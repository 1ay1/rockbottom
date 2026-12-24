#pragma once
// gui/widgets/charts.hpp — the live charts and the dial.
//
// A chart is one canvas node. Its curve passes through every sample and never
// beyond one (Steffen's monotone cubic): a smooth line that invented a peak
// would be a lie. Under it the fill thins toward the axis, around it the line
// glows, and at the left it dissolves, because older matters less.
//
// Give a chart a `name` and it can be pointed at: a crosshair marks the sample
// and a label says how long ago it was and what it read. Give it a `unit` and,
// when it is tall enough, it draws its scale.

#include "basics.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace rockbottom::gui {

struct Curve {
    std::vector<float> values;      // oldest first, one a sample
    Tone color{};
    bool fill = true;
    bool below = false;             // drawn downward from a centre line
    bool alarm = false;             // turns the warning colours as it nears the top
};

struct ChartSpec {
    std::vector<Curve> curves;      // later ones on top
    std::size_t capacity = 0;       // samples across, 0: the longest curve
    float max = 0;                  // top of the scale, 0: fit it
    float height = 100;             // all of it, its time axis included
    int   grid = 0;                 // guides, the top one at `max`
    float line = 2;
    float gamma = 1;                // 0.5: square root, for bursty rates
    float glow = 1;
    bool  head = true;              // a light on the newest sample
    std::string name = {};
    std::string (*unit)(float) = nullptr;
};

