// platform/darwin/proc.cpp — libproc process walk + per-proc CPU / mem / I/O.
//
// The macOS analogue of walking /proc/<pid>. proc_listpids() enumerates every
// pid; proc_pidinfo(PROC_PIDTASKALLINFO) yields the BSD info (name, uid, run
// state, thread count) and the task info (cumulative user+system CPU time in
// MACH ABSOLUTE-TIME ticks, resident size). Those ticks are NOT nanoseconds on
// Apple Silicon (timebase 125/3) — we convert them with mach_timebase_info and
// delta the result across the tick, the direct analogue of deltaing
// utime+stime jiffies on Linux. Per-process disk bytes come from
// proc_pid_rusage(RUSAGE_INFO_V2), the honest storage-layer counters Activity
// Monitor uses. Bound ports are joined in from sample_ports() as on Linux.

#include "../../sampler.hpp"
#include "mach_util.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <libproc.h>
#include <mach/mach_time.h>
#include <sys/proc_info.h>
#include <sys/resource.h>
#include <sys/sysctl.h>

namespace rockbottom {

namespace {

// Nanoseconds per mach absolute-time tick (numer/denom), read once. On Intel
// Macs this is 1.0 (ticks already ns); on Apple Silicon it's ~41.67.
double mach_ns_per_tick() {
    static const double f = [] {
        mach_timebase_info_data_t tb{};
        if (::mach_timebase_info(&tb) != KERN_SUCCESS || tb.denom == 0) return 1.0;
        return static_cast<double>(tb.numer) / static_cast<double>(tb.denom);
    }();
    return f;
}

// Full command line (argv joined by spaces) via sysctl(KERN_PROCARGS2), the
// only supported way to read another process's arguments on macOS. Layout:
//   [int argc][exec_path\0][padding\0...][argv[0]\0][argv[1]\0]...[env...]
// We skip the exec_path, then take argc NUL-terminated strings. Returns "" if
// unreadable (privilege/SIP) so the caller can fall back to the exe path.
std::string proc_argv(int pid) {
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, pid};
    std::size_t sz = 0;
    if (::sysctl(mib, 3, nullptr, &sz, nullptr, 0) != 0 || sz == 0) return {};
    std::string buf(sz, '\0');
    if (::sysctl(mib, 3, buf.data(), &sz, nullptr, 0) != 0) return {};
    if (sz < sizeof(int)) return {};

    int argc = 0;
    std::memcpy(&argc, buf.data(), sizeof(int));
    std::size_t pos = sizeof(int);
    // Skip exec_path (NUL-terminated) and any NUL padding that follows it.
    while (pos < sz && buf[pos] != '\0') ++pos;
    while (pos < sz && buf[pos] == '\0') ++pos;

    std::string out;
    for (int a = 0; a < argc && pos < sz; ++a) {
        std::size_t start = pos;
        while (pos < sz && buf[pos] != '\0') ++pos;
        if (pos > start) {
            if (!out.empty()) out += ' ';
            out.append(buf, start, pos - start);
        }
        ++pos;   // step over the NUL
    }
    return out;
}

}  // namespace

