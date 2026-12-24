// gui/panel.cpp — what a click on the tray icon opens on Linux: the counterpart
// of the macOS menu bar's panel. The verdict, the levels, the last hour, the
// network and the busiest apps, any of which can be told to quit from here.
//
// It is the window's own App with another face (g_panel): the same samples, the
// same menu for a process, the same question before one is ended.

#include "panel.hpp"

#include "manage.hpp"
#include "pages.hpp"

namespace rockbottom::gui {

namespace {

struct Panel : Pages {
    static constexpr float kAir = 12;    // around the panel, for its shadow
    static constexpr float kEdge = 12, kBetween = 9;
    static constexpr float kVerdict = 54, kLevels = 92, kColumns = 40, kFlow = 30, kFoot = 30;

    static float hour_height() { return card_extra() + kTimelineExtra + kColumns; }
    static float flow_height() { return 2 * card_pad() + kFlowHead + 8 + kFlow; }
    /// All but the rows of the list of apps.
    static float fixed_height() { return 2 * (kAir + kEdge) + kVerdict + kLevels + hour_height() + flow_height() + card_extra() + kFoot + 5 * kBetween; }

    struct Level { const char* name; double part; std::string note; Tone tone; bool alarms; Page to; };
    static Node level(const Level& k) {
        const Theme& t = th();
        const auto f = static_cast<float>(k.part);
        constexpr float d = 56;
        return (v(node(dial(f, k.alarms ? load_tone(t, k.tone, f) : k.tone, d, 5, (text_owned(ui::fmt::pct(k.part)) | font(12.5f) | bold | fg(t.text_primary)).build())),
                  node(txt(k.name, Tier::small, t.text_primary, true)), node(txt(k.note, Tier::fine, t.text_secondary)))
                | gap(1) | align(Align::center) | grow(1) | width(0) | min_size(0, 0) | height(kLevels) | pad(2, 2) | radius(t.rounded(8))
                | hovered(bg(wash(t.text_primary, 0.06f))) | pointer_cursor | role(a11y::Role::button) | label(k.name) | id_of("level", static_cast<std::size_t>(k.to)) | on_click(to_page(k.to))).build();
    }
    static Node levels(const Model& m) {
        const Hues hue = hues(th());
        const Snapshot& s = m.snap;
        std::vector<Node> out;
        out.push_back(level({"CPU", s.cpu.total.v, s.cpu.temp_c > 0 ? std::to_string(std::lround(s.cpu.temp_c)) + "\u00b0" : std::to_string(s.cpu.logical) + " cores", hue.cpu, true, Page::Cpu}));
        out.push_back(level({"Memory", memory_share(s.mem), humanize_bytes(memory_in_use(s.mem)), hue.mem, true, Page::Memory}));
        if (!s.gpus.empty() && s.gpus.front().usage_known) {
            const auto& g = s.gpus.front();
            out.push_back(level({"GPU", g.usage.v, g.temp_c > 0 ? std::to_string(std::lround(g.temp_c)) + "\u00b0" : g.vendor, hue.gpu, false, Page::Graphics}));
        }
        if (const DiskInfo* d = main_disk(s)) out.push_back(level({"Disk", d->usage().v, humanize_bytes(d->total.value - std::min(d->used.value, d->total.value)) + " free", hue.disk, true, Page::Disks}));
        if (s.battery.present) out.push_back(level({"Battery", s.battery.percent / 100.0, s.battery.minutes_left > 0 ? ui::fmt::minutes_text(s.battery.minutes_left) : power_state(s.battery), hue.gpu, false, Page::Sensors}));
        return (h(std::move(out)) | gap(4) | width(pct(100)) | height(kLevels) | shrink(0)).build();
    }

    /// The last minute, or the last hour with who was busy in it.
    static inline bool minute = false;
    static Node cpu(const Model& m, float w) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const auto to = [](bool on) { return change([on](Model&) { minute = on; }); };
        Node pick = (h(node(chip("Minute", minute, to(true))), node(chip("Hour", !minute, to(false)))) | gap(6)).build();
        Node body = nothing();
        if (minute) {
            const auto from = m.cpu.v.size() > 60 ? m.cpu.v.end() - 60 : m.cpu.v.begin();
            body = level_chart("panel-cpu", {Curve{std::vector<float>(from, m.cpu.v.end()), hue.cpu, true, false, true}}, kTimelineExtra + kColumns);
        } else {
            const int pinned = moment_index(m.hour, m.moment);
            body = timeline(m.hour, pinned, w - card_sides(), kColumns, [](int i) {
                return change([i](Model& x) { const auto* s = x.hour.at(i); x.moment = !s || s->id == x.moment ? -1 : s->id; });
            });
        }
        return card("CPU", hue.cpu, std::move(pick), std::move(body), hour_height());
    }

