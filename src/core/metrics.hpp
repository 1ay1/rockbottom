// metrics.hpp — Pure value types describing one snapshot of the machine.
//
// These structs are *plain data*: no I/O, no methods with side effects. The
// sampler (sampler.hpp) produces a `Snapshot`; the UI (view) consumes one.
// Keeping the data layer pure is what lets the whole render path stay an Elm
// pure function of the model.

#pragma once

#include "units.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace rockbottom {

// Scheduling class of a logical CPU on heterogeneous silicon (Apple
// P/E clusters, Intel hybrid Core/Atom, ARM big.LITTLE). Carried PER CORE
// rather than as a pair of counts: the two vendors disagree about cluster
// ORDERING (macOS enumerates efficiency first, Linux enumerates performance
// first, Intel hybrid interleaves SMT siblings), so a count plus an assumed
// layout is not enough to label core N. Unknown = homogeneous or unprobeable,
// and every consumer degrades to the flat view.
enum class CoreKind : std::uint8_t { Unknown = 0, Perf = 1, Eff = 2 };

// A single logical CPU with a small ring of recent load samples for the graph.
struct CpuCore {
    Ratio                usage{};      // 0..1 busy fraction over the last interval
    Hertz                freq{};       // current clock, 0 if unknown
    float                temp_c = 0;   // this core's die temperature, 0 if unknown
    double               power_w = -1; // its physical core's power (shared by SMT siblings), -1 if unknown
    CoreKind             kind = CoreKind::Unknown;   // performance / efficiency cluster
    int                  phys = -1;    // physical core id (SMT siblings share one), -1 unknown
    std::array<float, 48> history{};   // rolling load for the sparkline
    int                  hist_len = 0; // number of valid samples (grows to 48)
};

// Why the AMD SMU is holding the APU back, as it reports it. Bits of
// CpuThrottle::smu_causes.
enum class ThrottleCause : std::uint8_t {
    Prochot, ThermalCore, ThermalGfx, ThermalSoc, PowerSustained, PowerFast, PowerSlow, Current,
};
inline constexpr std::array kThrottleCauses{
    ThrottleCause::Prochot, ThrottleCause::ThermalCore, ThrottleCause::ThermalGfx, ThrottleCause::ThermalSoc,
    ThrottleCause::PowerSustained, ThrottleCause::PowerFast, ThrottleCause::PowerSlow, ThrottleCause::Current,
};
[[nodiscard]] constexpr std::uint8_t cause_bit(ThrottleCause c) {
    return static_cast<std::uint8_t>(1u << static_cast<unsigned>(c));
}
// PROCHOT and the temperature limits are heat; the rest are power/current budgets.
inline constexpr std::uint8_t kThermalCauses =
    cause_bit(ThrottleCause::Prochot) | cause_bit(ThrottleCause::ThermalCore) |
    cause_bit(ThrottleCause::ThermalGfx) | cause_bit(ThrottleCause::ThermalSoc);

[[nodiscard]] constexpr const char* throttle_cause_label(ThrottleCause c) {
    switch (c) {
    case ThrottleCause::Prochot:        return "PROCHOT";
    case ThrottleCause::ThermalCore:    return "core temp limit";
    case ThrottleCause::ThermalGfx:     return "GPU temp limit";
    case ThrottleCause::ThermalSoc:     return "SoC temp limit";
    case ThrottleCause::PowerSustained: return "sustained power limit (SPL)";
    case ThrottleCause::PowerFast:      return "fast power limit (FPPT)";
    case ThrottleCause::PowerSlow:      return "slow power limit (SPPT)";
    case ThrottleCause::Current:        return "current limit (TDC/EDC)";
    }
    return "";
}

// "core temp limit, slow power limit (SPPT)" for the causes set in `mask`.
inline std::string throttle_causes_text(std::uint8_t mask) {
    std::string out;
    for (ThrottleCause c : kThrottleCauses)
        if (mask & cause_bit(c)) out += (out.empty() ? "" : ", ") + std::string(throttle_cause_label(c));
    return out;
}

