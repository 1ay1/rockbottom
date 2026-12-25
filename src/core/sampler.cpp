// sampler.cpp — Orchestration only. Per-domain collection lives in
// collectors/*.cpp; this file wires them together and owns lifecycle.

#include "sampler.hpp"
#include "core_temps.hpp"
#include "platform/common/home_scan.hpp"
#include "platform/common/sys_util.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#if !MAYA_PLATFORM_WIN32
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#endif

namespace rockbottom {

#if !MAYA_PLATFORM_WIN32
// signal_process is pure POSIX (kill(2)) — identical on Linux and macOS — so it
// lives in the OS-agnostic orchestrator rather than a per-platform backend.
// Windows has no kill(2); its version lives in platform/windows/control.cpp.
std::string signal_process(int pid, int sig) {
    // Reject non-positive pids: kill(0,...) hits our OWN process group,
    // kill(-1,...) every process we may signal, kill(-pgid,...) a whole
    // group. A corrupted selection must never fan a signal out that way —
    // this UI only ever targets one real, listed process.
    if (pid <= 0) return "invalid process id";
    if (::kill(pid, sig) == 0) { Sampler::note_touched(); return {}; }
    switch (errno) {
        case EPERM: return "permission denied — not your process";
        case ESRCH: return "process no longer exists";
        default:    return "kill failed";
    }
}

// renice_process is also pure POSIX (setpriority(2)). Lowering a nice value
// (raising priority) requires privilege; raising it (yielding CPU) is always
// allowed for your own processes.
std::string renice_process(int pid, int nice) {
    if (pid <= 0) return "invalid process id";
    if (nice < -20) nice = -20;
    if (nice > 19)  nice = 19;
    errno = 0;
    if (::setpriority(PRIO_PROCESS, static_cast<id_t>(pid), nice) == 0) { Sampler::note_touched(); return {}; }
    switch (errno) {
        case EPERM:
        case EACCES: return "permission denied — raising priority needs privilege";
        case ESRCH:  return "process no longer exists";
        default:     return "renice failed";
    }
}

namespace {
double phase_clock_ms() {
    timespec ts{};
    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) * 1e3 + static_cast<double>(ts.tv_nsec) / 1e6;
}
}  // namespace

int self_pid() { return static_cast<int>(::getpid()); }
double self_cpu_ms() {
    timespec ts{};
    if (::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0) return 0;
    return static_cast<double>(ts.tv_sec) * 1e3 + static_cast<double>(ts.tv_nsec) / 1e6;
}
void init_console_io() {}

// read_static() and every sample_*() collector are defined per-platform under
// platform/<os>/. sysconf() is POSIX, so the tick-rate / page-size probe is
// safe to keep here in the OS-agnostic orchestrator; the constructor then hands
// off to the platform read_static() for the machine-identity facts.
Sampler::Sampler() {
    clk_tck_ = ::sysconf(_SC_CLK_TCK);
    if (clk_tck_ <= 0) clk_tck_ = 100;
    page_size_ = ::sysconf(_SC_PAGESIZE);
    if (page_size_ <= 0) page_size_ = 4096;
    read_static();
}
#else
// Windows: no sysconf. The page size comes from GetSystemInfo inside the
// backend's read_static(); clk_tck_ is unused there (CPU times are 100ns).
Sampler::Sampler() { read_static(); }
namespace {
double phase_clock_ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}  // namespace
#endif

namespace {

/// RB_PHASE's books: per collector, how often it ran and the CPU it took.
struct PhaseBook {
    struct Row { const char* name; long runs = 0; double ms = 0, worst = 0; };
    std::vector<Row> rows;
    const char* to = nullptr;
    std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
    ~PhaseBook() {
        if (rows.empty()) return;
        std::FILE* f = to[0] == '/' ? std::fopen(to, "w") : stderr;
        if (!f) return;
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
        double all = 0;
        for (const Row& r : rows) all += r.ms;
        std::fprintf(f, "%-12s %6s %10s %10s %10s\n", "collector", "runs", "ms each", "worst", "ms/s");
        for (const Row& r : rows)
            std::fprintf(f, "%-12s %6ld %10.3f %10.3f %10.3f\n", r.name, r.runs, r.ms / static_cast<double>(r.runs), r.worst, r.ms / secs);
        std::fprintf(f, "%-12s %6s %10s %10s %10.3f   over %.1f s\n", "all", "", "", "", all / secs, secs);
        if (f != stderr) std::fclose(f);
    }
};

void phase_note(const char* name, double ms, const char* to) {
    static PhaseBook book;
    book.to = to;
    for (auto& r : book.rows)
        if (r.name == name) { ++r.runs; r.ms += ms; r.worst = std::max(r.worst, ms); return; }
    book.rows.push_back({name, 1, ms, ms});
}

}  // namespace

