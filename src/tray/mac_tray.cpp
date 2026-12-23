// tray/mac_tray.cpp — the C++ half of the macOS menu-bar extra (see mac_ui.h).

#include "tray.hpp"

#include "../model/app_group.hpp"
#include "../model/drain.hpp"
#include "../model/hour.hpp"
#include "mac_ui.h"
#include "../core/platform/darwin/mach_util.hpp"   // before any Apple header
#include "../core/sampler.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/ps/IOPowerSources.h>
#include <crt_externs.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <pwd.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

namespace rockbottom::tray {
namespace {

// Copy into a fixed buffer without cutting a UTF-8 character in half.
void put(char* dst, std::size_t cap, std::string_view s) {
    std::size_t n = std::min(s.size(), cap - 1);
    if (n < s.size())
        while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    std::memcpy(dst, s.data(), n);
    dst[n] = '\0';
}
template <std::size_t N>
void put(char (&dst)[N], std::string_view s) { put(dst, N, s); }

std::string exe_path_of(int pid) {
    char buf[PROC_PIDPATHINFO_MAXSIZE];
    const int n = ::proc_pidpath(pid, buf, sizeof buf);
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string{};
}

// Works for every process, including root's (login sits between a terminal and
// its shell), which PROC_PIDTBSDINFO does not.
bool kernel_info(int pid, kinfo_proc& k) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    std::size_t len = sizeof k;
    return ::sysctl(mib, 4, &k, &len, nullptr, 0) == 0 && len == sizeof k && k.kp_proc.p_pid == pid;
}

// The process the system bills for `pid`'s work: Safari, for a WebContent
// process. Not in a public header, so look it up and do without if it's gone.
int responsible_pid(int pid) {
    using Fn = int (*)(int);
    static const Fn fn = reinterpret_cast<Fn>(::dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid"));
    return fn ? fn(pid) : pid;
}

template <std::size_t N, std::size_t M>
int copy_tail(float (&dst)[M], const std::array<float, N>& src, int len) {
    const int have = std::clamp(len, 0, static_cast<int>(N));
    const int n = std::min(have, static_cast<int>(M));
    for (int i = 0; i < n; ++i) dst[i] = src[static_cast<std::size_t>(have - n + i)];
    return n;
}

// Battery detail the collector doesn't carry: real power flow and time left.
void read_battery_detail(RbTraySnap& out) {
    out.bat_minutes_left = out.bat_cycles = -1;
    const io_service_t svc = ::IOServiceGetMatchingService(0, ::IOServiceMatching("AppleSmartBattery"));
    if (!svc) return;
    auto number = [svc](CFStringRef key) -> std::int64_t {
        std::int64_t v = 0;
        if (CFTypeRef ref = ::IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0)) {
            if (::CFGetTypeID(ref) == ::CFNumberGetTypeID())
                ::CFNumberGetValue(static_cast<CFNumberRef>(ref), kCFNumberSInt64Type, &v);
            ::CFRelease(ref);
        }
        return v;
    };
    auto flag = [svc](CFStringRef key, bool otherwise) {
        bool v = otherwise;
        if (CFTypeRef ref = ::IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0)) {
            if (::CFGetTypeID(ref) == ::CFBooleanGetTypeID()) v = ::CFBooleanGetValue(static_cast<CFBooleanRef>(ref));
            ::CFRelease(ref);
        }
        return v;
    };
    out.bat_charging = flag(CFSTR("IsCharging"), false);
    out.bat_on_ac = flag(CFSTR("ExternalConnected"), out.bat_on_ac);   // the collector's is up to 15 s old
    // mA (signed: negative while draining) x mV
    out.bat_watts = static_cast<double>(number(CFSTR("Amperage"))) * static_cast<double>(number(CFSTR("Voltage"))) / 1e6;
    if (const auto c = number(CFSTR("CycleCount")); c > 0) out.bat_cycles = static_cast<int>(c);
    ::IOObjectRelease(svc);
    // Negative means "still estimating" or "on mains".
    if (const CFTimeInterval left = ::IOPSGetTimeRemainingEstimate(); left > 0)
        out.bat_minutes_left = static_cast<int>(left / 60);
}