namespace chart_detail {
namespace td = mayag::dsl::telemetry_detail;

inline constexpr float kGutter = 42, kAxis = 18, kScaleFrom = 100;

struct Paint {
    ChartSpec spec;
    Tone surface{}, guide{}, faint{}, axis{}, mark{};
    std::array<Tone, 65> heat{};    // an alarm curve's colour by level; `calm` is the curve's own
    float max = 1;
    float area = 0.3f, halo = 1;
    float unit = g_unit;
    float period = sample_seconds();
    int   lit = -1;                 // the sample pointed at, counted back from the newest
    bool  mirrored = false;
};

/// One layer of a glow: how much wider than the line, and how strong.
struct Glow { float wide, much; };

/// Slopes for a cubic through `u` that never leaves the range of two neighbours.
inline std::vector<float> slopes(const std::vector<float>& u) {
    const std::size_t n = u.size();
    std::vector<float> m(n, 0.0f);
    if (n < 2) return m;
    for (std::size_t i = 1; i + 1 < n; ++i) {
        const float a = u[i] - u[i - 1], b = u[i + 1] - u[i];
        if (a * b > 0) m[i] = std::copysign(std::min({std::abs(a), std::abs(b), std::abs(a + b) * 0.25f}) * 2.0f, a);
    }
    m[0] = u[1] - u[0];
    m[n - 1] = u[n - 1] - u[n - 2];
    return m;
}
/// The curve at `s` samples from its first.
inline float along(const std::vector<float>& u, const std::vector<float>& m, float s) {
    const auto last = static_cast<float>(u.size() - 1);
    s = std::clamp(s, 0.0f, last);
    const auto i = std::min(static_cast<std::size_t>(s), u.size() - 2);
    const float t = s - static_cast<float>(i), t2 = t * t, t3 = t2 * t;
    const float y = (2 * t3 - 3 * t2 + 1) * u[i] + (t3 - 2 * t2 + t) * m[i] + (3 * t2 - 2 * t3) * u[i + 1] + (t3 - t2) * m[i + 1];
    return std::clamp(y, 0.0f, 1.0f);
}

/// Where values sit inside a plot `h` tall; the scale's labels use it too.
struct Frame { float base, span; };
inline Frame frame_of(const ChartSpec& p, bool mirrored, float h, float dpi) {
    const float room = (p.head ? 5.0f : p.line * 0.5f + 0.5f) * dpi;
    return mirrored ? Frame{h * 0.5f, h * 0.5f - room} : Frame{h - dpi, h - dpi - room};
}

inline void paint(DrawList& dl, const Rect& f, const void* user) {
    const auto& c = *static_cast<const Paint*>(user);
    const ChartSpec& p = c.spec;
    const float dpi = td::dpi_of(dl) * c.unit;
    // slices meet on whole pixels, so no seam shows between translucent ones
    const float x0 = std::round(f.origin.x), x1 = std::round(f.origin.x + f.size.x), w = x1 - x0;
    if (w <= 4 || f.size.y <= 4) return;
    std::size_t cap = std::max<std::size_t>(2, p.capacity);
    for (const auto& s : p.curves) cap = std::max(cap, s.values.size());
    const float dx = w / static_cast<float>(cap - 1), hair = std::max(1.0f, std::round(dpi * 0.75f)), lw = p.line * dpi;
    const Frame fr = frame_of(p, c.mirrored, f.size.y, dpi);
    const float base = std::round(f.origin.y + fr.base), span = fr.span;

    // guides: levels across, and a moment every so many seconds
    if (p.grid > 0) {
        const float whole = static_cast<float>(cap) * c.period;
        const int every = std::max(1, static_cast<int>(std::lround((whole <= 20 ? 5.0f : whole <= 60 ? 10.0f : whole <= 240 ? 30.0f : 120.0f) / c.period)));
        const float top = base - span, tall = c.mirrored ? 2 * span : span;
        for (int k = every; k < static_cast<int>(cap); k += every)
            dl.fill_rect(Rect{std::round(x1 - static_cast<float>(k) * dx), top, hair, tall}, c.faint);
        for (int i = 1; i <= p.grid; ++i) {
            const float y = span * static_cast<float>(i) / static_cast<float>(p.grid);
            dl.fill_rect(Rect{x0, std::round(base - y), w, hair}, c.guide);
            if (c.mirrored) dl.fill_rect(Rect{x0, std::round(base + y), w, hair}, c.guide);
        }
    }
    dl.fill_rect(Rect{x0, base, w, hair}, c.axis);

    // every curve, cut into slices a few pixels wide
    struct Slice { float x, y, level, show; };
    struct Cut { std::vector<Slice> at; std::vector<float> u; float crest = 0; };
    std::vector<Cut> cuts(p.curves.size());
    const float step = std::clamp(std::round(dx / 6), 2.0f, std::round(3 * dpi)), reach = std::min(56.0f * dpi, w * 0.25f);
    for (std::size_t q = 0; q < p.curves.size(); ++q) {
        const Curve& s = p.curves[q];
        Cut& cut = cuts[q];
        if (s.values.empty()) continue;
        cut.u.reserve(s.values.size());
        for (const float v : s.values) {
            const float r = std::clamp(v / c.max, 0.0f, 1.0f);
            cut.u.push_back(p.gamma == 1.0f ? r : std::pow(r, p.gamma));
            cut.crest = std::max(cut.crest, cut.u.back());
        }
        if (cut.u.size() < 2) continue;
        const auto m = slopes(cut.u);
        const float from = std::max(x0, std::round(x1 - static_cast<float>(cut.u.size() - 1) * dx));
        // finer where it fades in, or the steps show as stripes
        for (float x = from;; x = std::min(x + (x < from + reach ? std::max(1.0f, std::round(dpi)) : step), x1)) {
            const float level = along(cut.u, m, static_cast<float>(cut.u.size() - 1) - (x1 - x) / dx);
            const float in = std::clamp((x - from) / reach, 0.0f, 1.0f);
            cut.at.push_back({x, s.below ? base + level * span : base - level * span, level, in * in * (3 - 2 * in)});
            if (x >= x1) break;
        }
    }
    const auto tone = [&](const Curve& s, float level) {
        return s.alarm && level >= 0.75f ? c.heat[static_cast<std::size_t>(std::clamp(level, 0.0f, 1.0f) * 64)] : s.color;
    };

    // the glow, widest and faintest first; opaque, so its joints can't show
    static constexpr Glow kAround[] = {{15.0f, 0.035f}, {11.0f, 0.07f}, {7.5f, 0.12f}, {4.5f, 0.19f}};
    if (p.glow > 0 && c.halo > 0)
        for (const auto& [wide, much] : kAround)
            for (std::size_t q = 0; q < cuts.size(); ++q) {
                const auto& at = cuts[q].at;
                for (std::size_t i = 0; i + 1 < at.size();) {
                    // opaque means it would rub out the guides where it is faintest
                    if (at[i].show < 0.35f) { ++i; continue; }
                    const std::size_t j = std::min(i + 2, at.size() - 1);
                    dl.line({at[i].x, at[i].y}, {at[j].x, at[j].y}, lw + wide * p.glow * dpi,
                            mix(c.surface, tone(p.curves[q], std::max(at[i].level, at[j].level)), much * c.halo * (at[i].show - 0.35f) / 0.65f));
                    i = j;
                }
            }
    // fills: strongest at the curve's own crest, gone at the axis. The far end
    // keeps a trace of alpha, or the gradient would blend toward black.
    for (std::size_t q = 0; q < cuts.size(); ++q) {
        const Curve& s = p.curves[q];
        const auto& at = cuts[q].at;
        if (!s.fill || cuts[q].crest <= 0.001f) continue;
        const Vec2 crest{0, s.below ? base + cuts[q].crest * span : base - cuts[q].crest * span}, foot{0, base};
        for (std::size_t i = 0; i + 1 < at.size(); ++i) {
            const Slice &a = at[i], &b = at[i + 1];
            const float show = std::max(0.02f, (a.show + b.show) * 0.5f);
            if (a.level + b.level < 0.002f) continue;
            const Tone k = tone(s, std::max(a.level, b.level));
            dl.quad({a.x, a.y}, {b.x, b.y}, {b.x, base}, {a.x, base}, k.fade(c.area * show), k.fade(c.area * show * 0.06f), crest, foot);
        }
    }
    if (c.lit >= 0) {
        const float x = std::round(x1 - static_cast<float>(c.lit) * dx);
        dl.fill_rect(Rect{x - hair * 0.5f, base - span, hair, c.mirrored ? 2 * span : span}, c.mark);
    }
    for (std::size_t q = 0; q < cuts.size(); ++q) {
        const auto& at = cuts[q].at;
        for (std::size_t i = 0; i + 1 < at.size(); ++i) {
            const Slice &a = at[i], &b = at[i + 1];
            const Tone k = tone(p.curves[q], std::max(a.level, b.level));
            if (b.show >= 0.999f) { dl.line({a.x, a.y}, {b.x, b.y}, lw, k); continue; }
            // fading in: translucent, so whatever it lies on shows through;
            // slices rather than lines, whose round ends would overlap
            const float half = lw * 0.5f * std::min(3.0f, std::hypot(b.x - a.x, b.y - a.y) / std::max(1.0f, b.x - a.x));
            const Tone thin = k.fade(b.show);
            dl.quad({a.x, a.y - half}, {b.x, b.y - half}, {b.x, b.y + half}, {a.x, a.y + half}, thin);
        }
    }
    // the newest sample, and the one pointed at
    for (std::size_t q = 0; q < cuts.size(); ++q) {
        const Curve& s = p.curves[q];
        const auto& u = cuts[q].u;
        if (u.empty()) continue;
        const auto where = [&](std::size_t back) {
            const float y = u[u.size() - 1 - back] * span;
            return Vec2{x1 - static_cast<float>(back) * dx, s.below ? base + y : base - y};
        };
        if (p.head) {
            const Tone k = tone(s, u.back());
            const Vec2 e = where(0);
            const float r = std::min(12.0f, 6.0f * p.line) * dpi;
            Fill g;
            g.kind = FillKind::radial_gradient;
            g.stops[0] = {0.0f, k.fade(0.50f * c.halo)};
            g.stops[1] = {0.45f, k.fade(0.17f * c.halo)};
            g.stops[2] = {0.75f, k.fade(0.04f * c.halo)};
            g.stops[3] = {1.0f, k.fade(0.002f)};
            g.stop_count = 4;
            g.from = {0.5f, 0.5f};
            g.radius = 0.5f;
            if (c.halo > 0) dl.fill_gradient(Rect::centered(e, Vec2{r * 2, r * 2}), g, Corners{r});
            dl.circle(e, lw * 1.6f, k);
            dl.circle(e, lw * 0.7f, mix(k, colors::white, 0.80f));
        }
        if (c.lit >= 0 && static_cast<std::size_t>(c.lit) < u.size()) {
            const auto back = static_cast<std::size_t>(c.lit);
            const Vec2 e = where(back);
            dl.circle(e, 5.5f * dpi, c.surface);
            dl.circle(e, 4.0f * dpi, tone(s, u[u.size() - 1 - back]));
        }
    }
}

struct Dial {
    float fraction = 0, thick = 7, halo = 1, unit = g_unit;
    Tone  tone{}, track{}, surface{};
    bool  plain = false;            // the arc alone, at an icon's size
};

inline void paint_dial(DrawList& dl, const Rect& f, const void* user) {
    const auto& d = *static_cast<const Dial*>(user);
    const float dpi = td::dpi_of(dl) * d.unit, th_ = d.thick * dpi;
    const Vec2 c = f.center();
    const float r = std::min(f.size.x, f.size.y) * 0.5f - th_ * 0.5f - (d.plain ? 0.0f : 2 * dpi);
    if (r <= th_) return;
    // 270 degrees, open at the bottom
    constexpr float start = num::pi * 0.75f, sweep = num::pi * 1.5f;
    constexpr int kSteps = 60;
    const auto on = [&](float a, float at) { return Vec2{c.x + at * std::cos(a), c.y + at * std::sin(a)}; };
    const auto ring = [&](float share, float wide, auto color) {
        const int n = std::max(1, static_cast<int>(std::ceil(share * kSteps)));
        for (int i = 0; i < n; ++i) {
            const float a = static_cast<float>(i) / static_cast<float>(n), b = static_cast<float>(i + 1) / static_cast<float>(n);
            dl.line(on(start + sweep * share * a, r), on(start + sweep * share * b, r), wide, color(b));
        }
    };
    const float x = std::clamp(d.fraction, 0.0f, 1.0f);
    static constexpr Glow kAround[] = {{11.0f, 0.04f}, {8.0f, 0.08f}, {5.0f, 0.13f}, {2.5f, 0.20f}};
    if (x > 0.015f && d.halo > 0 && !d.plain)
        for (const auto& [wide, much] : kAround)
            ring(x, th_ + wide * dpi, [&](float k) { return mix(d.surface, d.tone, much * d.halo * k); });
    ring(1.0f, th_, [&](float) { return d.track; });
    // quarter marks, for judging a level at a glance
    for (int i = 0; i <= 4 && !d.plain; ++i) {
        const float a = start + sweep * static_cast<float>(i) / 4;
        dl.line(on(a, r - th_ * 0.5f - 4.5f * dpi), on(a, r - th_ * 0.5f - 2.5f * dpi), 1.25f * dpi, mix(d.track, d.tone, x >= static_cast<float>(i) / 4 - 0.001f ? 0.55f : 0.0f));
    }
    if (x <= 0) return;
    ring(x, th_, [&](float k) { return mix(d.surface, d.tone, 0.30f + 0.70f * k); });
    if (x < 0.015f || d.plain) return;
    const Vec2 e = on(start + sweep * x, r);
    dl.circle(e, th_ * 0.5f, mix(d.tone, colors::white, 0.15f));
    dl.circle(e, th_ * 0.24f, mix(d.tone, colors::white, 0.85f));
}

inline std::string ago(int samples) {
    if (samples <= 0) return "now";
    const int ms = samples * g_refresh.load(std::memory_order_relaxed), s = (ms + 500) / 1000;
    if (ms < 10000 && ms % 1000) return period_text(ms) + " ago";
    if (s < 60) return std::to_string(s) + " s ago";
    return std::to_string(s / 60) + " min" + (s % 60 ? " " + std::to_string(s % 60) + " s" : "") + " ago";
}

}  // namespace chart_detail

