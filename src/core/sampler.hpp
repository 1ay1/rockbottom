// sampler.hpp — The metrics orchestrator.
//
// `Sampler` owns the cross-tick state needed to compute deltas (CPU busy
// fractions, network rates, per-process CPU) and the rolling history rings.
// Its per-domain collection methods are the PLATFORM CONTRACT: this header is
// OS-agnostic, and each supported OS supplies a full set of implementations
// under core/platform/<os>/ (linux/ reads /proc + /sys; darwin/ uses
// sysctl / mach / libproc / IOKit). CMake compiles exactly one backend. The
// orchestration (sampler.cpp) and the verdict engine (verdict.cpp) stay
// platform-free, so a new OS only ever means a new platform/<os>/ directory.

#pragma once

#include "metrics.hpp"
#include "gpu_metrics.hpp"
#include "signals.hpp"
#include "throttle.hpp"
#include "platform/common/sys_util.hpp"
#if !MAYA_PLATFORM_WIN32
#include "platform/common/pid_fds.hpp"
#endif

#include <chrono>
#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rockbottom {

class SmiStream;

enum class SortKey { Cpu, Mem, Io, Pid, Name, Port };

// Send a signal to a pid. Returns empty string on success, error text on
// failure (permission, vanished, …). Lives here because it's the only other
// impure system boundary besides sampling.
[[nodiscard]] std::string signal_process(int pid, int sig);

// Set a process's nice value (scheduling priority, -20..19). Returns empty on
// success, error text on failure (permission to LOWER nice needs privilege).
[[nodiscard]] std::string renice_process(int pid, int nice);

// This process's own pid (the UI excludes itself from mass-kill plans).
[[nodiscard]] int self_pid();

// CPU time this process has used so far, all threads, user + kernel, in ms.
// --bench reports it: unlike wall time it doesn't move when the machine is
// busy, and it includes work on worker threads (the GPU collector).
[[nodiscard]] double self_cpu_ms();

// Make the process's std streams speak UTF-8 before anything is printed
// (--help, --selfcheck, --doctor). A no-op on POSIX; on Windows it switches
// the console output code page so "—" doesn't print as mojibake.
void init_console_io();

class Sampler {
public:
    Sampler();
    // Tell the background home scanner to stop. It can be several seconds into
    // walking a multi-hundred-GB tree, and quitting the app must not wait on
    // that — the flag is checked in the scanner's inner loop.
    ~Sampler() { home_scan_cancel_.store(true); }

    // Collect one snapshot. `sort` shapes the process table. When
    // `fast` is true (used for the synchronous startup priming reads) the
    // collectors that fork a subprocess — battery + wireless via Termux:API,
    // GPU via nvidia-smi — and the expensive per-fd port scan are SKIPPED, so
    // the first frame paints from cheap /proc reads alone instead of blocking
    // on cold-starting the Termux:API app (~1-2s). They fill in on the first
    // background tick a moment later. Their throttle stamps are left untouched
    // so they run promptly then, not on their slow cadence.
    //
    // There is deliberately no top_n: the UI windows and scrolls the list
    // itself, and tree mode needs full parentage to resolve roots, so a
    // truncated snapshot could silently orphan rows. The collectors return
    // every process and the view decides what fits.
    Snapshot sample(SortKey sort, bool fast = false);

    // The per-proc /proc/<pid>/status (ctxt switches) and /proc/<pid>/fd
    // (open-fd count) reads are the two most expensive syscalls in the tick
    // and feed ONLY the process detail pane. The UI sets the pid it's
    // inspecting (0 = none) so the bulk scan reads those two files for that
    // ONE process instead of all ~400 every tick. Atomic: set from the UI
    // thread, read from the sampler thread.
    void set_detail_pid(int pid) { detail_pid_.store(pid, std::memory_order_relaxed); }

    // The USERS pane graphs a PER-USER cpu trace, which is the sum of every
    // one of that user's processes' rings. The per-process ring is maintained
    // for every pid regardless (it lives in prev_proc_), but shipping it out
    // in ProcInfo costs ~192 bytes of memcpy per process per tick, so by
    // default only the inspected pid carries one. When the users pane is open
    // it needs them ALL — without this its graph sums a field that is zero for
    // every row and draws a flat line forever. Off again the moment the pane
    // closes, so the common case still pays nothing.
    void set_want_histories(bool on) { want_hist_.store(on, std::memory_order_relaxed); }