// CPU energy a process has used in its life, in nanojoules: the kernel's own
// per-process counter (Apple silicon, macOS 13+). 0 where it can't be read,
// which includes every process of root's or another user's.
std::uint64_t energy_nj(int pid) {
#ifdef RUSAGE_INFO_V6
    rusage_info_v6 u{};
    if (::proc_pid_rusage(pid, RUSAGE_INFO_V6, reinterpret_cast<rusage_info_t*>(&u)) == 0) return u.ri_energy_nj;
#endif
    (void)pid;
    return 0;
}

// CLOCK_MONOTONIC keeps counting through sleep on macOS, so a nap shows up as a
// gap in the records instead of being cut out of them.
double clock_sec() { return static_cast<double>(::clock_gettime_nsec_np(CLOCK_MONOTONIC)) / 1e9; }

class Source {
public:
    Source() {
        // The panel shows neither ports nor accounts: don't collect them.
        sampler_.set_want_ports(false);
        sampler_.set_want_accounts(false);
        (void)sampler_.sample(SortKey::Cpu, /*fast=*/true);   // prime the deltas
    }

    void sample(RbTraySnap& out) {
        out = RbTraySnap{};
        const Snapshot s = sampler_.sample(SortKey::Cpu);

        out.health = static_cast<int>(s.verdict.level);
        put(out.headline, s.verdict.headline);
        put(out.detail, s.verdict.detail);
        out.uptime_sec = s.uptime_sec;

        out.cpu = s.cpu.total.v;
        out.cpu_user = s.cpu.user.v;
        out.cpu_sys = s.cpu.system.v;
        out.load1 = s.cpu.loadavg[0];
        out.cpu_temp_c = s.cpu.temp_c;
        out.cpu_hist_len = copy_tail(out.cpu_hist, s.cpu.total_history, s.cpu.total_hist_len);
        out.ncores = static_cast<int>(std::min<std::size_t>(s.cpu.cores.size(), RB_TRAY_CORES));
        for (int i = 0; i < out.ncores; ++i) {
            const CpuCore& c = s.cpu.cores[static_cast<std::size_t>(i)];
            out.core_use[i] = static_cast<float>(c.usage.v);
            out.core_eff[i] = c.kind == CoreKind::Eff;
        }

        out.mem_total = s.mem.total.value;
        out.mem_app = s.mem.app.value;
        out.mem_wired = s.mem.wired.value;
        out.mem_compressed = s.mem.compressed.value;
        // Activity Monitor's "Memory Used", the number people will compare
        // with, and the sum of the panel's bar. Not s.mem.used: that derives
        // from pages the kernel could reclaim, which overlap, and reads lower.
        out.mem_used = std::min(out.mem_total, out.mem_app + out.mem_wired + out.mem_compressed);
        out.swap_used = s.mem.swap_used.value;
        out.mem_pressure = mac::sysctl_num<int>("kern.memorystatus_vm_pressure_level").value_or(1);

        if (!s.gpus.empty()) {
            const GpuInfo& g = s.gpus.front();
            out.gpu_known = g.usage_known;
            out.gpu = g.usage.v;
            out.gpu_temp_c = g.temp_c;
            out.gpu_power_w = g.power_w;
            out.gpu_hist_len = copy_tail(out.gpu_hist, g.util_history, g.hist_len);
        }

        for (const NetIface& n : s.nets) {
            if (!is_physical_interface(n.name)) continue;
            out.net_rx += n.rx.per_sec;
            out.net_tx += n.tx.per_sec;
        }
        push(rx_hist_, out.net_rx);
        push(tx_hist_, out.net_tx);
        out.net_hist_len = static_cast<int>(rx_hist_.size());
        std::copy(rx_hist_.begin(), rx_hist_.end(), out.net_rx_hist);
        std::copy(tx_hist_.begin(), tx_hist_.end(), out.net_tx_hist);

        out.disk_read = s.disk_io.read.per_sec;
        out.disk_write = s.disk_io.write.per_sec;
        // "/" is the sealed system snapshot; the user's files are on Data.
        // Both report the same container, so either answers for free space.
        for (const DiskInfo& d : s.disks) {
            const bool data = d.mount == "/System/Volumes/Data";
            if (!data && (d.mount != "/" || out.disk_total != 0)) continue;
            out.disk_total = d.total.value;
            out.disk_used = d.used.value;
            if (data) break;
        }

        out.bat_present = s.battery.present;
        out.bat_percent = s.battery.percent;
        out.bat_on_ac = s.battery.charging;   // the collector means "on mains"
        if (out.bat_present) read_battery_detail(out);

        group(s.procs, out);
        blame(s.procs, out);
    }

private:
    struct Owner {
        std::uint64_t start_sec = 0;
        std::string   path;            // the group: an app bundle or executable
        bool          is_app = false;
        bool          main = false;    // the app's own executable, not a helper
        bool          seen = false;
        std::uint64_t energy = 0;      // energy_nj() at the last look, on battery
    };

