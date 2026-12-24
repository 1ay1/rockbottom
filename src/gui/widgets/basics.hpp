#pragma once
// gui/widgets/basics.hpp — the few pieces every panel is made of. Panels,
// buttons and rows take their shape from the theme's widget sheet, so a theme
// changes corners, outlines and shadows as well as colours.

#include "../../model/readings.hpp"
#include "../look.hpp"

#include <mayag/widget/button.hpp>
#include <mayag/widget/icons.hpp>
#include <mayag/widget/sheet.hpp>
#include <mayag/widget/telemetry.hpp>

#include <atomic>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rockbottom::gui {

using namespace mayag;
using namespace mayag::dsl;

using Tone = Color<Srgb>;

/// Memory in use as the system's own monitor counts it. macOS reports the
/// three parts, and their sum is what the Memory page's bar adds up to;
/// elsewhere the sampler's figure stands.
[[nodiscard]] inline std::uint64_t memory_in_use(const MemInfo& m) {
    const std::uint64_t parts = m.app.value + m.wired.value + m.compressed.value;
    return parts ? std::min(parts, m.total.value) : m.used.value;
}
[[nodiscard]] inline double memory_share(const MemInfo& m) {
    return m.total.value ? static_cast<double>(memory_in_use(m)) / static_cast<double>(m.total.value) : 0.0;
}

// ── size ────────────────────────────────────────────────────────────────
//
// Everything here is laid out in design units, and this is the one place they
// become pixels: the modifiers below stand in front of mayag's own. So text,
// spacing, charts and the widths a layout switches at all grow together, and
// no widget has to know how large the window is.

inline float g_unit = 1.0f;   // pixels to a unit; Pages::draw sets it for the window

/// Milliseconds between samples. The sampling thread goes by it, and whatever
/// says how long ago a sample was.
inline std::atomic<int> g_refresh{1000};
[[nodiscard]] inline float sample_seconds() { return static_cast<float>(g_refresh.load(std::memory_order_relaxed)) / 1000.0f; }
/// "0.25 s", "1 s"
[[nodiscard]] inline std::string period_text(int ms) {
    std::string s = std::to_string(ms / 1000);
    if (ms % 1000) { s += "." + std::to_string(1000 + ms % 1000).substr(1); while (s.back() == '0') s.pop_back(); }
    return s + " s";
}
[[nodiscard]] inline float to_px(float v) { return v * g_unit; }

/// The unit for a window: larger on a large one, though less than in
/// proportion, since a big screen is also for seeing more. `zoom` is the
/// user's own. Never so large that the smallest layout wouldn't fit.
[[nodiscard]] inline float unit_for(Vec2 window, float zoom) {
    const float room = std::min(window.x / 1440.0f, window.y / 900.0f);
    const float own = std::round(std::clamp(1.0f + 0.6f * (room - 1.0f), 1.0f, 1.6f) * 20.0f) / 20.0f;   // in steps, so a drag doesn't shimmer
    return std::max(0.7f, std::min({own * zoom, window.x / 440.0f, window.y / 380.0f}));
}

[[nodiscard]] inline auto gap(float v) { return dsl::gap(to_px(v)); }
[[nodiscard]] inline auto pad(float all) { return dsl::pad(to_px(all)); }
[[nodiscard]] inline auto pad(float y, float x) { return dsl::pad(to_px(y), to_px(x)); }
[[nodiscard]] inline auto pad(float t, float r, float b, float l) { return dsl::pad(to_px(t), to_px(r), to_px(b), to_px(l)); }
[[nodiscard]] inline auto margin(float y, float x) { return dsl::margin(to_px(y), to_px(x)); }
[[nodiscard]] inline auto margin(float t, float r, float b, float l) { return dsl::margin(to_px(t), to_px(r), to_px(b), to_px(l)); }
[[nodiscard]] inline auto width(float v) { return dsl::width(to_px(v)); }
[[nodiscard]] inline auto width(Length l) { return dsl::width(l); }
[[nodiscard]] inline auto height(float v) { return dsl::height(to_px(v)); }
[[nodiscard]] inline auto height(Length l) { return dsl::height(l); }
[[nodiscard]] inline auto size(float w, float h_) { return dsl::size(to_px(w), to_px(h_)); }
[[nodiscard]] inline auto min_size(float w, float h_) { return dsl::min_size(to_px(w), to_px(h_)); }
[[nodiscard]] inline auto max_size(float w, float h_) { return dsl::max_size(to_px(w), to_px(h_)); }
[[nodiscard]] inline auto absolute(float x, float y) { return dsl::absolute(to_px(x), to_px(y)); }
[[nodiscard]] inline auto radius(float r) { return dsl::radius(to_px(r)); }
[[nodiscard]] inline auto translate(float x, float y) { return dsl::translate(to_px(x), to_px(y)); }
[[nodiscard]] inline auto font(float v) { return dsl::font(to_px(v)); }
[[nodiscard]] inline Node glyph(Icon i, float d, Tone c) { return icon_node(i, to_px(d), c); }