[[nodiscard]] inline std::string as_percent(float v) { return ui::fmt::pct(static_cast<double>(v)); }
[[nodiscard]] inline std::string as_degrees(float v) { return std::to_string(static_cast<int>(std::lround(v))) + "\u00b0"; }
[[nodiscard]] inline std::string as_rate(float v) { return humanize_rate(ByteRate{static_cast<double>(v)}); }

/// A top for a scale of bytes: a power of two, so the guides read "64K/s".
[[nodiscard]] inline float rate_top(float peak) { return std::max(16.0f * 1024.0f, std::exp2(std::ceil(std::log2(std::max(1.0f, peak))))); }

[[nodiscard]] inline Node chart(ChartSpec s) {
    namespace cd = chart_detail;
    const Theme& t = th();
    auto d = std::make_shared<cd::Paint>();
    d->surface = t.surface;
    d->guide = wash(t.text_primary, 0.065f);
    d->faint = wash(t.text_primary, 0.030f);
    d->axis = wash(t.text_primary, 0.13f);
    d->mark = wash(t.text_primary, 0.45f);
    // a big area needs less of its colour to weigh the same
    d->area = (worn().dark() ? 0.34f : 0.40f) * (s.height > 200 ? 0.75f : 1.0f);
    d->halo = worn().dark() ? 1.0f : 0.45f;
    std::size_t cap = std::max<std::size_t>(2, s.capacity);
    float top = s.max;
    for (const auto& c : s.curves) {
        cap = std::max(cap, c.values.size());
        d->mirrored = d->mirrored || c.below;
        if (s.max <= 0) for (const float v : c.values) top = std::max(top, v * 1.12f);
        if (c.alarm) for (std::size_t i = 0; i < d->heat.size(); ++i) d->heat[i] = load_tone(t, c.color, static_cast<float>(i) / 64.0f);
    }
    d->max = top > 0 ? top : 1.0f;

    std::size_t n = 0;   // samples there are to point at
    for (const auto& c : s.curves) n = std::max(n, c.values.size());
    if (!s.name.empty())
        for (std::size_t i = 0; i < n; ++i)
            if (ctx().hovered(node_id(s.name, i))) d->lit = static_cast<int>(i);

    const bool scale = s.unit && s.grid > 0 && s.height >= cd::kScaleFrom;
    const float plot = scale ? s.height - cd::kAxis : s.height;
    const int   lit = d->lit, grid = s.grid;
    const bool  mirrored = d->mirrored;
    const cd::Frame fr = cd::frame_of(s, mirrored, plot, 1.0f);

    std::vector<Node> layers;
    std::vector<Node> says;
    if (lit >= 0 && s.unit) {
        says.push_back(txt(cd::ago(lit), Tier::fine, t.text_secondary));
        for (const auto& c : s.curves)
            if (static_cast<std::size_t>(lit) < c.values.size())
                says.push_back((h(node(dot(c.color, 7)), node(txt(s.unit(c.values[c.values.size() - 1 - static_cast<std::size_t>(lit)]), Tier::small, t.text_primary, true)))
                                | gap(5) | align(Align::center) | shrink(0)).build());
    }
    const auto unit = s.unit;
    const float gamma = s.gamma, tall = s.height, most = d->max;
    const std::string name = s.name;
    d->spec = std::move(s);
    layers.push_back((z(cd::td::fill_canvas<cd::Paint>(&cd::paint, d)) | width(pct(100)) | height(plot)).build());
    if (!says.empty()) {
        // beside the crosshair, on whichever side has room
        const float at = 100.0f * (1.0f - static_cast<float>(lit) / static_cast<float>(cap - 1));
        Node pill = (h(std::move(says)) | gap(10) | align(Align::center) | height(26) | pad(0, 10) | radius(t.capsule(26)) | shrink(0)
                     | bg(wash(t.text_primary, 0.13f)) | border(t.stroke(1), wash(t.text_primary, 0.26f))).build();
        layers.push_back(at < 50 ? (h(box() | width(pct(at)) | shrink(0), node(std::move(pill))) | gap(10) | width(pct(100)) | pad(2, 0)).build()
                                 : (h(spacer(), node(std::move(pill)), box() | width(pct(100 - at)) | shrink(0)) | gap(10) | width(pct(100)) | pad(2, 0)).build());
    }
    if (!name.empty() && n > 0) {
        // one strip per sample, centred on it, over everything else
        const float each = 100.0f / static_cast<float>(cap - 1);
        std::vector<Node> strips;
        strips.push_back((box() | width(pct(std::max(0.0f, each * (static_cast<float>(cap - n) - 0.5f)))) | shrink(0)).build());
        for (std::size_t back = n; back-- > 0;)
            strips.push_back((box() | width(pct(back == 0 || back == cap - 1 ? each * 0.5f : each)) | height(plot) | shrink(0) | id_of(name, back)).build());
        layers.push_back((h(std::move(strips)) | width(pct(100)) | height(plot) | clip).build());
    }
    Node body = (z(std::move(layers)) | width(pct(100)) | height(plot)).build();
    if (!scale) return body;

    // the scale at the left, time below
    std::vector<Node> marks;
    const auto mark = [&](float y, float v) {
        marks.push_back((h(node(txt(unit(v), Tier::fine, t.text_disabled))) | justify(Justify::end) | align(Align::center) | size(cd::kGutter - 8, 14)
                         | absolute(0.0f, std::clamp(y - 7.0f, -4.0f, plot - 9.0f))).build());
    };
    for (int i = mirrored ? 1 : 0; i <= grid; ++i) {
        const float at = static_cast<float>(i) / static_cast<float>(grid), v = most * std::pow(at, 1.0f / gamma);
        mark(fr.base - at * fr.span, v);
        if (mirrored) mark(fr.base + at * fr.span, v);
    }
    const int secs = static_cast<int>(cap);
    return (v(h(z(std::move(marks)) | width(cd::kGutter) | height(plot) | shrink(0), h(node(std::move(body))) | grow(1) | width(0) | min_size(0, 0)) | width(pct(100)) | height(plot),
              h(node(txt(cd::ago(secs), Tier::fine, t.text_disabled)), spacer(), node(txt(cd::ago(secs / 2), Tier::fine, t.text_disabled)), spacer(), node(txt("now", Tier::fine, t.text_disabled)))
                  | align(Align::end) | width(pct(100)) | height(cd::kAxis) | pad(0, 0, 0, cd::kGutter))
            | width(pct(100)) | height(tall)).build();
}

