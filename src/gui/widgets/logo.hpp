#pragma once
// gui/widgets/logo.hpp — the terminal's logo, drawn as pixels: the block
// wordmark under its mauve to blue gradient, and the mountain that falls to a
// flat line. The art itself is in brand.hpp.

#include "../../brand.hpp"
#include "basics.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace rockbottom::gui {

namespace logo_detail {

inline constexpr float kWide = static_cast<float>(brand::kWordmarkCells);
inline constexpr float kLetters = 5, kSpace = 1.75f, kRise = 3;    // heights, in pixels of the art
inline constexpr float kTall = kLetters + kSpace + kRise;

struct Ink {
    Tone from{}, to{};
    float shine = 0;                // how much lighter the letters' top edge is
    std::vector<float> bars;        // the live mark's levels
    [[nodiscard]] Tone at(float x) const { return mix(from, to, std::clamp(x, 0.0f, 1.0f)); }
};

/// Bars on whole pixels, sharing one floor.
inline void bars(DrawList& dl, const Ink& ink, std::span<const float> levels, float x0, float w, float floor, float rise, float gap) {
    const float each = (w + gap) / static_cast<float>(levels.size());
    for (std::size_t i = 0; i < levels.size(); ++i) {
        const float a = std::round(x0 + static_cast<float>(i) * each), b = std::round(x0 + static_cast<float>(i + 1) * each - gap);
        const float h = std::max(1.0f, std::round(rise * levels[i]));
        dl.fill_rect(Rect{a, floor - h, std::max(1.0f, b - a), h}, ink.at(static_cast<float>(i) / static_cast<float>(std::max<std::size_t>(1, levels.size() - 1))));
    }
}

inline void paint_wordmark(DrawList& dl, const Rect& f, const void* user) {
    const Ink& ink = *static_cast<const Ink*>(user);
    // a whole number of device pixels to each pixel of the art keeps it crisp
    const float u = std::max(1.0f, std::floor(f.size.x / kWide + 0.01f));
    const float x0 = std::round(f.origin.x), y0 = std::round(f.origin.y);
    for (std::size_t r = 0; r < brand::kWordmark.size(); ++r) {
        const auto row = brand::cells(brand::kWordmark[r]);
        for (std::size_t c = 0; c < row.size(); ++c) {
            const Tone base = ink.at(static_cast<float>(c) / (kWide - 1));
            const auto half = [&](std::size_t k) {
                const float y = static_cast<float>(r * 2 + k);
                dl.fill_rect(Rect{x0 + static_cast<float>(c) * u, y0 + y * u, u, u}, mix(base, colors::white, ink.shine * (1 - y / (kLetters - 1))));
            };
            if (row[c].upper || row[c].eighths == 8) half(0);
            if (!row[c].upper && row[c].eighths >= 4) half(1);
        }
    }
    std::vector<float> slope;
    for (const auto& c : brand::cells(brand::kSlope)) slope.push_back(static_cast<float>(c.eighths) / 8.0f);
    bars(dl, ink, slope, x0, kWide * u, y0 + std::round(kTall * u), kRise * u, std::max(1.0f, std::round(u * 0.5f)));
}

inline void paint_mark(DrawList& dl, const Rect& f, const void* user) {
    const Ink& ink = *static_cast<const Ink*>(user);
    if (ink.bars.empty()) return;
    bars(dl, ink, ink.bars, std::round(f.origin.x), std::round(f.size.x), std::round(f.origin.y + f.size.y), std::round(f.size.y),
         std::max(1.0f, std::round(telemetry_detail::dpi_of(dl) * 1.5f)));
}

inline std::shared_ptr<Ink> ink() {
    const Theme& t = th();
    const Hues h = hues(t);
    auto i = std::make_shared<Ink>();
    i->from = legible(h.mem, t.background, 3.0f);
    i->to = legible(h.cpu, t.background, 3.0f);
    i->shine = worn().dark() ? 0.22f : 0.0f;
    return i;
}

}  // namespace logo_detail

/// The wordmark and its mountain, `pixel` points to each pixel of the art.
[[nodiscard]] inline Node wordmark(float pixel) {
    namespace ld = logo_detail;
    return (z(telemetry_detail::fill_canvas<ld::Ink>(&ld::paint_wordmark, ld::ink()))
            | size(ld::kWide * pixel, std::ceil(ld::kTall * pixel)) | shrink(0) | label("rockbottom")).build();
}

/// The small mark, alive as in the terminal's header: the newest levels, 0 to 1.
[[nodiscard]] inline Node live_mark(std::vector<float> levels, float w, float h) {
    namespace ld = logo_detail;
    auto i = ld::ink();
    i->bars = std::move(levels);
    for (float& v : i->bars) v = std::clamp(v, 0.10f, 1.0f);
    return (z(telemetry_detail::fill_canvas<ld::Ink>(&ld::paint_mark, i)) | size(w, h) | shrink(0) | label("rockbottom")).build();
}

}  // namespace rockbottom::gui
