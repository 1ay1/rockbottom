// model/readings.hpp — what the numbers mean, in a sentence.
//
// One function per subject. Each returns its readings with the worst first, so
// a frontend can headline [0] and list the rest. Pure functions of a snapshot;
// thresholds are the terminal detail panes'.
#pragma once

#include "../core/metrics.hpp"
#include "../core/os_terms.hpp"
#include "../core/units.hpp"
#include "fmt.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace rockbottom::model {

struct Reading {
    Health      level = Health::Calm;
    std::string text;     // the finding
    std::string detail;   // why, or what to do about it
};
using Readings = std::vector<Reading>;

namespace readings_detail {
inline Readings worst_first(Readings r) {
    std::stable_sort(r.begin(), r.end(), [](const Reading& a, const Reading& b) { return a.level > b.level; });
    return r;
}
inline std::string plural(std::uint64_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }
}  // namespace readings_detail

// ── cpu ─────────────────────────────────────────────────────────────────

/// How evenly the cores are loaded.
struct CoreSpread {
    double busiest = 0, quietest = 0, median = 0, average = 0;
    double perf = 0, eff = 0;   // average per cluster
    int    active = 0;          // cores over 5%
};
[[nodiscard]] inline CoreSpread core_spread(const CpuInfo& c) {
    CoreSpread s;
    if (c.cores.empty()) return s;
    std::vector<double> u;
    int perf = 0, eff = 0;
    for (const auto& k : c.cores) {
        u.push_back(k.usage.v);
        s.average += k.usage.v;
        if (k.usage.v > 0.05) ++s.active;
        if (k.kind == CoreKind::Perf) { s.perf += k.usage.v; ++perf; }
        if (k.kind == CoreKind::Eff) { s.eff += k.usage.v; ++eff; }
    }
    std::sort(u.begin(), u.end());
    s.quietest = u.front();
    s.busiest = u.back();
    s.median = u[u.size() / 2];
    s.average /= static_cast<double>(u.size());
    if (perf) s.perf /= perf;
    if (eff) s.eff /= eff;
    return s;
}

[[nodiscard]] inline Readings read_cpu(const Snapshot& s) {
    const CpuInfo& c = s.cpu;
    Readings r;
    const int n = std::max(1, c.logical);
    const double per_core = c.loadavg[0] / n;
    const std::string load = "load " + ui::fmt::fixed2(c.loadavg[0]) + " on " + readings_detail::plural(static_cast<std::uint64_t>(n), "core", "cores");
    // The load average remembers the last minute, and on Linux it also counts
    // tasks waiting on a disk. With cores standing idle nothing waits for one.
    if (per_core >= 1.0 && c.total.v < 0.5)
        r.push_back(s.dstate > 0 ? Reading{Health::Busy, "Tasks are waiting on storage, not on the CPU", load + ", yet most of it is idle"}
                                 : Reading{Health::Calm, "Cores are free now; the last minute was busier", load});
    else if (per_core >= 2.0) r.push_back({Health::Stressed, "Far more work than cores", load + ", so everything waits its turn and feels slow"});
    else if (per_core >= 1.0) r.push_back({Health::Stressed, "Tasks are waiting for a free core", load});
    else if (c.total.v > 0.9) r.push_back({Health::Busy, "Every core is working", load});
    else if (per_core >= 0.7 && c.total.v >= 0.5) r.push_back({Health::Busy, "Busy, and keeping up", load});
    // a hot CPU may be about to slow down, so spare cores aren't headroom
    else r.push_back({Health::Calm, c.temp_c > 82 || c.throttle.active() ? "Cores are free" : "Plenty of headroom", load + ", nothing is waiting"});

    const CpuThrottle& t = c.throttle;
    const auto heat = static_cast<std::uint8_t>(t.smu_causes & kThermalCauses);
    const auto budget = static_cast<std::uint8_t>(t.smu_causes & static_cast<std::uint8_t>(~kThermalCauses));
    if (t.active())
        r.push_back({Health::Critical, "The CPU is slowing itself down to cool off",
                     (t.events ? readings_detail::plural(t.events, "event", "events") + " in the last minute" : heat ? throttle_causes_text(heat) : std::string("cooling is engaged"))
                         + (t.capped() ? ", capped at " + humanize_hz(t.cap) : "")});
    else {
        // the verdict's limits, so this never says "headroom" under its warning
        const std::string at = ui::fmt::fixed1(static_cast<double>(c.temp_c)) + "\u00b0";
        if (c.temp_c > 92) r.push_back({Health::Critical, "The CPU is overheating", at + ", it may slow itself down soon"});
        else if (c.temp_c > 82) r.push_back({Health::Stressed, "Running hot", at});
        if (t.since_boot)
            r.push_back({Health::Calm, "Has overheated since boot, but not in the last minute", readings_detail::plural(t.since_boot, "throttle event", "throttle events")});
    }
    if (budget) r.push_back({Health::Busy, "Held back by its power budget", throttle_causes_text(budget)});

    const CoreSpread k = core_spread(c);
    if (c.hetero() && k.eff > 0.7 && k.perf < 0.3)
        r.push_back({Health::Busy, "The efficiency cores are doing the work", "while the performance cores idle at " + ui::fmt::pct(k.perf)});
    else if (k.busiest - k.quietest > 0.6 && k.busiest > 0.8 && k.average < 0.5)
        r.push_back({Health::Busy, "One core is pinned while others idle", "usually a program that can only use one core"});
    return readings_detail::worst_first(std::move(r));
}

