#pragma once
// gui/pages.hpp — what the window looks like: the frame, the overview, apps and
// process pages, and the sheets that open over them. subjects.cpp has the
// rest. Pure functions of App::Model.

#include "about.hpp"
#include "everything.hpp"
#include "kit.hpp"
#include "manage.hpp"
#include "subjects.hpp"
#include "widgets/logo.hpp"
#include "widgets/timeline.hpp"
#include "widgets/treemap.hpp"

#include <mayag/widget/text_field.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <span>

namespace rockbottom::gui {

struct Pages : Kit {
    // ── the frame ───────────────────────────────────────────────────────

    /// `trail` is the live figure at the end of the row, `key` what opens it.
    static Node nav_row(std::size_t id, Node icon, const char* name, std::string trail, Tone ink, const char* key, bool on, bool labels, Change c, float high) {
        const Theme& t = th();
        std::vector<Node> in;
        in.push_back((box() | size(std::max(t.mark, 2.0f), 16) | with_look(sheet_of(t).mark, t) | shrink(0)).build());
        in.push_back(std::move(icon));
        if (labels) {
            in.push_back(txt(name, Tier::body, on ? t.text_primary : t.text_secondary, on));
            in.push_back(spacer().build());
            in.push_back(txt(std::move(trail), Tier::fine, ink));
        }
        return (h(std::move(in)) | gap(9) | align(Align::center) | height(high) | pad(0, 10, 0, 4) | width(pct(100)) | shrink(0) | surface_caps | with_look(sheet_of(t).item, t)
                | group() | selected(on) | pointer_cursor | label(name) | tooltip(name, key) | id_of("nav", id) | on_click(std::move(c))).build();
    }

    /// The last six seconds of total CPU, quiet until there have been six.
    static std::vector<float> newest_load(const CpuInfo& c) {
        std::vector<float> v(6, 0.0f);
        const int n = std::clamp(c.total_hist_len, 0, 6);
        for (int i = 0; i < n; ++i) v[static_cast<std::size_t>(6 - n + i)] = c.total_history[static_cast<std::size_t>(c.total_hist_len - n + i)];
        return v;
    }

    /// `covered`: something lies over the page, so going to one uncovers it.
    static Node nav(const Model& m, bool labels, float tall, bool covered) {
        // sixteen rows that shrink with a short window; the machine's name only where it fits
        const float head = labels ? 52.0f : 44.0f, high = std::clamp((tall - head - 30) / 16 - 0.5f, 15.0f, 32.0f);
        const bool host_fits = tall > head + 30 + 16 * 34 + 76;
        const Theme& t = th();
        const Hues hue = hues(t);
        const Snapshot& s = m.snap;
        const DiskInfo* disk = main_disk(s);
        float heat = 0, warmest = 0;
        for (const auto& x : s.sensors) if (x.temp_c > 0) { heat = std::max(heat, model::sensor_heat(x)); warmest = std::max(warmest, x.temp_c); }
        std::vector<Node> items;
        // the wordmark, or in a narrow window the live mark
        items.push_back((h(node(labels ? wordmark(3.5f) : live_mark(newest_load(s.cpu), 26, 20)))
                         | align(Align::center) | height(head) | pad(0, 0, 0, labels ? 17 : 11) | shrink(0)).build());
        std::size_t at = 0;
        const auto add = [&](Node icon, const char* name, std::string trail, Tone ink) {
            static constexpr const char* kKeys[kPages] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"};
            const Page p = static_cast<Page>(at);
            items.push_back(nav_row(at, std::move(icon), name, std::move(trail), ink, kKeys[at], m.page == p, labels, covered ? change([p](Model& x) { keep_drawer(x); go(x, p); }) : to_page(p), high));
            ++at;
        };
        const auto symbol = [&](Icon i) { return glyph(i, 16, m.page == static_cast<Page>(at) ? t.readable(t.accent, 3.0f) : t.text_secondary); };
        // a subject shows its level twice: the small gauge, and the figure
        const auto subject = [&](const char* name, double f, Tone calm, bool alarms, std::string figure) {
            const auto x = static_cast<float>(f);
            const Tone c = alarms ? load_tone(t, calm, x) : calm;
            add(small_ring(x, c), name, std::move(figure), alarms && x > 0.80f ? legible(c, t.background, 4.5f) : t.text_secondary);
        };
        const Tone soft = t.text_disabled;
        add(symbol(Icon::home), "Overview", "", soft);
        add(symbol(Icon::layout), "Apps", m.have ? std::to_string(m.apps.size()) : "", soft);
        add(symbol(Icon::list_tree), "Processes", m.have ? std::to_string(s.procs.size()) : "", soft);
        subject("CPU", s.cpu.total.v, hue.cpu, true, ui::fmt::pct(s.cpu.total.v));
        subject("Memory", memory_share(s.mem), hue.mem, true, ui::fmt::pct(memory_share(s.mem)));
        subject("Disks", disk ? disk->usage().v : 0, hue.disk, true, disk ? ui::fmt::pct(disk->usage().v) : "");
        add(symbol(Icon::globe), "Network", m.rx.v.empty() ? "" : humanize_rate(ByteRate{static_cast<double>(m.rx.v.back() + m.tx.v.back())}), soft);
        const bool gpu = !s.gpus.empty() && s.gpus.front().usage_known;
        subject("Graphics", gpu ? s.gpus.front().usage.v : 0, hue.gpu, false, gpu ? ui::fmt::pct(s.gpus.front().usage.v) : "");
        subject("Sensors", static_cast<double>(heat), hue.rx, true, warmest > 0 ? std::to_string(static_cast<int>(warmest + 0.5f)) + "\u00b0" : "");
        add(symbol(Icon::key), "Users", "", soft);

        items.push_back(spacer().build());
        const auto tool = [&](std::size_t id, Icon i, const char* name, const char* key, Change c, std::string trail = {}, bool on = false) {
            items.push_back(nav_row(id, glyph(i, 16, t.text_secondary), name, trail.empty() ? key : std::move(trail), soft, key, on, labels, std::move(c), high));
        };
        tool(20, Icon::clock, m.paused ? "Resume" : "Pause", "Space", change([](Model& x) { x.paused = !x.paused; }));
        tool(24, Icon::refresh, "Refresh", "< >", change([](Model& x) { put_away(x); place_menu(x); x.rates = true; }), period_text(g_refresh.load(std::memory_order_relaxed)), m.rates);
        tool(21, Icon::palette, "Themes", "T", change([](Model& x) { open_gallery(x); }), {}, m.picking);
        tool(25, Icon::pencil, "Fonts", "F", change([](Model& x) { open_fonts(x); }), {}, m.fonts);
        tool(22, Icon::command, "Shortcuts", "?", change([](Model& x) { open_help(x); }));   // and F1
        tool(23, Icon::sparkles, "About", "", change([](Model& x) { open_about(x); }));
        if (labels && host_fits) {
            std::string host = s.hostname;
            if (host.ends_with(".local")) host.resize(host.size() - 6);
            items.push_back((v(node(txt(host, Tier::small, t.text_secondary, true)), node(txt(s.system.empty() ? s.kernel : s.system, Tier::fine, t.text_disabled)),
                               node(txt("up " + ui::fmt::age(s.uptime_sec), Tier::fine, t.text_disabled))) | gap(2) | pad(8, 10, 2, 17) | shrink(0)).build());
        }
        return (v(std::move(items)) | gap(2) | width(labels ? 184.0f : 46.0f) | shrink(0) | height(pct(100))).build();
    }