// Thermal throttling as the kernel reports it (Linux only for now). Window
// figures cover the last minute; `since_boot` is the raw kernel counter.
struct CpuThrottle {
    bool          supported = false;   // the kernel exposes some throttle signal
    int           cpus = 0;            // cpus that throttled in the window
    std::uint64_t events = 0;          // throttle events in the window
    std::uint64_t ms = 0;              // throttled time that ended in the window
    std::uint64_t since_boot = 0;      // events since boot (worst cpu)
    Hertz         cap{}, max{};        // lowest scaling_max_freq vs that cpu's hw max
    int           cooling_cur = 0, cooling_max = 0;   // "Processor" cooling devices
    std::uint8_t  smu_causes = 0;      // ThrottleCause bits engaged now (AMD APU SMU)
    bool active() const { return events > 0 || ms > 0 || cooling_cur > 0 || (smu_causes & kThermalCauses); }
    bool capped() const { return cap.value > 0 && max.value > 0 && cap.value * 100 < max.value * 95; }
};

struct CpuInfo {
    std::string          model = "CPU";
    int                  logical = 0;
    // Derived cluster tallies — a convenience for header strings. The
    // authoritative per-core answer is CpuCore::kind; these are just its
    // histogram, recomputed by the backend after it stamps the cores.
    int                  perf_cores = 0;  // performance cores (0 = homogeneous/unknown)
    int                  eff_cores = 0;   // efficiency cores
    // Vendor's own names for the two clusters ("Performance"/"Efficiency" on
    // Apple, "Core"/"Atom" on Intel hybrid). Empty = use the generic wording.
    std::string          perf_label, eff_label;
    bool hetero() const { return perf_cores > 0 && eff_cores > 0; }
    Ratio                total{};      // aggregate busy fraction
    Ratio                user{};       // busy fraction spent in user code
    Ratio                system{};     // busy fraction spent in the kernel
    Ratio                iowait{};     // fraction of time cores sat in iowait
    Ratio                listed{};     // busy fraction the processes we can list add up to
    bool                 others_hidden = false;  // the machine has processes we can't list (a container)
    std::array<double, 3> loadavg{};   // 1 / 5 / 15 minute load averages
    std::vector<CpuCore> cores;
    std::array<float, 96> total_history{};
    int                  total_hist_len = 0;
    float                temp_c = 0;    // package temperature, 0 if unavailable
    double               package_w = 0;        // APU package (socket) power, 0 if unavailable
    double               package_limit_w = 0;  // its PPT cap, 0 if unknown
    double               cpu_w = 0;            // CPU cores' share of it (SMU), 0 if unavailable
    float                skin_c = 0;           // chassis skin estimate (laptop APUs, SMU), 0 if unavailable
    CpuThrottle          throttle;
};

struct MemInfo {
    Bytes total{}, used{}, available{}, cached{}, buffers{};
    Bytes wired{};        // kernel-pinned pages, can never be paged out
    Bytes compressed{};   // pages held by the memory compressor (mac) / zram
    Bytes app{};          // anonymous pages apps actually allocated
    Bytes swap_total{}, swap_used{};
    ByteRate swap_in{}, swap_out{};    // live paging activity (vmstat) — the
                                       // difference between "swap is parked"
                                       // and "the machine is thrashing"
    ByteRate page_in{}, page_out{};    // file-backed pagein/pageout traffic
    double   faults_ps = 0;            // page faults per second (all kinds)
    // ── Hugepages (Linux /proc/meminfo) — the classic leak is pages that are
    // reserved-and-free forever: memory the kernel can't reclaim. huge_size is
    // the pool page size (typically 2 MiB); *_total/free are page COUNTS.
    std::uint64_t huge_total = 0, huge_free = 0, huge_rsvd = 0;
    Bytes         huge_size{};          // one hugepage's size, 0 = no pool
    Bytes         huge_idle{};          // (free-rsvd)*size — reserved but unused
    // ── NUMA auto-balancing (Linux /proc/vmstat) — a high hint-fault rate on a
    // multi-socket box means the kernel is churning page faults chasing memory
    // locality, which stalls memory-heavy apps. numa_on gates the display.
    bool     numa_on = false;           // /proc/sys/kernel/numa_balancing != 0
    double   numa_hint_faults_ps = 0;   // numa_hint_faults delta/sec
    std::array<float, 120> usage_history{};   // usage fraction ring (leak trend)
    int hist_len = 0;
    double   dram_read_mbs = -1, dram_write_mbs = -1;   // DRAM bandwidth MB/s (AMD APU SMU), -1 unknown
    Ratio usage() const { return Ratio::of(used, total); }
    Ratio swap_usage() const { return Ratio::of(swap_used, swap_total); }
};

