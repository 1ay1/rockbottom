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

    // Only tiles that can be read. The rest are added up into one tile that
    // says how many it stands for and is never drawn too small to say it.
    double total = 0;
    for (const auto& a : apps) total += weight_of(a);
    const double smallest = total * std::clamp(3600.0 / std::max(1.0, static_cast<double>(w * tall)), 0.006, 0.2);
    std::size_t keep = 0;
    while (keep < apps.size() && keep < 40 && weight_of(apps[keep]) >= smallest) ++keep;
    const std::vector<model::AppUse> all = std::move(apps);
    if (keep + 1 == all.size()) keep = all.size();   // a rest of one is that one
    // The rest comes last even when it outweighs what is before it: it isn't an
    // app. It may end up a full-height column, so its floor is a width too.
    const auto lay = [&](std::size_t n) {
        apps.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(n));
        if (n < all.size()) {
            model::AppUse rest;
            for (std::size_t i = n; i < all.size(); ++i) { rest.cpu += all[i].cpu; rest.mem += all[i].mem; rest.procs += all[i].procs; }
            rest.name = "+" + std::to_string(all.size() - n);
            apps.push_back(std::move(rest));
        }
        std::vector<double> weights;
        for (const auto& a : apps) weights.push_back(a.pid == 0 ? std::max({weight_of(a), smallest * 1.4, total * std::min(0.2, 64.0 / std::max(1.0, static_cast<double>(w)))}) : weight_of(a));
        return model::squarify(weights, w, tall);
    };
    constexpr float kSeam = 4;
    auto tiles = lay(keep);
    // Large enough can still be a sliver: those join the rest too.
    const auto sliver = [&] {
        for (std::size_t i = 0; i < apps.size(); ++i)
            if (apps[i].pid != 0 && (tiles[i].w < 48 + kSeam || tiles[i].h < 20 + kSeam)) return true;
        return false;
    };
    while (all.size() > 2 && keep > 1 && sliver()) {
        keep = std::max<std::size_t>(1, keep == all.size() ? keep - 2 : keep - 1);
        tiles = lay(keep);
    }

    std::vector<Node> kids;
    kids.push_back((box() | size(w, tall)).build());
    for (std::size_t i = 0; i < apps.size(); ++i) {
        const auto& a = apps[i];
        const auto& r = tiles[i];
        // seams between tiles, none at the outer edge
        const float tw = r.w - (r.x + r.w < w - 1 ? kSeam : 0), h_ = r.h - (r.y + r.h < tall - 1 ? kSeam : 0);
        if (tw < 3 || h_ < 3) continue;
        const float hot = static_cast<float>(std::clamp(a.cpu / 200.0, 0.0, 1.0));
        const Tone tone = a.pid == 0 ? t.text_disabled : load_tone(t, by_memory ? hue.mem : hue.cpu, 0.45f + 0.55f * hot);
        const Tone base = wash(tone, a.pid == 0 ? 0.10f : 0.20f + 0.12f * hot);
        const Tone quiet = legible(mix(base, t.text_primary, 0.72f), base, 4.5f);
        const bool big = a.pid != 0 && tw > 112 && h_ > 84;
        std::vector<Node> words;
        const std::string figure = by_memory ? humanize_bytes(a.mem) : ui::fmt::core_pct(a.cpu);
        if (h_ > 19 && h_ <= 44 && tw > 130)   // no second line: at the end of the first
            words.push_back((h(node(filling(txt(a.name, Tier::small, t.text_primary, true))), node(txt(figure, Tier::small, quiet))) | gap(8) | align(Align::center) | width(pct(100))).build());
        else if (tw > 40 && h_ > 19) words.push_back(txt(a.name, big ? Tier::body : Tier::small, t.text_primary, true));
        if (tw > 40 && h_ > 44) words.push_back(txt(figure, big ? Tier::title : Tier::small, big ? legible(tone, base, 4.5f) : quiet, big));
        if (tw > 120 && h_ > 66)
            words.push_back(txt((by_memory ? ui::fmt::core_pct(a.cpu) + " CPU" : humanize_bytes(a.mem))
                                    + (a.procs > 1 ? ", " + std::to_string(a.procs) + " processes" : ""), Tier::fine, quiet));
        auto tile = v(std::move(words)) | gap(2) | pad(big ? 10.0f : h_ < 32 ? 1.0f : 6.0f, big ? 12.0f : tw < 48 ? 4.0f : 8.0f) | size(tw, h_) | radius(std::min(t.rounded(6), h_ / 2)) | clip
                  | linear_gradient(base, wash(tone, a.pid == 0 ? 0.05f : 0.07f + 0.08f * hot), {0.0f, 0.0f}, {1.0f, 1.0f})   // lit from the corner the name is in
                  | border(t.stroke(1), wash(tone, a.pid == 0 ? 0.20f : 0.42f)) | absolute(r.x, r.y);
        // no transition on a tile: its colour follows the load, so every sample would
        // fade a dozen of them, seven frames where one will do
        if (a.pid == 0)
            kids.push_back((std::move(tile) | hovered(bg(wash(t.text_primary, 0.14f)), border_color(t.text_disabled)) | pointer_cursor | label("The rest")
                             | tooltip("Show all " + std::to_string(all.size()) + " apps") | id_of("tile-rest") | on_click(pick(0))).build());
        else kids.push_back((std::move(tile) | hovered(bg(wash(tone, 0.40f)), border_color(tone)) | pointer_cursor | label(a.name)
                             | tooltip(a.name + ": " + ui::fmt::core_pct(a.cpu) + " CPU, " + humanize_bytes(a.mem))
                             | id_of("tile", static_cast<std::size_t>(a.pid)) | on_click(pick(a.pid))).build());
    }
    if (apps.empty()) kids.push_back((h(node(txt("Measuring\u2026", Tier::small, t.text_disabled))) | absolute(8, 8)).build());
    return (z(std::move(kids)) | size(w, tall)).build();
}

}  // namespace rockbottom::gui