// ── memory ──────────────────────────────────────────────────────────────

[[nodiscard]] inline Readings read_memory(const Snapshot& s) {
    const MemInfo& m = s.mem;
    Readings r;
    const double avail = Ratio::of(m.available, m.total).v;
    const std::string free = humanize_bytes(m.available) + " available of " + humanize_bytes(m.total);
    if (avail > 0.4) r.push_back({Health::Calm, "Plenty of memory for new work", free});
    else if (avail > 0.2) r.push_back({Health::Calm, "Memory is well used", free + "; caches shrink first when more is needed"});
    else if (avail > 0.1) r.push_back({Health::Stressed, "Memory is low", free + "; new work may push things to " + os::kSwap});
    else r.push_back({Health::Critical, "Nearly out of memory", free});

    const double churn = m.swap_in.per_sec + m.swap_out.per_sec;
    if (churn > 4096) r.push_back({avail > 0.2 ? Health::Busy : Health::Critical, std::string("Actively moving memory to and from ") + os::kSwap, humanize_rate(ByteRate{churn})});
    if (!m.swap_total.value) r.push_back({Health::Calm, std::string("No ") + os::kSwap, "when memory runs out there is nowhere to put the overflow"});
    if (s.psi.mem.available && s.psi.mem.some_avg10 > 10)
        r.push_back({Health::Stressed, "Tasks are stalling on memory", ui::fmt::fixed1(s.psi.mem.some_avg10) + "% of the last 10 seconds"});
    if (m.huge_idle.value >= 512ull * 1024 * 1024)
        r.push_back({Health::Busy, humanize_bytes(m.huge_idle) + " of hugepages reserved but idle", "the kernel can't use it for anything else"});
    if (m.numa_on && m.numa_hint_faults_ps > 20000)
        r.push_back({Health::Busy, "The kernel is chasing memory between NUMA nodes", ui::fmt::count(m.numa_hint_faults_ps) + " hint faults/s; pin memory-heavy processes"});
    return readings_detail::worst_first(std::move(r));
}

// ── disk ────────────────────────────────────────────────────────────────

/// "120 µs", "4.8 ms", or a dash when nothing was measured.
[[nodiscard]] inline std::string latency_text(double ms) {
    if (ms <= 0) return "\u2013";
    return ms < 1.0 ? std::to_string(static_cast<int>(ms * 1000 + 0.5)) + " \u00b5s" : ui::fmt::fixed1(ms) + " ms";
}
[[nodiscard]] inline std::uint64_t free_bytes(const DiskInfo& d) { return d.total.value > d.used.value ? d.total.value - d.used.value : 0; }
/// Can filling up hurt? A read-only image is full by design. But macOS seals
/// "/" read-only while it shares its space with everything you write.
[[nodiscard]] inline bool can_fill(const DiskInfo& d) { return d.total.value && (!d.read_only || d.mount == "/"); }