    // Whether the USERS pane is open. Gates the background home-directory
    // scan, which is BY FAR the most expensive thing this program can do:
    // walking a real home is hundreds of thousands of lstat() calls (measured
    // on the dev box: 366k newfstatat per 40 samples, ~1.0s of system time,
    // dwarfing every collector combined). That cost only buys the per-user
    // DISK column, so paying it when nobody has opened pane 7 is pure waste —
    // it spun the disk and burned a core for a number that was never drawn.
    // Set when the pane opens; the scan then starts on the next accounts pass.
    void set_want_disk_usage(bool on) { want_disk_.store(on, std::memory_order_relaxed); }

    // Whether the GPU pane is open. The per-process GPU table only shows
    // there, and on NVIDIA it costs two extra nvidia-smi runs (pmon alone is
    // ~28ms of cpu), so skip it while nobody is looking.
    void set_want_gpu_procs(bool on) { want_gpu_procs_.store(on, std::memory_order_relaxed); }
    // Whether the GPU's fan and power limit are shown. On NVIDIA those two are
    // nine tenths of what a reading costs (measured: 0.25 ms without them, 2.3
    // with), so they are asked for only where they are on screen.
    void set_want_gpu_detail(bool on) { want_gpu_detail_.store(on, std::memory_order_relaxed); }

    // Whether anyone reads listening ports / the connection table, and the
    // user accounts / login sessions. The TUI does (the PORT column, the net
    // and users panes); the Windows tray shows neither, and skipping them
    // saves it the socket-table walk every tick and the account lookups
    // every 5 s. Off leaves those parts of the Snapshot empty.
    void set_want_ports(bool on) { want_ports_.store(on, std::memory_order_relaxed); }
    // Whether anyone is looking at the table of connections. Which process is
    // LISTENING on which port is cheap to keep up with, for listeners come and
    // go slowly; every open connection is not (a browser makes and drops them
    // all the time, and each new one means looking through file descriptors to
    // find whose it is). So that is done only while it is shown.
    void set_want_connections(bool on) { want_conns_.store(on, std::memory_order_relaxed); }
    void set_want_accounts(bool on) { want_accounts_.store(on, std::memory_order_relaxed); }

    // For something that shows only a few levels most of the time (a menu-bar
    // icon): read CPU, memory and network, and leave out what costs: the walk
    // over every process, per-core clocks, sensors, disks. Those parts of the
    // Snapshot are then old or empty, and there is no verdict. The next full
    // sample measures them over the whole time since the last one. `gpu`:
    // the GPU's level is shown too.
    void set_gauges_only(bool on, bool gpu = false) {
        gauges_only_.store(on, std::memory_order_relaxed);
        gauges_gpu_.store(gpu, std::memory_order_relaxed);
    }

    // How closely the GPU is watched.
    //   Watch    a figure a second, on NVIDIA from an nvidia-smi left running
    //   Glance   a figure every half minute, nothing left running, and a card that is
    //            asleep stays so: for a window nobody can see just now
    //   OnAsk    only when ask_gpu() says; gpu_told() is true once the answer
    //            is in gpus(). For a tray icon, which shows it in a menu.
    enum class GpuUse { Watch, Glance, OnAsk };
    void set_gpu_use(GpuUse u) { gpu_use_.store(u, std::memory_order_relaxed); }
    void ask_gpu();
    bool gpu_told();
    const std::vector<GpuInfo>& gpus() const { return gpus_cache_; }

    // How far apart the places of the history rings are, in time. A sample that
    // took longer then fills as many as it speaks for, so that a chart's time
    // stays right through a stretch of slower ones. 0: one sample, one place.
    void set_hist_step(std::chrono::milliseconds t) { hist_step_ms_.store(static_cast<int>(t.count()), std::memory_order_relaxed); }

    // How often temperatures are read, 2 s unless told otherwise. On a Mac it
    // is ~25 ms of round trips to the SMC, ten times all the rest.
    void set_sensor_period(std::chrono::milliseconds t) { sensor_ms_.store(static_cast<int>(t.count()), std::memory_order_relaxed); }