    static void push(std::vector<float>& ring, double v) {
        if (ring.size() == RB_TRAY_HIST) ring.erase(ring.begin());
        ring.push_back(static_cast<float>(v));
    }

    static Owner find_owner(const ProcInfo& p) {
        Owner o;
        o.start_sec = p.start_sec;
        std::string exe = exe_path_of(p.pid);
        if (is_code_sign_clone(exe) && !app_bundle_of(p.cmd).empty()) exe = p.cmd;
        std::string_view bundle = app_bundle_of(exe);
        std::string boss_exe;
        if (bundle.empty() && is_xpc_service(exe)) {
            if (const int boss = responsible_pid(p.pid); boss > 0 && boss != p.pid) {
                boss_exe = exe_path_of(boss);
                bundle = app_bundle_of(boss_exe);
            }
        }
        if (bundle.empty()) {
            o.path = exe.empty() ? p.name : exe;
            return o;
        }
        o.path = bundle;
        o.is_app = true;
        // A helper's path goes deeper than MacOS/. Stop at the first space-dash
        // so a clone's arguments (--user-data-dir=/…) aren't read as path.
        const std::string dir = o.path + "/Contents/MacOS/";
        const std::string_view self = std::string_view(exe).substr(0, exe.find(" -"));
        o.main = self.starts_with(dir) && self.find('/', dir.size()) == std::string_view::npos;
        return o;
    }

    void group(const std::vector<ProcInfo>& procs, RbTraySnap& out) {
        struct Group { RbTrayProc row{}; bool has_main = false; };
        std::unordered_map<std::string_view, Group> groups;   // views into owners_
        const int self = self_pid();
        for (auto& [pid, o] : owners_) o.seen = false;

        // Resolve everything first: `groups` keys point into owners_ entries.
        for (const ProcInfo& p : procs) {
            Owner& o = owners_[p.pid];
            if (o.path.empty() || o.start_sec != p.start_sec) o = find_owner(p);
            o.seen = true;
        }
        std::erase_if(owners_, [](const auto& kv) { return !kv.second.seen; });

        for (const ProcInfo& p : procs) {
            if (p.pid == self) continue;
            const Owner& o = owners_.at(p.pid);
            Group& g = groups[o.path];
            RbTrayProc& r = g.row;
            const bool first = r.count++ == 0;
            r.cpu += p.cpu;
            r.mem += p.footprint.value ? p.footprint.value : p.rss.value;
            // The process an action applies to: the app's main one, otherwise
            // the oldest.
            const bool older = p.start_sec < r.start_sec || (p.start_sec == r.start_sec && p.pid < r.pid);
            if (first || (o.main && !g.has_main) || (o.main == g.has_main && older)) {
                r.pid = p.pid;
                r.start_sec = p.start_sec;
                r.is_app = o.is_app;
                put(r.user, p.user);
                put(r.path, o.path);
                put(r.name, o.path.starts_with('/') ? display_name_of(o.path) : std::string_view(p.name));
            }
            g.has_main = g.has_main || o.main;
        }

        std::vector<const RbTrayProc*> rows;
        rows.reserve(groups.size());
        for (const auto& [path, g] : groups) rows.push_back(&g.row);
        auto top = [&rows](RbTrayProc* dst, int& len, auto figure, double floor) {
            const std::size_t k = std::min<std::size_t>(RB_TRAY_PROCS, rows.size());
            std::partial_sort(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(k), rows.end(),
                              [&](const RbTrayProc* a, const RbTrayProc* b) {
                                  return std::pair(figure(*a), b->pid) > std::pair(figure(*b), a->pid);
                              });
            len = 0;
            for (std::size_t i = 0; i < k && figure(*rows[i]) >= floor; ++i) dst[len++] = *rows[i];
        };
        top(out.by_cpu, out.by_cpu_len, [](const RbTrayProc& r) { return r.cpu; }, 0.05);
        top(out.by_mem, out.by_mem_len, [](const RbTrayProc& r) { return static_cast<double>(r.mem); }, 1);
        remember(rows, out);
    }

