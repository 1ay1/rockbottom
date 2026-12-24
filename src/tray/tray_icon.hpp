#pragma once
// tray/tray_icon.hpp — the Linux tray icon, drawn here since a tray takes
// pixels. Pure; tests/core_logic_test.cpp pins it.
//
// It stands on its own dark tile, like the logo: a panel may be light or dark
// and has no way to say which.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rockbottom::tray {

enum class IconStyle { History, Levels, Logo };
inline constexpr int kIconStyles = 3;
inline constexpr const char* kIconStyleIds[kIconStyles] = {"history", "levels", "logo"};
inline constexpr const char* kIconStyleNames[kIconStyles] = {"CPU history", "CPU and memory", "Logo"};

/// `size` by `size` pixels of ARGB in network byte order, as StatusNotifierItem
/// wants them. `health` is the verdict's level: from 2 up it colours the bars.
[[nodiscard]] inline std::string draw_icon(int size, IconStyle style, const std::vector<float>& history, double cpu, double mem, int health) {
    struct Rgb { double r, g, b; };
    constexpr Rgb kTile{14, 15, 16}, kGreen{135, 214, 75}, kAmber{242, 181, 61}, kOrange{240, 136, 60}, kRed{240, 84, 106}, kBlue{110, 168, 254};
    const auto n = static_cast<std::size_t>(size);
    std::vector<double> a(n * n, 0.0);
    std::vector<Rgb> c(n * n, kTile);

    // A rounded rectangle in units of the icon's side, its edges smoothed by
    // how far each pixel's middle is from them.
    const auto box = [&](double x0, double y0, double x1, double y1, double radius, Rgb ink, double alpha = 1) {
        const double s = size, r = std::min({radius * s, (x1 - x0) * s / 2, (y1 - y0) * s / 2});
        const double cx = (x0 + x1) * s / 2, cy = (y0 + y1) * s / 2, hw = (x1 - x0) * s / 2 - r, hh = (y1 - y0) * s / 2 - r;
        for (std::size_t y = 0; y < n; ++y) for (std::size_t x = 0; x < n; ++x) {
            const double dx = std::max(0.0, std::abs(static_cast<double>(x) + 0.5 - cx) - hw), dy = std::max(0.0, std::abs(static_cast<double>(y) + 0.5 - cy) - hh);
            const double cover = std::clamp(r + 0.5 - std::hypot(dx, dy), 0.0, 1.0) * alpha;
            if (cover <= 0) continue;
            const std::size_t i = y * n + x;
            const double under = a[i] * (1 - cover), all = cover + under;
            const auto mix = [&](double over, double below) { return (over * cover + below * under) / all; };
            c[i] = {mix(ink.r, c[i].r), mix(ink.g, c[i].g), mix(ink.b, c[i].b)};
            a[i] = all;
        }
    };
    const auto lit = [&](double v, Rgb calm) { return health >= 3 ? kRed : health == 2 ? kAmber : v > 0.9 ? kOrange : calm; };

    box(0, 0, 1, 1, 0.2, kTile);
    constexpr double kFoot = 0.86, kTop = 0.14;
    const auto rise = [&](double v) { return kFoot - std::max(0.06, std::clamp(v, 0.0, 1.0) * (kFoot - kTop)); };
    if (style == IconStyle::Logo) {
        constexpr Rgb kInk[] = {kGreen, kAmber, kOrange, kRed};
        for (int i = 0; i < 4; ++i) box(0.15 + 0.19 * i, 0.64 - 0.16 * i, 0.28 + 0.19 * i, kFoot, 0.025, kInk[i]);
    } else if (style == IconStyle::Levels) {
        box(0.18, kTop, 0.44, kFoot, 0.04, kGreen, 0.22);
        box(0.18, rise(cpu), 0.44, kFoot, 0.04, lit(cpu, kGreen));
        box(0.56, kTop, 0.82, kFoot, 0.04, kBlue, 0.22);
        box(0.56, rise(mem), 0.82, kFoot, 0.04, lit(mem, kBlue));
    } else {
        constexpr int kBars = 6;
        for (int i = 0; i < kBars; ++i) {
            const int back = kBars - i;   // the last one is now
            const double v = static_cast<int>(history.size()) >= back ? static_cast<double>(history[history.size() - static_cast<std::size_t>(back)]) : 0.0;
            box(0.12 + 0.13 * i, rise(v), 0.23 + 0.13 * i, kFoot, 0.02, lit(v, kGreen), 0.55 + 0.45 * i / (kBars - 1));
        }
    }

    std::string out;
    out.reserve(n * n * 4);
    const auto byte = [&](double v) { out += static_cast<char>(static_cast<unsigned char>(std::lround(std::clamp(v, 0.0, 255.0)))); };
    for (std::size_t i = 0; i < n * n; ++i) { byte(a[i] * 255); byte(c[i].r); byte(c[i].g); byte(c[i].b); }
    return out;
}

}  // namespace rockbottom::tray
