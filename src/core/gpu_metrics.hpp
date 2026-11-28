// core/gpu_metrics.hpp - amdgpu's gpu_metrics table on Ryzen APUs, as pure
// logic.
//
// On Ryzen APUs the amdgpu driver exposes the SMU's metrics table, world
// readable, at /sys/class/drm/cardN/device/gpu_metrics. The header names the
// layout: format 2 and 3 are APU tables; format 1 is a discrete card, which has
// no CPU. Layouts are the kernel's struct gpu_metrics_vF_C
// (include/kgd_pp_interface.h).
//
// The layout does not fix what a field means: each kernel path (amdgpu
// swsmu/*_ppt.c) fills the shared struct from its own firmware table, so the
// same slot holds different rails on different chips. Fields whose meaning
// varies are decoded per SmuPath; temperature_core[] means the same everywhere.

#pragma once

#include "metrics.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rockbottom::gpu_metrics {

struct Layout {
    std::uint8_t  format, content;
    std::uint16_t size;        // sizeof the struct; the file is exactly this long
    std::uint16_t core_temp;   // offset of temperature_core[0]
    int           cores;
};

// Renoir v2_2; Van Gogh v2_2-v2_4; Rembrandt/Phoenix/Mendocino v2_1;
// Strix Point/Krackan/Strix Halo v3_0.
inline constexpr std::array kLayouts{
    Layout{2, 1, 120, 8, 8},
    Layout{2, 2, 128, 8, 8},
    Layout{2, 3, 152, 8, 8},
    Layout{2, 4, 168, 8, 8},
    Layout{3, 0, 264, 8, 16},
};

// The kernel path that filled the table, named after its *_ppt.c file.
enum class SmuPath : std::uint8_t {
    Unknown, Renoir, VanGogh, YellowCarp, Smu13_0_4, Smu13_0_5, Smu14_0_0, Smu15_0_0,
};

// MP1 IP version -> path, as dispatched in amdgpu_smu.c (smu_set_funcs).
[[nodiscard]] constexpr SmuPath smu_path_of(int major, int minor, int rev) {
    const auto is = [&](int a, int b, std::initializer_list<int> revs) {
        if (major != a || minor != b) return false;
        for (int r : revs) if (r == rev) return true;
        return false;
    };
    if (is(12, 0, {0, 1}))       return SmuPath::Renoir;
    if (is(11, 5, {0, 2}))       return SmuPath::VanGogh;
    if (is(13, 0, {1, 3, 8}))    return SmuPath::YellowCarp;
    if (is(13, 0, {4, 11}))      return SmuPath::Smu13_0_4;
    if (is(13, 0, {5}))          return SmuPath::Smu13_0_5;
    if (is(14, 0, {0, 1, 4, 5})) return SmuPath::Smu14_0_0;
    if (is(15, 0, {0, 5, 9}))    return SmuPath::Smu15_0_0;
    return SmuPath::Unknown;
}

[[nodiscard]] constexpr std::uint16_t le_u16_at(std::string_view t, std::size_t off) {
    return static_cast<std::uint16_t>(static_cast<unsigned char>(t[off]) |
                                      static_cast<unsigned char>(t[off + 1]) << 8);
}

[[nodiscard]] constexpr std::uint32_t le_u32_at(std::string_view t, std::size_t off) {
    return std::uint32_t{le_u16_at(t, off)} | std::uint32_t{le_u16_at(t, off + 2)} << 16;
}

// The layout the header declares, when it is a known APU layout and the size
// agrees with both the header and the bytes read.
[[nodiscard]] constexpr std::optional<Layout> layout_of(std::string_view table) {
    if (table.size() < 4) return std::nullopt;
    const std::uint16_t size    = le_u16_at(table, 0);
    const auto          format  = static_cast<std::uint8_t>(table[2]);
    const auto          content = static_cast<std::uint8_t>(table[3]);
    for (const Layout& l : kLayouts)
        if (l.format == format && l.content == content)
            return size == l.size && table.size() == l.size ? std::optional<Layout>{l} : std::nullopt;
    return std::nullopt;
}

// The firmware leaves unpopulated slots at 0 (all of them on Strix Halo); the
// kernel pre-fills unset fields with 0xFF bytes.
[[nodiscard]] inline std::vector<Sensor> core_temps(std::string_view table) {
    std::vector<Sensor> out;
    const std::optional<Layout> l = layout_of(table);
    if (!l) return out;
    for (int n = 0; n < l->cores; ++n) {
        const std::uint16_t raw = le_u16_at(table, l->core_temp + 2 * static_cast<std::size_t>(n));
        const float t = static_cast<float>(raw) / 100.0f;
        if (raw == 0 || t > 200) continue;   // same bounds as hwmon; 0xFFFF is "unset"
        out.push_back(Sensor{"Core " + std::to_string(n), "cpu", t, 0, 0});
    }
    return out;
}