    /// `tall` with room for two lines puts the detail under the verdict.
    static Node banner(const Model& m, float w, float tall) {
        const Theme& t = th();
        const model::Reading vd = model::read_all(m.snap);
        const Tone c = level_tone(t, vd.level);
        const Tone ground = wash(c, vd.level == Health::Calm ? 0.06f : 0.14f);
        if (w < 560) {
            std::vector<Node> says = list(txt(m.have ? vd.text : "Taking the first sample\u2026", Tier::body, t.text_primary, true));
            if (tall > 50) says.push_back(txt(vd.detail, Tier::fine, t.text_secondary));
            std::vector<Node> in = list(dot(c, 10), (v(std::move(says)) | gap(1) | grow(1) | width(0) | min_size(0, 0)).build());
            if (tall <= 50 && m.have && !vd.detail.empty())   // one line: beside the verdict instead of under it
                in.back() = (h(node(txt(vd.text, Tier::body, t.text_primary, true)), node(filling(txt(vd.detail, Tier::small, t.text_secondary)))) | gap(10) | align(Align::center) | grow(1) | width(0) | min_size(0, 0)).build();
            if (m.paused) in.push_back((h(node(txt("Paused", Tier::small, legible(t.warning, ground), true))) | shrink(0)).build());
            return lit_panel((h(std::move(in)) | gap(12) | align(Align::center) | width(pct(100)) | height(tall - 2)).build(), c, vd.level == Health::Calm ? 0.10f : 0.22f, 0, 14);
        }
        std::vector<Node> in;
        in.push_back(dot(c, 10));
        in.push_back((h(node(txt(m.have ? vd.text : "Taking the first sample\u2026", Tier::body, t.text_primary, true))) | shrink(0)).build());
        in.push_back(filling(txt(vd.detail, Tier::small, t.text_secondary)));
        if (m.paused) in.push_back(txt("Paused", Tier::small, legible(t.warning, ground), true));
        else {
            // Linux says how long tasks sat waiting; that beats a load average
            struct Wait { const char* what; const PsiEntry& p; };
            // and in few words, for the room is the detail's: it names the culprit
            std::vector<Node> waits;
            for (const Wait x : {Wait{"CPU", m.snap.psi.cpu}, Wait{"memory", m.snap.psi.mem}, Wait{"disk", m.snap.psi.io}})
                if (x.p.available && x.p.some_avg10 >= 5)
                    waits.push_back(txt(std::string(x.what) + " " + ui::fmt::pct(x.p.some_avg10 / 100), Tier::small, legible(x.p.some_avg10 > 20 ? t.danger : t.warning, ground), true));
            if (!waits.empty()) {
                waits.insert(waits.begin(), txt("waiting on", Tier::small, t.text_secondary));
                in.push_back((h(std::move(waits)) | gap(8) | align(Align::center) | shrink(0)
                              | tooltip("How much of the last 10 seconds something waited its turn")).build());
            } else {
                const auto& load = m.snap.cpu.loadavg;
                in.push_back(txt(load[0] > load[2] * 1.15 ? "load, rising" : load[0] < load[2] * 0.85 ? "load, easing" : "load", Tier::small, t.text_secondary));
                in.push_back(txt(ui::fmt::fixed2(load[0]), Tier::small, t.text_primary, true));
            }
        }
        if (m.have && w > 700) in.push_back(chip("Show all", false, change([](Model& x) { show_all(x, All::Findings); })));
        return lit_panel((h(std::move(in)) | gap(12) | align(Align::center) | width(pct(100)) | height(42)).build(), c, vd.level == Health::Calm ? 0.10f : 0.22f, 0, 16);
    }

    static Node by_switch(const Model& m) {
        const auto to = [](bool mem) { return change([mem](Model& x) { x.map_by_memory = mem; }); };
        return (h(node(chip("CPU", !m.map_by_memory, to(false))), node(chip("Memory", m.map_by_memory, to(true)))) | gap(6)).build();
    }

    /// The switch, and where there is room for it the way to all of them.
    static Node apps_head(const Model& m, bool roomy) {
        std::vector<Node> in;
        if (roomy) in.push_back(all_chip(All::Apps, m.apps.size()));
        in.push_back(by_switch(m));
        return (h(std::move(in)) | gap(14) | align(Align::center) | shrink(0)).build();
    }

    // ── overview ────────────────────────────────────────────────────────