    /// The busiest apps. While the pointer is on the list its rows stay where
    /// they are and only their figures change, or the one under a click could
    /// become another between aiming and clicking.
    static std::vector<const model::AppUse*> busiest(const Model& m, std::size_t count) {
        static std::vector<std::string> held;
        static bool by_memory = false;
        std::vector<const model::AppUse*> out;
        bool over = false;
        for (const auto& a : m.apps) over = over || ctx().hovered(node_id("panel-app", static_cast<std::size_t>(a.pid)));
        if ((over || m.menu || m.pending) && by_memory == m.map_by_memory)
            for (const auto& key : held)
                if (const auto it = std::find_if(m.apps.begin(), m.apps.end(), [&](const auto& a) { return a.key == key; }); it != m.apps.end() && out.size() < count) out.push_back(&*it);
        std::vector<const model::AppUse*> rest;
        for (const auto& a : m.apps) if (std::find(out.begin(), out.end(), &a) == out.end()) rest.push_back(&a);
        const std::size_t more = std::min(count - out.size(), rest.size());
        std::partial_sort(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(more), rest.end(), [&](const auto* a, const auto* b) {
            return m.map_by_memory || a->cpu == b->cpu ? a->mem > b->mem : a->cpu > b->cpu;
        });
        out.insert(out.end(), rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(more));
        by_memory = m.map_by_memory;
        held.clear();
        for (const auto* a : out) held.push_back(a->key);
        return out;
    }
    /// Ends everything the row adds up.
    static Change quit(int pid) {
        return change([pid](Model& x) {
            const ProcInfo* p = find(x, pid);
            if (!p) return;
            const Reach r = model::pids_of_app(x.snap.procs, *p).size() > 1 ? Reach::App : ui::plan_by_name(x.snap.procs, p->name).size() > 1 ? Reach::Namesakes : Reach::One;
            act(x, pid, r, SIGTERM);
        });
    }
    static Node apps(const Model& m, std::size_t count) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const bool mem = m.map_by_memory;
        const auto list_of = busiest(m, count);
        double most = mem ? 1 : 100;
        for (const auto* a : list_of) most = std::max(most, mem ? static_cast<double>(a->mem) : a->cpu);
        std::vector<Node> rows;
        for (const auto* a : list_of) {
            const auto share = static_cast<float>((mem ? static_cast<double>(a->mem) : a->cpu) / most);
            const Tone tone = mem ? hue.mem : load_tone(t, hue.cpu, 0.45f + 0.55f * static_cast<float>(std::clamp(a->cpu / 200.0, 0.0, 1.0)));
            const int pid = a->pid;
            const bool over = ctx().hovered(node_id("panel-app", static_cast<std::size_t>(pid)));
            std::vector<Node> cells;
            cells.push_back(filling(txt(a->name, Tier::small, t.text_primary)));
            cells.push_back((h(node(meter(t, share, {.height = to_px(5), .tone = tone, .glow = false, .ramp = {}}))) | width(64) | shrink(0)).build());
            cells.push_back(num_cell(mem ? humanize_bytes(Bytes{a->mem}) : ui::fmt::core_pct(a->cpu), 58, t.text_primary, true));
            cells.push_back((v(node(icon_button(Icon::close, "Quit", nullptr, quit(pid), false, 20))) | opacity(over ? 1.0f : 0.25f) | shrink(0)).build());
            rows.push_back(press_row(std::move(cells), "panel-app", static_cast<std::size_t>(pid), pick_app()(pid)));
        }
        const float tall = card_extra() + kRow * static_cast<float>(count);
        return card("Apps", mem ? hue.mem : hue.cpu, apps_head(m, true), (v(std::move(rows)) | width(pct(100))).build(), tall);
    }

    static Node foot() {
        const auto leave = [](const char* where) { return change([where](Model&) { g_panel_left = where; }); };
        return (h(node(deed("Open Rockbottom", "Enter", ButtonVariant::primary, leave(""))), spacer(),
                  node(deed("Terminal", "T", ButtonVariant::secondary, leave(kToTerminal))))
                | gap(8) | align(Align::center) | height(kFoot) | width(pct(100)) | shrink(0)).build();
    }

