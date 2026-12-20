// platform/windows/gpu.cpp — GPUs via DXGI + the WDDM performance counters.
//
// Identity (name, vendor, VRAM size) comes from DXGI's adapter list. Live
// figures come from the counters WDDM 2.x drivers publish and Task Manager's
// GPU tab is drawn from, read through PDH with English counter paths (so a
// localized Windows still resolves them):
//
//   \GPU Engine(*)\Utilization Percentage      per (pid, adapter, engine)
//   \GPU Adapter Memory(*)\Dedicated Usage     per adapter
//   \GPU Adapter Memory(*)\Shared Usage        per adapter
//   \GPU Process Memory(*)\Dedicated Usage     per (pid, adapter)
//
// Instance names encode their keys: "pid_1234_luid_0x00000000_0x0000C3F2_
// phys_0_eng_3_engtype_3D". Adapter usage is computed the way Task Manager
// does it: sum each engine TYPE over processes, then take the busiest type.
// Encode/decode come from the VideoEncode/VideoDecode engine types.
//
// Integrated GPUs (DXGI dedicated memory < 512 MiB — the BIOS carve-out an
// iGPU reports) are marked unified and their memory is dedicated + shared,
// because that is where their allocations actually live.
//
// Not available without vendor libraries, and left at their sentinels:
// temperature, power, clocks, fan, P-state. Machines without WDDM 2 counters
// (old drivers, Basic Display) still list their adapters, with usage_known
// false so the UI says "unknown" rather than 0%.
//
// Runs on the GPU worker thread only; all its state lives in WinState::Gpu.

#include "win_util.hpp"

#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <cwchar>
#include <map>
#include <optional>

namespace rockbottom {

namespace {

struct Adapter {
    std::uint64_t luid = 0;   // (High << 32) | Low
    std::string   name, vendor;
    std::uint64_t dedicated = 0, shared = 0;
    bool          integrated = false;
};

const char* vendor_name(UINT id) {
    switch (id) {
        case 0x10DE: return "NVIDIA";
        case 0x1002: case 0x1022: return "AMD";
        case 0x8086: return "Intel";
        case 0x5143: return "Qualcomm";
        case 0x13B5: return "ARM";
        case 0x1414: return "Microsoft";
        default:     return "";
    }
}

std::vector<Adapter> enum_adapters() {
    std::vector<Adapter> out;
    IDXGIFactory1* f = nullptr;
    if (FAILED(::CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f))) || !f)
        return out;
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1* a = nullptr;
        if (f->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND || !a) break;
        DXGI_ADAPTER_DESC1 d{};
        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            Adapter ad;
            ad.luid = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(d.AdapterLuid.HighPart)) << 32) |
                      d.AdapterLuid.LowPart;
            ad.name = sys::sanitize_display(win::narrow(d.Description));
            ad.vendor = vendor_name(d.VendorId);
            ad.dedicated = d.DedicatedVideoMemory;
            ad.shared = d.SharedSystemMemory;
            ad.integrated = d.DedicatedVideoMemory < (512ull << 20);
            // The same physical GPU can be listed once per output; keep one.
            const bool dup = std::any_of(out.begin(), out.end(),
                                         [&](const Adapter& x) { return x.luid == ad.luid; });
            if (!dup) out.push_back(std::move(ad));
        }
        a->Release();
    }
    f->Release();
    return out;
}

// "…luid_0xHHHHHHHH_0xLLLLLLLL…" -> (High << 32) | Low
std::optional<std::uint64_t> parse_luid(const wchar_t* inst) {
    const wchar_t* p = std::wcsstr(inst, L"luid_0x");
    if (!p) return std::nullopt;
    wchar_t* e = nullptr;
    const unsigned long long hi = std::wcstoull(p + 7, &e, 16);
    if (!e || std::wcsncmp(e, L"_0x", 3) != 0) return std::nullopt;
    const unsigned long long lo = std::wcstoull(e + 3, &e, 16);
    return (static_cast<std::uint64_t>(hi) << 32) | (lo & 0xffffffffull);
}

int parse_pid(const wchar_t* inst) {
    const wchar_t* p = std::wcsstr(inst, L"pid_");
    return p ? static_cast<int>(std::wcstol(p + 4, nullptr, 10)) : 0;
}

std::wstring parse_engtype(const wchar_t* inst) {
    const wchar_t* p = std::wcsstr(inst, L"engtype_");
    return p ? std::wstring(p + 8) : std::wstring{};
}