    static Node overview(const Model& m, float w, float tall) {
        const float flow_h = 56, hour_h = 64;
        const float stats = metrics_height(m, w), hour = card_extra() + kTimelineExtra + hour_h, flows = card_extra() + kFlowHead + 8 + flow_h;
        const float map = std::max(196.0f, tall - stats - hour - flows - 3 * kGap);
        return paged(m, w, tall, [&](float iw) {
            const Hues hue = hues(th());
            const bool two = iw >= 780;
            const float lw = two ? std::floor(iw * 0.62f) : iw, inner = map - card_extra();
            std::vector<Node> mid = list(cell(card("Apps", hue.cpu, apps_head(m, lw > 420), treemap(m.apps, m.map_by_memory, lw - card_sides(), inner, pick_app()), map), lw));
            if (two)
                mid.push_back(cell(card(m.map_by_memory ? "Largest processes" : "Busiest processes", m.map_by_memory ? hue.mem : hue.cpu, all_chip(m.map_by_memory ? All::Memory : All::Cpu, m.snap.procs.size()),
                                        ranking(heaviest(m.snap.procs, m.map_by_memory ? By::Memory : By::Cpu, static_cast<int>(inner / kRow), hue), "top", pick_pid()), map), iw - lw - kGap));
            return column(list(metrics(m, iw), hour_card(m, iw, hour_h, hour), row(std::move(mid)),
                               abreast(iw, list(card("Network", hue.rx, nothing(), flow("net", "down", m.rx.v, hue.rx, "up", m.tx.v, hue.tx, span_of(m.rx.v), flow_h), flows),
                                                card("Disk activity", hue.disk, nothing(), flow("io", "read", m.rd.v, hue.disk, "write", m.wr.v, hue.write, span_of(m.rd.v), flow_h), flows)))));
        });
    }

    /// How the cards of the overview are laid out in `w`: all in one row, or in
    /// two without their trends. Where not even that fits, the last ones go.
    struct Shelf { std::size_t per, shown; bool brief; };
    static Shelf shelve(std::size_t n, float w) {
        const auto room = static_cast<std::size_t>(std::clamp(static_cast<int>((w + kGap) / (164 + kGap)), 2, 5));
        if (n <= room) return {n, n, false};
        const std::size_t half = (n + 1) / 2;
        return half <= room ? Shelf{half, n, true} : Shelf{room, room * 2, true};
    }
    static std::size_t metric_count(const Snapshot& s) {
        return 2 + (main_disk(s) ? 1u : 0u) + (!s.gpus.empty() && s.gpus.front().usage_known ? 1u : 0u) + (s.battery.present ? 1u : 0u);
    }
    static float metrics_height(const Model& m, float w) {
        const Shelf k = shelve(metric_count(m.snap), w);
        return k.brief ? 2 * metric_height(true) + kGap : metric_height();
    }

    static Node metrics(const Model& m, float w) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const Snapshot& s = m.snap;
        const Shelf shelf = shelve(metric_count(s), w);
        std::vector<Node> out;
        const auto add = [&](const Metric& k, Change to) { if (out.size() < shelf.shown) out.push_back(metric_card(k, span_of(*k.trend), shelf.brief, std::move(to))); };
        const std::string cores = std::to_string(s.cpu.logical) + " cores";
        const bool hot = s.cpu.temp_c > 0;
        add({"CPU", s.cpu.total.v, hot ? ui::fmt::fixed1(static_cast<double>(s.cpu.temp_c)) + "\u00b0" : cores, hot ? cores : "", hue.cpu, true, &m.cpu.v, 1.0f},
            to_page(Page::Cpu));
        add({"Memory", memory_share(s.mem), humanize_bytes(memory_in_use(s.mem)), "of " + humanize_bytes(s.mem.total), hue.mem, true, &m.mem.v, 1.0f},
            to_page(Page::Memory));
        if (const DiskInfo* disk = main_disk(s))
            add({"Disk", disk->usage().v, humanize_bytes(disk->total.value - std::min(disk->used.value, disk->total.value)) + " free",
                 "of " + humanize_bytes(disk->total), hue.disk, true, &m.io.v, 0.0f}, to_page(Page::Disks));
        if (!s.gpus.empty() && s.gpus.front().usage_known) {
            const auto& g = s.gpus.front();
            // the maker's name is what the card has no room for
            const std::string name = !g.vendor.empty() && g.name.starts_with(g.vendor + " ") ? g.name.substr(g.vendor.size() + 1) : g.name;
            std::string note = g.temp_c > 0 ? std::to_string(static_cast<int>(g.temp_c + 0.5f)) + "\u00b0" : "";
            if (g.mem_total.value) note += (note.empty() ? "" : ", ") + humanize_bytes(g.mem_used) + " of " + humanize_bytes(g.mem_total);
            add({"GPU", g.usage.v, name, g.cores > 0 ? std::to_string(g.cores) + " cores" : note.empty() ? g.vendor : note, hue.gpu, false, &m.gpu.v, 1.0f}, to_page(Page::Graphics));
        }
        if (s.battery.present) {
            const Battery& b = s.battery;
            const bool low = b.percent <= 10 && !b.on_mains();
            add({"Battery", b.percent / 100.0, power_state(b), power_note(b),
                 low ? t.danger : hue.gpu, false, &m.bat.v, 1.0f}, to_page(Page::Sensors));
        }
        if (!shelf.brief) return row(std::move(out));
        std::vector<Node> first, second;
        for (std::size_t i = 0; i < out.size(); ++i) (i < shelf.per ? first : second).push_back(std::move(out[i]));
        return column(list(row(std::move(first)), row(std::move(second))));
    }

    static Node hour_card(const Model& m, float w, float columns, float tall) {
        const Theme& t = th();
        const int pinned = moment_index(m.hour, m.moment);
        return card(timeline_title(m.hour), hues(t).cpu, txt(pinned >= 0 ? "Click it again to let go" : "Click a moment to keep it", Tier::fine, t.text_disabled),
                    timeline(m.hour, pinned, w - card_sides(), columns, [](int i) {
                        return change([i](Model& x) {
                            const auto* s = x.hour.at(i);
                            x.moment = !s || s->id == x.moment ? -1 : s->id;
                        });
                    }), tall);
    }

