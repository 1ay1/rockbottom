// core/gpu_metrics.hpp - per-core CPU temperatures from amdgpu's gpu_metrics,
// as pure logic.
//
// On Ryzen APUs the amdgpu driver exposes the SMU's metrics table, world
// readable, at /sys/class/drm/cardN/device/gpu_metrics. The header names the
// layout: format 2 and 3 are APU tables carrying temperature_core[] in
// centi-C; format 1 is a discrete card, which has no CPU. Layouts are the
// kernel's struct gpu_metrics_vF_C (include/kgd_pp_interface.h).

#pragma once

#include "metrics.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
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

[[nodiscard]] constexpr std::uint16_t le_u16_at(std::string_view t, std::size_t off) {
    return static_cast<std::uint16_t>(static_cast<unsigned char>(t[off]) |
                                      static_cast<unsigned char>(t[off + 1]) << 8);
}

// Unknown layouts and a size disagreeing with the header yield nothing. The
// firmware leaves unpopulated slots at 0 (all of them on Strix Halo).
[[nodiscard]] inline std::vector<Sensor> core_temps(std::string_view table) {
    std::vector<Sensor> out;
    if (table.size() < 4) return out;
    const std::uint16_t size    = le_u16_at(table, 0);
    const auto          format  = static_cast<std::uint8_t>(table[2]);
    const auto          content = static_cast<std::uint8_t>(table[3]);
    for (const Layout& l : kLayouts) {
        if (l.format != format || l.content != content) continue;
        if (size != l.size || table.size() != l.size) return out;
        for (int n = 0; n < l.cores; ++n) {
            const std::uint16_t raw = le_u16_at(table, l.core_temp + 2 * static_cast<std::size_t>(n));
            const float t = static_cast<float>(raw) / 100.0f;
            if (raw == 0 || t > 200) continue;   // same bounds as hwmon; 0xFFFF is "unsupported"
            out.push_back(Sensor{"Core " + std::to_string(n), "cpu", t, 0, 0});
        }
        return out;
    }
    return out;
}

}  // namespace rockbottom::gpu_metrics