    // Whether anyone shows how worn the battery is. On macOS only
    // system_profiler knows the figure System Settings gives, and that is a
    // process to start (~0.15 s, at most once an hour).
    void set_want_battery_health(bool on) { want_battery_health_.store(on, std::memory_order_relaxed); }

    // Static machine facts, populated once in the constructor.
    int         ncpu() const { return ncpu_; }
    Bytes       ram_total() const { return ram_total_; }

private:
    struct CpuTimes { std::uint64_t idle = 0, total = 0, user = 0, system = 0; };
    struct ProcPrev {
        std::uint64_t starttime = 0;        // /proc/pid/stat field 22; guards pid reuse
        std::uint64_t cpu_ticks = 0;
        std::uint64_t io_read = 0, io_write = 0;
        std::uint64_t faults = 0, csw = 0;
        bool csw_valid = false;              // /proc/status is sampled only for detail pid
        // /proc/pid/io is 0600 root-or-owner. On a normal desktop ~75% of
        // processes deny it (measured: 310 of 421), and that open() is a
        // syscall + dentry walk spent on a guaranteed EACCES every tick.
        // Latch the refusal and skip the file for that pid; the flag is keyed
        // on starttime like everything else here, so a recycled pid re-probes.
        bool io_denied = false;
        // Same idea for /proc/pid/fd, which the port scan walks. Set by
        // sample_ports on EACCES, carried forward while starttime matches.
        bool fd_denied = false;
        std::array<float, 48> cpu_hist{};   // rolling cpu% (0..1) so the detail pane can graph it
        int cpu_hist_len = 0;
        int ppid = 0;
#if MAYA_OS_LINUX
        // The process's CPU clock, in ns, at the last tick: what tells whether
        // it has run at all since, without reading anything of it.
        std::uint64_t cpu_ns = 0;
        std::uint64_t unread_ns = 0;                           // of that, since its stat was last read
        std::uint64_t io_ns = 0;                               // the clock when its I/O was last asked
        std::chrono::steady_clock::time_point io_at{};         // and when that was
        bool has_ns = false, no_clock = false;
        bool row_ok = false, cmd_ok = false, user_ok = false;
        bool reread = false;                                   // read it at the next tick, whatever it did
        std::uint8_t io_same = 0;                              // times in a row its I/O counters stood still
        std::uint64_t seen = 0;                               // the tick it was last listed in
        std::chrono::steady_clock::time_point read_at{};      // when its stat was last read
        // As it was last reported. Kept, for a process that hasn't run is as
        // it was: its row is handed out again, less what it did in the tick.
        ProcInfo row;
#endif
    };

