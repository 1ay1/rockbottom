// platform/windows/mem.cpp — physical memory, pagefile, paging rates.
//
// Mapping onto MemInfo:
//   total / available  GlobalMemoryStatusEx (available = free + zeroed +
//                      standby: exactly the reclaimable figure MemAvailable is)
//   used               total - available
//   cached             the system file cache working set (GetPerformanceInfo)
//   wired              non-paged kernel pool: memory that can never be paged
//   swap               the paging files (SystemPageFileInformation), in use
//                      vs. their current size
// Rates come from SYSTEM_PERFORMANCE_INFORMATION's cumulative counters:
//   page_in   pages read from disk to satisfy hard faults (pagefile AND
//             mapped files: NT counts them together)
//   swap_out  modified pages written to the paging file — the "memory is
//             being pushed to disk" signal the thrash finding keys on
//   page_out  mapped-file pages written back
//   swap_in   NOT separable from file-backed reads on NT, so left at 0
//             rather than double-counting page_in.

#include "win_util.hpp"

#include <psapi.h>

namespace rockbottom {

void Sampler::sample_mem(MemInfo& m) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    if (!::GlobalMemoryStatusEx(&ms)) return;

    m.total     = Bytes{ms.ullTotalPhys};
    m.available = Bytes{ms.ullAvailPhys};
    m.used      = Bytes{ms.ullTotalPhys > ms.ullAvailPhys ? ms.ullTotalPhys - ms.ullAvailPhys : 0};

    PERFORMANCE_INFORMATION pi{};
    WinState& ws = *win_;
    const auto now = std::chrono::steady_clock::now();
    if ((first_ || now - ws.perf_info_at >= std::chrono::seconds(5)) && ::GetPerformanceInfo(&pi, sizeof pi)) {
        const std::uint64_t page = pi.PageSize ? pi.PageSize : static_cast<std::uint64_t>(page_size_);
        ws.cached_bytes = static_cast<std::uint64_t>(pi.SystemCache) * page;
        ws.wired_bytes  = static_cast<std::uint64_t>(pi.KernelNonpaged) * page;
        ws.perf_info_at = now;
    }
    m.cached = Bytes{ws.cached_bytes};
    m.wired  = Bytes{ws.wired_bytes};

    std::vector<std::byte>& buf = ws.pagefile_buf;
    if (buf.empty()) buf.resize(4096);
    if (win::query_system_info(win::kSystemPageFileInformation, buf)) {
        std::uint64_t tot = 0, used = 0;
        std::size_t off = 0;
        for (int guard = 0; guard < 64 && off + sizeof(win::SysPageFile) <= buf.size(); ++guard) {
            win::SysPageFile pf;
            std::memcpy(&pf, buf.data() + off, sizeof pf);
            tot  += pf.TotalSize;
            used += pf.TotalInUse;
            if (pf.NextEntryOffset == 0) break;
            off += pf.NextEntryOffset;
        }
        const std::uint64_t page = static_cast<std::uint64_t>(page_size_);
        m.swap_total = Bytes{tot * page};
        m.swap_used  = Bytes{used * page};
    }

    sys::push_hist(mem_hist_, mem_hist_len_, static_cast<float>(m.usage().v));
    m.usage_history = mem_hist_;
    m.hist_len = mem_hist_len_;
}

void Sampler::sample_mem_rates(MemInfo& m, double dt) {
    const win::SysPerfCounters now = win::query_perf_counters();
    if (!now.ok) return;
    win::SysPerfCounters& prev = win_->perf_prev;
    if (!first_ && prev.ok && dt > 0) {
        // uint32 subtraction: the counters wrap, and the wrapped difference
        // is still the true count over one interval.
        const std::uint64_t page = static_cast<std::uint64_t>(page_size_);
        const std::uint32_t d_reads  = now.page_reads    - prev.page_reads;
        const std::uint32_t d_dirty  = now.dirty_writes  - prev.dirty_writes;
        const std::uint32_t d_mapped = now.mapped_writes - prev.mapped_writes;
        const std::uint32_t d_faults = now.page_faults   - prev.page_faults;
        m.page_in   = rate(Bytes{d_reads * page}, dt);
        m.swap_out  = rate(Bytes{d_dirty * page}, dt);
        m.page_out  = rate(Bytes{d_mapped * page}, dt);
        m.faults_ps = static_cast<double>(d_faults) / dt;
    }
    prev = now;
}

}  // namespace rockbottom
