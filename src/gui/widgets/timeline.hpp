#pragma once
// gui/widgets/timeline.hpp — recent CPU, one column per 15 seconds, up to an
// hour. Point at a moment to see who was busy; click to keep it there. It opens
// on five minutes and widens as there is more to show, so it is never a mostly
// empty hour.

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

/// The busiest recorded moment, or -1 when all of it was quiet.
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

/// How many slots to draw: 5, 15, 30 or 60 minutes, whichever holds it all.
[[nodiscard]] inline int moments_shown(const tray::Hour& hour) {
    int first = tray::Hour::kSlots - 1;
    while (first > 0 && !hour.at(tray::Hour::kSlots - 1 - first)) --first;
    for (const int n : {20, 60, 120}) if (first < n) return n;
    return tray::Hour::kSlots;
}
[[nodiscard]] inline const char* timeline_title(const tray::Hour& hour) {
    const int n = moments_shown(hour);
    return n == 20 ? "Last 5 minutes" : n == 60 ? "Last 15 minutes" : n == 120 ? "Last 30 minutes" : "Last hour";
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

/// The timeline's height around its columns.
inline constexpr float kTimelineExtra = 24 + 8 + 6 + 16;

/// `w` wide with columns up to `tall`. `pick(i)` is the message for a click on moment i.
template <class Pick>
[[nodiscard]] inline Node timeline(const tray::Hour& hour, int pinned, float w, float tall, Pick pick) {
    const Theme& t = th();
    const Tone calm = hues(t).cpu;
    const int over = hovered_moment();
    const int shown = over >= 0 ? over : pinned >= 0 ? pinned : busiest_moment(hour);

    // who was busy at the moment shown
    std::vector<Node> line;
    if (shown >= 0) {
        const auto* s = hour.at(shown);
        const char* why = over >= 0 ? "" : pinned >= 0 ? "Pinned " : "Busiest ";
        line.push_back(txt(why + moment_clock(shown), Tier::small, t.text_primary, true));
        if (!s) line.push_back(txt("not recorded", Tier::small, t.text_disabled));
        else {
            line.push_back(txt("CPU " + ui::fmt::pct(static_cast<double>(s->cpu)), Tier::small, t.readable(load_tone(t, calm, s->cpu)), true));
            for (int a = 0; a < s->napps; ++a) {
                const auto& app = s->apps[static_cast<std::size_t>(a)];
                line.push_back((h(node(txt(ui::fmt::clip(app.name, 24), Tier::small, t.text_primary)),
                                  node(txt(ui::fmt::core_pct(static_cast<double>(app.cpu)), Tier::small, t.text_secondary)))
                                | gap(6) | align(Align::center) | height(22) | pad(0, 9) | radius(t.capsule(22)) | bg(wash(t.text_primary, 0.07f))).build());
            }
        }
    } else {
        line.push_back(txt("Quiet so far. Point at the graph to see what was running.", Tier::small, t.text_disabled));
    }

    const int count = moments_shown(hour);
    const float air = std::min(count <= 20 ? 2.0f : count <= 60 ? 1.5f : count <= 120 ? 1.0f : 0.5f, w / static_cast<float>(count) * 0.16f);
    std::vector<Node> cols;
    cols.reserve(static_cast<std::size_t>(count));
    for (int i = tray::Hour::kSlots - count; i < tray::Hour::kSlots; ++i) {
        const auto* s = hour.at(i);
        const bool lit = i == shown;
        const float f = s ? std::clamp(s->cpu, 0.03f, 1.0f) : 0.0f;
        const Tone c = load_tone(t, calm, f);
        const Tone head = !s ? wash(t.text_primary, 0.10f) : lit ? mix(c, colors::white, 0.22f) : wash(c, 0.92f);
        const Tone foot = !s ? head : wash(c, lit ? 0.75f : 0.26f);
        const float top = s ? std::max(3.0f, f * tall) : 2.0f;
        const float r = std::min(t.rounded(count <= 60 ? 3.0f : 1.5f), top / 2);
        cols.push_back((v(spacer(), box() | width(pct(100)) | height(top) | shrink(0) | linear_gradient(head, foot, {0.0f, 0.0f}, {0.0f, 1.0f}) | radius(r)
                                        | shadow(lit && s ? 10.0f : 0.0f, c.fade(lit && s && worn().dark() ? 0.55f : 0.0f), {0.0f, 0.0f}))
                        | pad(0, air) | width(pct(100.0f / static_cast<float>(count))) | height(pct(100))
                        | bg(lit ? wash(t.text_primary, 0.09f) : t.surface.fade(0.0f)) | radius(t.rounded(3)) | pointer_cursor
                        | id_of("moment", static_cast<std::size_t>(i)) | on_click(pick(i))).build());
    }
    const auto tick = [&](const char* s) { return txt(s, Tier::fine, t.text_disabled); };
    std::vector<Node> ticks;
    ticks.push_back(tick(count == 20 ? "5 min ago" : count == 60 ? "15 min ago" : count == 120 ? "30 min ago" : "1 h ago"));
    ticks.push_back(spacer().build());
    if (count >= 120) {
        ticks.push_back(tick(count == 120 ? "15 min" : "30 min"));
        ticks.push_back(spacer().build());
    }
    ticks.push_back(tick("now"));
    // half and full load, behind the columns
    const auto guide = [&](float y) { return (box() | width(pct(100)) | height(1) | bg(wash(t.text_primary, 0.06f)) | absolute(0.0f, y)).build(); };
    // what doesn't fit wraps out of sight whole, rather than being cut mid-word
    return (v(h(std::move(line)) | gap(8) | wrap | align(Align::center) | height(24) | width(pct(100)) | clip,
              z(node(guide(0)), node(guide(tall / 2)), node(guide(tall - 1)), h(std::move(cols)) | height(tall) | width(pct(100))) | height(tall) | width(pct(100)) | margin(8, 0, 6, 0),
              h(std::move(ticks)) | height(16) | width(pct(100)))
            | width(pct(100))).build();
}

}  // namespace rockbottom::gui