    // Collectors (each lives in its own .cpp under platform/<os>/).
    void    read_static();
    // Probes the STATIC cpu topology (P/E class + physical core id per logical
    // cpu) into core_kind_/core_phys_/phys_siblings_. Called once from
    // read_static(); per-OS because the evidence differs (sysfs on Linux,
    // hw.perflevel* sysctls on Darwin).
    void    probe_topology();
    std::uint64_t uptime_sec() const;   // seconds since boot (platform-specific)
    void    sample_cpu(CpuInfo&, bool fast = false);
    // Stamps CpuCore::kind/phys from the topology probed at read_static() and
    // recomputes the perf/eff tallies. Platform-agnostic (the probe itself is
    // per-OS), so it lives in the orchestrator and both backends call it after
    // filling the per-core load figures.
    void    apply_topology(CpuInfo&) const;
    // Fans hwmon/SMC per-core temperatures out onto CpuCore::temp_c using the
    // physical->logical sibling map. Called by the orchestrator once sensors
    // and cpu are both sampled, so the UI never parses a sensor label.
    void    apply_core_temps(CpuInfo&, const std::vector<Sensor>&) const;
    void    sample_mem(MemInfo&);
    void    sample_mem_rates(MemInfo&, double dt);   // vmstat swap in/out
    void    sample_disks(std::vector<DiskInfo>&);
    void    sample_disk_io(DiskIO&, double dt);
    void    sample_drives(std::vector<DriveIO>&, double dt);   // per-device latency
    void    sample_ssd_health(std::vector<SsdHealth>&);        // NVMe SMART (root)
    void    sample_net(std::vector<NetIface>&, double dt);
    void    sample_gpu(std::vector<GpuInfo>&, bool with_procs);
    void    start_gpu(bool with_procs, int hist_times);   // on a thread; gpu_told() takes it in
    void    sample_sensors(std::vector<Sensor>&);
    void    list_sensors();                        // which there are (Linux)
    void    add_core_temps(std::vector<Sensor>&);  // the per-core ones from other tables, and the order (Linux)
    // amdgpu gpu_metrics of the APU, read once per tick into apu_now_ for every
    // consumer. Linux only; other platforms leave apu_now_ empty.
    void    sample_apu();
    // Thermal throttle state (kernel counters, freq cap, cooling devices).
    // Linux reads sysfs; other platforms leave it unsupported.
    void    sample_throttle(CpuThrottle&);
    void    sample_procs(Snapshot&, SortKey, double dt);
    void    sample_ports();                          // fills pid_ports_
    void    sample_psi(Psi&);
    void    sample_battery(Battery&);
    void    sample_wireless(Wireless&);
    void    sample_wireless_proc(Wireless&);   // /proc/net/wireless (non-Termux)
    // User accounts (passwd + quota disk) and live login sessions. On
    // platforms without a backend this is a no-op and the vectors stay empty,
    // which the UI reads as "no account data" rather than "no users".
    void    sample_accounts(std::vector<UserAccount>&, std::vector<LoginSession>&);
    // Kick the background home-directory scanner (see accounts.cpp for why
    // disk-per-user cannot be measured synchronously).
    void    start_home_scan(const std::vector<UserAccount>&);

public:
    // A signal was sent or a priority set from here: the next walk reads every
    // process anew instead of trusting that what hasn't run hasn't changed.
    static void note_touched() { touched_.store(true, std::memory_order_relaxed); }

    // The diagnosis engine. `dt` = seconds since the previous sample, so trend
    // findings (slope-based leak/rise detection) can report true per-minute
    // rates at ANY refresh cadence instead of assuming one sample per second.
    //
    // PUBLIC because it is a pure query — it reads only the Snapshot handed to
    // it plus ncpu_, mutates nothing, and is the single highest-consequence
    // function in the program (its output is the sentence every user reads
    // first). tests/core_logic_test.cpp drives it with synthetic snapshots to
    // pin which finding wins for a given machine state; that is worth more
    // than the encapsulation of a const member function with no side effects.
    Verdict judge(const Snapshot&, double dt) const;

private:
    static inline std::atomic<bool> touched_{false};

    // ── CPU topology, probed ONCE at read_static() ──
    // Heterogeneous-core class + physical-core id per logical CPU. Both are
    // static machine facts (the kernel never re-clusters a core at runtime),
    // so probing them per tick would be pure sysfs waste. `core_kind_` is
    // empty when the machine is homogeneous or the probe found nothing, and
    // every consumer treats that as CoreKind::Unknown.
    std::vector<CoreKind>                 core_kind_;   // by logical cpu index
    std::vector<int>                      core_phys_;   // logical -> dense physical core id
    // physical core id -> every logical cpu on it (SMT siblings). Lets a
    // per-PHYSICAL-core sensor ("Core 5" from Intel coretemp) fan out onto
    // both of its hyperthreads instead of being misfiled onto cpu5.
    std::unordered_map<int, std::vector<int>> phys_siblings_;
    // Same fan-out, keyed by the KERNEL's raw topology/core_id rather than the
    // dense id above — that is what a coretemp/zenpower label actually names,
    // and the two differ wherever core_ids aren't already 0..n-1 (arm64 MPIDR
    // numbering, hybrid x86 gaps, multi-socket).
    std::unordered_map<int, std::vector<int>> core_id_siblings_;
    std::string                           perf_label_, eff_label_;
    // Latched once the per-core cpufreq tree is found to be absent (cloud VMs,
    // most virtualised guests). Without it every tick pays two failed opens
    // per logical cpu forever, on exactly the machines that have the most
    // cores. Whether a cpufreq driver is bound doesn't change at runtime.
    bool                                  cpufreq_missing_ = false;
    // Where per-core CPU temperatures come from, settled on the first sensor
    // tick: the first source that yields a reading wins for the process life.
    enum class CoreTempSource : std::uint8_t { Unprobed, None, StrixHaloSmu, GpuMetrics };
    CoreTempSource                        core_temp_src_ = CoreTempSource::Unprobed;
    // The APU's gpu_metrics: found once (first AMD card with an APU layout),
    // with the kernel path that fills it. card -1 = no APU table.
    bool                                  apu_probed_ = false;
    int                                   apu_card_ = -1;
    std::string                           apu_path_;
    gpu_metrics::SmuPath                  apu_smu_ = gpu_metrics::SmuPath::Unknown;
    std::optional<gpu_metrics::ApuMetrics> apu_now_;
    std::optional<gpu_metrics::ApuMetrics> apu_prev_;   // for residency deltas
    std::uint8_t                          apu_causes_ = 0;
    std::chrono::steady_clock::time_point apu_at_{};
#if !MAYA_PLATFORM_WIN32
    sys::FdList                           freq_fds_;   // per-core cur_freq, kept open
#endif