[[nodiscard]] inline const Theme& th() { return ctx().theme; }

/// A panel's colour with a hint of `c` in it. Opaque on purpose: a translucent
/// fill blends in linear light, where a few percent over near-black is loud.
[[nodiscard]] inline Tone wash(Tone c, float amount) { return mix(th().surface, c, amount); }

/// One line of interface text; cut with an ellipsis when it doesn't fit.
[[nodiscard]] inline Node txt(std::string s, Tier tier, Tone c, bool strong = false) {
    return (text_owned(std::move(s)) | font(th().type(tier)) | (strong ? semibold : weight(FontWeight::regular))
            | fg(c) | ellipsis | min_size(0, 0)).build();
}

/// Text that wraps, to at most `lines`: for sentences, which mean nothing cut short.
[[nodiscard]] inline Node para(std::string s, Tier tier, Tone c, bool strong = false, int lines = 3) {
    return (text_owned(std::move(s)) | font(th().type(tier)) | (strong ? semibold : weight(FontWeight::regular))
            | fg(c) | clamp_lines(lines) | width(pct(100)) | min_size(0, 0)).build();
}

/// How many of `n` things to put in a row `w` wide when each needs `least`:
/// as many as fit, but no last row left nearly empty.
[[nodiscard]] inline int per_row(float w, std::size_t n, float least, float air) {
    const int all = std::max(1, static_cast<int>(n)), fit = std::clamp(static_cast<int>((w + air) / (least + air)), 1, all);
    const int rows = (all + fit - 1) / fit;
    return (all + rows - 1) / rows;
}

/// A line that takes the room left in its row, and no more. A column, because
/// a column gives its child a width, and that is what an ellipsis needs.
[[nodiscard]] inline Node filling(Node n) { return (v(node(std::move(n))) | grow(1) | width(0) | min_size(0, 0) | clip).build(); }

/// A figure in a column of fixed width: monospaced, so digits line up.
[[nodiscard]] inline Node num_cell(std::string s, float w, Tone c, bool strong = false, TextAlign al = TextAlign::right) {
    return (h(text_owned(std::move(s)) | font(th().type(Tier::small)) | monospace
              | (strong ? semibold : weight(FontWeight::regular)) | fg(c) | text_align(al) | ellipsis | width(pct(100)))
            | width(w) | shrink(0)).build();
}

[[nodiscard]] inline Node dot(Tone c, float d = 8.0f) {
    return (box() | size(d, d) | radius(d / 2) | bg(c) | shrink(0)).build();
}

[[nodiscard]] inline Node nothing() { return box().build(); }

// ── panels ──────────────────────────────────────────────────────────────

inline constexpr float kCardHead = 24;

[[nodiscard]] inline float card_pad() { return th().spaced(14); }
/// The height of a card beyond its body, and what its sides take from its width.
[[nodiscard]] inline float card_extra() { return 2 * card_pad() + kCardHead + th().spaced(10); }
[[nodiscard]] inline float card_sides() { return 2 * card_pad(); }   // a border is drawn inside, and takes no room

