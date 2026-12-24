#pragma once
// gui/kit.hpp — what every page and sheet is put together with: rows, columns
// and cards that wrap, charts with a legend, sheets over the page, and the
// messages pressing a process sends.

#include "app.hpp"
#include "widgets/instruments.hpp"
#include "widgets/processes.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace rockbottom::gui {

/// Layout helpers and messages every page uses.
struct Kit : App {
    static constexpr float kGap = 12;
    using Warn = std::optional<Tone>;

    /// Pressing a process opens its window; the other button, a menu.
    static auto pick_pid() {
        return [](int pid) { return [pid](const Clicked& c) { return change([pid, menu = c.button == MouseButton::right](Model& x) { if (menu) open_menu(x, pid); else open(x, pid); }); }; };
    }
    /// The same for an app, by its heaviest process; 0 is the tile of all the rest.
    static auto pick_app() {
        return [](int pid) { return [pid](const Clicked& c) { return change([pid, menu = c.button == MouseButton::right](Model& x) { if (!pid) show_all(x, All::Apps); else if (menu) open_menu(x, pid); else open_app(x, pid); }); }; };
    }
    /// What stands at the head of a list that may not be all of it.
    static Node all_chip(All what, std::size_t n, bool cut = true, int pid = 0, std::string user = {}) {
        if (!cut || n == 0) return nothing();
        return chip("Show all " + std::to_string(n), false, change([what, pid, who = std::move(user)](Model& x) { show_all(x, what, pid, who); }));
    }
    static Change to_page(Page p) { return change([p](Model& x) { go(x, p); }); }

    static Node cell(Node n, float w) { return (v(node(std::move(n))) | width(w) | shrink(0)).build(); }
    static Node row(std::vector<Node> kids) { return (h(std::move(kids)) | gap(kGap) | width(pct(100)) | shrink(0)).build(); }
    static Node column(std::vector<Node> kids, float air = kGap) { return (v(std::move(kids)) | gap(air) | width(pct(100)) | shrink(0)).build(); }
    template <class... N>
    static std::vector<Node> list(N... n) {
        std::vector<Node> out;
        (out.push_back(std::move(n)), ...);
        return out;
    }
    /// Side by side, equally wide, all as tall as the tallest; on more rows
    /// when each would get less than `least`.
    static Node abreast(float w, std::vector<Node> kids, float least = 300, float air = kGap) {
        const auto per = static_cast<std::size_t>(per_row(w, kids.size(), least, air));
        std::vector<Node> rows;
        for (std::size_t i = 0; i < kids.size(); i += per) {
            const std::size_t n = std::min(per, kids.size() - i);   // a last row that is short shares the width out
            std::vector<Node> cells;
            for (std::size_t k = i; k < i + n; ++k) cells.push_back(cell(std::move(kids[k]), share(w, n, air)));
            rows.push_back((h(std::move(cells)) | gap(air) | width(pct(100)) | shrink(0)).build());
        }
        return rows.size() == 1 ? std::move(rows.front()) : column(std::move(rows));
    }
    static float share(float w, std::size_t n, float air = kGap) { return (w - air * static_cast<float>(n - 1)) / static_cast<float>(n); }
    /// How wide the inside of one of `n` cards abreast is.
    static float inside_of(float w, std::size_t n, float least = 300) { return share(w, static_cast<std::size_t>(per_row(w, n, least, kGap))) - card_sides(); }
    /// Chips and pills: as many to a line as fit.
    static Node flowing(std::vector<Node> kids, float air = 6) { return (h(std::move(kids)) | wrap | gap(air) | align(Align::center) | width(pct(100)) | shrink(0)).build(); }

    /// A page that scrolls when it is taller than the window. `build(w)` draws
    /// it. The scrollbar stands in the window's margin, so a page is as wide
    /// with one as without.
    template <class F>
    static Node paged(const Model& m, float w, float tall, F build) {
        // it clips at its edge, so its edge lies past what the cards glow and shade
        constexpr float over = 8;
        if (m.page_scroll.max_offset.y > 0.5f) {
            const float bar = bar_room();
            return (v(node(scroll_view(ctx(), "page", m.page_scroll, v(node(build(w))) | pad(over, 0, 0, over) | width(pct(100)) | shrink(0),
                                       [](ScrollOp op) { return change([op](Model& x) { op(x.page_scroll); }); })))
                    | margin(-over, -bar, 0, -over) | width(w + bar + over) | height(tall + over) | min_size(0, 0) | shrink(0)).build();
        }
        return (v(node(build(w))) | scroll(m.page_scroll) | pad(over) | margin(-over, -over, -over, -over) | width(w + 2 * over) | height(tall + 2 * over) | min_size(0, 0) | shrink(0) | id_of("page")).build();
    }
    /// What a scrollbar takes from the width.
    static float bar_room() { return (12 + th().spaced(2)) / g_unit; }

