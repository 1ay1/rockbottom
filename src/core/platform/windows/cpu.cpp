// platform/windows/cpu.cpp — static machine facts + per-core CPU deltas.
//
// The Windows analogue of /proc/stat: SystemProcessorPerformanceInformation
// hands back cumulative idle / kernel / user time (100ns) per logical CPU,
// which we delta across ticks exactly like jiffies. Two Windows quirks:
//
//   * KernelTime INCLUDES IdleTime, so busy kernel time is Kernel - Idle and
//     the interval total is Kernel + User.
//   * One call reports one PROCESSOR GROUP (<= 64 cpus). Machines with more
//     logical cpus have several groups, so we ask per group with the Ex form
//     and concatenate, group 0 first — the same order GetLogicalProcessor-
//     InformationEx uses for the topology below.
//
// Not available, and left at their "unknown" sentinels rather than faked:
// iowait (no such accounting on NT), per-core clock
// (CallNtPowerInformation's CurrentMhz is widely stuck at base clock — a
// confident wrong number is worse than none), temperatures and throttle
// state (no unprivileged, vendor-neutral API).
// Load average is synthesized in proc.cpp from the thread census (NT keeps
// no run-queue EMA, but the inputs to one are in every process walk).

#include "win_util.hpp"

#include <algorithm>
#include <set>

namespace rockbottom {

namespace {

std::string reg_string(HKEY root, const wchar_t* key, const wchar_t* value) {
    wchar_t buf[512];
    DWORD bytes = sizeof buf;
    if (::RegGetValueW(root, key, value, RRF_RT_REG_SZ, nullptr, buf, &bytes) != ERROR_SUCCESS)
        return {};
    return win::narrow(buf);
}

DWORD reg_dword(HKEY root, const wchar_t* key, const wchar_t* value) {
    DWORD v = 0, bytes = sizeof v;
    if (::RegGetValueW(root, key, value, RRF_RT_REG_DWORD, nullptr, &v, &bytes) != ERROR_SUCCESS)
        return 0;
    return v;
}

// "Windows 11 Home 26H2 (26300.10251)" — what winver says, not the NT kernel
// triple. The version NUMBERS come from RtlGetVersion (GetVersionEx lies to
// un-manifested binaries); the marketing name, edition and feature release
// from the CurrentVersion key. One registry quirk to undo: Windows 11 never
// updated ProductName, which still reads "Windows 10 <edition>" — Microsoft's
// own documented test for 11 is build >= 22000 on a client SKU.
std::string os_display_name() {
    OSVERSIONINFOEXW vi{};
    vi.dwOSVersionInfoSize = sizeof vi;
    const auto rgv = win::Ntdll::get().rtl_get_version;
    if (!rgv || !win::nt_ok(rgv(reinterpret_cast<OSVERSIONINFOW*>(&vi)))) return "Windows";

    constexpr const wchar_t* kCv = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    std::string product = sys::trim(reg_string(HKEY_LOCAL_MACHINE, kCv, L"ProductName"));
    const bool client = vi.wProductType == VER_NT_WORKSTATION;
    if (product.empty())
        product = "Windows " + std::to_string(vi.dwMajorVersion) + "." + std::to_string(vi.dwMinorVersion);
    else if (client && vi.dwBuildNumber >= 22000 && product.starts_with("Windows 10"))
        product.replace(0, 10, "Windows 11");

    std::string out = product;
    // DisplayVersion ("23H2") since 20H2; ReleaseId ("2004") before it.
    std::string feature = sys::trim(reg_string(HKEY_LOCAL_MACHINE, kCv, L"DisplayVersion"));
    if (feature.empty()) feature = sys::trim(reg_string(HKEY_LOCAL_MACHINE, kCv, L"ReleaseId"));
    if (!feature.empty()) out += " " + feature;

    out += " (" + std::to_string(vi.dwBuildNumber);
    if (const DWORD ubr = reg_dword(HKEY_LOCAL_MACHINE, kCv, L"UBR")) out += "." + std::to_string(ubr);
    out += ")";
    return out;
}

}  // namespace

void Sampler::read_static() {
    win_ = {new WinState{}, [](WinState* s) { delete s; }};

    wchar_t host[256];
    DWORD hlen = 256;
    if (::GetComputerNameExW(ComputerNameDnsHostname, host, &hlen)) hostname_ = win::narrow(host, hlen);
    else if (hlen = 256; ::GetComputerNameW(host, &hlen))           hostname_ = win::narrow(host, hlen);

    kernel_ = os_display_name();

    cpu_model_ = sys::trim(reg_string(HKEY_LOCAL_MACHINE,
        L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString"));
    if (cpu_model_.empty()) cpu_model_ = "CPU";

    const WORD groups = ::GetActiveProcessorGroupCount();
    win_->group_sizes.clear();
    int total = 0;
    for (WORD g = 0; g < std::max<WORD>(groups, 1); ++g) {
        const int n = static_cast<int>(::GetActiveProcessorCount(g));
        win_->group_sizes.push_back(n);
        total += n;
    }
    ncpu_ = std::max(1, total);

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    if (::GlobalMemoryStatusEx(&ms)) ram_total_ = Bytes{ms.ullTotalPhys};

    SYSTEM_INFO si{};
    ::GetSystemInfo(&si);
    page_size_ = si.dwPageSize ? static_cast<long>(si.dwPageSize) : 4096;
    clk_tck_ = 10000000;   // CPU times are 100ns units throughout this backend

    probe_topology();
}

// Hybrid parts (Intel Alder Lake+, Snapdragon X, …) report an EfficiencyClass
// per physical core: HIGHER is more performant, and a homogeneous machine
// reports one class (0) for every core. SMT siblings share a core record, so
// the same walk yields the logical -> physical map.
void Sampler::probe_topology() {
    const std::size_t n = static_cast<std::size_t>(std::max(1, ncpu_));
    core_kind_.assign(n, CoreKind::Unknown);
    core_phys_.assign(n, -1);
    phys_siblings_.clear();
    core_id_siblings_.clear();

    std::vector<int> group_base;
    {
        int acc = 0;
        for (int sz : win_->group_sizes) { group_base.push_back(acc); acc += sz; }
    }

    DWORD len = 0;
    ::GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len == 0) { core_kind_.clear(); return; }
    std::vector<std::byte> buf(len);
    auto* base = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data());
    if (!::GetLogicalProcessorInformationEx(RelationProcessorCore, base, &len)) {
        core_kind_.clear();
        return;
    }

    struct Core { BYTE eff; std::vector<int> cpus; };
    std::vector<Core> cores;
    for (DWORD off = 0; off < len; ) {
        auto* e = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data() + off);
        if (e->Size == 0) break;
        if (e->Relationship == RelationProcessorCore) {
            Core c{e->Processor.EfficiencyClass, {}};
            for (WORD gi = 0; gi < e->Processor.GroupCount; ++gi) {
                const GROUP_AFFINITY& ga = e->Processor.GroupMask[gi];
                if (ga.Group >= group_base.size()) continue;
                for (int bit = 0; bit < static_cast<int>(sizeof(KAFFINITY) * 8); ++bit) {
                    if (!(ga.Mask & (static_cast<KAFFINITY>(1) << bit))) continue;
                    const int cpu = group_base[ga.Group] + bit;
                    if (cpu >= 0 && static_cast<std::size_t>(cpu) < n) c.cpus.push_back(cpu);
                }
            }
            if (!c.cpus.empty()) cores.push_back(std::move(c));
        }
        off += e->Size;
    }

