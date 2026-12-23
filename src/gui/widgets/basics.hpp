#pragma once
// gui/widgets/basics.hpp — the few pieces every panel is made of.

#include "../look.hpp"

#include <mayag/widget/icons.hpp>
#include <mayag/widget/telemetry.hpp>

#include <string>
#include <utility>
#include <vector>

namespace rockbottom::gui {

using namespace mayag;
using namespace mayag::dsl;

using Tone = Color<Srgb>;

[[nodiscard]] inline const Theme& th() { return ctx().theme; }

/// One line of interface text; cut with an ellipsis when it doesn't fit.
[[nodiscard]] inline Node txt(std::string s, Tier tier, Tone c, bool strong = false) {
    return (text_owned(std::move(s)) | font(th().type(tier)) | (strong ? semibold : weight(FontWeight::regular))
            | fg(c) | ellipsis | min_size(0, 0)).build();
}

/// A figure in a column of fixed width: monospaced, so digits line up.
[[nodiscard]] inline Node num_cell(std::string s, float w, Tone c, bool strong = false, TextAlign al = TextAlign::right) {
    return (h(text_owned(std::move(s)) | font(th().type(Tier::small)) | monospace
              | (strong ? semibold : weight(FontWeight::regular)) | fg(c) | text_align(al) | ellipsis | width(pct(100)))
            | width(w) | shrink(0)).build();
}

[[nodiscard]] inline Node dot(Tone c, float d = 8.0f) {
    return (box() | size(d, d) | radius(d / 2) | bg(c) | shrink(0)).build();
}

/// A titled panel. `aside` sits at the right end of the title line.
[[nodiscard]] inline Node card(std::string title, Tone accent, Node aside, Node body) {
    const Theme& t = th();
    return (v(h(node(dot(accent, 7)), node(txt(std::move(title), Tier::small, t.text_secondary, true)), spacer(), node(std::move(aside)))
                  | gap(8) | align(Align::center) | height(22) | width(pct(100)) | shrink(0),
              node(std::move(body)))
            | gap(10) | pad(12, 14, 14, 14) | bg(t.surface) | border(1, t.border) | radius(t.radius_medium)
            | min_size(0, 0) | clip).build();
}

/// "label ........ value"
[[nodiscard]] inline Node fact(std::string k, std::string val, std::optional<Tone> c = std::nullopt) {
    const Theme& t = th();
    return (h(node(txt(std::move(k), Tier::small, t.text_secondary)), spacer(),
              node(txt(std::move(val), Tier::small, c.value_or(t.text_primary), true)))
            | gap(10) | align(Align::center) | height(20) | width(pct(100))).build();
}

template <class M>
[[nodiscard]] inline Node push_button(std::string label, Tone c, bool filled, M msg) {
    const Theme& t = th();
    const Tone rest = filled ? c : mix(t.surface, c, 0.12f);
    return (h(node(txt(std::move(label), Tier::small, filled ? mayag::detail::contrasting_on(c, 4.5f) : t.readable(c), true)))
            | pad(6, 12) | center | radius(t.radius_small) | bg(rest) | hovered(bg(mix(rest, t.text_primary, 0.12f)))
            | pointer_cursor | on_click(std::move(msg))).build();
}

template <std::size_t N>
[[nodiscard]] inline std::vector<float> ring_values(const std::array<float, N>& a, int len) {
    const auto n = static_cast<std::ptrdiff_t>(std::clamp<int>(len, 0, static_cast<int>(N)));
    return {a.begin(), a.begin() + n};
}

}  // namespace rockbottom::gui