    // ── Cross-tick delta state ──
    CpuTimes                              prev_total_{};
    std::uint64_t                         prev_iowait_ = 0;
    std::vector<CpuTimes>                 prev_cores_;
    // Android/Termux degraded mode: under the SELinux untrusted_app sandbox
    // the GLOBAL /proc nodes (/proc/stat, /proc/loadavg, /proc/uptime) are
    // unreadable, but per-process /proc/<pid>/stat for our own uid is not.
    // When sample_cpu can't read /proc/stat it sets cpu_stat_ok_=false and
    // sample_procs then synthesizes aggregate CPU + load from the sum of the
    // visible processes' CPU deltas, so the flagship pane isn't stuck at 0%.
    bool                                  cpu_stat_ok_ = true;   // /proc/stat readable this tick
    bool                                  loadavg_ok_ = true;    // /proc/loadavg readable
    std::unordered_map<std::string, std::pair<std::uint64_t, std::uint64_t>> prev_net_;  // rx,tx
    std::unordered_map<std::string, std::pair<std::uint64_t, std::uint64_t>> prev_net_pkts_;  // rx,tx packets
    std::unordered_map<std::string, std::pair<std::uint64_t, std::uint64_t>> prev_net_errs_;  // (rx_errs+tx_errs), drops
    std::unordered_map<int, ProcPrev>     prev_proc_;
    std::uint64_t                         prev_io_read_ = 0, prev_io_write_ = 0;  // sectors
    std::uint64_t                         prev_io_rops_ = 0, prev_io_wops_ = 0;   // op counts (IOPS)
    std::uint64_t                         prev_pswpin_ = 0, prev_pswpout_ = 0;    // pages
    std::uint64_t                         prev_pgin_ = 0, prev_pgout_ = 0;        // file page io
    std::uint64_t                         prev_faults_ = 0;                       // page faults
    std::uint64_t                         prev_numa_hint_faults_ = 0;             // numa_hint_faults (vmstat)
    // Per-physical-device diskstats deltas, keyed by device name. Each entry
    // holds last tick's sector + op + tick counters so we can derive per-drive
    // rate, latency (Δticks/Δops) and busy% (Δio_ticks/dt).
    struct DrivePrev {
        std::uint64_t rd_sectors = 0, wr_sectors = 0;
        std::uint64_t rd_ops = 0, wr_ops = 0;
        std::uint64_t rd_ticks = 0, wr_ticks = 0, io_ticks = 0;
        std::array<float, 48> lat_hist{};
        int lat_hist_len = 0;
    };
    std::unordered_map<std::string, DrivePrev> prev_drive_;
    std::array<float, 48>                 io_read_hist_{}, io_write_hist_{};
    int                                   io_hist_len_ = 0;
    std::array<float, 120>                mem_hist_{};
    int                                   mem_hist_len_ = 0;
    std::unordered_map<int, std::vector<std::uint16_t>> pid_ports_;  // per tick
    // What the port scan knows from one time to the next (Linux): the sockets
    // each process holds, of those that matter; those nobody we may look into
    // holds; and who was there, so that only the new are looked through.
    std::unordered_map<int, std::vector<std::uint64_t>> pid_socks_;
    std::unordered_set<std::uint64_t>                   socks_unowned_;
    std::unordered_map<int, std::uint64_t>              ports_seen_;      // pid -> starttime
    std::chrono::steady_clock::time_point               ports_full_at_{}; // every process was looked through, the first time
    int                                                 ports_turn_ = 0;  // the last pid looked through in turn
    // The process walk's own (Linux): the pids in /proc's order, the count of
    // tasks ever started when they were listed, and the tick.
    std::vector<int>                                    pid_order_;
    std::uint64_t                                       forks_ = 0, procs_forks_ = 0, procs_tick_ = 0;
    // The last pid the kernel gave out, now and when the processes were last
    // listed; whether a number can be asked about instead of listing; and when
    // /proc itself was last listed.
    int                                                 last_pid_ = 0, procs_last_pid_ = 0;
    bool                                                can_probe_ = true;
    std::chrono::steady_clock::time_point               procs_listed_at_{};
    // When the kernel was last seen taking memory back (reclaim, swapping out).
    std::chrono::steady_clock::time_point               mem_taken_at_{};
    std::uint64_t                                       prev_pgsteal_ = 0;
    // Active sockets (filled by sample_ports), CAPPED at kMaxConnections.
    //
    // This list is deep-copied into every Snapshot, once per tick, forever.
    // Uncapped that is a production cliff rather than a slow leak: a busy
    // proxy / web server / CI box legitimately holds 100k+ sockets (plus
    // TIME_WAIT churn), and at ~120 bytes of std::string payload per row
    // that is tens of MB copied every second by a tool whose entire job is
    // to NOT be the thing eating the machine. The UI can only ever show a
    // screenful, so retaining the rest buys nothing.
    //
    // The cap is applied AFTER the established-then-listener sort in both
    // backends, so what survives is exactly what the pane shows first; the
    // summary counts are taken before the truncation so "N active · M
    // listening" still reports the machine's real totals.
    static constexpr std::size_t kMaxConnections = 4096;
    std::vector<Connection> connections_;
    int conns_established_ = 0;   // true totals, counted before the cap
    int conns_listening_ = 0;
    int conns_total_ = 0;