// Stamp every logical core with the class + physical id discovered once at
// read_static(), then recompute the cluster tallies from what was actually
// stamped. Deriving the counts here (instead of trusting a separate sysctl)
// keeps CpuCore::kind and CpuInfo::perf_cores structurally incapable of
// disagreeing — the histogram IS the counts.
void Sampler::apply_topology(CpuInfo& cpu) const {
    cpu.perf_cores = cpu.eff_cores = 0;
    cpu.perf_label = perf_label_;
    cpu.eff_label  = eff_label_;
    for (std::size_t i = 0; i < cpu.cores.size(); ++i) {
        CpuCore& c = cpu.cores[i];
        c.kind = i < core_kind_.size() ? core_kind_[i] : CoreKind::Unknown;
        c.phys = i < core_phys_.size() ? core_phys_[i] : -1;
        if (c.kind == CoreKind::Perf) ++cpu.perf_cores;
        else if (c.kind == CoreKind::Eff) ++cpu.eff_cores;
    }
    // A "heterogeneous" machine where one cluster is empty is just a
    // homogeneous machine with a noisy probe — fall back to the flat view
    // rather than labelling every core P.
    if (cpu.perf_cores == 0 || cpu.eff_cores == 0) {
        cpu.perf_cores = cpu.eff_cores = 0;
        cpu.perf_label.clear();
        cpu.eff_label.clear();
        for (CpuCore& c : cpu.cores) c.kind = CoreKind::Unknown;
    }
}

// Attach per-core die temperatures to the cores themselves.
//
// The resolution rules live in core_temps.hpp as a pure function; this is just
// the member that hands it the sampler's cached sibling map. Doing the work
// HERE rather than in the widget is what stopped the UI from parsing sensor
// labels — every view now sees the same resolved figure.
void Sampler::apply_core_temps(CpuInfo& cpu, const std::vector<Sensor>& sensors) const {
    resolve_core_temps(cpu, sensors, core_id_siblings_);
}