/// The theme's own panel around `inside`, `tall` high (0: as high as it needs).
[[nodiscard]] inline Node panel_around(Node inside, float tall = 0, std::optional<Tone> lights = std::nullopt) {
    const Theme& t = th();
    auto p = v(node(std::move(inside))) | surface_caps | with_look(sheet_of(t).card, t) | gap(0) | pad(card_pad())
           | width(pct(100)) | min_size(0, 0) | grow(1)   // beside a taller card, as tall as that one
           | inner_shadow(0.0f, colors::white.fade(worn().dark() && worn().light > 0 ? 0.07f : 0.0f), {0.0f, 1.0f});   // light catches the top edge
    // charts fade into the panel's colour, which needs glass to be nearly solid
    if (lights) {   // with the group it is in, while that is pointed at
        const Tone c = *lights, face = is_glass(t) ? t.surface.fade(0.80f) : t.surface;
        auto lit = std::move(p) | bg(face) | group_hovered(border_color(mix(t.border, c, 0.75f)), bg(is_glass(t) ? mix(t.surface, c, 0.10f).fade(0.86f) : mix(t.surface, c, 0.07f)),
                                                           shadow(to_px(12), c.fade(worn().dark() ? 0.26f : 0.20f), {0.0f, 0.0f}))
                   | transition(var::motion_ui, transition_props::color);
        return tall > 0 ? (std::move(lit) | height(tall)).build() : std::move(lit).build();
    }
    if (is_glass(t)) return tall > 0 ? (std::move(p) | bg(t.surface.fade(0.80f)) | height(tall)).build() : (std::move(p) | bg(t.surface.fade(0.80f))).build();
    return tall > 0 ? (std::move(p) | height(tall)).build() : std::move(p).build();
}

/// A titled panel. `aside` sits at the right end of the title line.
[[nodiscard]] inline Node card(std::string title, Tone accent, Node aside, Node body, float tall = 0) {
    const Theme& t = th();
    return panel_around((v(h(node(dot(accent, 7)), node(txt(std::move(title), Tier::body, t.text_primary, true)), spacer(), node(std::move(aside)))
                               | gap(8) | align(Align::center) | height(kCardHead) | width(pct(100)) | shrink(0),
                           node(std::move(body)))
                         | gap(t.spaced(10)) | width(pct(100)) | min_size(0, 0)).build(), tall);
}

// ── facts ───────────────────────────────────────────────────────────────

inline constexpr float kFact = 22;

/// "label ........ value"
[[nodiscard]] inline Node fact(std::string k, std::string val, std::optional<Tone> c = std::nullopt) {
    const Theme& t = th();
    // a long value gives way too, but the name keeps enough to be read
    return (h(v(node(txt(std::move(k), Tier::small, t.text_secondary))) | grow(1) | width(0) | min_size(val.empty() ? 0.0f : 64.0f, 0) | clip,
              v(node(txt(std::move(val), Tier::small, c.value_or(t.text_primary), true))) | shrink(1) | min_size(0, 0))
            | gap(10) | align(Align::center) | height(kFact) | width(pct(100))).build();
}

inline constexpr float kFigures = 38;

struct Figure { std::string name, value; std::optional<Tone> tone = std::nullopt; };
/// Figures side by side in `w`, each under its name, on as many lines as it takes.
[[nodiscard]] inline Node figures(std::vector<Figure> list, float w) {
    const Theme& t = th();
    const auto per = static_cast<std::size_t>(per_row(w, list.size(), 84, 12));
    std::vector<Node> lines;
    for (std::size_t i = 0; i < list.size(); i += per) {
        std::vector<Node> out;
        for (std::size_t k = i; k < i + per; ++k) {
            if (k >= list.size()) { out.push_back((box() | grow(1) | width(0)).build()); continue; }   // keeps the columns lined up
            Figure& f = list[k];
            out.push_back((v(node(txt(std::move(f.name), Tier::fine, t.text_secondary)),
                             node(txt(std::move(f.value), Tier::body, f.tone.value_or(t.text_primary), true)))
                           | gap(2) | grow(1) | width(0) | min_size(0, 0)).build());
        }
        lines.push_back((h(std::move(out)) | gap(12) | height(kFigures) | width(pct(100))).build());
    }
    return (v(std::move(lines)) | gap(8) | width(pct(100))).build();
}

// ── things to press ─────────────────────────────────────────────────────

template <class M>
[[nodiscard]] inline Node action(std::string label, ButtonVariant kind, M msg) {
    const Theme& t = th();
    return (h(text_owned(std::move(label)) | font(t.type(Tier::small)) | semibold)
            | center | surface_caps | with_look(mayag::dsl::detail::button_look(t, kind), t) | pad(t.spaced(6), t.spaced(13))
            | pointer_cursor | role(a11y::Role::button) | on_click(std::move(msg))).build();
}

/// A small switch: lit while `on`.
template <class M>
[[nodiscard]] inline Node chip(std::string label, bool on, M msg) {
    const Theme& t = th();
    const Tone rest = on ? wash(t.accent, 0.22f) : wash(t.text_primary, 0.05f);
    return (h(node(txt(std::move(label), Tier::small, on ? t.text_primary : t.text_secondary, on)))
            | center | height(26) | pad(0, 11) | radius(t.capsule(26)) | bg(rest) | border(t.stroke(1), on ? wash(t.accent, 0.60f) : t.border)
            | hovered(bg(mix(rest, t.text_primary, 0.08f))) | shrink(0) | pointer_cursor | on_click(std::move(msg))).build();
}