void Sampler::sample_procs(Snapshot& snap, SortKey sort, double dt) {
    // The process the detail pane is inspecting (0 = none). The expensive
    // per-pid probes below are for that ONE row, so they're gated on it — the
    // same contract the Linux backend already honoured. Without this the cost
    // is paid ~750 times per tick to fill columns nothing is showing.
    const int want_detail_pid = detail_pid_.load(std::memory_order_relaxed);
    // The users pane sums every process's ring into a per-user trace, so it
    // needs the ring on EVERY row — not just the inspected pid.
    const bool want_all_hist = want_hist_.load(std::memory_order_relaxed);

    int cap = ::proc_listpids(PROC_ALL_PIDS, 0, nullptr, 0);
    if (cap <= 0) return;
    std::vector<pid_t> pids(static_cast<std::size_t>(cap) / sizeof(pid_t) + 16);
    int got = ::proc_listpids(PROC_ALL_PIDS, 0, pids.data(),
                              static_cast<int>(pids.size() * sizeof(pid_t)));
    if (got <= 0) return;
    int npids = got / static_cast<int>(sizeof(pid_t));

    std::vector<ProcInfo> out;
    std::unordered_map<int, ProcPrev> cur;
    // We know the pid count up front. Reserve so the push_back/insert loop
    // over hundreds of processes doesn't repeatedly grow-and-rehash on the
    // sampler thread (each ProcInfo carries strings + a 48-float ring, so a
    // vector regrow is a chunky move). npids is a ceiling (some pids vanish
    // between listing and probe); a slight over-reserve is free.
    out.reserve(static_cast<std::size_t>(npids));
    cur.reserve(static_cast<std::size_t>(npids));
    int total_procs = 0, total_threads = 0, running = 0, zombies = 0, dstate = 0;

    for (int i = 0; i < npids; ++i) {
        int pid = pids[static_cast<std::size_t>(i)];
        if (pid <= 0) continue;

        proc_taskallinfo tai{};
        if (::proc_pidinfo(pid, PROC_PIDTASKALLINFO, 0, &tai, sizeof tai) < static_cast<int>(sizeof tai))
            continue;   // vanished or not permitted — skip like an unreadable /proc row

        int threads = static_cast<int>(tai.ptinfo.pti_threadnum);
        ++total_procs;
        total_threads += std::max(1, threads);

        // ONE hash lookup for the previous-tick record (used by the CPU, I/O,
        // fault and history deltas below) and ONE insert for this tick's
        // record. The prior code did prev_proc_.count()+operator[] three times
        // and cur[pid] six times — ~13 hashes/pid where 2 do. At 800 procs
        // that was ~9000 wasted hashes per tick on the sampler thread the UI
        // blocks on. `pp` is null on the first sighting of a pid (or first_).
        auto prev_it = prev_proc_.find(pid);
        const ProcPrev* pp = (!first_ && prev_it != prev_proc_.end() && dt > 0)
                                 ? &prev_it->second : nullptr;
        ProcPrev& np = cur[pid];

        // Cumulative CPU time in mach ticks → nanoseconds via the timebase.
        std::uint64_t cpu_ns = static_cast<std::uint64_t>(
            static_cast<double>(tai.ptinfo.pti_total_user + tai.ptinfo.pti_total_system) *
            mach_ns_per_tick());
        np.cpu_ticks = cpu_ns;
        double cpu_pct = 0;
        if (pp) {
            std::uint64_t d = cpu_ns > pp->cpu_ticks ? cpu_ns - pp->cpu_ticks : 0;
            // ns busy / ns elapsed → fraction of one core, ×100 for percent
            // (matches Linux's per-core convention: can exceed 100 across cores).
            cpu_pct = 100.0 * static_cast<double>(d) / (dt * 1e9);
        }

        // Run state. macOS's pbsd.pbi_status is the *process* status (nearly
        // always SRUN) — useless as Linux's per-thread R/S/D. So we do what the
        // UI actually means by "running": a process burning CPU this interval is
        // R (● working), otherwise S (sleeping). Zombies come from SZOMB. There
        // is no uninterruptible-D census on macOS, so dstate stays 0.
        char state;
        if (tai.pbsd.pbi_status == SZOMB)  state = 'Z';
        else if (cpu_pct > 0.5)            state = 'R';
        else                              state = 'S';
        if (state == 'R') ++running;
        if (state == 'Z') ++zombies;

        Bytes rss{tai.ptinfo.pti_resident_size};

        // Honest per-process disk bytes (not cache hits) via rusage_info_v2.
        // RUSAGE_INFO_V4 additionally carries phys_footprint — the figure
        // Activity Monitor's "Memory" column shows — plus lifetime pageins.
        //
        // This one stays unconditional: the I/O rates feed the process table's
        // io column AND the verdict's "which process is hammering the disk"
        // finding, so they are needed for every row, not just the inspected
        // one. footprint/pageins ride along for free in the same call.
        std::uint64_t io_r = 0, io_w = 0, footprint = 0, pageins = 0;
        const bool want_detail = (pid == want_detail_pid);
        rusage_info_v4 ru{};
        if (::proc_pid_rusage(pid, RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t*>(&ru)) == 0) {
            io_r = ru.ri_diskio_bytesread;
            io_w = ru.ri_diskio_byteswritten;
            footprint = ru.ri_phys_footprint;
            pageins = ru.ri_pageins;
        }
        ByteRate ior{}, iow{};
        if (pp) {
            if (io_r >= pp->io_read)  ior.per_sec = static_cast<double>(io_r - pp->io_read)  / dt;
            if (io_w >= pp->io_write) iow.per_sec = static_cast<double>(io_w - pp->io_write) / dt;
        }
        np.io_read = io_r;
        np.io_write = io_w;

        // Page-fault + context-switch RATES from the cumulative counters in
        // the task info — same delta discipline as CPU time.
        const std::uint64_t faults = tai.ptinfo.pti_faults;
        const std::uint64_t csw    = tai.ptinfo.pti_csw;
        double faults_ps = 0, csw_ps = 0;
        if (pp) {
            if (faults >= pp->faults) faults_ps = static_cast<double>(faults - pp->faults) / dt;
            if (csw >= pp->csw)       csw_ps    = static_cast<double>(csw - pp->csw) / dt;
        }
        np.faults = faults;
        np.csw = csw;

        // Rolling per-process cpu% ring — carry the prior history forward,
        // push this interval's sample (normalized to a single core, clamped),
        // so the detail pane can graph the selected process like htop's meter.
        if (prev_it != prev_proc_.end()) {
            np.cpu_hist = prev_it->second.cpu_hist;
            np.cpu_hist_len = prev_it->second.cpu_hist_len;
        }
        {
            auto& ring = np.cpu_hist;
            int& rl = np.cpu_hist_len;
            const float sample = static_cast<float>(std::clamp(cpu_pct / 100.0, 0.0, 1.0));
            if (rl < static_cast<int>(ring.size())) {
                ring[static_cast<std::size_t>(rl++)] = sample;
            } else {
                std::move(ring.begin() + 1, ring.end(), ring.begin());
                ring.back() = sample;
            }
        }
        ProcInfo p;
        p.pid = pid;
        p.ppid = static_cast<int>(tai.pbsd.pbi_ppid);
        // pbi_name/pbi_comm are influenced by the process — strip terminal
        // control bytes so a hostile name can't inject an escape sequence.
        p.name = sys::sanitize_display(
            tai.pbsd.pbi_name[0] ? tai.pbsd.pbi_name : tai.pbsd.pbi_comm);
        if (p.name.size() >= 30) {   // "Google Chrome Helper (Renderer" and the like
            char path[PROC_PIDPATHINFO_MAXSIZE] = {};
            if (::proc_pidpath(pid, path, sizeof path) > 0)
                p.name = sys::whole_name(std::move(p.name), sys::sanitize_display(path));
        }
        p.state = state;
        p.threads = std::max(1, threads);
        p.prio = tai.ptinfo.pti_priority;
        p.nice = tai.pbsd.pbi_nice;
        p.cpu = cpu_pct;
        p.cpu_ms = cpu_ns / 1000000;
        p.start_sec = tai.pbsd.pbi_start_tvsec;
        p.rss = rss;
        p.virt = Bytes{tai.ptinfo.pti_virtual_size};
        p.footprint = Bytes{footprint};
        p.mem_share = Ratio::of(rss, ram_total_);
        p.faults_ps = faults_ps;
        p.csw_ps = csw_ps;
        p.pageins = pageins;
        p.io_read = ior;
        p.io_write = iow;
        // The 48-float per-process history ring is read by ONE consumer: the
        // process detail pane, for the single selected pid. Copying it into
        // every ProcInfo meant ~192 bytes × hundreds of procs (~150 KB) of
        // memcpy per tick for data thrown away for all but one row. The ring
        // itself still lives in prev_proc_ (np.cpu_hist) for every pid so it's
        // populated the instant a process is selected; we just don't ship it
        // out unless this IS that row.
        if (want_detail || want_all_hist) {
            p.cpu_history = np.cpu_hist;
            p.hist_len = np.cpu_hist_len;
        }
        // Owner: map uid→name, CACHED. The uid is already in the task info
        // (no stat needed, unlike Linux), but user_of() is an Open Directory
        // lookup on macOS — doing it per process per tick is ~hundreds of
        // directory round-trips a second and is the single biggest per-tick
        // cost here. A uid maps to one name for the life of the run, so resolve
        // each distinct uid exactly once and reuse it forever.
        //
        // Deliberate asymmetry with the Linux backend: there is no puid_cache_
        // here because macOS hands us the uid directly in pbi_uid, so there is
        // no per-pid stat() to memoise — only the uid→name step is expensive.
        // uid_cache_ is keyed by uid, not pid, so it is bounded by the number
        // of DISTINCT owners rather than by process churn; the guard below is
        // a backstop for a pathological host (per-container uid ranges) rather
        // than an expected path.
        {
            const unsigned uid = tai.pbsd.pbi_uid;
            auto uit = uid_cache_.find(uid);
            if (uit == uid_cache_.end()) {
                // Never let a uid-per-container host grow this without bound.
                // Dropping the map costs one directory lookup per live uid on
                // the next tick and cannot produce a wrong name.
                if (uid_cache_.size() > 4096) uid_cache_.clear();
                uit = uid_cache_.emplace(uid, sys::user_of(static_cast<uid_t>(uid))).first;
            }
            p.user = uit->second;
        }

        // Open-fd census — proc_pidinfo(LISTFDS) with a null buffer returns
        // the byte size needed; divide by the record size for the count.
        //
        // SNAPPY: this walks the process's whole descriptor table in the
        // kernel and is ONLY read by the detail pane, so it runs for the
        // inspected pid alone. Every other row reports -1 ("not measured"),
        // which is what the UI already renders as a dash.
        p.fds = -1;
        if (want_detail) {
            int fdbytes = ::proc_pidinfo(pid, PROC_PIDLISTFDS, 0, nullptr, 0);
            p.fds = fdbytes > 0 ? fdbytes / PROC_PIDLISTFD_SIZE : -1;
        }

        // Full command line for the table's cmd-trail and the detail pane:
        // prefer argv (distinguishes two `python` rows by their script) via
        // KERN_PROCARGS2, falling back to the executable path when the args
        // aren't readable (privilege / SIP-protected binaries).
        //
        // SNAPPY: a process's argv is fixed after exec, and KERN_PROCARGS2 is
        // the single most expensive per-pid syscall here, so we cache it by pid
        // and only pay it the first time we see a process. The cache is pruned
        // to the live pid set below.
        const std::uint64_t starttime =
            static_cast<std::uint64_t>(tai.pbsd.pbi_start_tvsec);
        if (auto it = cmd_cache_.find(pid);
            it != cmd_cache_.end() && it->second.first == starttime) {
            p.cmd = it->second.second;
        } else {
            std::string argv = proc_argv(pid);
            if (argv.empty()) {
                char pathbuf[PROC_PIDPATHINFO_MAXSIZE] = {};
                if (::proc_pidpath(pid, pathbuf, sizeof pathbuf) > 0) argv = pathbuf;
            }
            // argv comes from the process's own memory (KERN_PROCARGS2) —
            // fully attacker-controlled. Sanitize before caching + drawing.
            argv = sys::sanitize_display(std::move(argv));
            cmd_cache_[pid] = {starttime, argv};
            p.cmd = std::move(argv);
        }

        if (auto it = pid_ports_.find(pid); it != pid_ports_.end())
            p.ports = it->second;

        out.push_back(std::move(p));
    }

    // Prune the argv cache to processes still alive this tick, so a long-running
    // session doesn't accumulate the cmdlines of every process that ever ran.
    if (cmd_cache_.size() > cur.size() * 2 + 64) {
        for (auto it = cmd_cache_.begin(); it != cmd_cache_.end(); )
            it = cur.count(it->first) ? std::next(it) : cmd_cache_.erase(it);
    }

    prev_proc_ = std::move(cur);
    snap.proc_count = total_procs;
    snap.thread_count = total_threads;
    snap.running = running;
    snap.zombies = zombies;
    snap.dstate = dstate;   // no uninterruptible-wait census on macOS; stays 0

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
    // Every process is kept — see the Linux backend for why truncating here
    // would break tree mode's parentage.
    snap.procs = std::move(out);
}

}  // namespace rockbottom