    static const DiskInfo* main_disk(const Snapshot& s) {
        const DiskInfo* best = nullptr;
        for (const auto& d : s.disks) if (d.total.value && (!best || d.used.value > best->used.value)) best = &d;
        return best;
    }

    // ── apps and processes ──────────────────────────────────────────────

    static Node apps_page(const Model& m, float w, float tall) {
        const Hues hue = hues(th());
        return card((w < 520 ? "Apps by " : "Every app, sized by ") + std::string(m.map_by_memory ? "memory" : "CPU"), m.map_by_memory ? hue.mem : hue.cpu, apps_head(m, w > 420),
                    treemap(m.apps, m.map_by_memory, w - card_sides(), tall - card_extra(), pick_app()), tall);
    }

    /// What the table's rows and headings do.
    struct TableActs {
        static Change sort_by(SortKey k) { return change([k](Model& x) { App::sort_by(x, k); }); }
        /// As in a file manager: with Ctrl or Command one more, with Shift all up to here.
        static auto press(int pid) {
            return [pid](const Clicked& c) {
                return change([pid, menu = c.button == MouseButton::right, more = c.mods.primary(), range = c.mods.shift](Model& x) {
                    if (menu) open_menu(x, pid);
                    else if (range) tick_to(x, pid);
                    else if (more) { App::tick(x, pid, !x.ticked.contains(pid)); x.selected = pid; }
                    else open(x, pid);
                });
            };
        }
        static auto tick(int pid) {
            return [pid](const Clicked& c) {
                return change([pid, range = c.mods.shift](Model& x) {
                    if (range) { tick_to(x, pid); return; }
                    App::tick(x, pid, !x.ticked.contains(pid));
                    x.selected = pid;
                });
            };
        }
        static Change fold(int pid) { return change([pid](Model& x) { App::fold(x, pid); }); }
        static Change go_to(int pid) { return change([pid](Model& x) { App::go_to(x, pid); }); }
        static Change end(int pid) { return change([pid](Model& x) { x.selected = pid; act(x, pid, Reach::One, SIGTERM); }); }
        static Change freeze(int pid) { return change([pid](Model& x) { x.selected = pid; App::freeze(x, pid, Reach::One); }); }
        static Change menu(int pid) { return change([pid](Model& x) { open_menu(x, pid); }); }
        static Change scrolled(ScrollOp op) { return change([op = std::move(op)](Model& x) { op(x.scroll); }); }
    };

    static Node processes(const Model& m, float w, float tall) {
        const Theme& t = th();
        const auto rows = order(m);
        const bool wide = w > 760;
        std::vector<Node> bar;
        bar.push_back((h(node(glyph(Icon::search, 15, m.typing ? t.accent : t.text_disabled)),
                         h(node(text_field(t, m.filter, m.typing, node_id("filter"), wide ? "Filter: name, pid, user:me, cpu:>20, mem:>1g, !not" : "Filter", to_px(t.type(Tier::small)))))
                             | grow(1) | min_size(0, 0) | skip_tab)   // Tab stops at the bar around it, and Enter there starts typing
                       | gap(9) | align(Align::center) | grow(1) | min_size(0, 0) | on_click(change([](Model& x) { x.typing = x.drop_focus = true; }))).build());
        if (!m.filter.text.empty()) bar.push_back(close_button(change([](Model& x) { x.filter = {}; x.typing = false; x.scroll.offset = {}; })));
        if (wide) {
            struct Quick { const char* name; const char* query; };
            for (const Quick q : {Quick{"Mine", "user:me"}, Quick{"Busy", "cpu:>5"}, Quick{"Large", "mem:>500m"}}) {
                const bool on = m.filter.text == q.query;
                bar.push_back(chip(q.name, on, change([on, q](Model& x) { set_filter(x, on ? "" : q.query); })));
            }
            bar.push_back((box() | size(1, 18) | bg(t.border) | shrink(0)).build());
        }
        bar.push_back(chip("Tree", m.tree, change([](Model& x) { set_tree(x, !x.tree); })));
        if (m.tree && w > 620) {
            bar.push_back(icon_button(Icon::minus_square, "Fold the quiet branches", "-", change([](Model& x) { prune(x, Prune::Quiet); }), false, 26));
            bar.push_back(icon_button(Icon::plus_square, "Unfold everything", "+", change([](Model& x) { prune(x, Prune::None); }), false, 26));
        }
        const int folded = std::accumulate(rows.hidden.begin(), rows.hidden.end(), 0);   // there all the same
        if (w > 440) bar.push_back((h(node(txt(std::to_string(rows.procs.size() + static_cast<std::size_t>(folded)) + (m.filter.text.empty() ? " processes" : " found"), Tier::small, t.text_secondary))) | shrink(0)).build());
        std::vector<Node> parts = list((h(std::move(bar)) | gap(8) | align(Align::center) | width(pct(100)) | shrink(0)).build(),
                                       process_table(rows, TableMarks{m.sort, m.desc, m.selected, m.pinned, m.ticked, m.asked}, m.scroll, w - card_sides(), TableActs{}));
        if (!m.ticked.empty()) parts.push_back(several_bar(m, rows, w - card_sides()));
        return panel_around((v(std::move(parts)) | gap(10) | width(pct(100)) | height(tall - 2 * card_pad()) | min_size(0, 0)).build(), tall);
    }

    // ── sheets over the page ────────────────────────────────────────────

