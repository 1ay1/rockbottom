// collectors/proc.cpp — walk /proc/<pid>/{stat,io}, compute per-proc CPU%.

#include "../../sampler.hpp"
#include "procfs.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <ctime>
#include <time.h>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <unordered_map>
#include <unordered_set>
#include <sys/syscall.h>
#include <unistd.h>

namespace rockbottom {

using namespace procfs;

namespace {

// How long a process has run, all its threads, to the nanosecond: its CPU
// clock, which the scheduler keeps. A fifth of what reading its stat costs,
// and a hundred thousand times as fine as stat's ticks. False where there is
// no such process, or no such clocks (some sandboxes).
bool cpu_clock(int pid, std::uint64_t& ns) {
    timespec ts{};
    const auto id = static_cast<clockid_t>((~static_cast<unsigned>(pid) << 3) | 2u);   // CPUCLOCK_SCHED of the whole process
    if (::clock_gettime(id, &ts) != 0) return false;
    ns = static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ull + static_cast<std::uint64_t>(ts.tv_nsec);
    return true;
}

// A process that hasn't run is read again all the same once in this long, for
// the little that can change about it from outside: its priority being set,
// its memory being taken back. Sooner while the kernel IS taking memory back
// (`taking`), for then what an idle process holds is what shrinks. And not
// all of them in the same tick.
std::chrono::milliseconds idle_reread(int pid, bool taking) {
    return std::chrono::milliseconds(taking ? 2000 + (pid & 7) * 250 : 8000 + (pid & 7) * 500);
}

// Under this share of a core a process counts as quiet: a timer going off, a
// poll coming back. A fifth of a percent is two milliseconds of a second.
constexpr double kQuiet = 0.002;
// And once a quiet one has run this much since it was read, it is read.
constexpr std::uint64_t kUnreadNs = 20000000;

// Whether `pid` is a process (and not one thread of one, or nobody): a
// descriptor for it can be had. -1 if the kernel won't say this way.
int is_process(int pid) {
#if defined(__ANDROID__)
    // An app's sandbox there ends the process for a system call it doesn't
    // know, where others say no: not tried.
    (void)pid;
    return -1;
#else
    const long fd = ::syscall(434 /* pidfd_open */, pid, 0u);
    if (fd >= 0) {
        ::close(static_cast<int>(fd));
        return 1;
    }
    return errno == ENOSYS || errno == EPERM ? -1 : 0;
#endif
}

}  // namespace

void Sampler::sample_procs(Snapshot& snap, SortKey sort, double dt) {
    ++procs_tick_;
    const auto now = std::chrono::steady_clock::now();
    // Who is there. /proc/stat counts every task ever started, and sample_cpu
    // has just read it: while that stands still nobody new can have come, and
    // those who left are found out one by one below. So nothing is listed
    // unless something was started since it last was.
    //
    // And then the kernel gives a new task the next free number after the
    // last it gave, which /proc/loadavg tells. So the new ones are among the
    // few numbers since: those are asked about, one cheap call each, instead of
    // /proc being listed, which costs by how many processes there ARE. /proc is
    // still listed every ten seconds, for what can pick its own number.
    bool listed = !(prev_proc_.empty() || forks_ == 0 || forks_ != procs_forks_);
    if (!listed && !prev_proc_.empty() && forks_ != 0 && can_probe_ && procs_last_pid_ > 0 && last_pid_ > procs_last_pid_ &&
        last_pid_ - procs_last_pid_ <= 512 && now - procs_listed_at_ < std::chrono::seconds(10)) {
        listed = true;
        const std::size_t before = pid_order_.size();
        for (int pid = procs_last_pid_ + 1; pid <= last_pid_ && listed; ++pid) {
            const int is = is_process(pid);
            if (is > 0 && !prev_proc_.contains(pid)) pid_order_.push_back(pid);
            if (is < 0) {   // not to be had here: list, now and from now on
                can_probe_ = listed = false;
                pid_order_.resize(before);
            }
        }
        if (listed && pid_order_.size() != before) {
            std::sort(pid_order_.begin(), pid_order_.end());
            pid_order_.erase(std::unique(pid_order_.begin(), pid_order_.end()), pid_order_.end());
        }
    }
    if (listed) {
        procs_forks_ = forks_;
        procs_last_pid_ = last_pid_;
    } else {
        DIR* proc = ::opendir("/proc");
        if (!proc) return;
        pid_order_.clear();
        for (dirent* e; (e = ::readdir(proc)) != nullptr;) {
            if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
            // Validated pid parse: reject overflow / trailing garbage (a malformed
            // /proc entry must not masquerade as pid 0). strtol over atoi.
            char* pend = nullptr;
            const long pidl = std::strtol(e->d_name, &pend, 10);
            if (pend == e->d_name || *pend != '\0' || pidl <= 0 || pidl > INT_MAX) continue;
            pid_order_.push_back(static_cast<int>(pidl));
        }
        ::closedir(proc);
        procs_forks_ = forks_;
        procs_last_pid_ = last_pid_;
        procs_listed_at_ = now;
    }

    std::vector<ProcInfo> out;
    out.reserve(pid_order_.size());
    // Sum of every visible process's CPU% this tick. On Android/Termux, where
    // /proc/stat is sandbox-blocked, this is the ONLY way to know aggregate
    // load — we can still read our own uid's /proc/<pid>/stat.
    double proc_cpu_sum = 0;
    int total_procs = 0, total_threads = 0, running = 0, zombies = 0, dstate = 0;
    // CPU ticks a single core accrues over this interval. cpu% below is
    // reported as "% of one core" (100% = one full core saturated), matching
    // the darwin backend's 100*ns/(dt*1e9). Deliberately NOT multiplied by
    // ncpu_.
    const double dt_ticks = dt * static_cast<double>(clk_tck_);
    // The pid whose expensive detail-only files (status, fd) we bother to read
    // this tick — the process the UI has open, or 0 for none. Loaded once.
    const int want_detail_pid = detail_pid_.load(std::memory_order_relaxed);
    // The users pane sums every process's ring into a per-user trace, so it
    // needs the ring on EVERY row — not just the inspected pid.
    const bool want_all_hist = want_hist_.load(std::memory_order_relaxed);
    const bool read_all = touched_.exchange(false, std::memory_order_relaxed);
    const bool taking = now - mem_taken_at_ < std::chrono::seconds(20);
    const auto quiet_ns = static_cast<std::uint64_t>(std::clamp(dt, 0.1, 10.0) * 1e9 * kQuiet);

    // Boot epoch (seconds) = now - uptime; a process's start_sec is then
    // boot_epoch + starttime_ticks/CLK_TCK. Computed ONCE and cached: both
    // time() and uptime quantize to seconds, so recomputing per tick made the
    // result jitter ±1s and every process age wobble frame to frame.
    if (boot_epoch_ == 0)
        boot_epoch_ = static_cast<std::uint64_t>(std::time(nullptr)) - uptime_sec();
    const std::uint64_t boot_epoch = boot_epoch_;

    // Scratch reused across EVERY pid this tick, so the per-process reads
    // don't churn the allocator.
    std::string path;
    path.reserve(64);
    std::string& fbuf = file_buf_;
    char pid_name[16];
    auto proc_path = [&](const char* leaf) -> const char* {
        path.assign("/proc/");
        path += pid_name;
        path += leaf;
        return path.c_str();
    };
    const auto count = [&](const ProcInfo& p) {
        ++total_procs;
        total_threads += p.threads;
        if (p.state == 'R') ++running;
        if (p.state == 'Z') ++zombies;
        if (p.state == 'D') ++dstate;
    };
    // Hand a process's row out. What only some want of it goes on the copy.
    const auto give = [&](int pid, const ProcPrev& np, bool detail) {
        ProcInfo& p = out.emplace_back(np.row);
        // The 48-float per-process history ring feeds the detail pane, for the
        // selected pid, and the users pane, for all: nobody else gets a copy.
        if (detail || want_all_hist) {
            p.cpu_history = np.cpu_hist;
            p.hist_len = np.cpu_hist_len;
        }
        if (auto it = pid_ports_.find(pid); it != pid_ports_.end()) p.ports = it->second;
    };
    const auto note_cpu = [](ProcPrev& np, double cpu_pct) {
        auto& ring = np.cpu_hist;
        int& rl = np.cpu_hist_len;
        const float sample = static_cast<float>(std::clamp(cpu_pct / 100.0, 0.0, 1.0));
        if (rl < static_cast<int>(ring.size())) {
            ring[static_cast<std::size_t>(rl++)] = sample;
        } else {
            std::move(ring.begin() + 1, ring.end(), ring.begin());
            ring.back() = sample;
        }
    };

    for (const int pid : pid_order_) {
        auto slot = prev_proc_.find(pid);
        ProcPrev* was = slot != prev_proc_.end() ? &slot->second : nullptr;
        const bool want_detail = (pid == want_detail_pid);

        std::uint64_t ns = 0;
        const bool clocked = !(was && was->no_clock) && cpu_clock(pid, ns);
        if (!clocked && was && was->has_ns) continue;   // it had a clock: it is gone

        // What it used since the last tick is known already, exactly. If that
        // is nothing, it is as it was; if next to nothing, nearly: no file of
        // it is read, and its row is handed out again with the CPU it did use.
        // It is read in full every few seconds all the same, sooner if it ran,
        // and at once when the little it ran adds up. (A pid given to a new
        // process has a clock that starts over, and is read.)
        const std::uint64_t ran_ns = clocked && was && was->has_ns && ns >= was->cpu_ns ? ns - was->cpu_ns : ~0ull;
        if (ran_ns < quiet_ns && was->row_ok && !was->reread && !want_detail && !read_all && !first_ &&
            was->unread_ns + ran_ns < kUnreadNs && now - was->read_at < idle_reread(pid, taking || was->unread_ns + ran_ns != 0)) {
            ProcPrev& np = *was;
            np.seen = procs_tick_;
            np.cpu_ns = ns;
            np.unread_ns += ran_ns;
            const double cpu_pct = dt > 0 ? 100.0 * static_cast<double>(ran_ns) / (dt * 1e9) : 0.0;
            proc_cpu_sum += cpu_pct;
            note_cpu(np, cpu_pct);
            ProcInfo& r = np.row;
            r.cpu = cpu_pct;
            r.cpu_ms = ns / 1000000;
            r.csw_ps = 0;
            // One that hasn't run at all did nothing; one that ran a little
            // keeps the rates it was last read with until it is read again.
            if (np.unread_ns == 0) {
                r.io_read = r.io_write = {};
                r.faults_ps = 0;
            }
            count(r);
            give(pid, np, false);
            continue;
        }

        *std::to_chars(pid_name, pid_name + sizeof pid_name - 1, pid).ptr = '\0';
        if (!pid_fds_.read(pid, pid_name, procfs::PidFds::Stat, fbuf)) continue;
        const std::string& stat = fbuf;
        if (stat.empty()) continue;

        // comm sits in parens and may itself contain spaces/parens.
        auto lp = stat.find('('), rp = stat.rfind(')');
        if (lp == std::string::npos || rp == std::string::npos || rp < lp) continue;
        // comm is settable by the process (prctl(PR_SET_NAME)) — untrusted.
        // Strip terminal-control bytes now so neither p.name nor the [comm]
        // kernel-thread fallback can inject an escape sequence when drawn.
        std::string comm = sys::sanitize_display(stat.substr(lp + 1, rp - lp - 1));

        // Pointer-walk the numeric tail (fields 3..22) instead of building an
        // istringstream: allocation-free, no locale/sentry overhead. `ok`
        // trips false the moment a field is missing so a process that died
        // mid-read (truncated stat) is skipped rather than parsed into
        // garbage that would corrupt the CPU% delta.
        const char* c = stat.c_str() + rp + 1;
        bool ok = true;
        auto skip_ws = [&] { while (*c == ' ' || *c == '\t') ++c; };
        auto next_u64 = [&]() -> std::uint64_t {
            skip_ws();
            if (*c < '0' || *c > '9') { ok = false; return 0; }
            std::uint64_t v = 0;
            for (; *c >= '0' && *c <= '9'; ++c) v = v * 10 + static_cast<std::uint64_t>(*c - '0');
            return v;
        };
        auto next_i64 = [&]() -> long long {
            skip_ws();
            const bool minus = *c == '-';
            if (minus) ++c;
            const auto v = static_cast<long long>(next_u64());
            return minus ? -v : v;
        };
        auto skip_field = [&] { skip_ws(); while (*c && *c != ' ' && *c != '\t') ++c; };

        char state = '?';
        { skip_ws(); if (*c) state = *c++; else ok = false; }   // field 3
        int ppid = static_cast<int>(next_i64());                // field 4
        for (int i = 0; i < 5; ++i) skip_field();               // 5..9
        std::uint64_t minflt = next_u64(); (void)next_u64();    // 10 minflt, 11 cminflt
        std::uint64_t majflt = next_u64(); (void)next_u64();    // 12 majflt, 13 cmajflt
        std::uint64_t utime  = next_u64();                      // 14
        std::uint64_t stime  = next_u64();                      // 15
        skip_field(); skip_field();                             // 16 cutime, 17 cstime
        long prio = static_cast<long>(next_i64());              // 18 priority
        long nice = static_cast<long>(next_i64());              // 19 nice
        int threads = static_cast<int>(next_i64());             // 20
        skip_field();                                           // 21 itrealvalue
        std::uint64_t starttime = next_u64();                   // 22 starttime
        std::uint64_t virt_bytes = next_u64();                  // 23 vsize
        std::int64_t rss_pages_raw = next_i64();                // 24 rss

        // A truncated stat (process exited between readdir and read) fails the
        // running parse — drop the row rather than emit a corrupt sample.
        if (!ok) continue;

        // Guard the delta state against PID reuse: a recycled pid points at a
        // brand-new process whose cumulative counters are unrelated to the
        // dead one's. starttime (immutable per process) disambiguates them, so
        // a reused pid is treated as "no previous sample" (0 rates this tick)
        // instead of diffing against a stranger and emitting a phantom CPU/IO
        // spike that would sort to the top and can trip the verdict.
        if (was && was->starttime != starttime) *was = ProcPrev{};
        const bool have_prev = !first_ && was && was->starttime == starttime;
        ProcPrev& np = was ? *was : prev_proc_[pid];
        // Rates are over the time since it was last read, which for a quiet
        // one is more than a tick.
        const double since = have_prev && np.row_ok ? std::chrono::duration<double>(now - np.read_at).count() : 0.0;
        const double since_io = have_prev && np.row_ok ? std::chrono::duration<double>(now - np.io_at).count() : 0.0;
        const bool ran = !(clocked && np.has_ns && have_prev && ns == np.io_ns);   // since its I/O was last asked

        // CPU over the tick: from the clock where there is one, to the
        // nanosecond; else from stat's ticks, which are hundredths of a second.
        const std::uint64_t cpu_ticks = utime + stime;
        double cpu_pct = 0;
        if (have_prev && clocked && np.has_ns && dt > 0) {
            if (ns > np.cpu_ns) cpu_pct = 100.0 * static_cast<double>(ns - np.cpu_ns) / (dt * 1e9);
        } else if (have_prev && dt_ticks > 0) {
            if (cpu_ticks > np.cpu_ticks) cpu_pct = 100.0 * static_cast<double>(cpu_ticks - np.cpu_ticks) / dt_ticks;
        }
        proc_cpu_sum += cpu_pct;
        np.starttime = starttime;
        np.cpu_ticks = cpu_ticks;
        np.cpu_ns = ns;
        np.has_ns = clocked;
        np.no_clock = !clocked;
        np.ppid = ppid;
        np.seen = procs_tick_;
        np.read_at = now;
        np.unread_ns = 0;
        np.reread = false;

        // vsize and resident pages are fields 23/24 of the stat record we
        // already parsed: no statm.
        const std::uint64_t rss_pages = rss_pages_raw > 0
            ? static_cast<std::uint64_t>(rss_pages_raw) : 0;
        Bytes rss{rss_pages * static_cast<std::uint64_t>(page_size_)};

        // Per-process block-device I/O from /proc/<pid>/io. read_bytes /
        // write_bytes are cumulative bytes actually fetched from / sent to the
        // storage layer (not page-cache hits). Readable only for our own
        // processes unless privileged; unreadable rows just stay at 0.
        //
        // Not asked of a pid that already refused us: permission on
        // /proc/pid/io doesn't change without an exec, and an exec changes
        // starttime, which starts this entry over. Nor of one that hasn't
        // run: its counters are where they were.
        //
        // And one that did no I/O the last few times it was asked is asked
        // every few seconds: most of what runs computes, or waits.
        std::uint64_t io_r = np.io_read, io_w = np.io_write;
        const bool skip_io = have_prev && (np.io_denied || !ran || (np.io_same >= 3 && since_io < 2.5));
        ByteRate ior{}, iow{};
        if (!skip_io) {
            // stat/comm are fully parsed above, so fbuf is free to reuse here.
            const bool io_ok = pid_fds_.read(pid, pid_name, procfs::PidFds::Io, fbuf);
            const std::string& io = fbuf;
            io_r = io_w = 0;
            if (auto pos = io.find("read_bytes:"); pos != std::string::npos)
                io_r = std::strtoull(io.c_str() + pos + 11, nullptr, 10);
            if (auto pos = io.find("write_bytes:"); pos != std::string::npos)
                io_w = std::strtoull(io.c_str() + pos + 12, nullptr, 10);
            if (have_prev && since_io > 0) {
                if (io_r >= np.io_read) ior.per_sec = static_cast<double>(io_r - np.io_read) / since_io;
                if (io_w >= np.io_write) iow.per_sec = static_cast<double>(io_w - np.io_write) / since_io;
            }
            np.io_same = have_prev && io_r == np.io_read && io_w == np.io_write ? static_cast<std::uint8_t>(std::min(np.io_same + 1, 3)) : std::uint8_t{0};
            np.io_denied = !io_ok;   // latch the refusal
            np.io_at = now;
            np.io_ns = ns;
        }
        np.io_read = io_r;
        np.io_write = io_w;

        // Context switches from /proc/pid/status (voluntary + involuntary).
        // This is a LARGE file and its only consumer is the process detail
        // pane, so read it ONLY for the pid the UI is inspecting (see
        // set_detail_pid). Every other row keeps csw at 0.
        std::uint64_t csw_total = np.csw;
        bool csw_read = false;
        if (want_detail) {
            std::string st = slurp(proc_path("/status"));
            std::uint64_t voluntary = 0, involuntary = 0;
            if (sys::line_value(st, "voluntary_ctxt_switches:", voluntary) &&
                sys::line_value(st, "nonvoluntary_ctxt_switches:", involuntary)) {
                csw_total = voluntary + involuntary;
                csw_read = true;
            }
        }

        // Page-fault + context-switch RATES: cumulative counters (majflt is
        // the honest "had to hit disk" fault; total faults = min+maj) diffed
        // across the tick.
        const std::uint64_t faults_total = minflt + majflt;
        double faults_ps = 0, csw_ps = 0;
        if (have_prev && since > 0) {
            if (faults_total >= np.faults)
                faults_ps = static_cast<double>(faults_total - np.faults) / since;
            // /proc/status is sampled only for the detail pid. Its first detail
            // tick establishes a baseline instead of reporting the process's
            // lifetime context-switch count as a one-tick rate.
            if (csw_read && np.csw_valid && csw_total >= np.csw)
                csw_ps = static_cast<double>(csw_total - np.csw) / since;
        }
        np.faults = faults_total;
        np.csw = csw_total;
        np.csw_valid = csw_read;   // a carried value is no baseline for a later one

        // Rolling per-process cpu% ring, so the detail pane can graph the
        // process like htop's meter.
        note_cpu(np, cpu_pct);

        // The row is the one kept for it: its strings are there already.
        ProcInfo& p = np.row;
        p.pid = pid;
        p.ppid = ppid;
        p.state = state;
        p.threads = std::max(1, threads);
        p.cpu = cpu_pct;
        p.prio = static_cast<int>(prio);
        p.nice = static_cast<int>(nice);
        p.cpu_ms = clocked ? ns / 1000000 : (utime + stime) * 1000ULL / static_cast<std::uint64_t>(clk_tck_);
        if (starttime > 0)
            p.start_sec = boot_epoch + starttime / static_cast<std::uint64_t>(clk_tck_);
        p.rss = rss;
        p.virt = Bytes{virt_bytes};
        p.mem_share = Ratio::of(rss, ram_total_);
        p.io_read = ior;
        p.io_write = iow;
        p.faults_ps = faults_ps;
        p.csw_ps = csw_ps;
        p.pageins = majflt;   // lifetime major faults = blocking disk pageins

        // Full command line from /proc/pid/cmdline: NUL-separated argv. It
        // stays as it is until the process becomes another program, so it is
        // read once, and again when the name the kernel has for it changes,
        // which it does on exec. (A pid given to a new process starts this
        // entry over, by its starttime.) Kernel threads have an empty cmdline
        // → fall back to [comm].
        const auto name_for = [&] {
            return comm.size() >= 15 ? sys::whole_name(comm, std::string_view(p.cmd).substr(0, p.cmd.find(' '))) : comm;
        };
        if (np.cmd_ok && np.row_ok && name_for() != p.name) np.cmd_ok = false;
        if (!np.cmd_ok) {
            std::string raw = slurp(proc_path("/cmdline"));
            if (!raw.empty()) {
                for (char& ch : raw) if (ch == '\0') ch = ' ';
                while (!raw.empty() && raw.back() == ' ') raw.pop_back();
                // cmdline is fully attacker-controlled — strip terminal
                // control bytes before it can be drawn.
                p.cmd = sys::sanitize_display(std::move(raw));
            } else {
                p.cmd = "[" + comm + "]";   // kernel thread (comm already clean)
            }
            np.cmd_ok = true;
        }
        p.name = name_for();

        // Open file descriptors: count entries in /proc/pid/fd. This opendir+
        // readdir loop is expensive and, like status, feeds ONLY the detail
        // pane, so run it just for the inspected pid; other rows keep fds=-1
        // ("n/a"), which the pane already renders gracefully.
        p.fds = -1;
        if (want_detail) {
            if (DIR* fdd = ::opendir(proc_path("/fd"))) {
                int nfd = 0;
                for (dirent* fe; (fe = ::readdir(fdd)) != nullptr; )
                    if (fe->d_name[0] != '.') ++nfd;
                ::closedir(fdd);
                p.fds = nfd;
            }
        }

        // Owner: the process's uid, by stat() on /proc/<pid>, then uid→name.
        // Once for a process: its uid is fixed for as long as it lives.
        if (!np.user_ok) {
            struct ::stat stbuf{};
            const unsigned uid = (::stat(proc_path(""), &stbuf) == 0)
                                     ? static_cast<unsigned>(stbuf.st_uid) : 0;
            auto uit = uid_cache_.find(uid);
            if (uit == uid_cache_.end()) {
                // Backstop against a host with a very large distinct-uid space
                // (per-container uid ranges). Bounded by DISTINCT owners, not
                // process churn, so this effectively never fires on a normal
                // machine. Mirrors the Darwin path.
                if (uid_cache_.size() > 4096) uid_cache_.clear();
                uit = uid_cache_.emplace(uid, user_of(static_cast<uid_t>(uid))).first;
            }
            p.user = uit->second;
            np.user_ok = true;
        }
        np.row_ok = true;

        count(p);
        give(pid, np, want_detail);
    }

    // Those not seen are gone: forget them, and close what was kept open of
    // them. What they leave behind has a new parent, so their children are
    // read at the next tick whether they run or not.
    if (out.size() != prev_proc_.size()) {
        std::unordered_set<int> gone;
        for (const auto& [pid, p] : prev_proc_) if (p.seen != procs_tick_) gone.insert(pid);
        std::erase_if(prev_proc_, [&](const auto& kv) { return kv.second.seen != procs_tick_; });
        for (auto& [pid, p] : prev_proc_) if (gone.contains(p.ppid)) p.reread = true;
        pid_fds_.retain(prev_proc_);
    }
    if (out.size() != pid_order_.size()) std::erase_if(pid_order_, [&](int pid) { return !prev_proc_.contains(pid); });
    snap.proc_count = total_procs;
    snap.thread_count = total_threads;
    snap.running = running;
    snap.zombies = zombies;
    snap.dstate = dstate;

    // ── Android/Termux degraded-CPU fallback ──
    // /proc/stat is sandbox-blocked, so sample_cpu left cpu.total at 0 and
    // didn't advance the history ring. Reconstruct aggregate utilisation from
    // the summed per-process CPU% (proc_cpu_sum is in "% of one core" units;
    // divide by core count for a 0..1 machine-wide fraction). We only see our
    // own uid's processes, so this is a floor, not the whole machine — but it
    // tracks *our* load faithfully, which is what a Termux user actually cares
    // about, and it makes the flagship graph live instead of a dead flat line.
    if (!cpu_stat_ok_) {
        double frac = ncpu_ > 0 ? (proc_cpu_sum / 100.0) / static_cast<double>(ncpu_) : 0.0;
        snap.cpu.total = Ratio{frac};
        push_hist(total_hist_, total_hist_len_, static_cast<float>(frac));
        snap.cpu.total_history = total_hist_;
        snap.cpu.total_hist_len = total_hist_len_;
    }
    // /proc/loadavg is likewise blocked; sysinfo(2) exposes the kernel's real
    // 1/5/15 load averages without a procfs node, so use that. (It's the same
    // three numbers /proc/loadavg formats, scaled by 1<<SI_LOAD_SHIFT.)
    if (!loadavg_ok_) {
        struct ::sysinfo si{};
        if (::sysinfo(&si) == 0) {
            constexpr double kScale = 1.0 / static_cast<double>(1 << SI_LOAD_SHIFT);
            snap.cpu.loadavg = {static_cast<double>(si.loads[0]) * kScale,
                                static_cast<double>(si.loads[1]) * kScale,
                                static_cast<double>(si.loads[2]) * kScale};
        }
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
                // Processes with bound ports first, ascending by lowest port;
                // ties (and the portless tail) fall back to CPU.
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
    // Sorted by their places, and each then moved to its own once: a row is
    // half a kilobyte, and sorting them moves each a dozen times.
    {
        std::vector<std::uint32_t> at(out.size());
        for (std::uint32_t i = 0; i < at.size(); ++i) at[i] = i;
        const Cmp before = by(sort);
        std::sort(at.begin(), at.end(), [&](std::uint32_t a, std::uint32_t b) {
            if (before(out[a], out[b])) return true;
            if (before(out[b], out[a])) return false;
            return a < b;   // as /proc has them: the same from one tick to the next
        });
        std::vector<ProcInfo> in_order;
        in_order.reserve(out.size());
        for (const std::uint32_t i : at) in_order.push_back(std::move(out[i]));
        out = std::move(in_order);
    }
    // Every process is kept: the UI windows/scrolls the list and tree mode
    // needs full parentage to resolve roots (a truncated list would orphan
    // children onto the root level and silently misreport the hierarchy).
    snap.procs = std::move(out);
}

}  // namespace rockbottom