/// A trend in a row's height: nothing but the curve.
[[nodiscard]] inline Node trend(std::vector<float> values, Tone tone, float tall, std::size_t capacity, float max = 0, bool lively = false, bool alarm = false) {
    ChartSpec s;
    s.curves.push_back({std::move(values), tone, true, false, alarm});
    s.capacity = capacity;
    s.max = max;
    s.height = tall;
    s.line = lively ? 1.75f : 1.5f;
    s.glow = lively ? 0.55f : 0.0f;
    s.head = lively;
    return chart(std::move(s));
}

/// A level on a 270-degree dial, `inside` at its middle.
[[nodiscard]] inline Node dial(float fraction, Tone tone, float d, float thick, Node inside) {
    namespace cd = chart_detail;
    const Theme& t = th();
    auto p = std::make_shared<cd::Dial>();
    p->fraction = fraction;
    p->thick = thick;
    p->tone = tone;
    p->surface = t.surface;
    p->track = wash(t.text_primary, 0.08f);
    p->halo = worn().dark() ? 1.0f : 0.4f;
    return (z(cd::td::fill_canvas<cd::Dial>(&cd::paint_dial, p), v(node(std::move(inside))) | center | width(pct(100)) | height(pct(100)))
            | size(d, d) | shrink(0)).build();
}

/// The same dial at an icon's size.
[[nodiscard]] inline Node small_dial(float fraction, Tone tone, float d, float thick) {
    namespace cd = chart_detail;
    const Theme& t = th();
    auto p = std::make_shared<cd::Dial>();
    p->fraction = fraction;
    p->thick = thick;
    p->tone = tone;
    p->surface = t.background;
    p->track = mix(t.background, t.text_primary, 0.15f);
    p->plain = true;
    return (z(cd::td::fill_canvas<cd::Dial>(&cd::paint_dial, p)) | size(d, d) | shrink(0)).build();
}

}  // namespace rockbottom::gui