// A milliwatt field, absent when the kernel left it at its 0xFF fill.
[[nodiscard]] constexpr std::optional<double> mw16(std::string_view t, std::size_t off) {
    const std::uint16_t v = le_u16_at(t, off);
    return v == 0xFFFF ? std::nullopt : std::optional<double>{v / 1000.0};
}
[[nodiscard]] constexpr std::optional<double> mw32(std::string_view t, std::size_t off) {
    const std::uint32_t v = le_u32_at(t, off);
    return v == 0xFFFFFFFFu ? std::nullopt : std::optional<double>{v / 1000.0};
}

// Graphics-engine power in W. Renoir fills no GFX slot; Rembrandt, Phoenix and
// Mendocino put the VDD (CPU core) rail in it, so it is not GPU power there.
[[nodiscard]] constexpr std::optional<double> gfx_w(std::string_view t, const Layout& l, SmuPath p) {
    switch (p) {
    case SmuPath::VanGogh:
        return l.format == 2 ? mw16(t, 46) : std::nullopt;
    case SmuPath::Smu14_0_0:
    case SmuPath::Smu15_0_0:
        return l.format == 3 ? mw32(t, 124) : std::nullopt;
    case SmuPath::Renoir:
    case SmuPath::YellowCarp:
    case SmuPath::Smu13_0_4:
    case SmuPath::Smu13_0_5:
    case SmuPath::Unknown:
        return std::nullopt;
    }
    return std::nullopt;
}

struct ApuMetrics {
    std::vector<Sensor>                core_temps;
    std::optional<double>              gfx_w;
    std::optional<double>              cpu_w;      // CPU cores (VDD rail or all-core sum)
    std::vector<std::optional<double>> core_w;     // per physical-core slot, W
    std::optional<std::uint32_t>       throttle_status;   // v2: firmware bitmask, instantaneous
    std::array<std::uint32_t, 7>       residency{};       // v3: cumulative counters, see below
    bool                               has_residency = false;
    // v3 only; smu14 and smu15 both fill these in the units named here.
    std::optional<float>               skin_c;
    std::optional<double>              vcn_busy;          // 0..1
    std::optional<double>              dram_read_mbs, dram_write_mbs;
};

// CPU power in W. Renoir/Van Gogh fill average_cpu_power with the VDD rail;
// Rembrandt/Phoenix/Mendocino put that same rail in the GFX slot; smu14/15
// report the all-core sum.
[[nodiscard]] constexpr std::optional<double> cpu_w(std::string_view t, const Layout& l, SmuPath p) {
    switch (p) {
    case SmuPath::Renoir:
    case SmuPath::VanGogh:
        return l.format == 2 ? mw16(t, 42) : std::nullopt;
    case SmuPath::YellowCarp:
    case SmuPath::Smu13_0_4:
    case SmuPath::Smu13_0_5:
        return l.format == 2 ? mw16(t, 46) : std::nullopt;
    case SmuPath::Smu14_0_0:
    case SmuPath::Smu15_0_0:
        return l.format == 3 ? mw32(t, 132) : std::nullopt;
    case SmuPath::Unknown:
        return std::nullopt;
    }
    return std::nullopt;
}

// average_core_power[] means the same on every path that fills it (mW per
// core); unfilled slots keep the 0xFF fill (Mendocino: all; Van Gogh: 4 of 8).
[[nodiscard]] inline std::vector<std::optional<double>> core_w(std::string_view t, const Layout& l) {
    const std::size_t off = l.format == 3 ? 136 : 48;
    std::vector<std::optional<double>> out;
    for (int n = 0; n < l.cores; ++n) out.push_back(mw16(t, off + 2 * static_cast<std::size_t>(n)));
    return out;
}

// Nothing for a table that is not a known APU layout.
[[nodiscard]] inline std::optional<ApuMetrics> decode(std::string_view table, SmuPath path) {
    const std::optional<Layout> l = layout_of(table);
    if (!l) return std::nullopt;
    ApuMetrics m{core_temps(table), gfx_w(table, *l, path), cpu_w(table, *l, path), core_w(table, *l), {}, {}, false, {}, {}, {}, {}};
    if (l->format == 2) {
        const std::uint32_t st = le_u32_at(table, 108);
        if (st != 0xFFFFFFFFu) m.throttle_status = st;
    } else {
        for (std::size_t i = 0; i < m.residency.size(); ++i) m.residency[i] = le_u32_at(table, 228 + 4 * i);
        m.has_residency = true;
        const auto u16 = [&](std::size_t off) -> std::optional<std::uint16_t> {
            const std::uint16_t v = le_u16_at(table, off);
            return v == 0xFFFF ? std::nullopt : std::optional<std::uint16_t>{v};
        };
        if (auto v = u16(40); v && *v > 0) m.skin_c = static_cast<float>(*v) / 100.0f;   // centi-C
        // smu14 firmware reports VCN busy in centi-percent despite its header's
        // "[0-100]" (the kernel's own sensor read divides by 100); smu15 in %.
        const double vcn_full = path == SmuPath::Smu14_0_0 ? 10000.0 : 100.0;
        if (auto v = u16(44); v && *v <= vcn_full) m.vcn_busy = *v / vcn_full;
        if (auto v = u16(94)) m.dram_read_mbs = *v;
        if (auto v = u16(96)) m.dram_write_mbs = *v;
    }
    return m;
}

