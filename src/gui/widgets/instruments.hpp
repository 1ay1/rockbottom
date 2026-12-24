#pragma once
// gui/widgets/instruments.hpp — metric cards, live charts, and the core matrix.

#include "../../core/metrics.hpp"
#include "../../core/os_terms.hpp"
#include "../../model/fmt.hpp"
#include "basics.hpp"
#include "charts.hpp"

namespace rockbottom::gui {

struct Metric {
    const char*        name;
    double             frac;        // the dial
    std::string        main, note;  // the two lines beside it
    Tone               tone;        // while calm
    bool               alarms;      // a high level is bad news
    const std::vector<float>* trend;
    float              top;         // top of the trend's scale, 0: fit it
};

inline constexpr float kDial = 72;
/// `brief` leaves the trend out, for when the cards take two rows.
[[nodiscard]] inline float metric_height(bool brief = false) { return 2 * card_pad() + (brief ? 60 : kDial + 8 + 26); }

/// One subject at a glance: a dial, what it means, and the last two minutes.
/// Pressing it goes where the detail is.
template <class M>
[[nodiscard]] inline Node metric_card(const Metric& k, std::size_t capacity, bool brief, M go) {
    const Theme& t = th();
    const auto f = static_cast<float>(k.frac);
    const Tone tone = k.alarms ? load_tone(t, k.tone, f) : k.tone;
    const float d = brief ? 60 : kDial, figure = std::min(t.type(Tier::body) * 1.14f, 17.0f) * d / kDial;   // "100%" has to clear the ring
    std::vector<Node> parts;
    parts.push_back((h(node(dial(f, tone, d, brief ? 5.5f : 6.5f, (text_owned(ui::fmt::pct(k.frac)) | font(figure) | bold | fg(t.text_primary)).build())),
                       v(node(txt(k.name, Tier::small, t.text_secondary, true)), node(txt(k.main, Tier::body, t.text_primary, true)),
                         node(txt(k.note, Tier::fine, t.text_disabled))) | gap(2) | grow(1) | width(0) | min_size(0, 0))
                         | gap(brief ? 10 : 12) | align(Align::center) | width(pct(100)) | height(d)).build());
    if (!brief) parts.push_back(trend(*k.trend, k.alarms && k.top > 0 ? k.tone : tone, 26, capacity, k.top, true, k.alarms && k.top > 0));
    Node inside = (v(std::move(parts)) | gap(8) | width(pct(100))).build();
    // Pointed at, it lights up in its own colour and stays where it is: a card
    // that moved up went under the edge of the page, and lost its top border.
    return (h(node(panel_around(std::move(inside), metric_height(brief), tone))) | grow(1) | width(0) | min_size(0, 0) | group()
            | pointer_cursor | label(k.name) | on_click(std::move(go))).build();
}

inline constexpr float kFlowHead = 20;

/// Two rates back to back: one up from the middle, one down. `name` is the
/// chart's own among those on the page.
[[nodiscard]] inline Node flow(std::string name, const char* up, const std::vector<float>& a, Tone ac, const char* down, const std::vector<float>& b, Tone bc,
                               std::size_t capacity, float tall) {
    const Theme& t = th();
    const auto now = [&](const char* k, const std::vector<float>& s, Tone c) {
        return (h(node(dot(c, 7)), node(txt(k, Tier::small, t.text_secondary)),
                  node(txt(humanize_rate(ByteRate{s.empty() ? 0.0 : static_cast<double>(s.back())}), Tier::body, t.text_primary, true)))
                | gap(6) | align(Align::center) | shrink(0)).build();
    };
    float peak = 0;
    for (const auto* s : {&a, &b}) for (const float x : *s) peak = std::max(peak, x);
    ChartSpec c;
    c.curves = {Curve{a, ac}, Curve{b, bc, true, true}};
    c.capacity = capacity;
    c.max = rate_top(peak);
    c.height = tall;
    c.grid = tall < 100 ? 1 : 2;   // the square root puts a quarter of the top at the middle
    c.gamma = 0.5f;
    c.name = std::move(name);
    c.unit = &as_rate;
    Node most = (text_owned(peak > 0 ? "peak " + humanize_rate(ByteRate{static_cast<double>(peak)}) : "") | font(t.type(Tier::fine)) | fg(t.text_disabled)
                 | text_align(TextAlign::right) | ellipsis | width(pct(100)) | min_size(0, 0)).build();
    return (v(h(node(now(up, a, ac)), node(now(down, b, bc)), node(filling(std::move(most))))
                  | gap(18) | align(Align::center) | height(kFlowHead) | width(pct(100)) | clip,
              node(chart(std::move(c))))
            | gap(8) | width(pct(100))).build();
}

/// One cell per value (0..1), `columns` to a row, filled from the bottom.
[[nodiscard]] inline Node level_cells(std::vector<float> values, int columns, float cell, float air, Tone calm) {
    namespace td = mayag::dsl::telemetry_detail;
    const Theme& t = th();
    auto d = std::make_shared<td::CellsPaint>();
    d->columns = columns;
    d->cell_h = to_px(cell);
    d->gap = to_px(air);
    d->radius = to_px(std::min(t.rounded(3), cell / 2));
    d->empty = wash(t.text_primary, 0.05f);
    d->tones.reserve(values.size());
    // busier is also brighter, so the pattern reads without telling hues apart
    for (const float x : values) d->tones.push_back(wash(load_tone(t, calm, x), 0.45f + 0.50f * std::clamp(x, 0.0f, 1.0f)));
    const auto rows = static_cast<float>((values.size() + static_cast<std::size_t>(columns) - 1) / static_cast<std::size_t>(columns));
    d->values = std::move(values);
    return (z(td::fill_canvas<td::CellsPaint>(&td::paint_cells, d)) | width(pct(100)) | height(std::max(0.0f, rows * cell + (rows - 1) * air))).build();
}

/// A dial small enough to stand where an icon would.
[[nodiscard]] inline Node small_ring(float f, Tone c) {
    return (h(node(small_dial(std::max(f, 0.02f), c, 18, 3))) | margin(0, -1) | shrink(0)).build();
}

/// Cores down, time across: which core did the work, and did it move? A
/// thread pinned to one core and a load spread over all look nothing alike.
/// Beside each: how busy, its clock, temperature and power, where known and
/// where `w` has room. `kSpan` is how many samples to show.
[[nodiscard]] inline Node core_matrix(const CpuInfo& cpu, const std::vector<std::size_t>& which, float cell, float w, int kSpan) {
    const Theme& t = th();
    const Hues hue = hues(t);
    bool clock = false, heat = false, power = false;
    for (const auto& k : cpu.cores) { clock |= k.freq.value > 0; heat |= k.temp_c > 0; power |= k.power_w >= 0; }
    clock &= w > 330; heat &= w > 400; power &= w > 480;
    std::vector<float> values;
    values.reserve(which.size() * static_cast<std::size_t>(kSpan));
    std::vector<Node> names, now;
    for (const std::size_t i : which) {
        const CpuCore& k = cpu.cores[i];
        auto past = ring_values(k.history, k.hist_len);
        if (past.size() > static_cast<std::size_t>(kSpan)) past.erase(past.begin(), past.end() - kSpan);
        for (int pad_ = kSpan - static_cast<int>(past.size()); pad_ > 0; --pad_) values.push_back(0.0f);
        values.insert(values.end(), past.begin(), past.end());
        if (cell < 11) continue;   // no room for text beside each row
        const bool eff = k.kind == CoreKind::Eff;
        names.push_back((h(node(txt((eff ? "E" : k.kind == CoreKind::Perf ? "P" : "") + std::to_string(i), Tier::fine, eff ? hue.eff : hue.cpu, true)))
                         | height(cell) | align(Align::center)).build());
        std::vector<Node> f;
        f.push_back(num_cell(ui::fmt::pct(k.usage.v), 38, t.text_primary, true));
        if (clock) f.push_back(num_cell(k.freq.value ? ui::fmt::fixed2(static_cast<double>(k.freq.value) / 1e9) + " GHz" : "", 66, t.text_secondary));
        if (heat) f.push_back(num_cell(k.temp_c > 0 ? std::to_string(static_cast<int>(k.temp_c + 0.5f)) + "\u00b0" : "", 34, t.text_secondary));
        if (power) f.push_back(num_cell(k.power_w >= 0 ? ui::fmt::fixed2(k.power_w) + " W" : "", 54, t.text_secondary));
        now.push_back((h(std::move(f)) | gap(6) | height(cell) | align(Align::center)).build());
    }
    return (h(v(std::move(names)) | gap(2) | shrink(0),
              h(node(level_cells(std::move(values), kSpan, cell, 2, hue.cpu))) | grow(1) | min_size(0, 0),
              v(std::move(now)) | gap(2) | shrink(0))
            | gap(8) | width(pct(100))).build();
}

inline constexpr float kMakeup = 12 + 10 + 20;

/// What memory is made of, as one bar and its legend.
[[nodiscard]] inline Node memory_makeup(const MemInfo& m) {
    const Theme& t = th();
    const Hues hue = hues(t);
    const double total = std::max(1.0, static_cast<double>(m.total.value));
    struct Part { const char* name; std::uint64_t v; Tone c; };
    std::vector<Part> parts;
    if (m.app.value || m.wired.value || m.compressed.value)
        parts = {{"Apps", m.app.value, hue.mem}, {"Wired", m.wired.value, hue.cpu}, {"Compressed", m.compressed.value, hue.write}};
    else
        parts = {{"Used", m.used.value, hue.mem}};
    parts.push_back({"Cached", m.cached.value, wash(t.text_secondary, 0.45f)});
    parts.push_back({m.app.value ? "Purgeable" : "Buffers", m.buffers.value, wash(t.text_secondary, 0.28f)});
    std::vector<Node> bar, legend;
    const auto part = [&](double share, Tone c, bool solid) {
        bar.push_back((box() | grow(static_cast<float>(share)) | width(0) | min_size(2, 0) | height(12) | radius(t.rounded(3))
                       | linear_gradient(solid ? mix(c, colors::white, 0.14f) : c, solid ? mix(t.surface, c, 0.72f) : c, {0.0f, 0.0f}, {0.0f, 1.0f})).build());
    };
    for (const auto& p : parts) {
        if (p.v == 0) continue;
        part(static_cast<double>(p.v) / total, p.c, true);
        legend.push_back((h(node(dot(p.c, 7)), node(txt(p.name, Tier::small, t.text_secondary)),
                            node(txt(humanize_bytes(p.v), Tier::small, t.text_primary, true))) | gap(6) | align(Align::center)).build());
    }
    std::uint64_t painted = 0;
    for (const auto& p : parts) painted += p.v;
    if (painted < m.total.value) part(static_cast<double>(m.total.value - painted) / total, wash(t.text_primary, 0.07f), false);
    if (painted < m.total.value) legend.push_back((h(node(txt("Free", Tier::small, t.text_secondary)), node(txt(humanize_bytes(m.total.value - painted), Tier::small, t.text_primary, true)))
                                                   | gap(6) | align(Align::center)).build());
    return (v(h(std::move(bar)) | gap(2) | width(pct(100)) | height(12), h(std::move(legend)) | gap(14) | wrap | align(Align::center) | width(pct(100))) | gap(10) | width(pct(100))).build();
}

/// "label ===---- value": a level among others of its kind.
[[nodiscard]] inline Node level(std::string name, float frac, std::string val, Tone tone, float name_w, float val_w) {
    const Theme& t = th();
    return (h(h(node(txt(std::move(name), Tier::small, t.text_secondary))) | width(name_w) | shrink(0) | clip,
              h(node(meter(t, frac, {.height = to_px(5), .tone = tone, .glow = false, .ramp = {}}))) | grow(1) | width(0) | min_size(0, 0),
              node(num_cell(std::move(val), val_w, t.text_primary, true)))
            | gap(10) | align(Align::center) | height(kFact) | width(pct(100))).build();
}

}  // namespace rockbottom::gui