template <class M>
[[nodiscard]] inline Node close_button(M msg) {
    const Theme& t = th();
    return (h(node(glyph(Icon::close, 14, t.text_secondary))) | size(26, 26) | center | radius(t.radius_small) | shrink(0)
            | hovered(bg(wash(t.text_primary, 0.10f))) | pointer_cursor | label("Close") | on_click(std::move(msg))).build();
}

/// A button that is only a picture; `name` and `key` say what it does when pointed at.
template <class M>
[[nodiscard]] inline Node picture_button(Node picture, const char* name, const char* key, M msg, bool on = false, float d = 28) {
    const Theme& t = th();
    return (h(node(std::move(picture))) | size(d, d) | center | radius(t.rounded(6)) | shrink(0) | bg(on ? wash(t.accent, 0.22f) : t.surface.fade(0.0f))
            | hovered(bg(wash(t.text_primary, 0.12f))) | pointer_cursor | role(a11y::Role::button) | label(name) | tooltip(name, key ? key : "") | on_click(std::move(msg))).build();
}
template <class M>
[[nodiscard]] inline Node icon_button(Icon i, const char* name, const char* key, M msg, bool on = false, float d = 28) {
    const Theme& t = th();
    return picture_button(glyph(i, d * 0.52f, on ? t.readable(t.accent, 3.0f) : t.text_secondary), name, key, std::move(msg), on, d);
}

/// Two bars, or the triangle that undoes them.
[[nodiscard]] inline Node pause_mark(bool paused, float d, Tone c) {
    if (paused) return glyph(Icon::chevron_right, d, c);
    const auto bar = [&] { return box() | size(d * 0.20f, d * 0.72f) | radius(1) | bg(c) | shrink(0); };
    return (h(bar(), bar()) | gap(d * 0.20f) | center | size(d, d) | shrink(0)).build();
}

/// A button that names the key doing the same, where there is room for it.
/// `ink`: its words in another colour, for the harsher of two choices.
template <class M>
[[nodiscard]] inline Node deed(std::string name, const char* key, ButtonVariant kind, M msg, std::optional<Tone> ink = std::nullopt) {
    const Theme& t = th();
    std::vector<Node> in;
    if (ink) in.push_back((text_owned(std::move(name)) | font(t.type(Tier::small)) | semibold | fg(*ink) | shrink(0)).build());
    else in.push_back((text_owned(std::move(name)) | font(t.type(Tier::small)) | semibold | shrink(0)).build());
    if (key) in.push_back((text_owned(std::string(key)) | font(t.type(Tier::fine)) | opacity(0.8f) | shrink(0)).build());
    return (h(std::move(in)) | gap(7) | center | surface_caps | with_look(mayag::dsl::detail::button_look(t, kind), t) | pad(t.spaced(6), t.spaced(key ? 11 : 13)) | shrink(0)
            | pointer_cursor | role(a11y::Role::button) | on_click(std::move(msg))).build();
}

/// A word on a tint of its own colour.
[[nodiscard]] inline Node pill(std::string s, Tone c) {
    const Tone ground = wash(c, 0.18f);
    return (h(node(txt(std::move(s), Tier::fine, legible(c, ground, 4.5f), true))) | center | height(18) | pad(0, 7) | radius(9) | bg(ground) | shrink(0)).build();
}

[[nodiscard]] inline Node tick_mark(bool on) {
    const Theme& t = th();
    return (h(node(on ? glyph(Icon::check, 11, legible(t.background, t.accent, 4.5f)) : nothing())) | size(15, 15) | center | radius(t.rounded(4)) | shrink(0)
            | bg(on ? t.accent : t.surface) | border(t.stroke(1.5f), on ? t.accent : t.text_disabled)).build();
}

[[nodiscard]] inline Node key_cap(std::string s) {
    const Theme& t = th();
    return (h(node(txt(std::move(s), Tier::fine, t.text_primary, true))) | center | min_size(24, 20) | pad(2, 7) | radius(t.rounded(4))
            | bg(wash(t.text_primary, 0.07f)) | border(t.stroke(1), t.border_strong) | shrink(0)).build();
}