    /// One look drawn in itself: its light, a panel, its button and its chart
    /// colours.
    static Node sample_of(const Look& k) {
        return themed(k.theme, [&k, round = th().rounded(7)] {
            const Wearing wear(k);
            const Theme& t = th();
            const Hues& hue = k.hue;
            const float glow = std::min(k.light, 1.5f) * (k.dark() ? 0.22f : 0.16f);
            std::vector<Node> dots;
            for (const Tone c : {hue.cpu, hue.mem, hue.gpu, hue.write, hue.tx}) dots.push_back(dot(c, 7));
            Node panel = (v(h(node(txt("72%", Tier::small, t.text_primary, true)), spacer(),
                              h(node(nothing())) | surface_caps | with_look(sheet_of(t).primary, t) | pad(0) | size(20, 10)) | align(Align::center) | width(pct(100)),
                            node(meter(t, 0.72f, {.height = to_px(4), .tone = hue.cpu, .glow = false, .ramp = {}})), h(std::move(dots)) | gap(4))
                          | surface_caps | with_look(sheet_of(t).card, t) | gap(6) | pad(7, 9) | width(pct(100))).build();
            return (v(node(std::move(panel))) | pad(8, 9) | width(pct(100)) | height(70) | justify(Justify::center) | radius(round)
                    | linear_gradient(mix(t.background, t.accent, glow), mix(t.background, hue.mem, glow * 0.8f), {0, 0}, {1, 1})).build();
        }).build();
    }

    /// Every look, beside the page: what is picked is worn at once, so it is
    /// judged on the real thing.
    static Node gallery(const Model& m, float w) {
        const Theme& t = th();
        const auto& all = all_looks();
        const auto shown = shown_looks(m);
        constexpr float kAir = 10;
        const float tile = (w - card_sides() - (12 + t.spaced(2)) / g_unit - kAir * static_cast<float>(kGalleryColumns - 1)) / static_cast<float>(kGalleryColumns);
        const auto one = [&](int i) {
            const Look& k = all[static_cast<std::size_t>(i)];
            const bool on = i == m.look;
            return (v(v(node(sample_of(k))) | width(pct(100)) | radius(t.rounded(8)) | border(2, on ? t.accent : t.border.fade(0.0f)) | hovered(border_color(on ? t.accent : t.text_disabled)),
                      h(node(filling(txt(k.name, Tier::fine, on ? t.text_primary : t.text_secondary, on))), node(on ? glyph(Icon::check, 11, t.readable(t.accent)) : nothing())) | align(Align::center) | height(16) | width(pct(100)) | pad(0, 3))
                    | gap(4) | width(tile) | shrink(0) | pointer_cursor | label(k.name) | tooltip(k.name) | id_of("look", static_cast<std::size_t>(i))
                    | on_click(change([i](Model& x) { x.look = x.look_before = i; x.follow = false; save(x); }))).build();
        };
        const int rows = (static_cast<int>(shown.size()) + kGalleryColumns - 1) / kGalleryColumns;
        // (the arrows walk the tiles, so Tab passes them by; and the field is typed into as it stands)
        auto tiles = v(virtual_list(m.look_scroll, rows, to_px(kLookRow), [&](int r) -> Node {
            std::vector<Node> line;
            for (int c = 0; c < kGalleryColumns; ++c)
                if (const auto at = static_cast<std::size_t>(r * kGalleryColumns + c); at < shown.size()) line.push_back(one(shown[at]));
            return (h(std::move(line)) | gap(kAir) | height(kLookRow) | width(pct(100)) | shrink(0)).build();
        })) | width(pct(100)) | skip_tab;
        const auto kind = [&](const char* name, int which) {
            return chip(name, m.look_kind == which, change([which](Model& x) { x.look_kind = which; show_look(x, true); }));
        };
        Node found = shown.empty() ? (v(node(glyph(Icon::palette, 22, t.text_disabled)), node(txt("No theme by that name", Tier::body, t.text_secondary, true))) | gap(8) | center | grow(1) | width(pct(100))).build()
                                   : (h(node(scroll_view(ctx(), "looks", m.look_scroll, std::move(tiles), [](ScrollOp op) { return change([op](Model& x) { op(x.look_scroll); }); })))
                                      | grow(1) | height(0) | width(pct(100)) | min_size(0, 0)).build();
        static const std::string hint = "Search " + std::to_string(all.size()) + " themes";   // the field keeps a view of it
        Node inside = (v(node(sheet_head("Themes", "Arrows try one, Enter keeps it, Tab reaches the rest.", change([](Model& x) { keep_look(x); }))),
                         h(node(text_field(t, m.look_query, true, node_id("look-query"), hint, to_px(t.type(Tier::small))))) | width(pct(100)) | shrink(0) | skip_tab,
                         h(node(kind("All", 0)), node(kind("Dark", 1)), node(kind("Light", 2)), spacer(), node(g_desk.dark ? chip("Match the system", m.follow, change([](Model& x) { follow_system(x, !x.follow); })) : aside(std::to_string(shown.size())))) | gap(6) | align(Align::center) | width(pct(100)) | shrink(0),
                         node(std::move(found)))
                       | gap(12) | width(pct(100)) | grow(1) | min_size(0, 0)).build();
        return (v(node(panel_around(std::move(inside)))) | width(w) | shrink(0) | height(pct(100)) | id_of("gallery") | focus_scope
                | starting(opacity(0.0f), translate(24, 0)) | transition(var::motion_ui, transition_props::opacity | transition_props::transform)).build();
    }