// v2 ThrottlerStatus bits from the firmware headers (smu12_driver_if.h,
// smu13_driver_if_*.h, smu11_driver_if_vangogh.h). Bits 0-8 agree on every
// path; 9-12 are PROCHOT/EDC except on Van Gogh, where 9-10 are TDC.
[[nodiscard]] constexpr std::uint8_t causes_of_status(std::uint32_t st, SmuPath p) {
    using C = ThrottleCause;
    constexpr std::array<C, 9> common{C::PowerSustained, C::PowerFast, C::PowerSlow, C::PowerSlow,
                                       C::ThermalCore, C::ThermalGfx, C::ThermalSoc, C::Current, C::Current};
    constexpr std::array<C, 4> upper{C::Prochot, C::Prochot, C::Current, C::Current};
    std::uint8_t m = 0;
    for (std::size_t b = 0; b < common.size(); ++b)
        if (st >> b & 1u) m |= cause_bit(common[b]);
    for (std::size_t b = 0; b < upper.size(); ++b) {
        if (!(st >> (9 + b) & 1u)) continue;
        if (p == SmuPath::VanGogh) { if (b < 2) m |= cause_bit(C::Current); }
        else m |= cause_bit(upper[b]);
    }
    return m;
}

// v3 throttle_residency_{prochot,spl,fppt,sppt,thm_core,thm_gfx,thm_soc}: the
// firmware increments each on every table update while that limit is engaged,
// so a counter that moved since the previous read is engaged now.
inline constexpr std::array<ThrottleCause, 7> kResidencyCauses{
    ThrottleCause::Prochot, ThrottleCause::PowerSustained, ThrottleCause::PowerFast, ThrottleCause::PowerSlow,
    ThrottleCause::ThermalCore, ThrottleCause::ThermalGfx, ThrottleCause::ThermalSoc,
};

[[nodiscard]] inline std::uint8_t throttle_causes(const ApuMetrics& now, const std::optional<ApuMetrics>& prev,
                                                  SmuPath p) {
    if (now.throttle_status) return causes_of_status(*now.throttle_status, p);
    if (!now.has_residency || !prev || !prev->has_residency) return 0;
    std::uint8_t m = 0;
    for (std::size_t i = 0; i < kResidencyCauses.size(); ++i) {
        const std::uint32_t a = prev->residency[i], b = now.residency[i];
        if (a == 0xFFFFFFFFu || b == 0xFFFFFFFFu) continue;   // unfilled (smu15: thm_core/gfx)
        if (b != a) m |= cause_bit(kResidencyCauses[i]);
    }
    return m;
}

// Slot n is the physical core with kernel core_id n; SMT siblings share it.
inline void attribute_core_power(CpuInfo& cpu, const std::vector<std::optional<double>>& slots,
                                 const std::unordered_map<int, std::vector<int>>& core_id_siblings) {
    const int n = static_cast<int>(cpu.cores.size());
    for (CpuCore& c : cpu.cores) c.power_w = -1;
    for (int s = 0; s < static_cast<int>(slots.size()); ++s) {
        if (!slots[static_cast<std::size_t>(s)]) continue;
        const double w = *slots[static_cast<std::size_t>(s)];
        if (auto it = core_id_siblings.find(s); it != core_id_siblings.end()) {
            for (int lg : it->second)
                if (lg >= 0 && lg < n) cpu.cores[static_cast<std::size_t>(lg)].power_w = w;
        } else if (core_id_siblings.empty() && s < n) {
            cpu.cores[static_cast<std::size_t>(s)].power_w = w;
        }
    }
}

// On an APU amdgpu's hwmon power1 is the whole package (amdgpu_pm.c: "On APUs
// this includes the CPU"), so the figure and its cap move to the CPU; the GPU
// keeps only the graphics engine's own figure, when the path reports one. The
// video engine (VCN) busy share rides along onto the same card.
inline void attribute_apu_power(CpuInfo& cpu, std::vector<GpuInfo>& gpus, int apu_card,
                                const std::optional<double>& gfx,
                                const std::optional<double>& vcn = std::nullopt) {
    if (apu_card < 0) return;
    for (GpuInfo& g : gpus) {
        if (g.vendor != "AMD" || g.drm_card != apu_card) continue;
        cpu.package_w       = g.power_w;
        cpu.package_limit_w = g.power_limit_w;
        g.power_w       = gfx.value_or(0);
        g.power_limit_w = 0;
        g.vcn_known = vcn.has_value();
        g.vcn_usage = Ratio{vcn.value_or(0)};
    }
}

}  // namespace rockbottom::gpu_metrics