// ── lists ───────────────────────────────────────────────────────────────

inline constexpr float kRow = 28;

/// A row that can be pressed. `kind` and `id` name it: give each list on a page
/// a kind of its own, or the same process in two of them lights up twice.
template <class M>
[[nodiscard]] inline Node press_row(std::vector<Node> cells, const char* kind, std::size_t id, M msg, bool on = false) {
    const Theme& t = th();
    return (h(std::move(cells)) | gap(10) | align(Align::center) | height(kRow) | pad(0, 8) | width(pct(100)) | shrink(0) | radius(t.rounded(5))
            | bg(on ? wash(t.accent, 0.22f) : t.surface.fade(0.0f)) | hovered(bg(on ? wash(t.accent, 0.28f) : wash(t.text_primary, 0.06f)))
            | pointer_cursor | id_of(kind, id) | on_click(std::move(msg))).build();
}

/// One entry of a "who uses most" list: a bar against the largest, and up to
/// two figures.
struct Ranked {
    int         pid = 0;
    std::string name;
    float       share = 0;
    Tone        tone{};
    std::string figure, second = {};
    std::string about = {};   // beside the name, what tells it from others of that name
};
template <class Pick>
[[nodiscard]] inline Node ranking(const std::vector<Ranked>& list, const char* kind, Pick pick, const char* none = "Nothing right now") {
    const Theme& t = th();
    if (list.empty()) return (h(node(txt(none, Tier::small, t.text_disabled))) | height(kRow) | align(Align::center) | pad(0, 8)).build();
    std::vector<Node> rows;
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Ranked& r = list[i];
        std::vector<Node> cells;
        Node name = txt(r.name.empty() ? "?" : r.name, Tier::small, t.text_primary, true);
        if (r.about.empty() || r.name.size() > 20) cells.push_back(filling(std::move(name)));
        else cells.push_back((h((h(node(std::move(name))) | shrink(0)).build(), filling(txt(r.about, Tier::small, t.text_disabled)))
                              | gap(7) | align(Align::center) | grow(1) | width(0) | min_size(0, 0) | clip).build());
        cells.push_back((h(node(meter(t, r.share, {.height = to_px(5), .tone = r.tone, .glow = false, .ramp = {}}))) | width(pct(r.second.empty() ? 30.0f : 22.0f)) | shrink(0)).build());
        cells.push_back(num_cell(r.figure, 66, t.text_primary, true));
        if (!r.second.empty()) cells.push_back(num_cell(r.second, 66, t.text_secondary));
        rows.push_back(press_row(std::move(cells), kind, static_cast<std::size_t>(r.pid), pick(r.pid)));
    }
    return (v(std::move(rows)) | width(pct(100))).build();
}

/// A heading inside a panel.
[[nodiscard]] inline Node subhead(std::string s, std::string aside = {}) {
    const Theme& t = th();
    return (h(node(txt(std::move(s), Tier::small, t.text_primary, true)), spacer(), node(txt(std::move(aside), Tier::fine, t.text_disabled)))
            | align(Align::center) | height(20) | width(pct(100)) | margin(6, 0, 0, 0) | shrink(0)).build();
}

// ── readings ────────────────────────────────────────────────────────────

[[nodiscard]] inline Tone level_tone(const Theme& t, Health l) {
    // busy isn't bad: the CPU's colour, since a theme's accent may well be red
    return l == Health::Calm ? t.success : l == Health::Busy ? hues(t).cpu : l == Health::Stressed ? t.warning : t.danger;
}

/// A finding: how serious, what, and why. On one line, or `stacked` with the
/// why below, both wrapping, where one line would cut it short.
[[nodiscard]] inline Node finding(const model::Reading& r, bool stacked = false) {
    const Theme& t = th();
    const Icon icon = r.level == Health::Calm ? Icon::check : r.level == Health::Busy ? Icon::info : Icon::triangle_alert;
    if (stacked) {
        std::vector<Node> says;
        says.push_back(para(r.text, Tier::small, t.text_primary, true, 2));
        if (!r.detail.empty()) says.push_back(para(r.detail, Tier::small, t.text_secondary, false, 2));
        return (h((h(node(glyph(icon, 14, t.readable(level_tone(t, r.level), 3.0f)))) | pad(1, 0, 0, 0) | shrink(0)).build(),
                  (v(std::move(says)) | gap(1) | grow(1) | width(0) | min_size(0, 0)).build())
                | gap(8) | align(Align::start) | pad(2, 0) | width(pct(100)) | shrink(0)).build();
    }
    return (h(node(glyph(icon, 14, t.readable(level_tone(t, r.level), 3.0f))),
              h(node(txt(r.text, Tier::small, t.text_primary, true))) | shrink(0), node(filling(txt(r.detail, Tier::small, t.text_secondary))))
            | gap(8) | align(Align::center) | height(22) | width(pct(100)) | shrink(0)).build();
}

