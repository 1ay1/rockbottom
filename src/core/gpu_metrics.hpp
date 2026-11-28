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
    std::vector<Sensor>   core_temps;
    std::optional<double> gfx_w;
};

// Nothing for a table that is not a known APU layout.
[[nodiscard]] inline std::optional<ApuMetrics> decode(std::string_view table, SmuPath path) {
    const std::optional<Layout> l = layout_of(table);
    if (!l) return std::nullopt;
    return ApuMetrics{core_temps(table), gfx_w(table, *l, path)};
}

// On an APU amdgpu's hwmon power1 is the whole package (amdgpu_pm.c: "On APUs
// this includes the CPU"), so the figure and its cap move to the CPU; the GPU
// keeps only the graphics engine's own figure, when the path reports one.
inline void attribute_apu_power(CpuInfo& cpu, std::vector<GpuInfo>& gpus, int apu_card,
                                const std::optional<double>& gfx) {
    if (apu_card < 0) return;
    for (GpuInfo& g : gpus) {
        if (g.vendor != "AMD" || g.drm_card != apu_card) continue;
        cpu.package_w       = g.power_w;
        cpu.package_limit_w = g.power_limit_w;
        g.power_w       = gfx.value_or(0);
        g.power_limit_w = 0;
    }
}

}  // namespace rockbottom::gpu_metrics