struct DiskInfo {
    std::string mount, device, fstype;
    std::string label;                                 // what the user calls it, if it has a name
    Bytes       total{}, used{};
    std::uint64_t inodes_total = 0, inodes_free = 0;   // 0 = not reported
    bool        read_only = false;
    Ratio       usage() const { return Ratio::of(used, total); }
};

struct NetIface {
    std::string name;
    std::string mac;                    // link-layer address, if known
    std::string ip4;                    // first IPv4 address, if any
    int         mtu = 0;
    Bytes       rx_total{}, tx_total{};
    ByteRate    rx{}, tx{};
    double      rx_pps = 0, tx_pps = 0;            // packets per second
    std::uint64_t rx_packets = 0, tx_packets = 0;  // lifetime packet counts
    std::uint64_t rx_errs = 0, tx_errs = 0;        // lifetime error counts
    std::uint64_t drops = 0;                       // lifetime dropped inbound
    double        err_ps = 0, drop_ps = 0;         // rx+tx errors / drops per sec (live)
    std::array<float, 48> rx_history{}, tx_history{};
    int         hist_len = 0;
    bool        up = false;
};

// One login session (logind, or utmp where logind isn't running). "Who is
// actually ON this box right now" — distinct from "who owns a process", since
// a daemon account owns plenty of processes and is logged in nowhere.
struct LoginSession {
    std::string id;       // logind session id ("3"), or the utmp line
    std::string user;
    std::string tty;      // pts/2, tty1, …
    std::string remote;   // remote host, empty = local
    std::string type;     // tty / x11 / wayland / unspecified
    bool        active = false;
    int         leader = 0;          // session leader pid
    std::uint64_t login_at = 0;      // unix seconds, 0 unknown
};

// A user ACCOUNT, as opposed to a bucket of running processes.
//
// Identity here comes from the passwd database, disk usage from quotas or a
// budgeted background scan, and `sessions` from logind/utmp. All of it is
// optional: an account with no quota and no completed scan simply reports
// disk_bytes = 0 with disk_known = false, and the UI says so rather than
// printing a confident zero.
//
// Where a user's disk figure came from. This was a `const char*` holding one
// of "quota"/"scan"/"", which meant every consumer compared it by building a
// std::string (`a.disk_source == std::string("quota")`) — an allocation to
// test a three-way tag, and a typo away from silently never matching.
//
// It's an enum now because jaal asked the right question: a Snapshot crosses
// from the sampler thread to the UI thread, and a raw pointer inside a value
// that gets sent is exactly what its Sendable check refuses. These particular
// pointers were safe (always string literals), but the fix that satisfies the
// check is also the one that should have been here to begin with.
enum class DiskSource : std::uint8_t {
    None = 0,   // not measured
    Quota,      // exact, kernel-maintained
    Scan,       // a budgeted walk of the home directory
};

// Human label for the detail pane. Returns a literal, never null.
inline const char* disk_source_label(DiskSource s) {
    switch (s) {
        case DiskSource::Quota: return "quota";
        case DiskSource::Scan:  return "scan";
        case DiskSource::None:  break;
    }
    return "";
}

struct UserAccount {
    std::string   name;
    unsigned      uid = 0;
    unsigned      gid = 0;
    std::string   home;
    std::string   shell;
    std::string   gecos;         // real name / description field
    // System accounts (uid < 1000 on Linux, the usual convention) are the
    // daemons; separating them lets the UI default to showing PEOPLE and hide
    // the 20 rows of service accounts nobody logged in as.
    bool          system = false;
    bool          can_login = false;   // shell is not nologin/false

    // Disk. `disk_known` distinguishes "genuinely zero" from "we haven't
    // measured it" — printing 0 for an unmeasured home is a lie an admin
    // would act on.
    std::uint64_t disk_bytes = 0;
    std::uint64_t disk_quota = 0;      // hard limit, 0 = none
    std::uint64_t disk_files = 0;      // inode count, 0 = unknown
    bool          disk_known = false;
    bool          disk_partial = false;  // a scan is still running
    DiskSource    disk_source = DiskSource::None;
};

