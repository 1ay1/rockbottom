// verdict.cpp — The diagnostic engine. bottom's soul.
//
// This is not a threshold ladder; it's a differential diagnosis. Each tick we
// collect FINDINGS (independent observations of distress, each with severity
// and plain-language evidence), then the strongest finding becomes the
// headline and the runners-up become the detail. The result reads like a
// good SRE glancing at the box, not like a gauge crossing a line.
//
// Signals used, in order of trustworthiness:
//   PSI            kernel's own stall accounting — ground truth for "waiting"
//   vmstat paging  live swap in/out — actual thrashing vs parked swap
//   iowait split   cores idle *because* of disk
//   per-core skew  one pinned core = single-threaded bottleneck, hidden in avg
//   temp           thermal throttling risk
//   run queue      loadavg vs cores + R-count — queued work vs busy work
//   D/Z states     stuck-on-io herds, zombie leaks
//   trends         CPU history slope + RAM history slope (leak suspicion)
//   OOM proximity  MemAvailable in absolute terms, not percentage

#include "sampler.hpp"
#include "cluster_skew.hpp"
#include "os_terms.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace rockbottom {
namespace {

struct Finding {
    int         score = 0;        // 0-100 severity; >=70 critical, >=45 stressed, >=25 busy
    std::string headline;         // plain sentence, no jargon required to parse
    std::string evidence;         // the receipts: numbers + culprit
};

std::string fmt_pct(double v)   { char b[16]; std::snprintf(b, sizeof b, "%.0f%%", v); return b; }
std::string fmt_1(double v)     { char b[16]; std::snprintf(b, sizeof b, "%.1f", v);   return b; }

// Least-squares slope of a history ring, in units-per-sample. Cheap, robust
// enough for "is this line going up".
double slope(const float* d, int n) {
    if (n < 8) return 0;
    double sx = 0, sy = 0, sxy = 0, sxx = 0;
    for (int i = 0; i < n; ++i) {
        sx += i; sy += d[i]; sxy += static_cast<double>(i) * d[i]; sxx += static_cast<double>(i) * i;
    }
    double denom = n * sxx - sx * sx;
    return denom == 0 ? 0 : (n * sxy - sx * sy) / denom;
}

}  // namespace