    /// Every family there is, each row in its own letters. As with the themes,
    /// what is picked is worn at once.
    static Node font_drawer(const Model& m, float w) {
        const Theme& t = th();
        const auto shown = shown_fonts(m);
        const std::string& worn_ = m.figuring ? m.figures : m.font;
        auto rows = v(virtual_list(m.font_scroll, static_cast<int>(shown.size()), to_px(kFontRow), [&](int i) -> Node {
            const Family* f = shown[static_cast<std::size_t>(i)];
            const std::string name = f ? f->name : m.figuring ? "Same as the text" : "Rockbottom's own";
            const bool on = f ? f->name == worn_ : worn_.empty();
            const auto slot = static_cast<std::size_t>(i) % custom_family_count;
            const bool in = f && m.font_in[slot] == f->name;   // until its file is read, the row waits in grey
            const FontFamily face = in ? custom_family(slot) : FontFamily::ui;
            Node big = (text_owned(name) | font(17) | family(face) | fg(in || !f ? t.text_primary : t.text_disabled) | ellipsis | min_size(0, 0)).build();
            Node small = (text_owned(f ? "0123456789  42.7%  1.8G" : m.figuring ? "Numbers go with the words" : "Made for this window") | font(t.type(Tier::small)) | family(face) | fg(t.text_secondary) | ellipsis | min_size(0, 0)).build();
            return (h(v(node(std::move(big)), node(std::move(small))) | gap(3) | grow(1) | width(0) | min_size(0, 0),
                      node(f && f->monospace ? pill("fixed", t.text_secondary) : nothing()), node(on ? glyph(Icon::check, 14, t.readable(t.accent)) : nothing()))
                    | gap(8) | align(Align::center) | height(kFontRow - 4) | margin(0, 0, 4, 0) | pad(0, 12) | width(pct(100)) | shrink(0) | radius(t.rounded(7)) | bg(on ? wash(t.accent, 0.16f) : t.surface.fade(0.0f))
                    | border(1, on ? t.accent : t.border.fade(0.0f)) | hovered(bg(wash(on ? t.accent : t.text_primary, on ? 0.22f : 0.06f))) | pointer_cursor | label(name) | id_of("font", static_cast<std::size_t>(i))
                    | on_click(change([pick = f ? f->name : std::string{}](Model& x) { worn_font(x) = pick; }))).build();
        })) | width(pct(100)) | skip_tab;
        const auto part = [&](const char* name, bool figures) {
            return chip(name, m.figuring == figures, change([figures](Model& x) { x.figuring = figures; show_font(x, true); }));
        };
        const auto kind = [&](const char* name, int which) {
            return chip(name, m.font_kind == which, change([which](Model& x) { x.font_kind = which; show_font(x, true); }));
        };
        std::vector<Node> kinds = list(kind("Suggested", 0), kind("All", 1));
        if (!m.figuring) kinds.push_back(kind("Fixed width", 2));   // numbers are offered no others
        kinds.push_back(spacer().build());
        kinds.push_back(aside(std::to_string(shown.size())));
        Node found = shown.empty() ? (v(node(glyph(Icon::pencil, 22, t.text_disabled)), node(txt("No font by that name", Tier::body, t.text_secondary, true))) | gap(8) | center | grow(1) | width(pct(100))).build()
                                   : (h(node(scroll_view(ctx(), "fonts", m.font_scroll, std::move(rows), [](ScrollOp op) { return change([op](Model& x) { op(x.font_scroll); }); })))
                                      | grow(1) | height(0) | width(pct(100)) | min_size(0, 0)).build();
        static const std::string hint = "Search " + std::to_string(typo::system::Database::instance().families().size()) + " fonts";
        Node inside = (v(node(sheet_head("Fonts", "Arrows try one, Enter keeps it, Tab reaches the rest.", change([](Model& x) { keep_font(x); }))),
                         h(node(part("Text", false)), node(part("Numbers", true)), spacer(),
                           node(icon_button(Icon::minus, "Smaller text", nullptr, change([](Model& x) { resize_text(x, -1); }), false, 24)),
                           h(node(txt(std::to_string(std::lround(m.zoom * 100)) + "%", Tier::small, t.text_primary, true))) | width(38) | center | shrink(0),
                           node(icon_button(Icon::plus, "Larger text", nullptr, change([](Model& x) { resize_text(x, 1); }), false, 24))) | gap(6) | align(Align::center) | width(pct(100)) | shrink(0),
                         h(node(text_field(t, m.font_query, true, node_id("font-query"), hint, to_px(t.type(Tier::small))))) | width(pct(100)) | shrink(0) | skip_tab,
                         h(std::move(kinds)) | gap(6) | align(Align::center) | width(pct(100)) | shrink(0),
                         node(std::move(found)))
                       | gap(12) | width(pct(100)) | grow(1) | min_size(0, 0)).build();
        return (v(node(panel_around(std::move(inside)))) | width(w) | shrink(0) | height(pct(100)) | id_of("font-drawer") | focus_scope
                | starting(opacity(0.0f), translate(24, 0)) | transition(var::motion_ui, transition_props::opacity | transition_props::transform)).build();
    }

    /// How often to look, and what looking that often costs.
    static Node rate_menu(const Model& m) {
        const Theme& t = th();
        const int now = g_refresh.load(std::memory_order_relaxed);
        const auto step = [&](Icon i, const char* name, const char* key, int by) {
            return icon_button(i, name, key, change([by](Model& x) { set_refresh(x, g_refresh.load(std::memory_order_relaxed) + by); }), false, 28);
        };
        std::vector<Node> up, down;
        for (const int ms : {250, 500, 1000, 2000, 3000, 5000})
            (ms < 2000 ? up : down).push_back((v(node(chip(period_text(ms), ms == now, change([ms](Model& x) { set_refresh(x, ms); })))) | align(Align::center) | grow(1) | width(0)).build());
        const ProcInfo* self = find(m, self_pid());
        return sheet((v(node(txt("Refresh every", Tier::small, t.text_secondary, true)),
                        h(node(step(Icon::minus, "Faster", ">", -250)), h(node(txt(period_text(now), Tier::title, t.text_primary, true))) | grow(1) | center, node(step(Icon::plus, "Slower", "<", 250))) | align(Align::center) | width(pct(100)),
                        h(std::move(up)) | gap(6) | width(pct(100)), h(std::move(down)) | gap(6) | width(pct(100)),
                        node(txt(self ? "rb uses " + ui::fmt::fixed1(self->cpu) + "% of one core now" : "Faster costs more CPU", Tier::fine, t.text_disabled)))
                      | gap(10) | width(pct(100))).build(), 224, 14);
    }

    /// The logo with its pitch, as the terminal's help screen opens.
    static Node splash() {
        const Theme& t = th();
        if (window().x < 560) return (h(node(wordmark(5))) | justify(Justify::center) | width(pct(100)) | pad(4, 0)).build();
        Node says = (v(node(txt(std::string(brand::kPitch), Tier::body, t.text_primary, true)),
                       node(txt("The one system monitor that reads", Tier::small, t.text_secondary)), node(txt("the scary numbers for you.", Tier::small, t.text_secondary)))
                     | gap(3) | grow(1) | width(0) | min_size(0, 0)).build();
        return lit_panel((h(node(wordmark(5)), node(std::move(says))) | gap(28) | align(Align::center) | width(pct(100))).build(), hues(t).mem, 0.12f, 18, 20);
    }