// One active network socket, attributed to its owning process. The connection
// table (nethogs / lsof -i / ss territory) answers "who is talking to whom":
// local and remote endpoints, TCP state, and the pid/name that owns it.
struct Connection {
    std::string proto;      // "tcp" / "tcp6" / "udp"
    std::string laddr;      // local  ip:port
    std::string raddr;      // remote ip:port ("*" for listeners / unbound udp)
    std::string state;      // LISTEN / ESTABLISHED / TIME_WAIT / … ("" for udp)
    int         pid = 0;    // owning process, 0 if unknown
    std::string pname;      // its name, for the table
};

// One process row. `cpu` is a Ratio of *one core* (so it can exceed 1.0 across
// cores, matching top's per-core percentage convention when multiplied out).
struct ProcInfo {
    int         pid = 0;
    int         ppid = 0;       // parent pid, 0 if unknown
    std::string name, user, cmd;
    double      cpu = 0;        // % of a single core (0..100*ncores)
    Bytes       rss{};          // resident memory
    Bytes       virt{};         // virtual address-space size (htop VIRT)
    Bytes       footprint{};    // phys footprint (mac) — the honest "memory" figure
    Ratio       mem_share{};    // rss / total ram
    char        state = '?';    // R S D Z T …
    int         threads = 0;
    int         prio = 0;       // scheduling priority (platform units)
    int         nice = 0;
    int         fds = -1;       // open file descriptors, -1 unknown
    std::uint64_t start_sec = 0;   // epoch seconds the process started, 0 unknown
    std::uint64_t cpu_ms = 0;      // cumulative CPU time, milliseconds
    double      faults_ps = 0;     // page faults / second this interval
    double      csw_ps = 0;        // context switches / second this interval
    std::uint64_t pageins = 0;     // lifetime blocking pageins (disk stalls)
    ByteRate    io_read{}, io_write{};   // block-device I/O rate (/proc/pid/io)
    std::vector<std::uint16_t> ports;   // bound TCP/UDP ports (sorted, deduped)
    std::array<float, 48> cpu_history{};   // rolling per-process cpu% ring (0..1, peak-normalized at render)
    int         hist_len = 0;               // valid samples in cpu_history
};

// Aggregate health verdict — the heart of the "what's going on?" answer.
enum class Health { Calm, Busy, Stressed, Critical };

struct Verdict {
    Health      level = Health::Calm;
    std::string headline;   // one plain-language sentence
    std::string detail;     // supporting context (the culprit, usually)
};

// PSI pressure-stall info (/proc/pressure/*): the kernel's own answer to
// "what are tasks waiting on?". avg10 = % of the last 10s stalled.
struct PsiEntry {
    double some_avg10 = 0;   // ≥1 task stalled
    double full_avg10 = 0;   // ALL non-idle tasks stalled (not for cpu)
    bool   available = false;
};

struct Psi {
    PsiEntry cpu, mem, io;
};

// System-wide block-device I/O rates from /proc/diskstats deltas.
struct DiskIO {
    ByteRate read{}, write{};
    double   read_iops = 0, write_iops = 0;   // read/write OPERATIONS per second
    std::array<float, 48> read_history{}, write_history{};
    int hist_len = 0;
};

// Per-physical-device I/O + service latency, from /proc/diskstats fields the
// aggregate DiskIO discards: read_ticks (f3), write_ticks (f7), io_ticks (f9).
// Average latency = Δticks/Δops; busy = Δio_ticks/dt. A single slow drive is the
// whole point of watching this — latency is the best early warning of a
// failing or saturated disk, so it's tracked PER DEVICE, not summed.
struct DriveIO {
    std::string name;                 // "nvme0n1", "sda", …
    ByteRate    read{}, write{};
    double      read_lat_ms = 0;      // avg ms per read this interval
    double      write_lat_ms = 0;     // avg ms per write this interval
    double      busy = 0;             // 0..1 fraction of wall time doing I/O
    std::array<float, 48> lat_history{};   // peak-normalized max(r,w) latency ring
    int         hist_len = 0;
    double      worst_lat_ms() const {
        return read_lat_ms > write_lat_ms ? read_lat_ms : write_lat_ms;
    }
};