Verdict Sampler::judge(const Snapshot& s, double dt) const {
    const double cpu       = s.cpu.total.percent();
    const double iowait    = s.cpu.iowait.percent();
    const double mem       = s.mem.usage().percent();
    const double avail_gb  = static_cast<double>(s.mem.available.value) / (1024.0 * 1024 * 1024);
    const double la1       = s.cpu.loadavg[0];
    const double la5       = s.cpu.loadavg[1];
    const double la15      = s.cpu.loadavg[2];
    const double la_ratio  = ncpu_ ? la1 / ncpu_ : la1;
    const double swap_traffic = s.mem.swap_in.per_sec + s.mem.swap_out.per_sec;   // B/s
    const double io_stall  = s.psi.io.available  ? s.psi.io.some_avg10  : 0;
    const double mem_stall = s.psi.mem.available ? s.psi.mem.some_avg10 : 0;
    const double cpu_stall = s.psi.cpu.available ? s.psi.cpu.some_avg10 : 0;

    // ── Culprits ────────────────────────────────────────────────────────────
    const ProcInfo* top_cpu = nullptr;
    const ProcInfo* top_mem = nullptr;
    const ProcInfo* top_d   = nullptr;   // a D-state process to name for io findings
    const ProcInfo* top_io  = nullptr;   // the heaviest disk-I/O process
    for (const auto& p : s.procs) {
        if (!top_cpu || p.cpu > top_cpu->cpu) top_cpu = &p;
        if (!top_mem || p.rss.value > top_mem->rss.value) top_mem = &p;
        if (p.state == 'D' && (!top_d || p.cpu > top_d->cpu)) top_d = &p;
        const double io = p.io_read.per_sec + p.io_write.per_sec;
        if (io > 64 * 1024 && (!top_io ||
            io > top_io->io_read.per_sec + top_io->io_write.per_sec)) top_io = &p;
    }
    auto name_pid = [](const ProcInfo* p) {
        return p ? p->name + " (pid " + std::to_string(p->pid) + ")" : std::string{};
    };

    // Concentration: how much of the total CPU burn is ONE process? Of what the
    // cores do, not only of what the list adds up to: in a container the list is
    // a few idle processes while the machine is full of others.
    double procs_cpu_sum = 0;
    double procs_rss_sum = 0;
    for (const auto& p : s.procs) { procs_cpu_sum += p.cpu; procs_rss_sum += static_cast<double>(p.rss.value); }
    const double cpu_burn  = std::max(procs_cpu_sum, cpu * std::max(1, s.cpu.logical));
    const double cpu_share = (top_cpu && procs_cpu_sum > 1)
                                 ? top_cpu->cpu / cpu_burn : 0;
    // The load is somebody we can't list, so there is nobody here to name.
    const bool cpu_elsewhere = s.cpu.others_hidden && procs_cpu_sum < cpu_burn / 2;
    const bool mem_elsewhere = s.cpu.others_hidden && procs_rss_sum < static_cast<double>(s.mem.used.value) / 2;
    const std::string elsewhere_cpu = "it is going to processes outside this container; those in it use " +
                                      fmt_1(100 * procs_cpu_sum / cpu_burn) + "% of that";
    const std::string elsewhere_mem = "most of it is held outside this container";

    // Per-core skew: max core vs average — the single-thread signature.
    double max_core = 0;
    for (const auto& c : s.cpu.cores) max_core = std::max(max_core, c.usage.percent());
    const double avg_core = cpu;
    const bool one_core_pinned = max_core > 92 && avg_core < 55 && ncpu_ > 2;

    // Trends. slope() is units-per-SAMPLE; the refresh cadence is user-tunable
    // (250ms..5s), so convert to per-second before thresholding — otherwise a
    // 250ms refresh reports a leak 4x too fast and a 5s refresh hides one 5x.
    // The history windows likewise cover dt*len seconds, not len seconds.
    const double per_sec   = dt > 0 ? 1.0 / dt : 1.0;   // samples per second
    const double cpu_slope = slope(s.cpu.total_history.data(), s.cpu.total_hist_len) * 100 * per_sec;
    const double mem_slope = slope(s.mem.usage_history.data(), s.mem.hist_len) * 100 * per_sec;
    const double mem_window_sec = dt > 0 ? dt * s.mem.hist_len : s.mem.hist_len;
    const double cpu_window_sec = dt > 0 ? dt * s.cpu.total_hist_len : s.cpu.total_hist_len;
    const bool mem_leaking = mem_slope > 0.08 && mem_window_sec > 60 && mem > 50;
    const bool cpu_rising  = cpu_slope > 0.25 && cpu_window_sec > 30;

    std::vector<Finding> findings;

    // ── 1. Thrashing: live paging traffic is the emergency, not swap % ──────
    if (swap_traffic > 5.0 * 1024 * 1024) {
        findings.push_back({90,
            "The machine is thrashing — RAM is overcommitted",
            "paging " + humanize_rate(ByteRate{swap_traffic}) + " to " + os::kSwap + "; " +
                (mem_elsewhere ? elsewhere_mem :
                name_pid(top_mem) + " holds " + humanize_bytes(top_mem ? top_mem->rss : Bytes{}))});
    } else if (swap_traffic > 256.0 * 1024) {
        findings.push_back({55,
            os::kSwapping,
            "paging " + humanize_rate(ByteRate{swap_traffic}) +
                "; available RAM down to " + humanize_bytes(s.mem.available)});
    }

    // ── 2. OOM proximity: absolute available matters more than percent ──────
    if (avail_gb < 0.35 && s.mem.total.value > (2ull << 30)) {
        findings.push_back({95,
            os::kOutOfMemory,
            "only " + humanize_bytes(s.mem.available) + " available; " +
                (mem_elsewhere ? elsewhere_mem : "biggest holder is " +
                name_pid(top_mem) + " at " + humanize_bytes(top_mem ? top_mem->rss : Bytes{}))});
    } else if (mem > 90 || mem_stall > 20) {
        findings.push_back({60,
            "Memory is very tight",
            (mem_stall > 20
                 ? "tasks stalled on memory " + fmt_pct(mem_stall) + " of the last 10s; "
                 : humanize_bytes(s.mem.available) + " available; ") +
                (mem_elsewhere ? elsewhere_mem : name_pid(top_mem) +
                " holds " + humanize_bytes(top_mem ? top_mem->rss : Bytes{}))});
    }

    // ── 3. I/O-bound: PSI + iowait + D-states, with the stuck process named ─
    if (io_stall > 30 || iowait > 30 || s.dstate >= 3) {
        int sev = io_stall > 60 ? 80 : io_stall > 30 ? 60 : 45;
        std::string ev;
        if (io_stall > 0)  ev += "tasks stalled on I/O " + fmt_pct(io_stall) + " of the last 10s";
        if (iowait > 15)   ev += (ev.empty() ? "" : "; ") + ("cores idle-waiting " + fmt_pct(iowait));
        if (top_io) {
            const double io = top_io->io_read.per_sec + top_io->io_write.per_sec;
            ev += (ev.empty() ? "" : "; ") + name_pid(top_io) + " is moving " +
                  humanize_rate(ByteRate{io});
        } else if (s.dstate > 0) {
            ev += (ev.empty() ? "" : "; ") + std::to_string(s.dstate) +
                  " uninterruptible" + (top_d ? " incl. " + name_pid(top_d) : "");
        }
        findings.push_back({sev, "Disk I/O is the bottleneck", std::move(ev)});
    }

    // ── 4. CPU saturated: distinguish one-hog vs many-way contention ────────
    if (cpu > 92) {
        std::string ev;
        if (cpu_elsewhere) {
            ev = elsewhere_cpu;
        } else if (cpu_share > 0.6 && top_cpu) {
            ev = name_pid(top_cpu) + " alone is burning " + fmt_1(top_cpu->cpu) + "% \u2014 " +
                 "kill it and the machine is fine";
        } else {
            ev = std::to_string(s.running) + " processes runnable across " +
                 std::to_string(ncpu_) + " cores; top: " + name_pid(top_cpu) +
                 " at " + fmt_1(top_cpu ? top_cpu->cpu : 0) + "%";
        }
        findings.push_back({cpu_stall > 25 ? 78 : 70, "The CPU is saturated", std::move(ev)});
    } else if (cpu > 70) {
        findings.push_back({48, "CPU is working hard",
            (cpu_elsewhere ? elsewhere_cpu :
            name_pid(top_cpu) + " leads at " + fmt_1(top_cpu ? top_cpu->cpu : 0) + "%") +
                (cpu_rising ? "; load has been climbing" : "")});
    }

    // ── 5. Single-thread bottleneck: invisible in the average ───────────────
    if (one_core_pinned && top_cpu && top_cpu->cpu > 80) {
        findings.push_back({40,
            "Single-threaded bottleneck — one core pinned",
            name_pid(top_cpu) + " is maxing one core (" + fmt_pct(max_core) +
                ") while the machine averages " + fmt_pct(avg_core)});
    }

    // ── 5b. Wrong cluster: work parked on the efficiency cores ────────────
    // On heterogeneous silicon (Apple P/E, Intel hybrid, ARM big.LITTLE) a job
    // scheduled onto the efficiency cluster runs at a fraction of the speed it
    // would on a performance core — and the AVERAGE hides it completely: the
    // machine reads as half idle, because half of it is. This is an advisory,
    // not distress, so it scores in the "busy" band and only speaks up when
    // there is genuinely idle performance capacity to move the work to.
    if (s.cpu.hetero()) {
        const ClusterLoad cl = cluster_load(s.cpu.cores);
        if (cl.misplaced()) {
            std::string ev = "efficiency cores at " + fmt_pct(cl.eff_avg) + " while the " +
                             std::to_string(cl.perf_n) + " performance cores sit at " +
                             fmt_pct(cl.perf_avg);
            if (top_cpu && top_cpu->cpu > 20)
                ev += "; " + name_pid(top_cpu) + " would run faster pinned to a P core";
            findings.push_back({32,
                "Work is running on the slow cores", std::move(ev)});
        }
    }

    // ── 6. Run-queue backlog: work queued beyond capacity ───────────────────
    if (la_ratio > 2.0 && cpu < 80) {
        // High load + moderate CPU = queue is full of something not running
        // (usually D-state I/O), a classically confusing state for users.
        findings.push_back({50,
            "Work is queuing up faster than it can run",
            "load " + fmt_1(la1) + " on " + std::to_string(ncpu_) + " cores (" +
                fmt_1(la_ratio) + "x capacity)" +
                (s.dstate > 0 ? "; " + std::to_string(s.dstate) + " tasks stuck in I/O" : "")});
    } else if (la_ratio > 1.3) {
        findings.push_back({35, "Load exceeds core count",
            "load " + fmt_1(la1) + " / " + fmt_1(la5) + " / " + fmt_1(la15) + " on " +
                std::to_string(ncpu_) + " cores" +
                (la1 > la15 * 1.4 ? " and rising" : la1 < la15 * 0.7 ? " but falling" : "")});
    }

    // ── 7. Thermal ───────────────────────────────────────────────────────────────────
    // The kernel saying it throttled beats any temperature guess: laptops
    // often throttle well below the 92°C line (issue #11).
    const CpuThrottle& th = s.cpu.throttle;
    if (th.active()) {
        std::string ev;
        if (th.events > 0)
            ev = std::to_string(th.events) + " throttle event" + (th.events == 1 ? "" : "s") +
                 " in the last minute";
        if (th.ms > 0)
            ev += (ev.empty() ? "" : ", ") + fmt_1(static_cast<double>(th.ms) / 1000.0) + "s throttled";
        if (th.cooling_cur > 0)
            ev += (ev.empty() ? "" : "; ") + std::string("cpu cooling at ") +
                  std::to_string(th.cooling_cur) + "/" + std::to_string(th.cooling_max);
        if (th.smu_causes & kThermalCauses)
            ev += (ev.empty() ? "" : "; ") + std::string("firmware reports ") +
                  throttle_causes_text(th.smu_causes & kThermalCauses);
        if (th.capped())
            ev += "; clock capped at " + humanize_hz(th.cap) + " of " + humanize_hz(th.max);
        if (s.cpu.temp_c > 1) ev += " at " + fmt_1(s.cpu.temp_c) + "°C";
        if (top_cpu && top_cpu->cpu > 50) ev += "; heat source: " + name_pid(top_cpu);
        findings.push_back({th.ms >= 5000 || th.events >= 10 ? 75 : 60,
            "The CPU is thermal-throttling", std::move(ev)});
    } else if (s.cpu.temp_c > 92) {
        findings.push_back({72, "The CPU is overheating",
            fmt_1(s.cpu.temp_c) + "°C — expect thermal throttling" +
                (top_cpu && top_cpu->cpu > 50 ? "; heat source: " + name_pid(top_cpu) : "")});
    } else if (s.cpu.temp_c > 82) {
        findings.push_back({38, "Running hot",
            fmt_1(s.cpu.temp_c) + "°C under " + fmt_pct(cpu) + " CPU load"});
    }

    // ── 8. Memory leak suspicion: steady climb, no obvious spike ────────────
    if (mem_leaking) {
        findings.push_back({42, "Memory use is climbing steadily",
            "RAM grew ~" + fmt_pct(mem_slope * 60) + "/min for the last few minutes; " +
                (mem_elsewhere ? elsewhere_mem :
                "watch " + name_pid(top_mem) + " (" +
                humanize_bytes(top_mem ? top_mem->rss : Bytes{}) + ")")});
    }

    // ── 9. Zombie herd: cosmetic but worth a mention ────────────────────────
    if (s.zombies >= 10) {
        findings.push_back({30, "Zombie processes are accumulating",
            std::to_string(s.zombies) + " zombies — a parent isn't reaping its children"});
    }

    // ── 10. Disk latency: service time is the early warning, but distinguish
    // an actually slow drive from a merely saturated one. Crucially, only stop
    // after ADDING a finding — a mildly slow first device must not hide a much
    // worse later device.
    for (const auto& d : s.drives) {
        const double lat = d.worst_lat_ms();
        if (lat < 20 && d.busy < 0.97) continue;

        const bool rd = d.read_lat_ms >= d.write_lat_ms;
        const std::string direction = rd ? "read" : "write";
        if (lat > 100) {
            findings.push_back({66, "Disk " + d.name + " has extreme " + direction + " latency",
                fmt_1(lat) + " ms per " + direction + ", " +
                    fmt_pct(d.busy * 100) + " busy — a failing or overwhelmed drive"});
            break;
        }
        if (lat > 50) {
            findings.push_back({48, "Disk " + d.name + " is slow to respond",
                fmt_1(lat) + " ms average " + direction + " latency, " +
                    fmt_pct(d.busy * 100) + " busy"});
            break;
        }
        // Busy with normal latency is saturation, not evidence of failure.
        if (d.busy > 0.97) {
            findings.push_back({48, "Disk " + d.name + " is saturated",
                fmt_pct(d.busy * 100) + " busy" +
                    (lat > 0 ? "; " + fmt_1(lat) + " ms average " + direction + " latency" : "")});
            break;
        }
    }

    // ── 11. SSD write endurance: alert as the drive burns through its rated
    // write budget. percentage_used can exceed 100 (past warranty).
    for (const auto& h : s.ssd_health) {
        if (h.crit_warning != 0) {
            findings.push_back({80, "SSD " + h.name + " reports a critical health warning",
                "SMART critical-warning flags set — back up this drive now"});
            break;
        }
        if (h.spare_pct <= h.spare_thresh) {
            findings.push_back({70, "SSD " + h.name + " is out of spare blocks",
                fmt_pct(h.spare_pct) + " spare left (alert threshold " +
                    fmt_pct(h.spare_thresh) + ") — drive is wearing out"});
            break;
        }
        if (h.pct_used >= 100) {
            findings.push_back({62, "SSD " + h.name + " is past its rated endurance",
                fmt_pct(h.pct_used) + " of rated write endurance used"});
            break;
        } else if (h.pct_used >= 85) {
            findings.push_back({40, "SSD " + h.name + " is wearing out",
                fmt_pct(h.pct_used) + " of rated write endurance used"});
            break;
        }
    }

    // ── 12. NIC errors/drops: both are rate-based, but they mean different
    // things. Link errors point at cable/link/driver; drops alone usually mean
    // the host or queue cannot keep up. Don't prescribe the wrong fix.
    for (const auto& nic : s.nets) {
        if (nic.name == "lo") continue;
        if (nic.err_ps < 1 && nic.drop_ps < 1) continue;

        if (nic.err_ps >= 1) {
            std::string ev = fmt_1(nic.err_ps) + " link errors/s";
            if (nic.drop_ps >= 1) ev += ", " + fmt_1(nic.drop_ps) + " drops/s";
            ev += " — check cable, optics, negotiated link speed, or NIC driver";
            findings.push_back({nic.err_ps >= 10 ? 52 : 30,
                "NIC " + nic.name + " reports link errors", std::move(ev)});
            break;
        }

        // Drops with NO link errors are not a cable diagnosis. The receiver,
        // queue/ring, IRQ/CPU path, or congestion is the likely bottleneck.
        findings.push_back({nic.drop_ps >= 100 ? 52 : 30,
            "NIC " + nic.name + " is dropping packets",
            fmt_1(nic.drop_ps) + " drops/s with no link errors — receiver or queue "
            "cannot keep up; check host CPU, IRQ affinity, ring sizes, or congestion"});
        break;
    }

    // ── 13. Hugepages reserved but idle: memory the kernel can't reclaim, the
    // exact leak the issue describes. Only worth a word once it's a real chunk.
    if (s.mem.huge_idle.value >= 512ull * 1024 * 1024) {
        const bool tight = avail_gb < 4.0;
        // Page count for the message. Guard the subtraction: huge_free and
        // huge_rsvd come from separate, non-atomic /proc/meminfo lines, so a
        // reservation landing between the two reads can momentarily make
        // rsvd > free and underflow this unsigned diff into ~1.8e19 pages in
        // the headline. huge_idle itself is already computed with the same
        // guard in mem.cpp; mirror it here.
        const std::uint64_t idle_pages = s.mem.huge_free > s.mem.huge_rsvd
                                       ? s.mem.huge_free - s.mem.huge_rsvd : 0;
        findings.push_back({tight ? 46 : 28, "Hugepages are reserved but idle",
            humanize_bytes(s.mem.huge_idle) + " in the hugepage pool is unused (" +
                std::to_string(idle_pages) + " of " +
                std::to_string(s.mem.huge_total) + " pages) — the kernel can't reclaim it" +
                (tight ? ", and RAM is tight" : "")});
    }

    // ── 14. NUMA auto-balancing thrash: high hint-fault rate on a multi-socket
    // box means the kernel is churning faults chasing memory locality. Advisory.
    if (s.mem.numa_on && s.cpu.loadavg[0] > 0 && s.mem.numa_hint_faults_ps > 20000) {
        findings.push_back({33, "NUMA auto-balancing is thrashing page faults",
            fmt_1(s.mem.numa_hint_faults_ps / 1000.0) + "k NUMA hint-faults/s — pin "
            "memory-heavy processes or disable kernel.numa_balancing"});
    }

    // ── Synthesis: strongest finding wins; runner-up rides in the detail ────
    Verdict v;
    if (findings.empty()) {
        v.level = Health::Calm;
        // Even calm is informative: say WHY it's calm and what the busiest thing is.
        v.headline = "All calm — nothing is straining this machine";
        std::string busiest;
        if (top_cpu && top_cpu->cpu >= 3)
            busiest = "; busiest: " + top_cpu->name + " at " + fmt_1(top_cpu->cpu) + "%";
        v.detail = "CPU " + fmt_pct(cpu) + " · RAM " + fmt_pct(mem) + " (" +
                   humanize_bytes(s.mem.available) + " free) · load " + fmt_1(la1) + busiest;
        return v;
    }

    std::sort(findings.begin(), findings.end(),
              [](const Finding& a, const Finding& b) { return a.score > b.score; });
    const Finding& top = findings.front();

    v.level = top.score >= 70 ? Health::Critical
            : top.score >= 45 ? Health::Stressed
            : Health::Busy;
    v.headline = top.headline;
    v.detail   = top.evidence;

    // Second opinion: if a distinct runner-up is also significant, append it.
    if (findings.size() > 1 && findings[1].score >= 35 &&
        findings[1].headline != top.headline) {
        v.detail += "  ·  also: " + findings[1].headline;
    }
    return v;
}

}  // namespace rockbottom
