#pragma once
// gui/widgets/timeline.hpp — the last hour of CPU, one column per 15 seconds.
// Point at a moment to see who was busy; click to keep it there.

#include "../../model/fmt.hpp"
#include "../../model/hour.hpp"
#include "basics.hpp"

#include <ctime>

namespace rockbottom::gui {

/// The moment under the pointer, or -1.
[[nodiscard]] inline int hovered_moment() {
    const Ctx& c = ctx();
    for (int i = 0; i < tray::Hour::kSlots; ++i)
        if (c.hovered(node_id("moment", static_cast<std::size_t>(i)))) return i;
    return -1;
}

/// The busiest recorded moment, or -1 when the hour was quiet.
[[nodiscard]] inline int busiest_moment(const tray::Hour& hour) {
    int best = -1;
    float top = 0.25f;
    for (int i = 0; i < tray::Hour::kSlots; ++i)
        if (const auto* s = hour.at(i); s && s->cpu > top) { top = s->cpu; best = i; }
    return best;
}

/// Where the slot with this id sits now, or -1 once it is over an hour old.
[[nodiscard]] inline int moment_index(const tray::Hour& hour, std::int64_t id) {
    if (id < 0) return -1;
    for (int i = 0; i < tray::Hour::kSlots; ++i)
        if (const auto* s = hour.at(i); s && s->id == id) return i;
    return -1;
}

[[nodiscard]] inline std::string moment_clock(int i) {
    const std::time_t at = std::time(nullptr) - static_cast<std::time_t>((tray::Hour::kSlots - 1 - i) * tray::Hour::kSlotSec);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &at);
#else
    localtime_r(&at, &tm);
#endif
    char b[8];
    std::strftime(b, sizeof b, "%H:%M", &tm);
    return b;
}

/// `pick(i)` is the message for a click on moment i.
template <class Pick>
[[nodiscard]] inline Node timeline(const tray::Hour& hour, int pinned, float tall, Pick pick) {
    const Theme& t = th();
    const int over = hovered_moment();
    const int busiest = busiest_moment(hour);
    const int shown = over >= 0 ? over : pinned >= 0 ? pinned : busiest;

    // who was busy at the moment shown
    std::vector<Node> line;
    if (shown >= 0) {
        const auto* s = hour.at(shown);
        const char* why = over >= 0 ? "" : pinned >= 0 ? "pinned " : "busiest ";
        line.push_back(txt(why + moment_clock(shown), Tier::small, t.text_primary, true));
        if (!s) line.push_back(txt("not recorded", Tier::small, t.text_disabled));
        else {
            line.push_back(txt("CPU " + ui::fmt::pct(static_cast<double>(s->cpu)), Tier::small, t.readable(heat(t, s->cpu)), true));
            for (int a = 0; a < s->napps; ++a) {
                const auto& app = s->apps[static_cast<std::size_t>(a)];
                line.push_back((h(node(txt(ui::fmt::clip(app.name, 24), Tier::small, t.text_primary)),
                                  node(txt(ui::fmt::fixed1(static_cast<double>(app.cpu)) + "%", Tier::small, t.text_secondary)))
                                | gap(6) | pad(2, 8) | radius(t.radius_small) | bg(t.surface_raised)).build());
            }
        }
    } else {
        line.push_back(txt("quiet so far; point at the graph to see what was running", Tier::small, t.text_disabled));
    }

    std::vector<Node> cols;
    cols.reserve(tray::Hour::kSlots);
    for (int i = 0; i < tray::Hour::kSlots; ++i) {
        const auto* s = hour.at(i);
        const float f = s ? std::clamp(s->cpu, 0.012f, 1.0f) : 0.0f;
        const bool lit = i == shown;
        const Tone c = heat(t, f);
        cols.push_back((v(spacer(), box() | width(pct(100)) | height(pct(f * 100.0f)) | shrink(0)
                                        | bg(lit ? c : mix(t.surface, c, 0.72f)))
                        | width(pct(100.0f / static_cast<float>(tray::Hour::kSlots))) | height(pct(100))
                        | bg(lit ? t.text_primary.fade(0.14f) : t.text_primary.fade(0.0f))
                        | id_of("moment", static_cast<std::size_t>(i)) | on_click(pick(i))).build());
    }
    const auto tick = [&](const char* s) { return txt(s, Tier::fine, t.text_disabled); };
    return (v(h(std::move(line)) | gap(8) | align(Align::center) | height(24) | width(pct(100)),
              h(std::move(cols)) | height(tall) | width(pct(100)) | bg(t.text_primary.fade(0.025f)) | radius(4) | clip,
              h(node(tick("1 h ago")), spacer(), node(tick("45 m")), spacer(), node(tick("30 m")), spacer(), node(tick("15 m")), spacer(),
                node(tick("now"))) | width(pct(100)))
            | gap(6) | width(pct(100))).build();
}

}  // namespace rockbottom::gui