    void remember(const std::vector<const RbTrayProc*>& rows, RbTraySnap& out) {
        std::vector<Hour::Load> loads;
        loads.reserve(rows.size());
        for (const RbTrayProc* r : rows) loads.push_back({r->path, r->name, r->cpu});
        hour_.add(clock_sec(), out.cpu, loads);
        for (int i = 0; i < RB_TRAY_MOMENTS; ++i) {
            RbTrayMoment& m = out.hour[i];
            const Hour::Slot* slot = hour_.at(i);
            m.cpu = slot ? slot->cpu : -1.0f;
            m.napps = slot ? slot->napps : 0;
            for (int a = 0; a < m.napps; ++a) {
                const Hour::App& app = slot->apps[static_cast<std::size_t>(a)];
                m.app_cpu[a] = app.cpu;
                put(m.app[a], app.name);
            }
        }
    }
    static_assert(RB_TRAY_MOMENTS == Hour::kSlots && static_cast<int>(Hour::kSlotSec) == RB_TRAY_MOMENT_SEC &&
                  RB_TRAY_MOMENT_APPS == Hour::kTop);

    // Charge the battery's drain to apps. Runs after group(), which resolved
    // the owners. rb counts itself here: a monitor that costs you battery
    // should say so.
    void blame(const std::vector<ProcInfo>& procs, RbTraySnap& out) {
        const bool on_battery = out.bat_present && !out.bat_on_ac;
        std::vector<Drain::Use> uses;
        if (on_battery) {
            uses.reserve(procs.size());
            for (const ProcInfo& p : procs) {
                const std::uint64_t e = energy_nj(p.pid);
                if (!e) continue;
                Owner& o = owners_.at(p.pid);
                // First look: a process born since the last sample is charged
                // from birth, the rest only from here on. (Drain drops what
                // the first sample on battery reports.)
                if (e > o.energy)
                    uses.push_back({o.path, o.path.starts_with('/') ? display_name_of(o.path) : std::string_view(o.path),
                                    static_cast<double>(e - o.energy) / 1e9});
                o.energy = e;
            }
        }
        drain_.add(clock_sec(), on_battery, -out.bat_watts, uses);

        out.drain_minutes = drain_.ready() ? static_cast<int>(drain_.seconds() / 60) : -1;
        if (out.drain_minutes < 0) return;
        for (const Drain::Share& s : drain_.top(RB_TRAY_DRAIN)) {
            out.drain_part[out.drain_len] = s.part;
            put(out.drain_app[out.drain_len++], s.name);
        }
    }

    Sampler                        sampler_;
    Hour                           hour_;
    Drain                          drain_;
    std::vector<float>             rx_hist_, tx_hist_;
    std::unordered_map<int, Owner> owners_;   // a path never changes: look it up once per process
};

