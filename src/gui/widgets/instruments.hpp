#pragma once
// gui/widgets/instruments.hpp — dials, live charts, and the core matrix.

#include "../../core/metrics.hpp"
#include "../../core/os_terms.hpp"
#include "../../model/fmt.hpp"
#include "basics.hpp"

namespace rockbottom::gui {

[[nodiscard]] inline Node dial(std::string label, double frac, std::string note, Tone c, float d) {
    const Theme& t = th();
    return (v(node(ring_gauge(t, static_cast<float>(frac),
                              {.size = d, .thickness = 9, .value = ui::fmt::pct(frac), .label = std::move(label), .note = {},
                               .tone = frac > 0.8 ? heat(t, static_cast<float>(frac)) : c, .surface = t.surface})),
              node(txt(std::move(note), Tier::small, t.text_secondary)))
            | gap(4) | align(Align::center) | grow(1) | min_size(0, 0)).build();
}

/// Two rates back to back: one up from the middle, one down.
[[nodiscard]] inline Node flow(const char* up, const std::vector<float>& a, Tone ac, const char* down, const std::vector<float>& b, Tone bc,
                               std::size_t capacity, float tall) {
    const Theme& t = th();
    const auto now = [&](const char* k, const std::vector<float>& s, Tone c) {
        return (h(node(dot(c, 6)), node(txt(k, Tier::small, t.text_secondary)),
                  node(txt(humanize_rate(ByteRate{s.empty() ? 0.0 : static_cast<double>(s.back())}), Tier::body, t.text_primary, true)))
                | gap(6) | align(Align::center)).build();
    };
    return (v(h(node(now(up, a, ac)), node(now(down, b, bc))) | gap(18) | height(20),
              node(area_chart(t, {.series = {{a, ac}, {b, bc, true, true}}, .capacity = capacity, .min_max = 16.0f * 1024.0f, .grid = 1,
                                  .height = tall, .gamma = 0.5f, .surface = t.surface})))
            | gap(8) | width(pct(100))).build();
}

/// Cores down, time across: which core did the work, and did it move? A
/// thread pinned to one core and a load spread over all look nothing alike.
[[nodiscard]] inline Node core_matrix(const CpuInfo& cpu, float tall) {
    const Theme& t = th();
    const Hues hue = hues(t);
    constexpr int kSpan = 48;
    const auto n = cpu.cores.size();
    if (n == 0) return txt("no per-core data here", Tier::small, t.text_disabled);
    const float cell = std::clamp((tall - 2.0f * static_cast<float>(n - 1)) / static_cast<float>(n), 5.0f, 26.0f);
    std::vector<float> values;
    values.reserve(n * kSpan);
    std::vector<Node> names, figures;
    for (std::size_t i = 0; i < n; ++i) {
        const CpuCore& k = cpu.cores[i];
        const auto past = ring_values(k.history, k.hist_len);
        for (int pad_ = kSpan - static_cast<int>(past.size()); pad_ > 0; --pad_) values.push_back(0.0f);
        values.insert(values.end(), past.begin(), past.end());
        if (cell < 11) continue;   // no room for text beside each row
        const bool eff = k.kind == CoreKind::Eff;
        names.push_back((h(node(txt((eff ? "E" : k.kind == CoreKind::Perf ? "P" : "") + std::to_string(i), Tier::fine, eff ? hue.eff : hue.cpu, true)))
                         | height(cell) | align(Align::center)).build());
        figures.push_back((h(node(num_cell(ui::fmt::pct(k.usage.v), 40, t.text_secondary))) | height(cell) | align(Align::center)).build());
    }
    return (h(v(std::move(names)) | gap(2) | shrink(0),
              h(node(heat_cells(t, std::move(values), {.columns = kSpan, .cell_height = cell, .gap = 2, .surface = t.surface}))) | grow(1) | min_size(0, 0),
              v(std::move(figures)) | gap(2) | shrink(0))
            | gap(8) | width(pct(100))).build();
}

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
    parts.push_back({"Cached", m.cached.value, mix(t.surface, t.text_secondary, 0.45f)});
    std::vector<MeterPart> bar;
    std::vector<Node> legend;
    for (const auto& p : parts) {
        if (p.v == 0) continue;
        bar.push_back({static_cast<float>(static_cast<double>(p.v) / total), p.c});
        legend.push_back((h(node(dot(p.c, 7)), node(txt(p.name, Tier::small, t.text_secondary)),
                            node(txt(humanize_bytes(p.v), Tier::small, t.text_primary, true))) | gap(6) | align(Align::center)).build());
    }
    if (m.swap_total.value)
        legend.push_back(txt(std::string(os::kSwap) + " " + humanize_bytes(m.swap_used) + " of " + humanize_bytes(m.swap_total), Tier::small,
                             m.swap_usage().v > 0.8 ? t.readable(t.warning) : t.text_secondary));
    return (v(node(stacked_meter(t, bar, 12)), h(std::move(legend)) | gap(16) | align(Align::center) | height(20)) | gap(10) | width(pct(100))).build();
}

}  // namespace rockbottom::gui