/// A panel lit from its left edge in `tone`, `tall` high (0: as high as it needs).
[[nodiscard]] inline Node lit_panel(Node inside, Tone tone, float amount, float pad_y, float pad_x, float tall = 0) {
    const Theme& t = th();
    auto p = h(node(std::move(inside))) | surface_caps | with_look(sheet_of(t).card, t) | gap(0) | pad(pad_y, pad_x) | width(pct(100)) | shrink(0) | align(Align::center)
            | linear_gradient(wash(tone, amount), wash(tone, amount * 0.12f), {0.0f, 0.0f}, {0.75f, 0.0f}) | border_color(mix(t.border, tone, 0.38f))
            | inner_shadow(0.0f, colors::white.fade(worn().dark() && worn().light > 0 ? 0.07f : 0.0f), {0.0f, 1.0f});
    return tall > 0 ? (std::move(p) | height(tall)).build() : std::move(p).build();
}

inline constexpr float kHero = 104;

/// The head of a page `w` wide: its one number, large, and what it means.
/// `side` is a few figures for the right end, such as who is responsible;
/// they are left out where there is no room for them.
[[nodiscard]] inline Node hero(float w, std::string name, std::string big, std::string under, Tone tone, const model::Readings& r, std::vector<Figure> side = {}) {
    const Theme& t = th();
    if (w <= 820) side.clear();
    const bool narrow = w < 560;
    // what is left for the findings, between the number and the figures
    const float room = w - 40 - 190 - 45 - (side.empty() ? 0.0f : 22 + 160 * static_cast<float>(side.size()) - 16);
    const bool stacked = narrow || room < 400;
    std::vector<Node> lines;
    for (std::size_t i = 0; i < r.size() && i < (stacked && !narrow ? 2u : 3u); ++i) lines.push_back(finding(r[i], stacked));
    if (narrow) {
        Node figure = (text_owned(std::move(big)) | font(t.type(Tier::display) * 1.25f) | bold | fg(legible(tone, wash(tone, 0.20f), 3.2f)) | shrink(0)).build();
        return lit_panel((v(node(txt(std::move(name), Tier::small, t.text_secondary, true)),
                            h(node(std::move(figure)), node(filling(txt(std::move(under), Tier::small, t.text_secondary)))) | gap(12) | align(Align::center) | width(pct(100)),
                            v(std::move(lines)) | gap(4) | width(pct(100)) | margin(6, 0, 0, 0))
                          | gap(2) | width(pct(100))).build(), tone, 0.20f, 14, 16);
    }
    std::vector<Node> ends;
    for (auto& f : side)
        ends.push_back((v(node(txt(std::move(f.name), Tier::fine, t.text_secondary)), node(txt(std::move(f.value), Tier::large, f.tone.value_or(t.text_primary), true)))
                        | gap(3) | width(144) | shrink(0)).build());
    return lit_panel((h(v(node(txt(std::move(name), Tier::small, t.text_secondary, true)),
                          node((text_owned(std::move(big)) | font(t.type(Tier::display) * 1.25f) | bold | fg(legible(tone, wash(tone, 0.20f), 3.2f)) | ellipsis).build()),
                          node(txt(std::move(under), Tier::small, t.text_secondary)))
                            | gap(2) | width(190) | shrink(0),
                        box() | size(1, 56) | bg(mix(t.border, tone, 0.30f)) | shrink(0),
                        v(std::move(lines)) | gap(4) | grow(1) | width(0) | min_size(0, 0),
                        h(std::move(ends)) | gap(16) | shrink(0))
                      | gap(22) | align(Align::center) | width(pct(100))).build(),
                     tone, 0.20f, 0, 20, kHero);
}

template <std::size_t N>
[[nodiscard]] inline std::vector<float> ring_values(const std::array<float, N>& a, int len) {
    const auto n = static_cast<std::ptrdiff_t>(std::clamp<int>(len, 0, static_cast<int>(N)));
    return {a.begin(), a.begin() + n};
}

}  // namespace rockbottom::gui