    static Node shortcuts() {
        const Theme& t = th();
        struct Row { const char* key; const char* does; };
        static constexpr Row kLeft[] = {{"1 \u2013 0", "Go to a page"}, {"/", "Filter processes"}, {"\u2191 \u2193", "Choose a process"}, {"\u2190 \u2192", "Fold, or go to the parent"}, {"Enter", "Open it"}, {"Menu", "What can be done to it"},
                                        {"\u21e7 \u2193", "Select several"}, {"*", "Pin it to the top"}, {"c m i", "Sort by CPU, mem, disk"}, {"n p o", "By name, pid, port"}, {"t", "List or tree"}, {"+ \u2212", "Unfold it, fold the quiet"}, {"A", "Show all of a list"}, {"Tab", "To the next button; Enter presses"}, {"Esc", "Close, or clear"}};
        static constexpr Row kRight[] = {{"x", os::kWindows ? "Close the process" : "End the process"}, {"X", os::kWindows ? "Close all of its name" : "End all of its name"}, {"K", os::kWindows ? "End task" : "Force kill it"}, {"z", "Pause it, or resume it"},
                                         {"r", os::kWindows ? "Its priority" : "Its priority and signals"}, {"g G", "First, last"}, {"R", "Turn the order around"}, {"Space", "Freeze the picture"}, {"< >", "Refresh slower, faster"}, {"T", "Themes"}, {"F", "Fonts"}, {kZoomKeys, "Text size, 0 resets"}, {"? F1", "This list"}, {"q", kCloses}};
        constexpr float kRows = 15;
        const bool logo = window().y > 640;
        const float high = std::clamp((window().y - 150) / kRows, 25.0f, 29.0f);
        const Shrunk fit(130 + kRows * high + (logo ? 116.0f : 0.0f));
        const auto col = [&](std::span<const Row> rows) {
            std::vector<Node> out;
            for (const Row& r : rows)
                out.push_back((h(h(node(key_cap(r.key))) | width(62) | shrink(0), node(filling(txt(r.does, Tier::small, t.text_primary)))) | align(Align::center) | width(pct(100)) | height(high)).build());
            return (v(std::move(out)) | grow(1) | width(0) | min_size(0, 0)).build();
        };
        Node both = (h(node(col(kLeft)), node(col(kRight))) | gap(20) | width(pct(100))).build();
        std::vector<Node> parts = list(sheet_head("Shortcuts", "Ending a process always asks first.", change([](Model& x) { x.help = false; })));
        if (logo) parts.push_back(splash());
        parts.push_back(std::move(both));
        return sheet(column(std::move(parts), 16), 620);
    }
#if MAYA_PLATFORM_MACOS
    static constexpr const char* kZoomKeys = "\u2318 + \u2212";
    static constexpr const char* kCloses = "Close to the menu bar";
#else
    static constexpr const char* kCloses = os::kWindows ? "Close to the tray" : "Quit";
    static constexpr const char* kZoomKeys = "Ctrl + \u2212";
#endif

    // ── all of it ───────────────────────────────────────────────────────

    /// The ground everything stands on: two soft lights in the look's own
    /// colours, one above the sidebar and one below the far corner.
    static Node on_ground(Node frame, float W, float H) {
        const Theme& t = th();
        const Look& k = worn();
        const float s = k.light * (k.dark() ? 0.11f : 0.15f);
        const Tone a = t.accent, b = k.hue.mem;
        return (z(box() | size(W, H) | bg(t.background),
                  box() | size(W * 0.95f, H * 1.15f) | absolute(W * -0.32f, H * -0.55f) | radial_gradient(a.fade(s), a.fade(0.0f)),
                  box() | size(W * 0.95f, H * 1.15f) | absolute(W * 0.42f, H * 0.38f) | radial_gradient(b.fade(s * 0.85f), b.fade(0.0f)),
                  v(node(std::move(frame))) | size(W, H) | absolute(0, 0))
                | size(W, H) | clip).build();
    }

    /// A title bar for desktops that draw none: the strip above the page, which
    /// moves the window, and at its end the three buttons.
    static Node title_buttons() {
        using K = WindowAction::Kind;
        return (h(node(icon_button(Icon::minus, "Minimize", nullptr, Wm{K::minimize})), node(icon_button(Icon::maximize, "Maximize", nullptr, Wm{K::toggle_maximize})),
                  node(icon_button(Icon::close, "Close", nullptr, Quit{}))) | gap(4) | align(Align::center)).build();
    }