// ── launching ───────────────────────────────────────────────────────────────

std::string home_dir() {
    if (const char* h = std::getenv("HOME"); h && *h == '/') return h;
    const passwd* pw = ::getpwuid(::getuid());
    return pw && pw->pw_dir ? pw->pw_dir : "";
}

std::string support_dir() {
    const std::string home = home_dir();
    if (home.empty()) return {};
    const std::string dir = home + "/Library/Application Support/rockbottom";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return std::filesystem::is_directory(dir, ec) ? dir : std::string{};
}

// This binary's absolute path with a final symlink left alone: Homebrew and
// friends keep the link stable and move what it points at, and "Start at
// Login" has to survive an upgrade.
std::string stable_exe_path() {
    std::uint32_t len = 0;
    (void)::_NSGetExecutablePath(nullptr, &len);
    std::string raw(len, '\0');
    if (::_NSGetExecutablePath(raw.data(), &len) != 0) return {};
    raw.resize(std::strlen(raw.c_str()));
    const std::filesystem::path p(raw);
    std::error_code ec;
    const auto dir = std::filesystem::canonical(p.has_parent_path() ? p.parent_path() : ".", ec);
    return ec ? std::string{} : (dir / p.filename()).string();
}

// The host holds this lock for its whole life; the kernel drops it if it dies.
int open_lock(const std::string& dir) {
    return ::open((dir + "/tray.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
}

bool host_running(const std::string& dir) {
    const int fd = open_lock(dir);
    if (fd < 0) return false;
    const bool held = ::flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    ::close(fd);
    return held;
}

int spawn_host(const std::string& exe) {
    // Remember the terminal we were started from: rb opens there later. The
    // variable itself is removed, since it would claim we ARE that terminal.
    if (const char* id = std::getenv("__CFBundleIdentifier")) ::setenv("RB_TRAY_TERMINAL", id, 1);
    ::unsetenv("__CFBundleIdentifier");

    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    ::posix_spawn_file_actions_init(&files);
    ::posix_spawnattr_init(&attr);
    for (int fd = 0; fd < 3; ++fd)
        ::posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_RDWR, 0);
    // Its own session, so closing this terminal doesn't take the tray with it.
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_CLOEXEC_DEFAULT);
    std::string arg0 = exe, arg1 = "--tray-host";
    char* argv[] = {arg0.data(), arg1.data(), nullptr};
    pid_t pid = 0;
    const int err = ::posix_spawn(&pid, exe.c_str(), &files, &attr, argv, *::_NSGetEnviron());
    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&files);
    return err;
}

// One environment variable of another of our own processes.
std::string env_of(int pid, std::string_view name) {
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, pid};
    std::size_t len = 0;
    if (::sysctl(mib, 3, nullptr, &len, nullptr, 0) != 0 || len <= sizeof(int)) return {};
    std::string buf(len, '\0');
    if (::sysctl(mib, 3, buf.data(), &len, nullptr, 0) != 0 || len <= sizeof(int)) return {};
    buf.resize(len);
    // argc, executable path, padding, argv[], envp[] — all NUL-separated. The
    // name is specific enough to search for without counting through argv.
    const std::string key = '\0' + std::string(name) + '=';
    const std::size_t at = buf.find(key, sizeof(int));
    return at == std::string::npos ? std::string{} : std::string(buf.c_str() + at + key.size());
}

}  // namespace

int start() {
    if (::geteuid() == 0) {
        std::fputs("rb: run --tray as yourself, not with sudo: the menu bar belongs to your login\n", stderr);
        return 1;
    }
    if (!rb_tray_ui_available()) {
        std::fputs("rb: --tray needs a logged-in desktop session (this looks like ssh)\n", stderr);
        return 1;
    }
    const std::string dir = support_dir(), exe = stable_exe_path();
    if (dir.empty() || exe.empty()) {
        std::fputs("rb: couldn't start the menu bar item (no home directory?)\n", stderr);
        return 1;
    }
    if (host_running(dir)) {
        std::puts("rockbottom is already in the menu bar.");
        return 0;
    }
    if (const int err = spawn_host(exe)) {
        std::fprintf(stderr, "rb: couldn't start the menu bar item (%s)\n", std::strerror(err));
        return 1;
    }
    std::puts("rockbottom is now in the menu bar: click it for the live panel,\n"
              "right-click for the icon style and \"Start at Login\".");
    return 0;
}