std::string exe_name(int pid) {
    win::Handle h(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid)));
    if (!h) return {};
    wchar_t path[MAX_PATH * 2];
    DWORD len = static_cast<DWORD>(std::size(path));
    if (!::QueryFullProcessImageNameW(h.get(), 0, path, &len)) return {};
    std::wstring s(path, len);
    const auto slash = s.find_last_of(L"\\/");
    return sys::sanitize_display(win::narrow(slash == std::wstring::npos ? s : s.substr(slash + 1)));
}

}  // namespace

struct Sampler::WinState::Gpu {
    std::vector<Adapter> adapters;
    PDH_HQUERY   q = nullptr;
    PDH_HCOUNTER engine = nullptr, ad_ded = nullptr, ad_shared = nullptr, proc_ded = nullptr;
    bool         counters = false;
    bool         primed = false;
    std::vector<std::byte> buf;

    Gpu() {
        adapters = enum_adapters();
        if (adapters.empty()) return;
        if (::PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) { q = nullptr; return; }
        const bool e  = ::PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &engine) == ERROR_SUCCESS;
        const bool d  = ::PdhAddEnglishCounterW(q, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &ad_ded) == ERROR_SUCCESS;
        const bool s  = ::PdhAddEnglishCounterW(q, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &ad_shared) == ERROR_SUCCESS;
        const bool pm = ::PdhAddEnglishCounterW(q, L"\\GPU Process Memory(*)\\Dedicated Usage", 0, &proc_ded) == ERROR_SUCCESS;
        if (!e) engine = nullptr;
        if (!d) ad_ded = nullptr;
        if (!s) ad_shared = nullptr;
        if (!pm) proc_ded = nullptr;
        counters = e || d || s;
    }
    ~Gpu() { if (q) ::PdhCloseQuery(q); }
    Gpu(const Gpu&) = delete;
    Gpu& operator=(const Gpu&) = delete;

    // Every instance of a wildcard counter, as (instance name, value).
    template <class Fn>
    void each(PDH_HCOUNTER c, Fn&& fn) {
        if (!c) return;
        DWORD bytes = 0, count = 0;
        PDH_STATUS st = ::PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100,
                                                       &bytes, &count, nullptr);
        if (st != static_cast<PDH_STATUS>(PDH_MORE_DATA) || bytes == 0) return;
        buf.resize(bytes);
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
        st = ::PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &count, items);
        if (st != ERROR_SUCCESS) return;
        for (DWORD i = 0; i < count; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            if (items[i].szName) fn(items[i].szName, items[i].FmtValue.doubleValue);
        }
    }
};