    // ── background home-directory scanner ──────────────────────────────
    // Disk-per-user has no cheap kernel counter when quotas are off, and a
    // real home takes SECONDS to walk (measured: 12.3s for 242 GB, warm
    // cache). So it runs on its own thread, at most one at a time, under a
    // wall-clock budget, and publishes into this cache. sample_accounts()
    // only ever reads completed results — no frame ever waits on a walk.
    struct HomeScan {
        std::uint64_t bytes = 0;
        std::uint64_t files = 0;
        bool complete = false;
        std::chrono::steady_clock::time_point next_at{};
    };
    static constexpr auto kHomeScanBudget = std::chrono::seconds(4);
    static constexpr auto kHomeScanPeriod = std::chrono::minutes(10);
    static constexpr auto kHomeScanRetry  = std::chrono::minutes(2);
    static constexpr std::uint64_t kHomeScanFileCap = 2'000'000;
    std::unordered_map<std::string, HomeScan> home_scan_;
    std::mutex        home_scan_mu_;
    std::atomic<bool> home_scan_busy_{false};
    std::atomic<bool> home_scan_cancel_{false};
    std::vector<UserAccount>  accounts_cache_;
    std::vector<LoginSession> sessions_cache_;
    std::unordered_map<int, std::pair<std::uint64_t, std::string>> cmd_cache_;  // pid -> (starttime, argv); starttime guards pid reuse
    std::unordered_map<int, std::pair<std::uint64_t, unsigned>> puid_cache_;  // pid -> (starttime, uid); skips per-tick stat()
    std::unordered_map<unsigned, std::string> uid_cache_;  // uid -> user name (getpwuid is slow)
#if !MAYA_PLATFORM_WIN32
    procfs::PidFds                        pid_fds_;   // /proc/N/{stat,io} kept open across ticks
    // The files read at every tick, kept open (Linux).
    sys::KeptFile                         stat_file_{"/proc/stat"}, loadavg_file_{"/proc/loadavg"},
                                          meminfo_file_{"/proc/meminfo"}, vmstat_file_{"/proc/vmstat", true},
                                          netdev_file_{"/proc/net/dev", true}, diskstats_file_{"/proc/diskstats", true};
    std::string                           file_buf_, diskstats_buf_;   // their text; reused
    sys::FdList                           cpu_temp_fd_;                // the CPU's thermal zone, once found
    bool                                  cpu_temp_probed_ = false;
    std::unordered_map<std::string, int>  net_up_;                     // operstate by interface: 1 up, 0 down, -1 not told
    bool                                  numa_on_ = false;
    // The temperature sensors: which there are is looked up now and then, and
    // in between each is one read of a file kept open.
    struct SensorSlot {
        std::string label, zone;
        float high_c = 0, crit_c = 0;
        // Some take long to answer (a drive is asked over its bus, a board
        // through ACPI): those are asked less often, and this is what they said.
        float last_c = 0;
        int   slow = 0;                                    // readings in a row that took long
        std::chrono::steady_clock::time_point read_at{};
    };
    std::vector<SensorSlot>               sensor_slots_;
    sys::FdList                           sensor_fds_{256};
    std::chrono::steady_clock::time_point sensors_listed_at_{};
    long long                             sensors_changed_ = 0;   // /sys/class/hwmon's time of change when they were
    std::uint64_t                         slow_tick_ = 0;              // counts samples, for what is read every few
#else
    // Everything the Windows backend keeps across ticks that has no POSIX
    // counterpart above (open disk handles, the PDH query for GPU engines,
    // SID->name resolution, …). Opaque here so this header never includes
    // <windows.h>; defined in platform/windows/win_state.hpp and created in
    // read_static(), i.e. before any sampling thread exists.
    struct WinState;
    std::unique_ptr<WinState, void (*)(WinState*)> win_{nullptr, nullptr};
#endif