int host() {
    if (::geteuid() == 0 || !rb_tray_ui_available()) return 1;
    const std::string dir = support_dir(), exe = stable_exe_path();
    if (dir.empty() || exe.empty()) return 1;
    const int lock = open_lock(dir);   // held until exit
    if (lock < 0 || ::flock(lock, LOCK_EX | LOCK_NB) != 0) return 0;
    (void)::chdir("/");   // don't pin the volume we happened to start from
    std::signal(SIGHUP, SIG_IGN);
    const char* terminal = std::getenv("RB_TRAY_TERMINAL");
    return rb_tray_ui_run(exe.c_str(), dir.c_str(), terminal ? terminal : "");
}

int render(const char* dir) { return rb_tray_ui_render(dir); }

}  // namespace rockbottom::tray

// ── the C surface mac_ui.m calls ────────────────────────────────────────────

using namespace rockbottom;

extern "C" void rb_tray_sample(RbTraySnap* out) {
    // Never destroyed: Quit calls exit() from the main thread while the
    // sampling queue may still be inside it.
    static auto* const source = new tray::Source;
    source->sample(*out);
}

extern "C" void rb_tray_format_bytes(uint64_t bytes, char* out, size_t n) {
    tray::put(out, n, humanize_bytes(bytes));
}

extern "C" void rb_tray_format_rate(double bps, char* out, size_t n) {
    tray::put(out, n, humanize_rate(ByteRate{bps}));
}

extern "C" bool rb_tray_kill(int pid, uint64_t start_sec, bool force, char* err, size_t n) {
    kinfo_proc k{};
    if (pid <= 1 || !tray::kernel_info(pid, k) ||
        static_cast<uint64_t>(k.kp_proc.p_starttime.tv_sec) != start_sec) {
        tray::put(err, n, pid <= 1 ? "It's part of macOS." : "It has already exited.");
        return false;
    }
    if (k.kp_eproc.e_ucred.cr_uid != ::geteuid()) {
        tray::put(err, n, "It belongs to macOS or another user. Run sudo rb in a terminal to end it.");
        return false;
    }
    const std::string why = signal_process(pid, force ? SIGKILL : SIGTERM);
    tray::put(err, n, why);
    return why.empty();
}

extern "C" int rb_tray_find_tui(int* ancestors, int max, char* bundle, size_t n) {
    if (n) bundle[0] = '\0';
    const std::string me = tray::exe_path_of(::getpid());
    const int cap = ::proc_listallpids(nullptr, 0);
    if (me.empty() || cap <= 0) return -1;
    std::vector<int> pids(static_cast<std::size_t>(cap) + 64);
    const int got = ::proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(int)));
    for (int i = 0; i < got; ++i) {
        const int pid = pids[static_cast<std::size_t>(i)];
        kinfo_proc k{};
        // Same binary, on a terminal: a TUI. (The tray host has no terminal.)
        if (pid == ::getpid() || tray::exe_path_of(pid) != me || !tray::kernel_info(pid, k) ||
            k.kp_eproc.e_tdev == static_cast<dev_t>(-1))
            continue;
        int count = 0;
        for (int up = k.kp_eproc.e_ppid; up > 1 && count < max; up = k.kp_eproc.e_ppid) {
            ancestors[count++] = up;
            if (!tray::kernel_info(up, k)) break;
        }
        // iTerm and tmux run shells under a daemon that isn't a child of the
        // window's app, but the environment still names the app.
        tray::put(bundle, n, tray::env_of(pid, "__CFBundleIdentifier"));
        return count;
    }
    return -1;
}