    static Node draw(const Model& m) {
        const Wearing wear(all_looks()[static_cast<std::size_t>(m.look)]);
        const Ctx& c = ctx();
        const Theme& t = c.theme;
        const Vec2 px = c.size.x > 0 && c.size.y > 0 ? c.size : Vec2{1280, 860};
        g_window = px;
        g_unit = unit_for(px, m.zoom);
        const float W = px.x / g_unit, H = px.y / g_unit;
        constexpr float kPad = 14;
        const bool labels = W >= 1080;
        const float room = W - 2 * kPad - (labels ? 184.0f : 46.0f) - kGap;
        const float drawer = m.picking || m.fonts ? (labels ? 404.0f : 320.0f) : 0.0f;
        // the window's own buttons stand over the sidebar, and at the smallest text over the page's corner too
        const float title = std::max(kPad, title_room() + (labels ? 6.0f : 4.0f)), over_nav = title_room() > 0 ? title : kPad;
        const float over_page = bare() ? kTitle : title_room() > 0 && (2 * kPad + (labels ? 184.0f : 46.0f)) * g_unit < 72 ? title : kPad;
        // beside the page, or over it where the page would be left a sliver
        const bool covered = drawer > 0 && room - drawer - kGap < 340;
        const float w = drawer > 0 && !covered ? room - drawer - kGap : room;
        const float kBanner = w < 560 && H > 520 ? 56.0f : 44.0f, tall = H - over_page - kPad - kBanner - kGap;

        // Only a page that scrolls reaches past `w`, with its scrollbar.
        const auto within = [&](Node n) { return (v(node(std::move(n))) | width(w) | height(tall) | min_size(0, 0) | shrink(0)).build(); };
        const auto page = [&]() -> Node {
            switch (m.page) {
                case Page::Overview:  return overview(m, w, tall);
                case Page::Apps:      return within(apps_page(m, w, tall));
                case Page::Processes: return within(processes(m, w, tall));
                default:              return subject_page(m, w, tall);
            }
        };
        const auto whole = [&]() -> Node {
            std::vector<Node> across;
            across.push_back((v(node(nav(m, labels, H - over_nav - kPad, covered))) | pad(over_nav, 0, kPad, 0) | shrink(0) | height(pct(100))).build());
            // A page slides up into place when it is opened. Its column takes in the
            // margin beside it: a press on the scrollbar there only arrives if every
            // parent's frame has it inside.
            if (!covered)
                across.push_back((v(v(node(banner(m, w, kBanner))) | width(w) | shrink(0), v(node(page())) | height(tall) | width(pct(100)) | min_size(0, 0) | id_of("page-in", static_cast<std::size_t>(m.page))
                                                                     | starting(opacity(0.0f), translate(0, 12)) | transition(var::motion_ui, transition_props::opacity | transition_props::transform))
                                  | gap(kGap) | width(w + kPad) | margin(0, -kPad, 0, 0) | height(pct(100)) | pad(over_page, 0, kPad, 0) | shrink(0)).build());
            if (drawer > 0) across.push_back((v(node(m.fonts ? font_drawer(m, covered ? room : drawer) : gallery(m, covered ? room : drawer))) | pad(over_page, 0, kPad, 0) | shrink(0) | height(pct(100))).build());
            Node all = on_ground((h(std::move(across)) | gap(kGap) | pad(0, kPad) | width(pct(100)) | height(pct(100)) | fg(t.text_primary)).build(), W, H);
            if (bare()) all = (z(node(std::move(all)), v(node(title_buttons())) | size(92, 28) | absolute(W - kPad - 92, 4)) | size(W, H)).build();
            return all;
        };
        // About's scene is drawn at every frame, and what lies under it is not
        Node root = m.about ? memo(MemoKey{}.add(m.changes).add(m.scroll.viewport).add(m.scroll.content).add(m.page_scroll.viewport).add(m.page_scroll.content), whole) : whole();
        // news floats over the foot of the page; an open window has it in itself
        if (!m.toast.empty() && !m.opened && m.all == All::None && !m.about) {
            const float nw = std::min(W - 2 * kPad, 560.0f), foot = m.page == Page::Processes && !m.ticked.empty() ? kSeveralBar + 10 : 0;
            root = (z(node(std::move(root)), v(node(news(m, nw))) | size(nw, kNews) | absolute((W - nw) / 2, H - kNews - 2 * kPad - foot)) | size(W, H)).build();
        }

        // What lies over the page, lowest first. Only the topmost takes a press
        // outside itself as "close me"; nothing under a question can be pressed.
        // (`hung`: where a menu goes when a key opened it and there is a control to hang it from)
        struct Layer { Node n; const char* id; Dismiss dismiss; float scrim; bool at_pointer = false; Placement hung = Placement::below_start; };
        std::vector<Layer> over;
        const bool asking = m.pending.has_value(), menu = m.menu != 0;
        if (m.help) over.push_back({shortcuts(), "sheet-keys", Dismiss::on_click_outside, 0.5f});
        if (m.about) over.push_back({about(m), "sheet-about", Dismiss::on_click_outside, 0.55f});
        if (m.all != All::None) over.push_back({everything(m), "sheet-all", Dismiss::on_click_outside, 0.5f});
        if (m.opened) over.push_back({process_window(m), "sheet-process", Dismiss::on_click_outside, over.empty() ? 0.5f : 0.35f});
        if (menu) over.push_back({process_menu(m), "sheet-menu", Dismiss::on_click_outside, 0.0f, true});
        if (m.rates) over.push_back({rate_menu(m), "sheet-rates", Dismiss::on_click_outside, 0.0f, true, Placement::right_start});
        if (asking) over.push_back({question(m, *m.pending), "sheet-ask", Dismiss::modal, over.empty() ? 0.5f : 0.35f});
        for (std::size_t i = 0; i + 1 < over.size(); ++i) over[i].dismiss = Dismiss::modal;
        for (std::size_t i = 0; i < over.size(); ++i) {
            Layer& l = over[i];
            if (c.overlays != nullptr) {
                // its own id, not the overlay's: only a node that has one is ever "new", and slides in
                Overlay o{.content = (node(std::move(l.n)) | id_of("sheet-in", static_cast<std::size_t>(node_id(l.id)))).build(), .id = node_id(l.id), .placement = l.at_pointer ? Placement::cursor : Placement::centered, .dismiss = l.dismiss,
                          .layer = 20 + static_cast<int>(i), .scrim = l.scrim, .passthrough = asking && i + 1 < over.size()};
                if (l.at_pointer) o.at = m.menu_at;
                if (l.at_pointer && m.menu_anchor != 0) {
                    o.anchor_id = m.menu_anchor;
                    o.placement = l.hung;
                    // under a whole row it would hang at the window's edge: a little in, and close under
                    if (m.menu != 0 && m.menu_anchor == node_id("proc", static_cast<std::size_t>(m.menu))) o.shift = Vec2{to_px(64), 0};
                }
                c.overlay(std::move(o));
                continue;
            }
            // drawn to a file: there is no overlay layer, so the sheet goes on top by hand
            auto sheet = v(node(std::move(l.n))) | size(W, H) | bg(colors::black.fade(l.scrim));
            Node placed = l.at_pointer ? (std::move(sheet) | absolute(m.menu_at.x / g_unit, m.menu_at.y / g_unit)).build() : (std::move(sheet) | center | absolute(0, 0)).build();
            root = (z(node(std::move(root)), node(std::move(placed))) | size(W, H)).build();
        }
        return root;
    }
};

}  // namespace rockbottom::gui