    std::chrono::steady_clock::time_point last_time_{};
    std::chrono::steady_clock::time_point procs_time_{};   // when processes were last read
    bool                                  first_ = true;
    // Boot epoch (seconds), computed ONCE. time(nullptr) - uptime jitters by
    // up to a second between ticks; recomputing it per sample made every
    // process's start_sec wobble frame to frame (visible in age columns, and
    // it would break exact start-time comparison for pid-reuse guards).
    mutable std::uint64_t                 boot_epoch_ = 0;
    std::atomic<int>                      detail_pid_{0};    // proc pane target (0 = none)
    std::atomic<bool>                     want_hist_{false}; // ship every proc's cpu ring
    std::atomic<bool>                     want_disk_{false}; // users pane open → scan homes
    std::atomic<bool>                     want_gpu_procs_{false}; // gpu pane open → per-proc gpu table
    std::atomic<bool>                     want_gpu_detail_{false}; // fan and power limit shown
    std::atomic<bool>                     want_ports_{true};      // ports + connections read by someone
    std::atomic<bool>                     want_conns_{true};      // every connection, not the listeners alone
    bool                                  conns_wanted_ = false;  // last value seen, sampler thread only
    std::atomic<bool>                     gauges_only_{false}, gauges_gpu_{false};
    std::atomic<GpuUse>                   gpu_use_{GpuUse::Watch};
    std::atomic<int>                      hist_step_ms_{0};
    std::atomic<int>                      sensor_ms_{2000};
    std::chrono::steady_clock::time_point disk_io_time_{};        // when disk I/O was last read
    std::atomic<bool>                     want_accounts_{true};   // accounts + sessions read by someone
    std::atomic<bool>                     want_battery_health_{false};
    bool                                  battery_health_asked_ = false;   // sampler thread only
    int                                   battery_capacity_ = 0;      // darwin: the last answer
    std::chrono::steady_clock::time_point battery_capacity_at_{};     //         and when we asked
    bool                                  gpu_procs_wanted_ = false; // last value seen, sampler thread only