void Sampler::sample_gpu(std::vector<GpuInfo>& gpus, bool with_procs) {
    WinState& ws = *win_;
    if (!ws.gpu) ws.gpu = {new WinState::Gpu{}, [](WinState::Gpu* g) { delete g; }};
    WinState::Gpu& g = *ws.gpu;

    // Carry the previous per-process table forward when this run doesn't
    // refresh it (the orchestrator seeds `gpus` with last tick's result).
    std::map<std::uint64_t, std::vector<GpuProc>> carried;
    for (std::size_t i = 0; i < gpus.size() && i < g.adapters.size(); ++i)
        carried[g.adapters[i].luid] = std::move(gpus[i].procs);
    gpus.clear();
    if (g.adapters.empty()) return;

    // Engine utilization is a rate: the first collect only primes it.
    bool fresh = false;
    if (g.counters && ::PdhCollectQueryData(g.q) == ERROR_SUCCESS) {
        fresh = g.primed;
        g.primed = true;
    }

    // luid -> engine type -> summed utilization (%).
    std::map<std::uint64_t, std::map<std::wstring, double>> eng;
    // (luid, pid) -> summed utilization over compute-ish engines.
    std::map<std::pair<std::uint64_t, int>, double> pid_util;
    std::map<std::pair<std::uint64_t, int>, std::uint64_t> pid_mem;
    std::map<std::uint64_t, double> ded_used, shared_used;
    if (fresh) {
        g.each(g.engine, [&](const wchar_t* inst, double v) {
            const auto luid = parse_luid(inst);
            if (!luid) return;
            const std::wstring type = parse_engtype(inst);
            eng[*luid][type] += v;
            if (with_procs) pid_util[{*luid, parse_pid(inst)}] += v;
        });
        g.each(g.ad_ded, [&](const wchar_t* inst, double v) {
            if (auto l = parse_luid(inst)) ded_used[*l] += v;
        });
        g.each(g.ad_shared, [&](const wchar_t* inst, double v) {
            if (auto l = parse_luid(inst)) shared_used[*l] += v;
        });
        if (with_procs)
            g.each(g.proc_ded, [&](const wchar_t* inst, double v) {
                if (auto l = parse_luid(inst)) pid_mem[{*l, parse_pid(inst)}] += static_cast<std::uint64_t>(v);
            });
    }

    for (const Adapter& a : g.adapters) {
        GpuInfo gi;
        gi.name = a.name.empty() ? "GPU" : a.name;
        gi.vendor = a.vendor;
        gi.unified = a.integrated;
        gi.usage_known = g.engine != nullptr && fresh;
        if (auto it = eng.find(a.luid); it != eng.end()) {
            double busiest = 0;
            for (const auto& [type, v] : it->second) busiest = std::max(busiest, v);
            gi.usage = Ratio{busiest / 100.0};
            if (auto e = it->second.find(L"VideoEncode"); e != it->second.end()) gi.enc_usage = Ratio{e->second / 100.0};
            if (auto d = it->second.find(L"VideoDecode"); d != it->second.end()) gi.dec_usage = Ratio{d->second / 100.0};
        }
        const std::uint64_t ded = ded_used.count(a.luid) ? static_cast<std::uint64_t>(ded_used[a.luid]) : 0;
        const std::uint64_t shr = shared_used.count(a.luid) ? static_cast<std::uint64_t>(shared_used[a.luid]) : 0;
        if (a.integrated) {
            gi.mem_total = Bytes{a.dedicated + a.shared};
            gi.mem_used  = Bytes{ded + shr};
        } else {
            gi.mem_total = Bytes{a.dedicated};
            gi.mem_used  = Bytes{ded};
        }
        gi.mem_usage = Ratio::of(gi.mem_used, gi.mem_total);

        if (with_procs && fresh) {
            std::map<int, GpuProc> per;
            for (const auto& [key, v] : pid_util) {
                if (key.first != a.luid || key.second <= 0) continue;
                GpuProc& p = per[key.second];
                p.pid = key.second;
                p.sm = Ratio{v / 100.0};
                p.has_util = true;
            }
            for (const auto& [key, v] : pid_mem) {
                if (key.first != a.luid || key.second <= 0) continue;
                GpuProc& p = per[key.second];
                p.pid = key.second;
                p.mem = Bytes{v};
            }
            for (auto& [pid, p] : per) {
                if (p.mem.value == 0 && p.sm.v <= 0) continue;
                p.type = 'G';
                p.name = exe_name(pid);
                if (p.name.empty()) p.name = std::to_string(pid);
                gi.procs.push_back(std::move(p));
            }
            std::sort(gi.procs.begin(), gi.procs.end(), [](const GpuProc& x, const GpuProc& y) {
                if (x.mem.value != y.mem.value) return x.mem.value > y.mem.value;
                return x.sm.v > y.sm.v;
            });
            if (gi.procs.size() > 32) gi.procs.resize(32);
        } else if (auto it = carried.find(a.luid); it != carried.end()) {
            gi.procs = std::move(it->second);
        }
        gpus.push_back(std::move(gi));
    }

    // History rings, by GPU index (same bookkeeping as the other backends,
    // including pruning indices that disappeared).
    for (auto hit = gpu_hist_.begin(); hit != gpu_hist_.end(); )
        hit = static_cast<std::size_t>(hit->first) < gpus.size() ? std::next(hit) : gpu_hist_.erase(hit);
    for (auto lit = gpu_hist_len_.begin(); lit != gpu_hist_len_.end(); )
        lit = static_cast<std::size_t>(lit->first) < gpus.size() ? std::next(lit) : gpu_hist_len_.erase(lit);
    for (std::size_t i = 0; i < gpus.size(); ++i) {
        const int idx = static_cast<int>(i);
        auto& rings = gpu_hist_[idx];
        int& len = gpu_hist_len_[idx];
        int mlen = len;
        sys::push_hist(rings.first, len, static_cast<float>(gpus[i].usage.v));
        sys::push_hist(rings.second, mlen, static_cast<float>(gpus[i].mem_usage.v));
        gpus[i].util_history = rings.first;
        gpus[i].mem_history = rings.second;
        gpus[i].hist_len = len;
        gpus[i].mem_hist_len = mlen;
    }
}

}  // namespace rockbottom
