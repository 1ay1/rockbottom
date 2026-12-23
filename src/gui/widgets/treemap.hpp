#pragma once
// gui/widgets/treemap.hpp — every app as a tile. Area is what it uses; colour
// is how hot it runs, so a small hot app and a big idle one both stand out.

#include "../../core/units.hpp"
#include "../../model/apps.hpp"
#include "../../model/fmt.hpp"
#include "basics.hpp"

namespace rockbottom::gui {

/// `pick(pid)` is the message for a click on an app (its heaviest process).
template <class Pick>
[[nodiscard]] inline Node treemap(std::vector<model::AppUse> apps, bool by_memory, float w, float tall, Pick pick) {
    const Theme& t = th();
    const Hues hue = hues(t);
    const auto weight_of = [&](const model::AppUse& a) { return by_memory ? static_cast<double>(a.mem) : a.cpu; };
    std::erase_if(apps, [&](const model::AppUse& a) { return weight_of(a) <= (by_memory ? 1e6 : 0.05); });
    std::sort(apps.begin(), apps.end(), [&](const auto& a, const auto& b) { return weight_of(a) > weight_of(b); });

    // Past a point tiles are specks: keep the ones that can be read, and add
    // the rest up into one that says how many it stands for.
    const std::size_t cap = static_cast<std::size_t>(std::clamp(w * tall / 7000.0f, 6.0f, 48.0f));
    int folded = 0;
    if (apps.size() > cap) {
        model::AppUse rest;
        for (std::size_t i = cap - 1; i < apps.size(); ++i) { rest.cpu += apps[i].cpu; rest.mem += apps[i].mem; rest.procs += apps[i].procs; ++folded; }
        apps.resize(cap - 1);
        rest.name = std::to_string(folded) + " more";
        apps.push_back(std::move(rest));
        std::stable_sort(apps.begin(), apps.end(), [&](const auto& a, const auto& b) { return weight_of(a) > weight_of(b); });
    }
    std::vector<double> weights;
    for (const auto& a : apps) weights.push_back(weight_of(a));
    const auto tiles = model::squarify(weights, w, tall);

    std::vector<Node> kids;
    kids.push_back((box() | size(w, tall)).build());
    for (std::size_t i = 0; i < apps.size(); ++i) {
        const auto& a = apps[i];
        const auto& r = tiles[i];
        const float tw = r.w - 3, h_ = r.h - 3;
        if (tw < 2 || h_ < 2) continue;
        const float hot = static_cast<float>(std::clamp(a.cpu / 100.0, 0.0, 1.0));
        const Tone base = a.pid == 0 ? t.surface_raised : mix(mix(t.surface, by_memory ? hue.mem : hue.cpu, 0.20f), heat(t, 0.55f + 0.45f * hot), 0.55f * hot);
        std::vector<Node> label;
        if (tw > 46 && h_ > 20) label.push_back(txt(a.name, tw > 150 && h_ > 60 ? Tier::body : Tier::small, t.text_primary, true));
        if (tw > 60 && h_ > 40)
            label.push_back(txt(by_memory ? humanize_bytes(a.mem) : ui::fmt::fixed1(a.cpu) + "%", Tier::small, t.text_secondary));
        if (tw > 110 && h_ > 62)
            label.push_back(txt((by_memory ? ui::fmt::fixed1(a.cpu) + "% cpu" : humanize_bytes(a.mem))
                                    + (a.procs > 1 ? " \u00b7 " + std::to_string(a.procs) + " procs" : ""), Tier::fine, t.text_secondary));
        auto tile = v(std::move(label)) | gap(1) | pad(4, 7) | size(tw, h_) | radius(5) | clip | bg(base) | absolute(r.x, r.y);
        if (a.pid == 0) kids.push_back(std::move(tile).build());
        else kids.push_back((std::move(tile) | hovered(bg(mix(base, t.text_primary, 0.16f))) | pointer_cursor
                             | id_of("tile", static_cast<std::size_t>(a.pid)) | on_click(pick(a.pid))).build());
    }
    if (apps.empty()) kids.push_back((h(node(txt("measuring\u2026", Tier::small, t.text_disabled))) | absolute(8, 8)).build());
    return (z(std::move(kids)) | size(w, tall)).build();
}

}  // namespace rockbottom::gui