[[nodiscard]] inline Readings read_disk(const Snapshot& s) {
    Readings r;
    const DiskInfo* worst = nullptr;
    for (const auto& d : s.disks) if (can_fill(d) && (!worst || d.usage().v > worst->usage().v)) worst = &d;
    if (worst) {
        const double f = worst->usage().v;
        const std::string left = humanize_bytes(free_bytes(*worst)) + " left", name = worst->mount == "/" ? "The disk" : worst->mount;
        if (f > 0.95) r.push_back({Health::Critical, name + " is essentially full", left + ", clear some space now"});
        else if (f > 0.85) r.push_back({Health::Stressed, name + " is filling up", left});
        else r.push_back({Health::Calm, "Plenty of room everywhere", "fullest is " + worst->mount + " at " + ui::fmt::pct(f)});
    }
    for (const auto& d : s.disks)
        if (d.inodes_total && static_cast<double>(d.inodes_free) < 0.1 * static_cast<double>(d.inodes_total))
            r.push_back({Health::Stressed, d.mount + " is running out of inodes", "too many small files; it can refuse new ones while showing free space"});
    if (s.psi.io.available && s.psi.io.some_avg10 > 20)
        r.push_back({Health::Stressed, "Storage is the bottleneck", "tasks waited on it " + ui::fmt::fixed1(s.psi.io.some_avg10) + "% of the last 10 seconds"});
    for (const auto& d : s.drives) {
        const double lat = d.worst_lat_ms();
        if (lat > 100) r.push_back({Health::Critical, d.name + " is failing or overwhelmed", latency_text(lat) + " per request"});
        else if (lat > 50 || d.busy > 0.97) r.push_back({Health::Stressed, d.name + " is slow to respond", latency_text(lat) + " per request, " + ui::fmt::pct(d.busy) + " busy"});
    }
    for (const auto& h : s.ssd_health) {
        if (h.crit_warning || h.spare_pct <= h.spare_thresh) r.push_back({Health::Critical, h.name + " reports a fault", "back it up now"});
        else if (h.pct_used >= 100) r.push_back({Health::Critical, h.name + " is past its rated write endurance", std::to_string(h.pct_used) + "% used"});
        else if (h.pct_used >= 85) r.push_back({Health::Stressed, h.name + " is wearing out", std::to_string(h.pct_used) + "% of its rated writes used; plan a replacement"});
    }
    if (r.empty()) r.push_back({Health::Calm, "No drives to report on", ""});
    return readings_detail::worst_first(std::move(r));
}

// ── network ─────────────────────────────────────────────────────────────

/// `recent` is total traffic (bytes/s, both ways), oldest first, newest last.
[[nodiscard]] inline Readings read_network(const Snapshot& s, const std::vector<float>& recent) {
    Readings r;
    const bool up = std::any_of(s.nets.begin(), s.nets.end(), [](const NetIface& n) { return n.up && n.name != "lo" && n.name != "lo0"; });
    const double now = recent.empty() ? 0.0 : static_cast<double>(recent.back());
    double before = 0;
    const std::size_t n = recent.size() > 3 ? recent.size() - 3 : 0;
    for (std::size_t i = 0; i < n; ++i) before += static_cast<double>(recent[i]);
    if (n) before /= static_cast<double>(n);
    const std::string rate = humanize_rate(ByteRate{now});
    if (!up) r.push_back({Health::Stressed, "Offline", "every link is down"});
    else if (n >= 8 && now > 512.0 * 1024 && now > before * 4) r.push_back({Health::Busy, "Traffic just jumped", rate + ", well above the last few minutes"});
    else if (now > 80.0 * 1024 * 1024) r.push_back({Health::Busy, "Moving a lot of data", rate});
    else if (now > 1024.0 * 1024) r.push_back({Health::Calm, "Active", rate + ", nothing straining"});
    else r.push_back({Health::Calm, "Quiet", "barely any traffic"});
    for (const auto& i : s.nets) {
        if (i.err_ps >= 0.5) r.push_back({Health::Stressed, i.name + " has link errors", ui::fmt::count(i.err_ps) + "/s; check the cable, the signal or the driver"});
        else if (i.drop_ps >= 0.5) r.push_back({Health::Stressed, i.name + " is dropping packets", ui::fmt::count(i.drop_ps) + "/s; something isn't keeping up"});
    }
    if (const Wireless& w = s.wireless; w.wifi_present && w.wifi_rssi != 0 && w.wifi_rssi < -75)
        r.push_back({Health::Busy, "Weak wifi signal", std::to_string(w.wifi_rssi) + " dBm"});
    return readings_detail::worst_first(std::move(r));
}

// ── gpu ─────────────────────────────────────────────────────────────────