    // ── Wall-clock throttles for SLOW-CHANGING collectors ──
    // These metrics (disk capacity, hardware temps, battery, PSI) move on the
    // order of seconds, not milliseconds. Re-running their syscalls/subprocess
    // every tick is pure waste — worst of all at fast refresh rates. Instead we
    // refresh each on its own wall-clock cadence and hand back a CACHED copy in
    // between, so CPU per tick stays low and, crucially, INDEPENDENT of the
    // refresh interval. Timestamps are steady_clock; a zero/`first_` forces the
    // first run.
    std::chrono::steady_clock::time_point disks_at_{}, sensors_at_{},
                                          battery_at_{}, psi_at_{}, ports_at_{},
                                          wireless_at_{}, gpus_at_{}, gpu_ran_at_{}, gpu_procs_at_{},
                                          ssd_at_{}, accounts_at_{};
    std::vector<DiskInfo>                 disks_cache_;
    std::vector<Sensor>                   sensors_cache_;
    // Thermal throttle: the probed plan, its open fds, and the last two reads.
    std::chrono::steady_clock::time_point throttle_at_{};
    CpuThrottle                           throttle_cache_;
    throttle::Plan                        throttle_plan_;
#if !MAYA_PLATFORM_WIN32
    sys::FdList                           throttle_fds_;
#endif
    std::vector<std::uint64_t>            throttle_prev_, throttle_now_;
    throttle::Window                      throttle_window_;
    bool                                  throttle_probed_ = false;
    std::vector<GpuInfo>                  gpus_cache_;
    std::vector<SsdHealth>                ssd_cache_;
    Battery                               battery_cache_{};
    Psi                                   psi_cache_{};
    Wireless                              wireless_cache_{};

    // ── Static facts (once) ──
    std::string hostname_, kernel_, system_, cpu_model_;
    int         ncpu_ = 1;
    bool        others_hidden_ = false;   // in a container: the machine runs more than we can list
    long        clk_tck_ = 100;
    long        page_size_ = 4096;
    Bytes       ram_total_{};

    // ── Identity-keyed history so graphs survive re-sorting ──
    std::array<float, 96>                     total_hist_{};
    int                                       total_hist_len_ = 0;
    std::unordered_map<int, CpuCore>          core_hist_;   // by core index
    std::unordered_map<std::string, NetIface> net_hist_;    // by iface name
    std::unordered_map<int, std::pair<std::array<float,96>,std::array<float,96>>> gpu_hist_;  // util,mem rings by gpu index
    std::unordered_map<int, int>              gpu_hist_len_; // valid samples by gpu index
    // Per-process DRM fdinfo engine-time attribution (AMD/Intel). fdinfo hands
    // us a MONOTONIC nanosecond counter of GPU engine time per pid; a busy
    // fraction is its delta over the wall-clock delta between per-process
    // ticks. Stash identity + the last (gfx_ns, when) per pid so a recycled
    // pid cannot inherit the dead process's counter baseline. Entries for pids
    // gone this tick are dropped.
    struct GpuFdinfoPrev {
        std::uint64_t starttime = 0;
        std::uint64_t gfx_ns = 0;
        std::chrono::steady_clock::time_point sampled_at{};
    };
    std::unordered_map<int, GpuFdinfoPrev> gpu_fdinfo_prev_;
    // Long-lived `nvidia-smi -lms` for the GPU gauges (Linux). Declared before
    // gpu_inflight_ so the worker that uses it is joined first.
    std::unique_ptr<SmiStream, void (*)(SmiStream*)> smi_holder_{nullptr, nullptr};
    SmiStream& smi_stream();

    // DECLARED LAST so it is DESTROYED FIRST. The GPU worker runs on a future
    // that spans ticks and captures `this`, touching gpu_fdinfo_prev_, gpu_hist_*
    // and the per-GPU history rings. A std::async future blocks in its
    // destructor until the task finishes, so it must out-die (be destroyed
    // before) every member the task can touch — hence its position at the very
    // end of the class. sample() harvests a finished result and launches the
    // next run without ever blocking on nvidia-smi (its subprocess can take
    // 25-150ms); the visible gauges lag by at most one refresh interval, which
    // is already the GPU cadence. valid() means a run is in flight;
    // gpu_inflight_procs_ records whether that run refreshes the expensive
    // per-process table, so a gauges-only run never supersedes a pending one.
    bool                                 gpu_inflight_procs_ = false;
    std::future<std::vector<GpuInfo>>    gpu_inflight_;
};

}  // namespace rockbottom