    static Warn warn(bool yes) { return yes ? Warn{th().readable(th().warning)} : std::nullopt; }
    static Warn bad(bool yes) { return yes ? Warn{th().readable(th().danger)} : std::nullopt; }
    static Node aside(std::string s) { return txt(std::move(s), Tier::small, th().text_secondary); }
    static Node none(const char* s) { return txt(s, Tier::small, th().text_disabled); }
    static std::string degrees(float c) { return ui::fmt::fixed1(static_cast<double>(c)) + "\u00b0"; }
    static std::string watts(double w) { return ui::fmt::fixed1(w) + " W"; }
    static std::string power_state(const Battery& b) {
        return !b.on_mains() ? "On battery" : b.percent >= 100 ? "Full" : b.charging ? "Charging" : "Plugged in";
    }
    /// What to add to that: how long, or that it is being held where it is.
    static std::string power_note(const Battery& b) {
        if (b.minutes_left > 0) return ui::fmt::minutes_text(b.minutes_left) + (b.charging ? " to full" : " left");
        if (b.on_mains() && !b.charging && b.percent < 100) return "not charging";
        return b.cycles > 0 ? std::to_string(b.cycles) + " cycles" : "";
    }

    /// Samples across a chart: it fills from a short span instead of starting
    /// out nearly empty.
    static std::size_t span_of(const std::vector<float>& s) { return std::max<std::size_t>(30, s.size()); }
    static Node level_chart(std::string name, std::vector<Curve> curves, float tall, float max = 1, std::string (*unit)(float) = &as_percent) {
        ChartSpec c;
        c.capacity = curves.empty() ? 30 : span_of(curves.front().values);
        c.curves = std::move(curves);
        c.max = max;
        c.height = tall;
        c.grid = tall < 150 ? 2 : 4;
        c.name = std::move(name);
        c.unit = unit;
        return chart(std::move(c));
    }
    struct Key { const char* name; std::string value; Tone tone; };
    /// The figures a chart is about, wearing its colours.
    static Node legend(std::vector<Key> keys) {
        const Theme& t = th();
        std::vector<Node> out;
        for (auto& k : keys)
            out.push_back((h(node(dot(k.tone, 7)), node(txt(k.name, Tier::small, t.text_secondary)), node(txt(std::move(k.value), Tier::body, t.text_primary, true)))
                           | gap(6) | align(Align::center) | shrink(0)).build());
        return (h(std::move(out)) | gap(18) | align(Align::center) | height(kFlowHead) | width(pct(100)) | clip).build();
    }
    static float chart_height(float tall, float share = 0.20f) { return std::clamp(tall * share, 96.0f, 460.0f); }
    /// A chart that takes what a page's other parts leave, so the page ends
    /// where the window does. `others` are their heights, chart's own card included.
    static float chart_filling(float tall, std::initializer_list<float> others) {
        float left = tall - 2;
        for (const float x : others) left -= x;
        return std::max(110.0f, left - kGap * static_cast<float>(others.size() - 1));
    }

    /// The app using most of something, for a page's head.
    template <class Of>
    static std::string top_app(const Model& m, Of of) {
        const model::AppUse* best = nullptr;
        for (const auto& a : m.apps) if (of(a) > 0 && (!best || of(a) > of(*best))) best = &a;
        return best ? best->name : "\u2013";
    }

    /// "N% of the last 10 s": Linux's own measure of being held up.
    static void add_pressure(std::vector<Node>& to, const char* what, const PsiEntry& p) {
        if (p.available) to.push_back(fact(what, ui::fmt::fixed1(p.some_avg10) + "% of the last 10 s", warn(p.some_avg10 > 10)));
    }

    // ── sheets over the page ────────────────────────────────────────────

    /// The window, in units.
    static Vec2 window() {
        const Vec2 s = ctx().size;
        return {(s.x > 0 ? s.x : 1280) / g_unit, (s.y > 0 ? s.y : 860) / g_unit};
    }
    /// A sheet up to `w` wide, less where the window is narrower. `tall` 0: as
    /// high as it needs.
    static Node sheet(Node inside, float w, float air = 20, float tall = 0) {
        const Theme& t = th();
        w = std::min(w, window().x - 24);
        auto s = v(node(std::move(inside))) | surface_caps | with_look(sheet_of(t).card, t) | pad(air) | width(w) | bg(mix(t.surface, t.overlay, 0.35f))
               | border_color(t.border_strong) | starting(opacity(0.0f), translate(0, 10)) | transition(var::motion_ui, transition_props::opacity | transition_props::transform);
        return tall > 0 ? (std::move(s) | height(tall)).build() : std::move(s).build();
    }
    static Node sheet_head(std::string title, const char* hint, Change shut) {
        const Theme& t = th();
        return (h(v(node(txt(std::move(title), Tier::title, t.text_primary, true)), node(txt(hint, Tier::small, t.text_secondary))) | gap(3) | grow(1) | width(0) | min_size(0, 0),
                  node(close_button(std::move(shut)))) | width(pct(100))).build();
    }
    /// While it lives, everything is drawn small enough for a sheet `need` high
    /// to fit the window.
    struct Shrunk {
        float before = g_unit;
        explicit Shrunk(float need) { g_unit *= std::clamp((window().y - 20) / need, 0.72f, 1.0f); }
        ~Shrunk() { g_unit = before; }
        Shrunk(const Shrunk&) = delete;
        Shrunk& operator=(const Shrunk&) = delete;
    };
};

}  // namespace rockbottom::gui