[[nodiscard]] inline Readings read_gpu(const Snapshot& s) {
    if (s.gpus.empty()) return {{Health::Calm, "No GPU readings", os::kWindows ? "no driver reports them" : "NVIDIA needs nvidia-smi; AMD and Intel need their kernel driver"}};
    Readings r;
    for (const auto& g : s.gpus) {
        const std::string who = s.gpus.size() > 1 ? g.name + ": " : "";
        const double u = g.usage.v, mem = g.mem_usage.v;
        if (!g.unified && mem > 0.95) r.push_back({Health::Critical, who + "Video memory is nearly full", "the next allocation may fail or spill into slower memory"});
        else if (g.unified && mem > 0.5) r.push_back({Health::Stressed, who + "Holding over half of the system's memory", "it is shared with your apps"});
        else if (u > 0.9) r.push_back({Health::Busy, who + "Working flat out", "graphics or compute work is limited by the GPU right now"});
        else if (g.temp_c > 84) r.push_back({Health::Stressed, who + "Running hot", ui::fmt::fixed1(static_cast<double>(g.temp_c)) + "\u00b0, it may be slowing itself down"});
        else if (!g.usage_known) r.push_back({Health::Calm, who + "Memory and clocks look normal", "this platform hides the load"});
        else if (u < 0.05) r.push_back({Health::Calm, who + "Idle", "nothing is really using it"});
        else r.push_back({Health::Calm, who + "Working comfortably", ui::fmt::pct(u) + " busy"});
    }
    return readings_detail::worst_first(std::move(r));
}

// ── sensors ─────────────────────────────────────────────────────────────

/// Drivers report nonsense limits (65261° on some drives); believe plausible ones.
[[nodiscard]] inline bool plausible_limit(float c) { return c > 40 && c < 150; }
[[nodiscard]] inline float sensor_ceiling(const Sensor& s) { return plausible_limit(s.crit_c) ? s.crit_c : 95.0f; }
/// 0 at 30°, 1 at the sensor's critical limit.
[[nodiscard]] inline float sensor_heat(const Sensor& s) { return std::clamp((s.temp_c - 30.0f) / (sensor_ceiling(s) - 30.0f), 0.0f, 1.0f); }

/// What a sensor is on, in words. Drivers name them after themselves
/// ("gigabyte_wmi 3", "Composite"); one that says something better keeps it.
[[nodiscard]] inline std::string sensor_name(const Sensor& s) {
    const std::string& l = s.label;
    const auto has = [&](std::string_view w) { return l.find(w) != std::string::npos; };
    // the number a driver's nameless sensors are told apart by
    const std::size_t space = l.rfind(' ');
    const bool counted = space != std::string::npos && space + 1 < l.size() && l.find_first_not_of("0123456789", space + 1) == std::string::npos;
    const std::string nth = counted ? l.substr(space) : "";
    const std::string bare = l.substr(0, counted ? space : l.size());
    if (s.zone == "cpu") return l.starts_with("Package id") ? "CPU package" + (nth == " 0" ? "" : nth) : l == "Tctl" || l == "Tdie" ? "CPU" : l.starts_with("Tccd") ? "CPU die " + l.substr(4) : l;
    if (s.zone == "nvme") return l == "Composite" ? "SSD" : bare == "Sensor" ? "SSD sensor" + nth : l;
    if (s.zone == "drive" && bare == "drivetemp") return "Drive" + nth;
    if (s.zone == "acpi" && bare == "acpitz") return "System zone" + nth;
    if (s.zone == "wifi") return "Wi-Fi" + nth;
    if (s.zone == "amdgpu" || s.zone == "nouveau" || s.zone == "xe" || s.zone == "i915")
        return l == "edge" || bare == s.zone ? "GPU" + nth : l == "junction" ? "GPU hotspot" : l == "mem" ? "GPU memory" : "GPU " + l;
    if (s.zone == "spd5118" || s.zone == "jc42") return "Memory module" + nth;
    if (has("_wmi") && bare.find(' ') == std::string::npos) return "Motherboard" + nth;
    for (const std::string_view nic : {"r8169", "r8125", "igc", "igb", "ixgbe", "atlantic", "tg3", "bnxt", "mlx"}) if (l.starts_with(nic)) return "Ethernet" + nth;
    return l;
}

