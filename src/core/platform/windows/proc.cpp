// platform/windows/proc.cpp — the process table from SystemProcessInformation.
//
// One NtQuerySystemInformation call per tick returns every process with its
// cumulative CPU time (100ns), creation time, memory counters, I/O transfer
// counters, handle count and every thread's scheduler state — no OpenProcess,
// so nothing is blank for protected or other-user processes. See win_util.hpp
// for why this, not Toolhelp, is the right primitive.
//
// Identity: a pid is paired with its CreateTime everywhere (cross-tick deltas,
// the owner and command-line caches, start_sec for the kill path's pid-reuse
// guard), the exact analogue of Linux's starttime.
//
// Field notes, where Windows differs from /proc:
//   state    'R' when any thread is running, ready or on standby (i.e. wants
//            a CPU, which is what R means); 'T' when every thread is waiting
//            in a Suspended wait; else 'S'. NT has no zombies (an exited
//            process leaves the list) and no D-state census: both stay 0.
//   io       Read/WriteTransferCount: ALL I/O the process issued (files,
//            devices, pipes), as Task Manager's I/O columns show. NT keeps no
//            storage-layer-only per-process counter.
//   fds      the process's handle count — the Windows analogue of open fds.
//   footprint  private working set, Task Manager's default "Memory" column.
//   pageins  hard faults over the process's life.
//   nice     derived from the base priority's class (see win_util.hpp).
//   user     owner account, from the most authoritative source that answers
//            (resolved once per (pid, create), names cached per SID):
//              1. WTSEnumerateProcessesEx — one call, every process the
//                 caller may see (unelevated: its own and other sessions'
//                 user processes; service SIDs come back NULL)
//              2. the process token (PROCESS_QUERY_LIMITED_INFORMATION)
//              3. the Service Control Manager — the configured account of
//                 the service(s) hosted in that pid. Readable by any user,
//                 and it covers nearly every SYSTEM / LOCAL SERVICE /
//                 NETWORK SERVICE process an unelevated caller can't open.
//              4. fixed identities NT assigns by design: the kernel and
//                 session-manager processes (SYSTEM), the per-session DWM-n
//                 and UMFD-n virtual accounts, WUDFHost (LOCAL SERVICE).
//                 Only consulted for processes we could NOT open, so a user
//                 binary named csrss.exe still shows its real owner.
//              5. token inheritance: a process runs as its creator unless
//                 the creator passes another token, so an unreadable child
//                 of a known-owner parent shares its owner. services.exe is
//                 excluded — launching under per-service tokens is its job.
//            Elevated, step 1 answers for everything.
//   cmd      the command line; if the process can't be opened, the services
//            it hosts ("svchost.exe [BthAvctpSvc]"), else the image name.
//   load     NT keeps no load average, but its definition — an EMA of the
//            runnable-thread count — needs only the thread states this walk
//            already reads. Same 1/5/15-minute time constants as Linux.

#include "win_util.hpp"

#include <sddl.h>
#include <winsvc.h>
#include <wtsapi32.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_set>