// SSD/NVMe write-endurance + health, from the NVMe SMART log page (0x02) read
// via ioctl. Root-only: on permission-denied or non-NVMe the vector stays
// empty and the UI explicitly explains that SMART data is unavailable. pct_used
// can legitimately exceed 100 — the drive is past its rated write budget.
struct SsdHealth {
    std::string   name;               // "nvme0", …
    int           pct_used = 0;       // % of rated write endurance consumed
    int           spare_pct = 100;    // available spare blocks, %
    int           spare_thresh = 10;  // vendor's low-spare alert threshold, %
    std::uint64_t media_errors = 0;   // lifetime uncorrectable media errors
    int           crit_warning = 0;   // SMART critical-warning bitmask (0 = ok)
    float         temp_c = 0;         // composite temperature, 0 if unknown
};

struct Battery {
    bool  present = false;
    int   percent = 0;
    bool  charging = false;   // charge is going in (or it is full); see on_mains()
    float temp_c = 0.0f;    // battery temperature in Celsius; 0 if unknown
    // Rich fields — populated where the source exposes them (Termux:API does;
    // most Linux sysfs does too). Sentinels mean "unknown", panes omit them.
    double current_ma = 0.0;    // instantaneous current; <0 discharging, >0 charging
    double voltage_v = 0.0;     // terminal voltage, 0 if unknown
    int    cycles = -1;         // charge cycle count, -1 if unknown
    int    capacity_pct = 0;    // what a full charge holds, in % of when it was new; 0 if unknown
    int    minutes_left = -1;   // until full while charging, until empty on battery; -1 if unknown
    std::string health;         // "GOOD" / "OVERHEAT" / "DEAD" / …, empty if unknown
    std::string plug;           // "AC" / "USB" / "WIRELESS" / "" (unplugged)
    std::string tech;           // "Li-ion", …
    // Plugged in and charging are not the same: a laptop held at 80% to spare
    // its battery is the first and not the second.
    bool on_mains() const { return charging || !plug.empty(); }
};

// Wireless connectivity (WiFi + cellular), sourced on Android/Termux from the
// Termux:API wifi/telephony helpers. On desktop Linux these stay empty (the
// net pane already shows interface rates); the fields exist so the UI can
// surface signal strength / link speed / operator when a phone reports them.
// Any helper that a given Termux build doesn't implement just leaves its slice
// blank — `wifi_present` / `cell_present` gate the display.
struct Wireless {
    bool        wifi_present = false;
    std::string ssid;           // connected network name
    std::string iface;          // interface, when the source names one (wlan0)
    int         wifi_rssi = 0;  // dBm, 0 if unknown (closer to 0 = stronger)
    int         link_mbps = 0;  // negotiated link speed, Mbps
    int         wifi_freq = 0;  // MHz (2400/5000 band hint)
    std::string ip;             // IPv4 on the wifi link

    bool        cell_present = false;
    std::string operator_name; // carrier
    std::string net_type;      // "LTE" / "NR" / "HSPA" / …
    std::string data_state;    // "connected" / "disconnected"
};

// A process holding GPU memory / doing GPU work (from nvidia-smi compute- and
// graphics-apps, nvidia-smi pmon, or the DRM fdinfo scan). `mem` is bytes of
// VRAM the process has mapped; `sm` is its share of GPU compute (0..1) where
// the backend can attribute it per-process.
struct GpuProc {
    int         pid = 0;
    std::string name;
    Bytes       mem{};
    Ratio       sm{};        // per-process GPU/compute busy 0..1, 0 if unknown
    Ratio       enc{};       // per-process encoder busy 0..1, 0 if unknown
    Ratio       dec{};       // per-process decoder busy 0..1, 0 if unknown
    char        type = '?';  // 'C' compute · 'G' graphics · 'B' both · '?' unknown
    bool        has_util = false;  // true when sm/enc/dec are real (pmon/fdinfo)
};

