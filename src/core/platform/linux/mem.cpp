// collectors/mem.cpp — /proc/meminfo.

#include "../../sampler.hpp"
#include "procfs.hpp"

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>

namespace rockbottom {

void Sampler::sample_mem(MemInfo& m) {
    // The dozen lines wanted, looked up in the text as it was read: no map of
    // all fifty, no stream.
    std::string& text = file_buf_;
    (void)meminfo_file_.read(text);
    const auto count = [&](std::string_view key) -> std::uint64_t {
        std::uint64_t v = 0;
        (void)sys::line_value(text, key, v);
        return v;
    };
    const auto kb = [&](std::string_view key) { return count(key) * 1024; };   // kB → bytes
    std::uint64_t available = 0;
    const bool has_available = sys::line_value(text, "MemAvailable:", available);
    m.total      = Bytes{kb("MemTotal:")};
    m.available  = Bytes{has_available ? available * 1024 : kb("MemFree:")};
    m.cached     = Bytes{kb("Cached:")};
    m.buffers    = Bytes{kb("Buffers:")};
    m.used       = Bytes{m.total.value > m.available.value ? m.total.value - m.available.value : 0};
    m.swap_total = Bytes{kb("SwapTotal:")};
    const std::uint64_t swap_free = kb("SwapFree:");
    m.swap_used  = Bytes{m.swap_total.value > swap_free ? m.swap_total.value - swap_free : 0};

    // HugeTLB: counts of pages, and the size of one.
    m.huge_total = count("HugePages_Total:");
    m.huge_free  = count("HugePages_Free:");
    m.huge_rsvd  = count("HugePages_Rsvd:");
    m.huge_size  = Bytes{kb("Hugepagesize:")};
    std::uint64_t idle_pages = m.huge_free > m.huge_rsvd ? m.huge_free - m.huge_rsvd : 0;
    m.huge_idle  = Bytes{idle_pages * m.huge_size.value};

    procfs::push_hist(mem_hist_, mem_hist_len_, static_cast<float>(m.usage().v));
    m.usage_history = mem_hist_;
    m.hist_len = mem_hist_len_;
}

void Sampler::sample_mem_rates(MemInfo& m, double dt) {
    // /proc/vmstat pswpin/pswpout are cumulative PAGE counts. Their delta is
    // live paging traffic — the true "thrashing" signal. A machine can sit at
    // 60% swap harmlessly for weeks; it cannot page 50MB/s harmlessly.
    std::string& text = file_buf_;
    (void)vmstat_file_.read(text);
    std::uint64_t in = 0, out = 0, pgin = 0, pgout = 0, faults = 0, numa_hint = 0;
    (void)sys::line_value(text, "pswpin ", in);
    (void)sys::line_value(text, "pswpout ", out);
    (void)sys::line_value(text, "pgpgin ", pgin);       // file-backed page-ins (kB units)
    (void)sys::line_value(text, "pgpgout ", pgout);
    (void)sys::line_value(text, "pgfault ", faults);    // all minor+major faults
    (void)sys::line_value(text, "numa_hint_faults ", numa_hint);   // auto-NUMA balancer churn
    // Pages the kernel took back from whoever had them. While that goes on,
    // what a process holds can shrink without it running (see sample_procs).
    std::uint64_t stolen = 0, part = 0;
    for (const char* key : {"pgsteal_kswapd ", "pgsteal_direct ", "pgsteal_khugepaged "})
        if (sys::line_value(text, key, part)) stolen += part;
    if (!first_ && (stolen != prev_pgsteal_ || out != prev_pswpout_)) mem_taken_at_ = std::chrono::steady_clock::now();
    prev_pgsteal_ = stolen;
    // vmstat counts pswpin/pswpout in PAGES — use the real kernel page size
    // (16K on new Android, 64K on some ARM64 server kernels), not a hardcoded
    // 4096: the swap-traffic rate feeds the verdict's thrashing thresholds in
    // absolute bytes/sec, so a 16K kernel would under-report paging 4x.
    const std::uint64_t page = static_cast<std::uint64_t>(page_size_);
    std::uint64_t di = in > prev_pswpin_ ? in - prev_pswpin_ : 0;
    std::uint64_t dout = out > prev_pswpout_ ? out - prev_pswpout_ : 0;
    m.swap_in  = first_ ? ByteRate{0} : rate(Bytes{di * page}, dt);
    m.swap_out = first_ ? ByteRate{0} : rate(Bytes{dout * page}, dt);
    // pgpgin/pgpgout are in KILOBYTES (not pages) per the kernel's vmstat.
    std::uint64_t dpi = pgin > prev_pgin_ ? pgin - prev_pgin_ : 0;
    std::uint64_t dpo = pgout > prev_pgout_ ? pgout - prev_pgout_ : 0;
    m.page_in  = first_ ? ByteRate{0} : rate(Bytes{dpi * 1024}, dt);
    m.page_out = first_ ? ByteRate{0} : rate(Bytes{dpo * 1024}, dt);
    std::uint64_t df = faults > prev_faults_ ? faults - prev_faults_ : 0;
    m.faults_ps = first_ || dt <= 0 ? 0.0 : static_cast<double>(df) / dt;
    // NUMA auto-balancing hint-fault rate. Only meaningful when the balancer is
    // on (single-socket boxes report 0). numa_balancing is read live — cheap,
    // one tiny sysctl file — so a runtime toggle is reflected immediately.
    std::uint64_t dnh = numa_hint > prev_numa_hint_faults_ ? numa_hint - prev_numa_hint_faults_ : 0;
    m.numa_hint_faults_ps = first_ || dt <= 0 ? 0.0 : static_cast<double>(dnh) / dt;
    if (first_ || slow_tick_ % 16 == 0) {   // a setting: nobody turns it every second
        std::string nb = procfs::trim(procfs::first_line(
            procfs::slurp("/proc/sys/kernel/numa_balancing")));
        numa_on_ = !nb.empty() && nb != "0";
    }
    m.numa_on = numa_on_;
    prev_pswpin_ = in;
    prev_pswpout_ = out;
    prev_pgin_ = pgin;
    prev_pgout_ = pgout;
    prev_faults_ = faults;
    prev_numa_hint_faults_ = numa_hint;
}

}  // namespace rockbottom