namespace rockbottom {

namespace {

// KTHREAD_STATE. Transition = ready but its kernel stack is paged out;
// DeferredReady = readied, not yet assigned a processor. All want a CPU.
constexpr ULONG kThreadReady = 1, kThreadRunning = 2, kThreadStandby = 3, kThreadWaiting = 5,
                kThreadTransition = 6, kThreadDeferredReady = 7;
constexpr ULONG kWaitSuspended = 5;

int pid_of(HANDLE h) { return static_cast<int>(reinterpret_cast<ULONG_PTR>(h)); }

// WTSEnumerateProcessesExW (level 1) gives every process's owner SID in one
// call. Declared here and resolved from wtsapi32 at runtime: it's in every
// Windows since 7, but not in every SDK's headers (MinGW's lack it).
struct WtsProcInfoEx {
    DWORD  SessionId;
    DWORD  ProcessId;
    LPWSTR pProcessName;
    PSID   pUserSid;
    DWORD  NumberOfThreads;
    DWORD  HandleCount;
    DWORD  PagefileUsage;
    DWORD  PeakPagefileUsage;
    DWORD  WorkingSetSize;
    DWORD  PeakWorkingSetSize;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
};
struct WtsEx {
    using Enum = BOOL(WINAPI*)(HANDLE, DWORD*, DWORD, LPWSTR*, DWORD*);
    using Free = BOOL(WINAPI*)(int, PVOID, ULONG);
    Enum enumerate = nullptr;
    Free free_mem = nullptr;
    static const WtsEx& get() {
        static const WtsEx w = [] {
            WtsEx r;
            if (HMODULE m = ::LoadLibraryExW(L"wtsapi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
                r.enumerate = reinterpret_cast<Enum>(
                    reinterpret_cast<void*>(::GetProcAddress(m, "WTSEnumerateProcessesExW")));
                r.free_mem = reinterpret_cast<Free>(
                    reinterpret_cast<void*>(::GetProcAddress(m, "WTSFreeMemoryExW")));
                if (!r.enumerate || !r.free_mem) r = {};
            }
            return r;
        }();
        return w;
    }
};
constexpr int kWtsTypeProcessInfoLevel1 = 1;   // WTS_TYPE_CLASS
constexpr DWORD kWtsAnySession = 0xFFFFFFFEu;   // WTS_ANY_SESSION

std::string sid_string(PSID sid) {
    LPWSTR s = nullptr;
    if (!sid || !::ConvertSidToStringSidW(sid, &s)) return {};
    std::string out = win::narrow(s);
    ::LocalFree(s);
    return out;
}

std::string account_of(PSID sid) {
    wchar_t name[256], dom[256];
    DWORD nlen = 256, dlen = 256;
    SID_NAME_USE use;
    if (::LookupAccountSidW(nullptr, sid, name, &nlen, dom, &dlen, &use)) return win::narrow(name, nlen);
    return {};
}

// Owner through the process token: the fallback when WTS can't answer.
std::string token_owner_sid(int pid, PSID* out_sid, std::vector<std::byte>& buf) {
    win::Handle ph(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid)));
    if (!ph) return {};
    HANDLE tok = nullptr;
    if (!::OpenProcessToken(ph.get(), TOKEN_QUERY, &tok)) return {};
    win::Handle t(tok);
    DWORD need = 0;
    ::GetTokenInformation(tok, TokenUser, nullptr, 0, &need);
    if (need == 0) return {};
    buf.resize(need);
    if (!::GetTokenInformation(tok, TokenUser, buf.data(), need, &need)) return {};
    PSID sid = reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid;
    *out_sid = sid;
    return sid_string(sid);
}

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lc = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
        if (lc(a[i]) != lc(b[i])) return false;
    }
    return true;
}

// Localized name of a well-known SID ("SYSTEM", "LOCAL SERVICE", ...).
std::string well_known_account(WELL_KNOWN_SID_TYPE type) {
    alignas(SID) BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD len = sizeof sid;
    if (!::CreateWellKnownSid(type, nullptr, sid, &len)) return {};
    return account_of(sid);
}

// A service's configured start name -> the account shown in USER.
// "LocalSystem" is the SCM's spelling of SYSTEM and isn't an account name
// LookupAccountName knows; everything else ("NT AUTHORITY\LocalService",
// "NT SERVICE\Foo", ".\bob", "CORP\svc_sql") round-trips through its SID
// so it reads the way token-derived names do.
std::string service_account_display(const std::wstring& start) {
    if (start.empty()) return {};   // per-user service: runs as its session's user
    if (::_wcsicmp(start.c_str(), L"LocalSystem") == 0) return well_known_account(WinLocalSystemSid);
    alignas(SID) BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD slen = sizeof sid;
    wchar_t dom[256];
    DWORD dlen = 256;
    SID_NAME_USE use;
    if (::LookupAccountNameW(nullptr, start.c_str(), sid, &slen, dom, &dlen, &use))
        if (std::string a = account_of(sid); !a.empty()) return a;
    std::string s = win::narrow(start);
    if (const auto cut = s.find_last_of('\\'); cut != std::string::npos) s.erase(0, cut + 1);
    return s;
}