    static Node draw(const Model& m) {
        const Wearing wear(all_looks()[static_cast<std::size_t>(m.look)]);
        const Theme& t = th();
        g_unit = m.zoom;
        const float W = window().x - 2 * kAir, H = window().y - 2 * kAir, w = W - 2 * kEdge;
        const auto count = static_cast<std::size_t>(std::clamp(static_cast<int>((window().y - fixed_height()) / kRow + 0.01f), 1, 8));
        const Hues hue = hues(t);

        Node verdict = (v(node(banner(m, w, kVerdict))) | width(pct(100)) | shrink(0) | radius(t.rounded(8)) | pointer_cursor | label("Findings")
                        | id_of("verdict") | on_click(change([](Model& x) { show_all(x, All::Findings); }))).build();
        Node net = (v(node(panel_around(flow("panel-net", "down", m.rx.v, hue.rx, "up", m.tx.v, hue.tx, span_of(m.rx.v), kFlow), flow_height())))
                    | width(pct(100)) | shrink(0) | pointer_cursor | label("Network") | id_of("panel-net") | on_click(to_page(Page::Network))).build();
        Node inside = (v(node(std::move(verdict)), node(levels(m)), node(cpu(m, w)), node(std::move(net)), node(apps(m, count)), spacer(), node(foot()))
                       | gap(kBetween) | pad(kEdge) | size(W, H) | fg(t.text_primary)).build();

        const float round = t.rounded(14);
        // on_ground()'s two lights, for a shape with round corners: clipping cuts square
        const Look& k = worn();
        const float lit = k.light * (k.dark() ? 0.11f : 0.15f);
        const auto light = [&](Tone c, bool top) {
            return (box() | size(W, H * 0.45f) | absolute(0, top ? 0.0f : H * 0.55f) | radius(round)
                    | linear_gradient(c.fade(top ? lit : 0.0f), c.fade(top ? 0.0f : lit))).build();
        };
        Node root = (z(box() | size(W, H) | radius(round) | bg(t.background), node(light(t.accent, true)), node(light(hue.mem, false)), node(std::move(inside))) | size(W, H)).build();
        const bool covered = m.pending || m.menu;
        if (!m.toast.empty() && !covered)
            root = (z(node(std::move(root)), v(node(news(m, w))) | size(w, kNews) | absolute(kEdge, H - kNews - kEdge)) | size(W, H)).build();
        if (m.pending) root = (z(node(std::move(root)), box() | size(W, H) | radius(round) | bg(colors::black.fade(0.5f)) | absolute(0, 0)) | size(W, H)).build();
        const bool still = g_desk.still && g_desk.still();
        root = (v(node((v(node(std::move(root))) | size(W, H) | radius(round) | border(t.stroke(1), t.border_strong)
                        | shadow(to_px(kAir), colors::black.fade(t.mode == Mode::dark ? 0.55f : 0.28f), {0.0f, to_px(2)})
                        | id_of("panel-in") | starting(opacity(still ? 1.0f : 0.0f), translate(0, still ? 0.0f : -6.0f))
                        | transition(var::motion_ui, transition_props::opacity | transition_props::transform)).build())) | pad(kAir)).build();

        // over it: what the window shows for the same
        struct Layer { Node n; const char* id; Dismiss dismiss; bool at_pointer; };
        std::vector<Layer> over;
        if (m.menu) over.push_back({process_menu(m), "sheet-menu", m.pending ? Dismiss::modal : Dismiss::on_click_outside, true});
        if (m.pending) over.push_back({question(m, *m.pending), "sheet-ask", Dismiss::modal, false});
        for (std::size_t i = 0; i < over.size(); ++i) {
            Layer& l = over[i];
            if (ctx().overlays == nullptr) {   // drawn to a file
                Node placed = l.at_pointer ? (v(node(std::move(l.n))) | absolute(m.menu_at.x / g_unit, m.menu_at.y / g_unit)).build()
                                           : (v(node(std::move(l.n))) | size(window().x, window().y) | center | absolute(0, 0)).build();
                root = (z(node(std::move(root)), node(std::move(placed))) | size(window().x, window().y)).build();
                continue;
            }
            Overlay o{.content = (node(std::move(l.n)) | id_of("sheet-in", static_cast<std::size_t>(node_id(l.id)))).build(), .id = node_id(l.id),
                      .placement = l.at_pointer ? Placement::cursor : Placement::centered, .dismiss = l.dismiss, .layer = 20 + static_cast<int>(i), .scrim = 0.0f};
            if (l.at_pointer) o.at = m.menu_at;
            if (l.at_pointer && m.menu_anchor != 0) {   // a key opened it: under what it pressed
                o.anchor_id = m.menu_anchor;
                o.placement = Placement::below_start;
            }
            ctx().overlay(std::move(o));
        }
        return root;
    }
};

}  // namespace

Vec2 panel_size(int look, float zoom) {
    const Wearing wear(all_looks()[static_cast<std::size_t>(look)]);
    Ctx c;
    c.theme = all_looks()[static_cast<std::size_t>(look)].theme;
    const mayag::detail::ctx_scope scope(c);
    g_unit = zoom;
    return {to_px(404), to_px(Panel::fixed_height() + 5 * kRow)};
}

Node panel(const App::Model& m) { return Panel::draw(m); }

}  // namespace rockbottom::gui