// One GPU. Fields that a given vendor can't report stay at their sentinel
// (usage/temp = 0, freq = 0, power = 0) and the pane just omits them. `history`
// is the rolling utilisation ring for the hero graph.
struct GpuInfo {
    std::string           name = "GPU";
    std::string           vendor;        // "NVIDIA" / "AMD" / "Intel" / "Apple"
    std::string           driver;        // driver version, if known
    int                   cores = 0;      // GPU core count (Apple) / SM count, 0 unknown
    bool                  unified = false;// unified memory (Apple Silicon) — VRAM is RAM
    Ratio                 usage{};        // core/SM busy fraction 0..1
    bool                  usage_known = true; // false when the platform hides it
    Ratio                 renderer_usage{}; // 3D/render engine busy (Apple)
    Ratio                 tiler_usage{};    // tiler / geometry engine busy (Apple)
    Ratio                 mem_usage{};    // vram used / total 0..1
    Bytes                 mem_used{}, mem_total{};
    float                 temp_c = 0;     // 0 if unavailable
    double                power_w = 0;    // current draw, 0 if unavailable
    double                power_limit_w = 0;
    Hertz                 core_clock{};   // current core/SM clock
    Hertz                 mem_clock{};
    int                   fan_pct = -1;   // -1 if unavailable
    Ratio                 enc_usage{};    // encoder busy (NVENC)
    Ratio                 dec_usage{};    // decoder busy (NVDEC)
    bool                  vcn_known = false; // AMD APU: video engine busy in vcn_usage
    Ratio                 vcn_usage{};    // AMD VCN (encode + decode share one engine)
    std::string           pstate;         // perf state (P0..P8), if known
    std::array<float, 96> util_history{};
    int                   hist_len = 0;
    std::array<float, 96> mem_history{};
    int                   mem_hist_len = 0;
    std::vector<GpuProc>  procs;          // top VRAM consumers
    int                   drm_card = -1;  // /sys/class/drm/cardN (AMD), -1 elsewhere
};

// A hardware temperature sensor (or fan). Populated from Linux /sys/class/hwmon
// (coretemp, nvme, drivetemp, acpitz, chipset, battery, …); empty where the
// platform has no clean public API (macOS CPU/NVMe temps need private SMC).
struct Sensor {
    std::string label;      // "Package", "nvme0", "Core 0", "battery", …
    std::string zone;       // grouping: "cpu" / "nvme" / "drive" / "acpi" / …
    float       temp_c = 0; // current temperature, °C
    float       high_c = 0; // manufacturer high/target threshold, 0 if unknown
    float       crit_c = 0; // critical threshold, 0 if unknown
};

struct Snapshot {
    std::string           hostname, kernel;
    std::string           system;                    // what people call it ("macOS 26.1"), empty where only the kernel is known
    std::uint64_t         uptime_sec = 0;
    int                   hist_times = 1;            // places of the history rings this sample filled (Sampler::set_hist_step)
    int                   proc_count = 0, thread_count = 0, running = 0;
    int                   zombies = 0, dstate = 0;   // Z and D state counts
    CpuInfo               cpu;
    MemInfo               mem;
    std::vector<DiskInfo> disks;
    DiskIO                disk_io;
    std::vector<DriveIO>  drives;    // per-device I/O + latency (Linux); empty on macOS
    std::vector<SsdHealth> ssd_health; // NVMe endurance (Linux, root); empty otherwise
    std::vector<NetIface> nets;
    std::vector<Connection> connections;   // active sockets + owning pids (capped)
    // TRUE totals, counted before the connection list is capped. The vector is
    // truncated to a few thousand rows so a 100k-socket server doesn't get
    // deep-copied every tick, but the summary line must still report what the
    // machine is actually doing — counting the truncated vector would quietly
    // under-report "N active" on exactly the busy hosts where it matters.
    int conns_established = 0;
    int conns_listening = 0;
    int conns_total = 0;
    std::vector<GpuInfo>  gpus;
    // User ACCOUNTS (passwd + quota/scan disk) and live login sessions. These
    // describe the machine's PEOPLE, independent of what's currently running:
    // an account with no processes still has a home directory and a shell.
    std::vector<UserAccount>  accounts;
    std::vector<LoginSession> sessions;
    std::vector<Sensor>   sensors;   // hwmon temps (Linux); empty on macOS
    std::vector<ProcInfo> procs;   // sorted by the active key (full list)
    Psi                   psi;
    Battery               battery;
    Wireless              wireless;   // WiFi + cellular (Termux/Android); empty on desktop
    Verdict               verdict;
};

}  // namespace rockbottom
