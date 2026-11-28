// core/smu_pm_table.hpp - per-core temperatures from an SMU PM table snapshot,
// as pure logic.
//
// AMD exposes no per-core temperature through hwmon; the SMU's PM table does.
// strix_halo_smu (github.com/seamanticus/strix_halo_smu) serves its snapshot
// world-readable at kStrixHaloPmTablePath, refreshed by the module itself, so
// reading it adds no SMU traffic. Layout: firmware table 0x0064020C, 0x1028
// bytes of little-endian floats, core n's temperature at 0xC10 + 4n.

#pragma once

#include "metrics.hpp"

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rockbottom::smu {

inline constexpr const char*  kStrixHaloPmTablePath = "/sys/class/misc/strix_halo_smu/pm_table";
inline constexpr std::size_t  kStrixHaloTableSize   = 0x1028;
inline constexpr std::size_t  kStrixHaloCoreTemp    = 0xC10;
inline constexpr int          kStrixHaloCores       = 16;

[[nodiscard]] constexpr float le_float_at(std::string_view t, std::size_t off) {
    std::uint32_t w = 0;
    for (std::size_t i = 0; i < 4; ++i)
        w |= std::uint32_t{static_cast<unsigned char>(t[off + i])} << (8 * i);
    return std::bit_cast<float>(w);
}

// The size is the only layout check sysfs allows; any other table yields
// nothing rather than temperatures read from the wrong offsets. Labels are
// "Core n" so resolve_core_temps step 1 fans them out over SMT siblings.
[[nodiscard]] inline std::vector<Sensor> strix_halo_core_temps(std::string_view table) {
    std::vector<Sensor> out;
    if (table.size() != kStrixHaloTableSize) return out;
    for (int n = 0; n < kStrixHaloCores; ++n) {
        const float t = le_float_at(table, kStrixHaloCoreTemp + 4 * static_cast<std::size_t>(n));
        if (!std::isfinite(t) || t <= 0 || t > 200) continue;   // same bounds as hwmon
        out.push_back(Sensor{"Core " + std::to_string(n), "cpu", t, 0, 0});
    }
    return out;
}

}  // namespace rockbottom::smu