// Every running service process: pid -> the services it hosts and the
// account they run as. EnumServicesStatusEx and SERVICE_QUERY_CONFIG are
// granted to every authenticated user. Accounts are cached per service name
// in `acct_cache` (a running service can't change identity).
struct ServiceProc {
    std::vector<std::string> names;
    std::string account;            // empty: per-user service / unknown
};
std::unordered_map<int, ServiceProc> services_by_pid(
        std::unordered_map<std::string, std::string>& acct_cache) {
    std::unordered_map<int, ServiceProc> out;
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return out;
    struct Close { void operator()(SC_HANDLE h) const { ::CloseServiceHandle(h); } };
    const std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, Close> scm_guard(scm);

    constexpr DWORD kTypes = SERVICE_WIN32 | 0x40;   // | SERVICE_USER_SERVICE (not in every SDK)
    std::vector<std::byte> buf(64 * 1024);
    std::vector<std::byte> cfg;
    DWORD resume = 0;
    for (int round = 0; round < 32; ++round) {
        DWORD need = 0, n = 0;
        const BOOL ok = ::EnumServicesStatusExW(
            scm, SC_ENUM_PROCESS_INFO, kTypes, SERVICE_ACTIVE,
            reinterpret_cast<LPBYTE>(buf.data()), static_cast<DWORD>(buf.size()),
            &need, &n, &resume, nullptr);
        if (!ok && ::GetLastError() != ERROR_MORE_DATA) break;
        const auto* svc = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
        for (DWORD i = 0; i < n; ++i) {
            const DWORD pid = svc[i].ServiceStatusProcess.dwProcessId;
            if (pid == 0 || !svc[i].lpServiceName) continue;
            std::string name = win::narrow(svc[i].lpServiceName);
            auto cit = acct_cache.find(name);
            if (cit == acct_cache.end()) {
                std::string acct;
                if (SC_HANDLE sh = ::OpenServiceW(scm, svc[i].lpServiceName, SERVICE_QUERY_CONFIG)) {
                    DWORD cneed = 0;
                    ::QueryServiceConfigW(sh, nullptr, 0, &cneed);
                    if (cneed > 0 && cneed < (1u << 16)) {
                        cfg.resize(cneed);
                        auto* qc = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(cfg.data());
                        if (::QueryServiceConfigW(sh, qc, cneed, &cneed) && qc->lpServiceStartName)
                            acct = service_account_display(qc->lpServiceStartName);
                    }
                    ::CloseServiceHandle(sh);
                }
                if (acct_cache.size() > 4096) acct_cache.clear();
                cit = acct_cache.emplace(name, sys::sanitize_display(acct)).first;
            }
            ServiceProc& sp = out[static_cast<int>(pid)];
            if (sp.account.empty()) sp.account = cit->second;
            sp.names.push_back(std::move(name));
        }
        if (ok) break;                                   // that was the last batch
        if (n == 0) {                                    // one entry didn't fit
            if (need <= buf.size()) break;
            buf.resize(need);
        }
    }
    for (auto& [pid, sp] : out) std::sort(sp.names.begin(), sp.names.end());
    return out;
}

// Identities NT assigns by design, for processes we couldn't open. Kernel
// and session-manager processes are SYSTEM; DWM and the user-mode font
// driver run as per-session virtual accounts named for the session; the
// UMDF driver host runs as LOCAL SERVICE.
std::string fixed_identity(std::string_view image, unsigned session) {
    static constexpr std::string_view kSystem[] = {
        "System", "Secure System", "Registry", "Memory Compression",
        "smss.exe", "csrss.exe", "wininit.exe", "winlogon.exe", "services.exe",
        "lsass.exe", "LsaIso.exe", "NgcIso.exe",
    };
    for (std::string_view s : kSystem)
        if (iequals(image, s)) {
            static const std::string sys_name = well_known_account(WinLocalSystemSid);
            return sys_name;
        }
    if (iequals(image, "dwm.exe"))         return "DWM-" + std::to_string(session);
    if (iequals(image, "fontdrvhost.exe")) return "UMFD-" + std::to_string(session);
    if (iequals(image, "WUDFHost.exe")) {
        static const std::string ls = well_known_account(WinLocalServiceSid);
        return ls;
    }
    return {};
}