    std::set<BYTE> classes;
    for (std::size_t pid = 0; pid < cores.size(); ++pid) {
        classes.insert(cores[pid].eff);
        for (int cpu : cores[pid].cpus) {
            core_phys_[static_cast<std::size_t>(cpu)] = static_cast<int>(pid);
            phys_siblings_[static_cast<int>(pid)].push_back(cpu);
        }
    }
    // No vendor core-id distinct from the dense one is exposed; both maps
    // carry the same fan-out (there are no per-core temperature sources on
    // this platform for them to serve yet).
    core_id_siblings_ = phys_siblings_;

    if (classes.size() < 2) { core_kind_.clear(); return; }
    const BYTE top = *classes.rbegin();
    for (const Core& c : cores)
        for (int cpu : c.cpus)
            core_kind_[static_cast<std::size_t>(cpu)] = c.eff == top ? CoreKind::Perf : CoreKind::Eff;
    perf_label_ = "Performance";
    eff_label_  = "Efficiency";
}

std::uint64_t Sampler::uptime_sec() const { return ::GetTickCount64() / 1000; }

void Sampler::sample_cpu(CpuInfo& cpu, bool /*fast*/) {
    cpu.model = cpu_model_;
    cpu.logical = ncpu_;

    const win::Ntdll& nt = win::Ntdll::get();
    std::vector<win::SysCpuPerf> per;
    per.reserve(static_cast<std::size_t>(ncpu_));
    std::vector<win::SysCpuPerf> buf;
    for (std::size_t g = 0; g < win_->group_sizes.size(); ++g) {
        buf.assign(static_cast<std::size_t>(std::max(1, win_->group_sizes[g])), {});
        const ULONG bytes = static_cast<ULONG>(buf.size() * sizeof(win::SysCpuPerf));
        ULONG got = 0;
        bool ok = false;
        if (nt.query_system_ex) {
            USHORT grp = static_cast<USHORT>(g);
            ok = win::nt_ok(nt.query_system_ex(win::kSystemProcessorPerformanceInformation,
                                                &grp, sizeof grp, buf.data(), bytes, &got));
        }
        if (!ok && g == 0 && nt.query_system)   // pre-Win7 fallback: caller's group only
            ok = win::nt_ok(nt.query_system(win::kSystemProcessorPerformanceInformation,
                                             buf.data(), bytes, &got));
        if (!ok) continue;
        const std::size_t cnt = std::min<std::size_t>(buf.size(), got / sizeof(win::SysCpuPerf));
        per.insert(per.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(cnt));
    }
    if (per.empty()) return;

    std::vector<CpuTimes> cores(per.size());
    CpuTimes agg{};
    for (std::size_t i = 0; i < per.size(); ++i) {
        const auto& p = per[i];
        const std::uint64_t idle   = static_cast<std::uint64_t>(p.IdleTime.QuadPart);
        const std::uint64_t kernel = static_cast<std::uint64_t>(p.KernelTime.QuadPart);
        const std::uint64_t user   = static_cast<std::uint64_t>(p.UserTime.QuadPart);
        const std::uint64_t sys_busy = kernel > idle ? kernel - idle : 0;
        cores[i] = {idle, kernel + user, user, sys_busy};
        agg.idle += idle;
        agg.total += kernel + user;
        agg.user += user;
        agg.system += sys_busy;
    }

    auto busy = [](CpuTimes now, CpuTimes prev) -> Ratio {
        if (now.total <= prev.total) return Ratio{0};
        const std::uint64_t dt = now.total - prev.total;
        const std::uint64_t di = now.idle > prev.idle ? now.idle - prev.idle : 0;
        return Ratio{1.0 - static_cast<double>(di) / static_cast<double>(dt)};
    };

    if (!first_ && agg.total > prev_total_.total) {
        cpu.total = busy(agg, prev_total_);
        const double dt = static_cast<double>(agg.total - prev_total_.total);
        cpu.user   = Ratio{static_cast<double>(agg.user > prev_total_.user ? agg.user - prev_total_.user : 0) / dt};
        cpu.system = Ratio{static_cast<double>(agg.system > prev_total_.system ? agg.system - prev_total_.system : 0) / dt};
    }
    prev_total_ = agg;

    cpu.cores.resize(cores.size());
    if (prev_cores_.size() != cores.size()) prev_cores_.assign(cores.size(), CpuTimes{});
    for (std::size_t i = 0; i < cores.size(); ++i) {
        CpuCore& c = core_hist_[static_cast<int>(i)];
        if (!first_) c.usage = busy(cores[i], prev_cores_[i]);
        prev_cores_[i] = cores[i];
        sys::push_hist(c.history, c.hist_len, static_cast<float>(c.usage.v));
        cpu.cores[i] = c;
    }
    apply_topology(cpu);

    sys::push_hist(total_hist_, total_hist_len_, static_cast<float>(cpu.total.v));
    cpu.total_history = total_hist_;
    cpu.total_hist_len = total_hist_len_;
}

// No unprivileged, vendor-neutral throttle signal on Windows.
void Sampler::sample_throttle(CpuThrottle& out) { out = {}; }

// amdgpu gpu_metrics is Linux-only.
void Sampler::sample_apu() { apu_now_.reset(); apu_prev_.reset(); apu_causes_ = 0; }

// Hardware temperatures need a vendor driver (or WMI's ACPI thermal zone,
// which is admin-only and on most machines a constant). Report none.
void Sampler::sample_sensors(std::vector<Sensor>& out) { out.clear(); }

// PSI is a Linux kernel interface; there is no Windows equivalent.
void Sampler::sample_psi(Psi& p) {
    p.cpu.available = false;
    p.mem.available = false;
    p.io.available  = false;
}

}  // namespace rockbottom