bool Sampler::gpu_told() {
    if (!gpu_inflight_.valid() || gpu_inflight_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    try {
        gpus_cache_ = gpu_inflight_.get();   // publish; also clears valid()
    } catch (...) {
        gpu_inflight_ = {};                   // drop a failed run, keep old cache
    }
    return true;
}

void Sampler::start_gpu(bool with_procs, int hist_times) {
    gpu_inflight_procs_ = with_procs;
    std::vector<GpuInfo> seed = gpus_cache_;  // carry per-process table forward
    gpu_inflight_ = std::async(std::launch::async,
        [this, with_procs, hist_times, seed = std::move(seed)]() mutable {
            sys::hist_times = hist_times;
            sample_gpu(seed, with_procs);
            return std::move(seed);
        });
}

void Sampler::ask_gpu() {
    if (!gpu_inflight_.valid()) start_gpu(false, 1);
}

Snapshot Sampler::sample(SortKey sort, bool fast) {
    auto now = std::chrono::steady_clock::now();
    double dt = first_ ? 0.0 : std::chrono::duration<double>(now - last_time_).count();
    if (dt <= 0 && !first_) dt = 0.001;
    last_time_ = now;

    // Is a throttled collector due? True on first sample, or once `period` has
    // elapsed since it last ran. Updates the stamp in place when it fires, so
    // the cadence is wall-clock and INDEPENDENT of the refresh interval: at
    // 250ms refresh a 3s collector still runs once per 3s, not 12× more often.
    auto due = [&](std::chrono::steady_clock::time_point& at,
                   std::chrono::milliseconds period) -> bool {
        if (first_ || at.time_since_epoch().count() == 0 || now - at >= period) {
            at = now;
            return true;
        }
        return false;
    };
    using ms = std::chrono::milliseconds;

    const int step = hist_step_ms_.load(std::memory_order_relaxed);
    const int times = step > 0 && !first_ ? static_cast<int>(std::clamp(std::lround(dt * 1000 / step), 1L, 1000L)) : 1;
    sys::hist_times = times;

    Snapshot s;
    s.hist_times = times;
    s.hostname = hostname_;
    s.kernel = kernel_;
    s.system = system_;
    s.uptime_sec = uptime_sec();

    // Env-gated phase accounting (RB_PHASE=1, or a file to write to): what
    // each collector cost in CPU time, user and kernel, and how often it ran,
    // as a table when the program ends. CPU time, not wall: it doesn't move
    // with how busy the machine is. Zero cost when the var is unset.
    static const char* const kPhaseTo = [] { const char* e = std::getenv("RB_PHASE"); return e && *e && *e != '0' ? e : nullptr; }();
    static const bool kPhase = kPhaseTo != nullptr;
    double pt = kPhase ? phase_clock_ms() : 0;
    auto phase = [&](const char* nm) {
        if (!kPhase) return;
        const double n = phase_clock_ms();
        phase_note(nm, n - pt, kPhaseTo);
        pt = phase_clock_ms();
    };

    // Fast, genuinely per-tick metrics: CPU, memory, network, disk I/O rates,
    // GPU. These change every frame and must run every tick.
    const bool light = gauges_only_.load(std::memory_order_relaxed) && !first_;
    sample_cpu(s.cpu, fast || light);        phase("cpu");
    sample_mem(s.mem);        phase("mem");
    sample_mem_rates(s.mem, dt);
    if (!light) {   // timed from its own last reading: light ticks skip it
        const double io_dt = first_ ? 0.0 : std::max(0.001, std::chrono::duration<double>(now - disk_io_time_).count());
        disk_io_time_ = now;
        sample_disk_io(s.disk_io, io_dt); phase("disk_io");
        sample_drives(s.drives, io_dt);   phase("drives");
    }
    sample_net(s.nets, dt);   phase("net");
    // GPU collection can fork nvidia-smi, the most expensive thing the sampler
    // does. Two cadences: the always-visible gauges (util/temp/vram/clocks)
    // refresh every ~1s, but the per-process app table — which needs TWO more
    // forks (`--query-compute-apps` + `pmon -c 1`) or an O(all-pids) fdinfo
    // walk — refreshes every ~3s and is carried over in between. The fast
    // startup prime skips GPU entirely, so the first paint never blocks.
    //
    // DOUBLE-BUFFERED: the GPU worker runs on a future that SPANS ticks. Each
    // sample() (a) harvests a finished result into the cache, then (b) launches
    // the next run if one is due and none is already in flight — but it NEVER
    // blocks on nvidia-smi. The visible gauges therefore lag by at most one
    // refresh interval (already the GPU cadence), in exchange for a sample()
    // whose wall time no longer includes the 25-150ms subprocess latency.
    //
    // Safe against races: everything sample_gpu() mutates on `this`
    // (gpu_fdinfo_prev_, gpu_hist_*, the per-GPU history rings) is touched ONLY
    // by sample_gpu, and we never launch a second run while one is pending, so
    // there is never concurrent access to that state. sample() itself only ever
    // reads/writes gpus_cache_ and the throttle stamps, which the worker never
    // touches.

    // (a) Harvest a finished GPU run. ready() is a non-blocking poll.
    // Who asked for it takes it in himself, or he would wait for it forever.
    const GpuUse gpu_use = gpu_use_.load(std::memory_order_relaxed);
    if (gpu_use != GpuUse::OnAsk) (void)gpu_told();

    // (b) Launch the next run if due and nothing is already in flight. A slow
    // procs run in progress must not be superseded by a gauges-only run that
    // would drop the per-process table, so we only (re)launch when idle.
    if (gpu_use != GpuUse::Watch && smi_holder_ && !gpu_inflight_.valid()) smi_holder_.reset();
    if (!fast && gpu_use != GpuUse::OnAsk && (!light || gauges_gpu_.load(std::memory_order_relaxed)) && !gpu_inflight_.valid() && due(gpus_at_, ms(gpu_use == GpuUse::Glance ? 30'000 : 1000))) {
        // Per-process table only while the GPU pane is open. Opening it
        // forces a procs run now instead of waiting out the 3s cadence.
        const bool want_procs = want_gpu_procs_.load(std::memory_order_relaxed);
        if (want_procs && !gpu_procs_wanted_) gpu_procs_at_ = {};
        gpu_procs_wanted_ = want_procs;
        start_gpu(want_procs && due(gpu_procs_at_, ms(3000)),
                  step > 0 && gpu_ran_at_ != std::chrono::steady_clock::time_point{} ? static_cast<int>(std::clamp(std::lround(std::chrono::duration<double, std::milli>(now - gpu_ran_at_).count() / step), 1L, 1000L)) : 1);
        gpu_ran_at_ = now;
    }
    phase("gpu");

    // Disk CAPACITY (statvfs per mount) barely moves — refresh ~every 5s.
    if (!light && due(disks_at_, ms(5000))) { disks_cache_.clear(); sample_disks(disks_cache_); }
    s.disks = disks_cache_;
    phase("disks");

    // Hardware temperatures drift slowly — refresh ~every 2s. Skipped on a
    // fast startup prime: the FIRST call to sample_sensors is the expensive
    // one (on macOS it enumerates the whole ~1600-key AppleSMC table over
    // thousands of synchronous IOKit round-trips — ~360ms one-time), and
    // temperatures are detail-pane data, not part of the first visible frame.
    // They land on the first real background tick a heartbeat later, exactly
    // like GPU/battery/ports.
    // One gpu_metrics read per second feeds core temps, GPU power and CPU
    // power alike; each read makes amdgpu fetch a fresh table from the SMU.
    if (!fast && !light && due(apu_at_, ms(1000))) sample_apu();
    if (!fast && !light && due(sensors_at_, ms(sensor_ms_.load(std::memory_order_relaxed)))) { sensors_cache_.clear(); sample_sensors(sensors_cache_); }
    s.sensors = sensors_cache_;
    phase("sensors");

    // Throttle counters: a few small sysfs reads per cpu, on the same 2s
    // cadence as temperatures.
    if (!fast && !light && due(throttle_at_, ms(2000))) sample_throttle(throttle_cache_);
    s.cpu.throttle = throttle_cache_;
    if (apu_now_) {
        s.cpu.throttle.supported = true;
        s.cpu.throttle.smu_causes = apu_causes_;
    }
    phase("throttle");

    // SSD write-endurance (NVMe SMART ioctl) is a glacial figure — it moves
    // percentage points over MONTHS — and the ioctl needs privilege, so it's
    // refreshed only ~every 30s and cached. On non-root / non-NVMe the
    // collector leaves the vector empty and the UI shows nothing. Skipped on a
    // fast startup prime.
    if (!fast && !light && due(ssd_at_, ms(30000))) { ssd_cache_.clear(); sample_ssd_health(ssd_cache_); }
    s.ssd_health = ssd_cache_;
    phase("ssd");

    // Resolve per-core die temps onto the cores now that both halves exist.
    // Doing it HERE, once, means the UI never has to parse a sensor label and
    // every view (panel, drill-down, verdict) sees the same resolved figure.
    apply_core_temps(s.cpu, s.sensors);
    if (apu_now_) {
        s.cpu.cpu_w = apu_now_->cpu_w.value_or(0);
        s.cpu.skin_c = apu_now_->skin_c.value_or(0);
        s.mem.dram_read_mbs  = apu_now_->dram_read_mbs.value_or(-1);
        s.mem.dram_write_mbs = apu_now_->dram_write_mbs.value_or(-1);
        gpu_metrics::attribute_core_power(s.cpu, apu_now_->core_w, core_id_siblings_);
    }

    // Processes are timed from when THEY were last read, not from the top of
    // the tick. The collectors above can take a while (the first sensor sweep on
    // macOS is ~360ms), and with the tick's dt that time would count as CPU
    // burnt in no time at all: 1000%+ per process on the first real sample.
    if (!light) {
        const auto procs_now = std::chrono::steady_clock::now();
        const double procs_dt = first_ ? 0.0 : std::max(0.001, std::chrono::duration<double>(procs_now - procs_time_).count());
        procs_time_ = procs_now;
        sample_procs(s, sort, procs_dt);
        double listed = 0;
        for (const auto& p : s.procs) listed += p.cpu;
        s.cpu.listed = Ratio{std::min(1.0, listed / 100 / std::max(1, ncpu_))};
        s.cpu.others_hidden = others_hidden_;
    }
    phase("procs");
    // Who listens on which port changes slowly, so it is looked up on a
    // wall-clock cadence (~1.5s) and pid_ports_ kept in between. After the
    // processes, so that it knows of those that have only just started. Not
    // on a fast startup prime: the first paint doesn't wait on it.
    {   // asked for every connection just now: don't wait out the cadence
        const bool conns = want_conns_.load(std::memory_order_relaxed);
        if (conns && !conns_wanted_) ports_at_ = {};
        conns_wanted_ = conns;
    }
    const bool scanned = !fast && !light && want_ports_.load(std::memory_order_relaxed) && due(ports_at_, ms(1500));
    if (scanned) sample_ports();
    phase("ports");
    // The connection table, each row with the name of its process; and the
    // ports on the processes' own rows, as the scan has just found them.
    {
        std::unordered_map<int, const std::string*> name_of;
        for (const auto& c : connections_) name_of.emplace(c.pid, nullptr);
        if (scanned || !name_of.empty())
            for (auto& p : s.procs) {
                if (scanned) {
                    const auto has = pid_ports_.find(p.pid);
                    if (has != pid_ports_.end()) p.ports = has->second;
                    else p.ports.clear();
                }
                if (const auto it = name_of.find(p.pid); it != name_of.end()) it->second = &p.name;
            }
        s.connections = connections_;
        s.conns_established = conns_established_;
        s.conns_listening   = conns_listening_;
        s.conns_total       = conns_total_;
        for (auto& c : s.connections)
            if (auto it = name_of.find(c.pid); it != name_of.end() && it->second) c.pname = *it->second;
    }
    phase("connections");

    // User accounts + login sessions. getpwent() walks NSS (which can mean a
    // network round-trip on an LDAP/AD-joined box), and quotactl touches every
    // quota-enabled filesystem, so this is throttled hard — account identity
    // changes on the timescale of useradd, not of a refresh tick. Skipped on
    // a fast prime so the first paint never waits on NSS.
    const bool want_accounts = want_accounts_.load(std::memory_order_relaxed);
    if (!fast && want_accounts && due(accounts_at_, ms(5000))) {
        sample_accounts(accounts_cache_, sessions_cache_);
        // Kick at most one background home-directory scan per pass, for the
        // accounts quotas didn't answer. This never blocks: it either starts a
        // thread or returns immediately.
        start_home_scan(accounts_cache_);
    } else if (!fast && want_accounts && want_disk_.load(std::memory_order_relaxed)) {
        // The pane was JUST opened, mid-throttle-window. Kick the scan off the
        // already-cached account list rather than making the user stare at
        // "—" for up to five seconds — start_home_scan is itself idempotent
        // and rate-limited per user, so calling it on every tick is cheap.
        start_home_scan(accounts_cache_);
    }
    s.accounts = accounts_cache_;
    s.sessions = sessions_cache_;
    phase("accounts");

    // PSI pressure (/proc/pressure/*) is a moving average already; ~1s is ample.
    if (!light && due(psi_at_, ms(1000))) { psi_cache_ = Psi{}; sample_psi(psi_cache_); }
    s.psi = psi_cache_;
    phase("psi");

    // Battery: percent/temp crawl, and on Termux the collector forks a whole
    // process (termux-battery-status). Refresh ~every 15s — plenty for a
    // battery gauge, and it keeps process spawns near zero. Skipped on a fast
    // startup prime (leave the stamp at zero so it runs on the first real tick).
    if (want_battery_health_.load(std::memory_order_relaxed) && !battery_health_asked_) {
        battery_health_asked_ = true;
        battery_at_ = {};   // the first time, don't wait out the 15 s
    }
    if (!fast && !light && due(battery_at_, ms(15000))) { battery_cache_ = Battery{}; sample_battery(battery_cache_); }
    s.battery = battery_cache_;

    // Wireless (WiFi + cellular) is Termux-only and each helper forks a
    // process; refresh ~every 10s. On desktop Linux sample_wireless is a
    // no-op, so this costs nothing there. Also skipped on a fast prime.
    if (!fast && !light && due(wireless_at_, ms(10000))) { wireless_cache_ = Wireless{}; sample_wireless(wireless_cache_); }
    s.wireless = wireless_cache_;

    // GPU gauges are published from the double-buffered cache harvested at the
    // top of this sample() (or carried over from a previous tick). No join here
    // — the worker runs across ticks and sample() never blocks on nvidia-smi.
    s.gpus = gpus_cache_;
    gpu_metrics::attribute_apu_power(s.cpu, s.gpus, apu_card_,
                                     apu_now_ ? apu_now_->gfx_w : std::nullopt,
                                     apu_now_ ? apu_now_->vcn_busy : std::nullopt);

    if (!light) s.verdict = judge(s, dt / times);   // it wants the time between places of the rings
    phase("verdict+rest");

    first_ = false;
    return s;
}

// Kick off a home-directory scan for accounts quotas couldn't answer.
//
// Lives here rather than in a platform backend because it is pure POSIX and
// identical everywhere — see platform/common/home_scan.hpp for why the walk is
// budgeted rather than simply run to completion.
//
// At most ONE scan runs at a time, and each account is re-scanned only every
// kHomeScanPeriod. This is by far the most expensive thing rockbottom can do,
// so it is also the most rate-limited. The thread is detached and observes
// home_scan_cancel_, which ~Sampler sets — quitting never waits on a walk.
void Sampler::start_home_scan(const std::vector<UserAccount>& accounts) {
    if (home_scan_busy_.load()) return;
    // Nobody is looking at the DISK column, so don't walk anyone's home for
    // it. This is the single biggest cost in the program (a real home is
    // hundreds of thousands of lstat calls) and it was previously paid on
    // every run, whether or not pane 7 was ever opened.
    if (!want_disk_.load(std::memory_order_relaxed)) return;

    std::string target_user, target_home;
    {
        std::lock_guard<std::mutex> lk(home_scan_mu_);
        const auto now = std::chrono::steady_clock::now();
        for (const UserAccount& a : accounts) {
            if (a.system || !a.can_login) continue;
            if (a.disk_source == DiskSource::Quota) continue;   // already exact
            if (!homescan::scannable_home(a.home)) continue;
            auto it = home_scan_.find(a.name);
            if (it != home_scan_.end() && now < it->second.next_at) continue;
            target_user = a.name;
            target_home = a.home;
            break;
        }
    }
    if (target_user.empty()) return;

    home_scan_busy_.store(true);
    std::thread([this, user = std::move(target_user), home = std::move(target_home)] {
        const auto deadline = std::chrono::steady_clock::now() + kHomeScanBudget;
        const homescan::Result r =
            homescan::scan_tree(home, deadline, kHomeScanFileCap, home_scan_cancel_);
        {
            std::lock_guard<std::mutex> lk(home_scan_mu_);
            HomeScan& hs = home_scan_[user];
            hs.bytes = r.bytes;
            hs.files = r.files;
            hs.complete = r.complete;
            // A finished scan is good for a long while. A truncated one is
            // retried sooner — but not so soon that it re-burns the budget on
            // every pass, which would turn a bounded cost into a continuous one.
            hs.next_at = std::chrono::steady_clock::now() +
                         (r.complete ? kHomeScanPeriod : kHomeScanRetry);
        }
        home_scan_busy_.store(false);
    }).detach();
}

}  // namespace rockbottom