// Full command line. NtQueryInformationProcess(ProcessCommandLineInformation)
// needs only PROCESS_QUERY_LIMITED_INFORMATION (no reading the target's
// memory, unlike the PEB walk older tools do), and fails cleanly for
// protected processes; then the image path, then nothing.
std::string command_line(int pid) {
    win::Handle ph(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid)));
    if (!ph) return {};
    if (const auto qip = win::Ntdll::get().query_process) {
        std::vector<std::byte> buf(2048);
        for (int attempt = 0; attempt < 3; ++attempt) {
            ULONG need = 0;
            const win::NTSTATUS_ st = qip(ph.get(), win::kProcessCommandLineInformation,
                                          buf.data(), static_cast<ULONG>(buf.size()), &need);
            if (win::nt_ok(st)) {
                const auto* us = reinterpret_cast<const win::UnicodeStr*>(buf.data());
                if (us->Buffer && us->Length)
                    return win::narrow(us->Buffer, us->Length / sizeof(wchar_t));
                break;
            }
            if (need <= buf.size() || need > (1u << 20)) break;
            buf.resize(need);
        }
    }
    wchar_t path[MAX_PATH * 4];
    DWORD plen = static_cast<DWORD>(std::size(path));
    if (::QueryFullProcessImageNameW(ph.get(), 0, path, &plen)) return win::narrow(path, plen);
    return {};
}

}  // namespace