[[nodiscard]] inline Readings read_sensors(const Snapshot& s) {
    Readings r;
    const Sensor* hot = nullptr;
    for (const auto& x : s.sensors) if (x.temp_c > 0 && (!hot || sensor_heat(x) > sensor_heat(*hot))) hot = &x;
    if (!hot) r.push_back({Health::Calm, "No temperature sensors", "nothing on this machine reports one we can read"});
    else {
        const float h = sensor_heat(*hot);
        const std::string at = sensor_name(*hot) + " at " + ui::fmt::fixed1(static_cast<double>(hot->temp_c)) + "\u00b0";
        if (h > 0.97) r.push_back({Health::Critical, "Too hot", at});
        else if (h > 0.85) r.push_back({Health::Stressed, "Running hot", at});
        else if (h > 0.65) r.push_back({Health::Busy, "Warm", at});
        else r.push_back({Health::Calm, "Cool", "warmest is " + at});
    }
    if (const Battery& b = s.battery; b.present) {
        if (!b.on_mains() && b.percent <= 10)
            r.push_back({Health::Stressed, "Battery is nearly empty", std::to_string(b.percent) + "%" + (b.minutes_left > 0 ? ", " + ui::fmt::minutes_text(b.minutes_left) + " left" : "")});
        if (b.capacity_pct > 0 && b.capacity_pct < 80)   // where makers call it worn out
            r.push_back({Health::Busy, "The battery is worn", "a full charge holds " + std::to_string(b.capacity_pct) + "% of what it did when new"});
    }
    return readings_detail::worst_first(std::move(r));
}

// ── the whole machine ───────────────────────────────────────────────────

/// The one thing to say about the machine: the verdict, unless something it
/// doesn't weigh (a full disk, a hot part) is worse.
[[nodiscard]] inline Reading read_all(const Snapshot& s) {
    Reading best{s.verdict.level, s.verdict.headline, s.verdict.detail};
    if (best.level == Health::Calm) {   // its detail repeats figures every page already shows
        const auto top = std::max_element(s.procs.begin(), s.procs.end(), [](const ProcInfo& a, const ProcInfo& b) { return a.cpu < b.cpu; });
        best.detail = top == s.procs.end() ? "" : "busiest is " + top->name + ", at " + ui::fmt::core_pct(top->cpu) + " of one core";
    }
    for (Readings r : {read_memory(s), read_disk(s), read_sensors(s)})
        if (!r.empty() && r[0].level >= Health::Stressed && r[0].level > best.level) best = std::move(r[0]);
    return best;
}

// ── one process ─────────────────────────────────────────────────────────

[[nodiscard]] inline const char* state_word(char s) {
    switch (s) {
    case 'R': return "Running";
    case 'S': case 'I': return os::kWindows ? "Waiting" : "Sleeping";
    case 'D': return "Blocked";
    case 'T': return os::kWindows ? "Suspended" : "Stopped";
    case 'Z': return "Zombie";
    default:  return "Unknown";
    }
}
[[nodiscard]] inline const char* state_meaning(char s) {
    switch (s) {
    case 'R': return "on a core right now";
    case 'S': case 'I': return "waiting for something to happen";
    case 'D': return "stuck waiting on I/O; it can't be ended until that returns";
    case 'T': return "paused until you resume it";
    case 'Z': return "already finished; its parent hasn't noticed";
    default:  return "";
    }
}

/// 1 for the biggest. Ties share a rank.
struct Standing { int cpu = 1, mem = 1; };
[[nodiscard]] inline Standing standing(const ProcInfo& p, const std::vector<ProcInfo>& all) {
    Standing r;
    for (const auto& q : all) { if (q.cpu > p.cpu) ++r.cpu; if (q.rss.value > p.rss.value) ++r.mem; }
    return r;
}

/// Only what is worth pointing out; empty for an ordinary process.
[[nodiscard]] inline Readings read_process(const ProcInfo& p, const std::vector<ProcInfo>& all) {
    Readings r;
    if (p.state == 'D' || p.state == 'Z' || p.state == 'T')
        r.push_back({p.state == 'T' ? Health::Busy : Health::Stressed, state_word(p.state), state_meaning(p.state)});
    const Standing at = standing(p, all);
    if (at.cpu == 1 && p.cpu > 20) r.push_back({Health::Busy, "Using the most CPU of anything", ""});
    if (at.mem == 1 && p.mem_share.v > 0.1) r.push_back({Health::Busy, "Using the most memory of anything", ""});
    if (p.faults_ps > 50000) r.push_back({Health::Busy, "Touching new memory very fast", ui::fmt::count(p.faults_ps) + " faults/s"});
    if (p.csw_ps > 50000) r.push_back({Health::Busy, "Switching tasks very often", "contention, or chatty messaging"});
    if (p.fds > os::kHandlesHot) r.push_back({Health::Busy, "Holding a lot of " + std::string(os::kHandles), std::to_string(p.fds)});
    return readings_detail::worst_first(std::move(r));
}

}  // namespace rockbottom::model