void Sampler::sample_procs(Snapshot& snap, SortKey sort, double dt) {
    const int want_detail_pid = detail_pid_.load(std::memory_order_relaxed);
    const bool want_all_hist = want_hist_.load(std::memory_order_relaxed);

    WinState& ws = *win_;
    if (!win::query_system_info(win::kSystemProcessInformation, ws.proc_buf)) return;

    std::vector<ProcInfo> out;
    std::unordered_map<int, ProcPrev> cur;
    out.reserve(prev_proc_.size() + 64);
    cur.reserve(prev_proc_.size() + 64);
    std::vector<std::size_t> need_owner;   // indices into `out`
    std::vector<std::size_t> need_cmd;     // indices into `out`: command line unreadable
    std::vector<std::uint64_t> creates;    // parallel to `out`
    std::vector<unsigned> sessions;        // parallel to `out`
    int total_procs = 0, total_threads = 0, running = 0;
    int runnable_threads = 0;              // load-average input

    const std::byte* const base = ws.proc_buf.data();
    const std::size_t cap = ws.proc_buf.size();
    for (std::size_t off = 0; off + sizeof(win::SysProcessInfo) <= cap; ) {
        const auto* sp = reinterpret_cast<const win::SysProcessInfo*>(base + off);
        const std::size_t next = sp->NextEntryOffset;
        const int pid = pid_of(sp->UniqueProcessId);
        // pid 0 is the System Idle Process: its "CPU" is the machine's idle
        // time, which no /proc has a row for and which would top every sort.
        if (pid > 0) {
            const std::uint64_t create = static_cast<std::uint64_t>(sp->CreateTime.QuadPart);
            const int nthreads = static_cast<int>(sp->NumberOfThreads);
            ++total_procs;
            total_threads += std::max(1, nthreads);

            auto prev_it = prev_proc_.find(pid);
            const bool same = prev_it != prev_proc_.end() && prev_it->second.starttime == create;
            const ProcPrev* pp = (!first_ && same && dt > 0) ? &prev_it->second : nullptr;
            ProcPrev& np = cur[pid];
            np.starttime = create;

            const std::uint64_t cpu100 = static_cast<std::uint64_t>(sp->UserTime.QuadPart) +
                                         static_cast<std::uint64_t>(sp->KernelTime.QuadPart);
            np.cpu_ticks = cpu100;
            double cpu_pct = 0;
            if (pp && cpu100 > pp->cpu_ticks)
                cpu_pct = 100.0 * static_cast<double>(cpu100 - pp->cpu_ticks) / (dt * 1e7);

            // Thread census: run state + context switches in one pass.
            bool runnable = false, all_suspended = nthreads > 0;
            std::uint64_t csw = 0;
            const std::size_t thr_bytes = static_cast<std::size_t>(nthreads) * sizeof(win::SysThreadInfo);
            if (off + sizeof(win::SysProcessInfo) + thr_bytes <= cap) {
                const auto* th = reinterpret_cast<const win::SysThreadInfo*>(sp + 1);
                for (int t = 0; t < nthreads; ++t) {
                    const ULONG st = th[t].ThreadState;
                    if (st == kThreadRunning || st == kThreadReady || st == kThreadStandby ||
                        st == kThreadTransition || st == kThreadDeferredReady) {
                        runnable = true;
                        ++runnable_threads;
                    }
                    if (!(st == kThreadWaiting && th[t].WaitReason == kWaitSuspended)) all_suspended = false;
                    csw += th[t].ContextSwitches;
                }
            } else {
                all_suspended = false;
            }
            const char state = runnable ? 'R' : all_suspended ? 'T' : 'S';
            if (state == 'R') ++running;

            const std::uint64_t io_r = static_cast<std::uint64_t>(sp->ReadTransferCount.QuadPart);
            const std::uint64_t io_w = static_cast<std::uint64_t>(sp->WriteTransferCount.QuadPart);
            ByteRate ior{}, iow{};
            if (pp) {
                if (io_r >= pp->io_read)  ior.per_sec = static_cast<double>(io_r - pp->io_read)  / dt;
                if (io_w >= pp->io_write) iow.per_sec = static_cast<double>(io_w - pp->io_write) / dt;
            }
            np.io_read = io_r;
            np.io_write = io_w;

            const std::uint64_t faults = sp->PageFaultCount;
            double faults_ps = 0, csw_ps = 0;
            if (pp) {
                if (faults >= pp->faults) faults_ps = static_cast<double>(faults - pp->faults) / dt;
                // A thread exiting removes its count from the sum; a drop is
                // not negative activity, so it reads as zero for the interval.
                if (pp->csw_valid && csw >= pp->csw) csw_ps = static_cast<double>(csw - pp->csw) / dt;
            }
            np.faults = faults;
            np.csw = csw;
            np.csw_valid = true;

            if (same) {
                np.cpu_hist = prev_it->second.cpu_hist;
                np.cpu_hist_len = prev_it->second.cpu_hist_len;
            }
            sys::push_hist(np.cpu_hist, np.cpu_hist_len,
                           static_cast<float>(std::clamp(cpu_pct / 100.0, 0.0, 1.0)));

            ProcInfo p;
            p.pid = pid;
            p.ppid = pid_of(sp->InheritedFromUniqueProcessId);
            p.name = sys::sanitize_display(
                win::narrow(sp->ImageName.Buffer, sp->ImageName.Length / sizeof(wchar_t)));
            if (p.name.empty()) p.name = pid == 4 ? "System" : "?";
            p.state = state;
            p.threads = std::max(1, nthreads);
            p.prio = static_cast<int>(sp->BasePriority);
            p.nice = win::nice_of_base_priority(sp->BasePriority);
            p.fds = static_cast<int>(sp->HandleCount);
            p.cpu = cpu_pct;
            p.cpu_ms = cpu100 / 10000;
            p.start_sec = win::filetime_to_unix(create);
            p.rss = Bytes{static_cast<std::uint64_t>(sp->WorkingSetSize)};
            p.virt = Bytes{static_cast<std::uint64_t>(sp->VirtualSize)};
            p.footprint = Bytes{static_cast<std::uint64_t>(sp->WorkingSetPrivateSize.QuadPart)};
            p.mem_share = Ratio::of(p.rss, ram_total_);
            p.faults_ps = faults_ps;
            p.csw_ps = csw_ps;
            p.pageins = sp->HardFaultCount;
            p.io_read = ior;
            p.io_write = iow;
            if (pid == want_detail_pid || want_all_hist) {
                p.cpu_history = np.cpu_hist;
                p.hist_len = np.cpu_hist_len;
            }

            if (auto it = ws.owner.find(pid); it != ws.owner.end() && it->second.first == create)
                p.user = it->second.second;
            else
                need_owner.push_back(out.size());

            // argv is fixed after CreateProcess: fetch once per (pid, create).
            if (auto it = cmd_cache_.find(pid); it != cmd_cache_.end() && it->second.first == create) {
                p.cmd = it->second.second;
            } else {
                std::string cl = command_line(pid);
                if (cl.empty()) {
                    p.cmd = p.name;            // provisional; services filled in below
                    need_cmd.push_back(out.size());
                } else {
                    cl = sys::sanitize_display(cl);
                    cmd_cache_[pid] = {create, cl};
                    p.cmd = std::move(cl);
                }
            }

            if (auto it = pid_ports_.find(pid); it != pid_ports_.end()) p.ports = it->second;

            creates.push_back(create);
            sessions.push_back(static_cast<unsigned>(sp->SessionId));
            out.push_back(std::move(p));
        }
        if (next == 0) break;
        off += next;
    }

    // The SCM census is only needed for processes first seen this tick that
    // nothing else could identify; build it at most once, on demand.
    std::optional<std::unordered_map<int, ServiceProc>> svc;
    const auto services = [&]() -> const std::unordered_map<int, ServiceProc>& {
        if (!svc) svc = services_by_pid(ws.svc_account);
        return *svc;
    };

    // ── owners for processes first seen this tick ──
    if (!need_owner.empty()) {
        std::unordered_map<int, std::string> sid_of;   // pid -> string SID
        std::unordered_map<std::string, PSID> sid_ptr;
        DWORD level = 1;
        WtsProcInfoEx* info = nullptr;
        DWORD count = 0;
        const WtsEx& wx = WtsEx::get();
        const bool wts = wx.enumerate &&
                         wx.enumerate(WTS_CURRENT_SERVER_HANDLE, &level, kWtsAnySession,
                                      reinterpret_cast<LPWSTR*>(&info), &count) && info;
        if (wts) {
            for (DWORD i = 0; i < count; ++i) {
                if (!info[i].pUserSid) continue;
                std::string s = sid_string(info[i].pUserSid);
                if (s.empty()) continue;
                sid_ptr.emplace(s, info[i].pUserSid);
                sid_of[static_cast<int>(info[i].ProcessId)] = std::move(s);
            }
        }
        std::vector<std::byte> tokbuf;
        std::vector<std::size_t> unresolved;
        for (std::size_t idx : need_owner) {
            ProcInfo& p = out[idx];
            std::string sid;
            PSID raw = nullptr;
            if (auto it = sid_of.find(p.pid); it != sid_of.end()) {
                sid = it->second;
                raw = sid_ptr[sid];
            } else {
                sid = token_owner_sid(p.pid, &raw, tokbuf);
            }
            std::string name;
            if (!sid.empty()) {
                auto nit = ws.sid_name.find(sid);
                if (nit == ws.sid_name.end()) {
                    if (ws.sid_name.size() > 4096) ws.sid_name.clear();
                    std::string acct = raw ? account_of(raw) : std::string{};
                    if (acct.empty()) acct = sid;   // unresolvable: show the SID, like a bare uid
                    nit = ws.sid_name.emplace(sid, sys::sanitize_display(acct)).first;
                }
                name = nit->second;
            }
            if (name.empty()) {
                if (auto it = services().find(p.pid); it != services().end())
                    name = it->second.account;
            }
            if (name.empty()) name = fixed_identity(p.name, sessions[idx]);
            if (name.empty()) { unresolved.push_back(idx); continue; }
            ws.owner[p.pid] = {creates[idx], name};
            p.user = std::move(name);
        }

        // Token inheritance, after every direct answer is in (a parent may
        // have been resolved above). The walk stops at a pid whose create
        // time is newer than its child's (pid reuse: not the real parent).
        if (!unresolved.empty()) {
            std::unordered_map<int, std::size_t> at;
            at.reserve(out.size());
            for (std::size_t i = 0; i < out.size(); ++i) at.emplace(out[i].pid, i);
            for (std::size_t idx : unresolved) {
                std::string name;
                std::size_t cur_i = idx;
                for (int depth = 0; depth < 16 && name.empty(); ++depth) {
                    const auto pit = at.find(out[cur_i].ppid);
                    if (pit == at.end() || pit->second == cur_i) break;
                    const std::size_t par = pit->second;
                    if (creates[par] > creates[cur_i]) break;
                    if (iequals(out[par].name, "services.exe")) break;
                    if (!out[par].user.empty() && out[par].user != "?") name = out[par].user;
                    cur_i = par;
                }
                // Cache even a failure (as "?") so an inaccessible process
                // doesn't cost an enumeration every tick of its life.
                if (name.empty()) name = "?";
                ProcInfo& p = out[idx];
                ws.owner[p.pid] = {creates[idx], name};
                p.user = std::move(name);
            }
        }
        if (wts) wx.free_mem(kWtsTypeProcessInfoLevel1, info, count);
    }

    // ── unreadable command lines: name the hosted services ──
    for (std::size_t idx : need_cmd) {
        ProcInfo& p = out[idx];
        std::string cl = p.name;
        if (auto it = services().find(p.pid); it != services().end()) {
            cl += " [";
            for (std::size_t i = 0; i < it->second.names.size(); ++i)
                cl += (i ? ", " : "") + it->second.names[i];
            cl += "]";
        }
        cl = sys::sanitize_display(cl);
        cmd_cache_[p.pid] = {creates[idx], cl};
        p.cmd = std::move(cl);
    }

    // Prune per-pid caches to the live set.
    if (cmd_cache_.size() > cur.size() * 2 + 64) {
        for (auto it = cmd_cache_.begin(); it != cmd_cache_.end(); )
            it = cur.count(it->first) ? std::next(it) : cmd_cache_.erase(it);
    }
    if (ws.owner.size() > cur.size() * 2 + 64) {
        for (auto it = ws.owner.begin(); it != ws.owner.end(); )
            it = cur.count(it->first) ? std::next(it) : ws.owner.erase(it);
    }

    prev_proc_ = std::move(cur);
    snap.proc_count = total_procs;
    snap.thread_count = total_threads;
    snap.running = running;
    snap.zombies = 0;   // NT has no zombie state
    snap.dstate = 0;    // no uninterruptible-wait census

    // ── load average: the kernel's own recurrence, at our sample spacing ──
    // Linux folds the runnable count into three EMAs every 5 s with
    // e^(-5/60), e^(-5/300), e^(-5/900); the continuous form e^(-dt/T)
    // makes that exact for any tick interval. Linux starts from 0 at boot;
    // we start on a machine that's already running and have no history, so
    // the raw EMA starts at 0 and is divided by its accumulated weight
    // 1 - e^(-elapsed/T) (bias correction): the shown value is the weighted
    // mean of the samples actually seen, never one instant posing as a
    // 15-minute average, and it converges to the plain EMA as time passes.
    {
        const double n = static_cast<double>(runnable_threads);
        static constexpr double kTau[3] = {60.0, 300.0, 900.0};
        if (!ws.load_seeded) {
            ws.load = {n, n, n};          // nothing else to show at t = 0
            ws.load_raw = {0, 0, 0};
            ws.load_elapsed = 0;
            ws.load_seeded = true;
        } else if (dt > 0) {
            ws.load_elapsed += dt;
            for (std::size_t i = 0; i < 3; ++i) {
                const double a = std::exp(-dt / kTau[i]);
                ws.load_raw[i] = ws.load_raw[i] * a + n * (1.0 - a);
                const double weight = 1.0 - std::exp(-ws.load_elapsed / kTau[i]);
                ws.load[i] = weight > 0 ? ws.load_raw[i] / weight : n;
            }
        }
        snap.cpu.loadavg = ws.load;
    }

    using Cmp = bool (*)(const ProcInfo&, const ProcInfo&);
    auto by = [](SortKey k) -> Cmp {
        switch (k) {
            case SortKey::Cpu:  return [](const ProcInfo& a, const ProcInfo& b){ return a.cpu > b.cpu; };
            case SortKey::Mem:  return [](const ProcInfo& a, const ProcInfo& b){ return a.rss.value > b.rss.value; };
            case SortKey::Io:   return [](const ProcInfo& a, const ProcInfo& b){
                    return (a.io_read.per_sec + a.io_write.per_sec)
                         > (b.io_read.per_sec + b.io_write.per_sec); };
            case SortKey::Pid:  return [](const ProcInfo& a, const ProcInfo& b){ return a.pid < b.pid; };
            case SortKey::Name: return [](const ProcInfo& a, const ProcInfo& b){ return a.name < b.name; };
            case SortKey::Port:
                return [](const ProcInfo& a, const ProcInfo& b){
                    const bool ha = !a.ports.empty(), hb = !b.ports.empty();
                    if (ha != hb) return ha;
                    if (ha && a.ports.front() != b.ports.front())
                        return a.ports.front() < b.ports.front();
                    return a.cpu > b.cpu;
                };
        }
        return [](const ProcInfo& a, const ProcInfo& b){ return a.cpu > b.cpu; };
    };
    std::sort(out.begin(), out.end(), by(sort));
    snap.procs = std::move(out);   // every process: tree mode needs full parentage
}

}  // namespace rockbottom
