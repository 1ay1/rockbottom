#pragma once
// gui/app.hpp — rb-gui: rockbottom in a window, drawn on the GPU by mayag.
//
// The same collectors, verdict and process logic as the terminal rb (src/core,
// src/model); only the drawing differs. One sample a second on a stream of its
// own; between samples and input the window draws nothing.
//
//   Overview   verdict, dials, the last hour, apps, network and disk
//   Apps       every app as a tile, by CPU or memory
//   Processes  the table: filter, sort, tree
//   Network    traffic per interface
//   Hardware   cores over time, memory, GPU, drives, temperatures
//
// Selecting a process anywhere opens the inspector beside the page.

#include "../core/sampler.hpp"
#include "../model/apps.hpp"
#include "../model/hour.hpp"
#include "../model/kill_plan.hpp"
#include "../model/proc_order.hpp"
#include "look.hpp"
#include "widgets/basics.hpp"
#include "widgets/instruments.hpp"
#include "widgets/processes.hpp"
#include "widgets/timeline.hpp"
#include "widgets/treemap.hpp"

#include <mayag/core/text_edit.hpp>
#include <mayag/widget/segmented.hpp>
#include <mayag/widget/text_field.hpp>

#include <atomic>
#include <chrono>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace rockbottom::gui {

/// The process whose costly details the sampler should read (0: none). The one
/// thing the window tells the sampling thread.
inline std::atomic<int> g_inspected{0};

struct Series {
    static constexpr std::size_t kKeep = 120;   // two minutes at 1 Hz
    std::vector<float> v;
    void push(double x) {
        if (v.size() == kKeep) v.erase(v.begin());
        v.push_back(static_cast<float>(x));
    }
};

enum class Page { Overview, Apps, Processes, Network, Hardware };
inline constexpr int kPages = 5;

struct App {
    struct Model {
        Snapshot snap;
        bool     have = false, paused = false, dark = true;
        Page     page = Page::Overview;
        std::vector<model::AppUse> apps;
        Series   rx, tx, rd, wr, gpu;
        tray::Hour hour;
        std::int64_t moment = -1;      // pinned on the timeline, by slot id: it stays put as time moves on
        bool     map_by_memory = false;
        SortKey  sort = SortKey::Cpu;
        bool     desc = true, tree = false;
        TextEditState filter;
        bool     typing = false;
        ScrollState scroll;
        int      selected = 0;         // pid in the inspector, 0 = closed
        std::optional<PendingKill> pending;
        std::string toast;
        bool     toast_error = false;
        int      toast_ttl = 0;
    };

    struct Sampled { Snapshot snap; };
    struct Move { int by; };
    struct Arm { int pid; int sig; };
    struct Confirm {};
    struct TypeKey { Key key; Mods mods; };
    struct TypeText { std::string text; };
    struct Quit {};
    using Change = Edit<Model>;
    using Msg = std::variant<Sampled, Move, Arm, Confirm, TypeKey, TypeText, Quit, Change>;
    using Cmd = mayag::Cmd<Msg, set_title>;
    using Sub = mayag::Sub<Msg>;

    static Cmd init(Model&) { return SetTitle{"rockbottom"}; }
    static Theme theme(const Model& m) { return look(m.dark); }

    // ── update ──────────────────────────────────────────────────────────────

    static bool carries_traffic(const NetIface& n) {
#if MAYA_PLATFORM_MACOS
        return tray::is_physical_interface(n.name);
#else
        return n.name != "lo";
#endif
    }

    static Cmd update(Model& m, Sampled e) {
        if (m.paused && m.have) return {};
        m.snap = std::move(e.snap);
        m.have = true;
        const Snapshot& s = m.snap;
        if (m.toast_ttl > 0 && --m.toast_ttl == 0) m.toast.clear();
        double rx = 0, tx = 0;
        for (const auto& n : s.nets) if (carries_traffic(n)) { rx += n.rx.per_sec; tx += n.tx.per_sec; }
        m.rx.push(rx);
        m.tx.push(tx);
        m.rd.push(s.disk_io.read.per_sec);
        m.wr.push(s.disk_io.write.per_sec);
        m.gpu.push(s.gpus.empty() ? 0.0 : s.gpus.front().usage.v);
        m.apps = model::group_apps(s.procs);
        std::vector<tray::Hour::Load> loads;
        loads.reserve(m.apps.size());
        for (const auto& a : m.apps) loads.push_back({a.key, a.name, a.cpu});
        m.hour.add(std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(), s.cpu.total.v, loads);
        return {};
    }
    static Cmd update(Model& m, Move e) {
        const auto rows = order(m);
        const int n = static_cast<int>(rows.procs.size());
        if (n == 0) return {};
        int at = -1;
        for (int i = 0; i < n; ++i) if (rows.procs[static_cast<std::size_t>(i)]->pid == m.selected) { at = i; break; }
        at = at < 0 ? (e.by > 0 ? 0 : n - 1) : std::clamp(at + e.by, 0, n - 1);
        select(m, rows.procs[static_cast<std::size_t>(at)]->pid);
        // keep it in sight
        const float top = static_cast<float>(at) * kProcRow, view = std::max(m.scroll.viewport.y, kProcRow);
        if (top < m.scroll.offset.y) m.scroll.offset.y = top;
        else if (top + kProcRow > m.scroll.offset.y + view) m.scroll.offset.y = top + kProcRow - view;
        return {};
    }
    static Cmd update(Model& m, Arm e) {
        for (const auto& p : m.snap.procs) {
            if (p.pid != e.pid) continue;
            m.pending = PendingKill{p.pid, p.name, e.sig, {p.pid}, {p.start_sec}};
            break;
        }
        return {};
    }
    static Cmd update(Model& m, Confirm) {
        if (!m.pending) return {};
        const PendingKill k = std::move(*m.pending);
        m.pending.reset();
        // The pid may have been reused while the question was on screen.
        const auto targets = ui::resolve_targets(k.pids, k.starts, m.snap.procs);
        int ok = 0, failed = 0;
        std::string first;
        for (const int pid : targets.signalable) {
            const std::string err = signal_process(pid, k.sig);
            if (err.empty()) ++ok;
            else { ++failed; if (first.empty()) first = err; }
        }
        const auto r = ui::describe_outcome(k.sig, k.name, k.pid, k.pids.size(), ok, failed, targets.recycled, first);
        m.toast = r.text;
        m.toast_error = r.error;
        m.toast_ttl = 5;
        return {};
    }
    static Cmd update(Model& m, TypeKey e) { (void)m.filter.handle_key(e.key, e.mods); m.scroll.offset = {}; return {}; }
    static Cmd update(Model& m, TypeText e) { m.filter.insert(e.text); m.scroll.offset = {}; return {}; }
    static Cmd update(Model&, Quit) { return Cmd::quit(); }
    static Cmd update(Model& m, Change e) { e(m); return {}; }

    static void select(Model& m, int pid) {
        m.selected = pid;
        g_inspected.store(pid, std::memory_order_relaxed);
    }
    static void open_filter(Model& m) { m.page = Page::Processes; m.typing = true; }
    template <class F>
    static Change change(F f) { return Change{std::move(f)}; }

    static Sub subscribe(const Model&) {
        return Sub::stream("sampler", [](mayag::Sink<Msg> out, std::stop_token st) {
            using namespace std::chrono_literals;
            Sampler sampler;
            sampler.set_want_accounts(false);
            out.send(Sampled{sampler.sample(SortKey::Cpu, true)});
            while (!st.stop_requested()) {
                for (int i = 0; i < 10 && !st.stop_requested(); ++i) std::this_thread::sleep_for(100ms);
                if (st.stop_requested()) break;
                sampler.set_detail_pid(g_inspected.load(std::memory_order_relaxed));
                out.send(Sampled{sampler.sample(SortKey::Cpu)});
            }
        });
    }

    // ── input ───────────────────────────────────────────────────────────────

    static std::optional<Msg> on(const Model& m, const KeyEvent& k) {
        const auto say = [](auto f) { return std::optional<Msg>{change(f)}; };
        if (k.mods.primary()) {
            if (k.key == Key::q || k.key == Key::w) return Quit{};
            if (k.key == Key::f) return say([](Model& x) { open_filter(x); });
            if (!m.typing) return std::nullopt;
        }
        if (m.pending) {
            if (k.key == Key::y || k.key == Key::enter) return Confirm{};
            if (k.key == Key::n || k.key == Key::escape) return say([](Model& x) { x.pending.reset(); });
            return std::nullopt;
        }
        if (k.key == Key::down) return Move{1};
        if (k.key == Key::up) return Move{-1};
        if (k.key == Key::page_down) return Move{15};
        if (k.key == Key::page_up) return Move{-15};
        if (m.typing) {
            switch (k.key) {
                case Key::escape: return say([](Model& x) { x.typing = false; x.filter = {}; });
                case Key::enter:  return say([](Model& x) { x.typing = false; });
                case Key::backspace: case Key::del: case Key::left: case Key::right: case Key::home: case Key::end:
                    return TypeKey{k.key, k.mods};
                case Key::a: if (k.mods.primary()) return TypeKey{k.key, k.mods}; break;
                default: break;
            }
            return std::nullopt;
        }
        const auto sort = [&](SortKey by) { return say([by](Model& x) { sort_by(x, by); }); };
        switch (k.key) {
            case Key::escape: return say([](Model& x) { if (x.selected) select(x, 0); else x.filter = {}; });
            case Key::q:      return Quit{};
            case Key::space:  return say([](Model& x) { x.paused = !x.paused; });
            case Key::t:      return k.mods.shift ? say([](Model& x) { x.dark = !x.dark; }) : say([](Model& x) { x.tree = !x.tree; });
            case Key::c:      return sort(SortKey::Cpu);
            case Key::m:      return sort(SortKey::Mem);
            case Key::i:      return sort(SortKey::Io);
            case Key::n:      return sort(SortKey::Name);
            case Key::x:      return m.selected ? std::optional<Msg>{Arm{m.selected, SIGTERM}} : std::nullopt;
            case Key::k:      return m.selected && k.mods.shift ? std::optional<Msg>{Arm{m.selected, SIGKILL}} : std::nullopt;
            default: break;
        }
        return std::nullopt;
    }
    // The filter key and the page digits are read as text, so they work on
    // layouts where "/" is a shifted key.
    static std::optional<Msg> on(const Model& m, const TextEvent& e) {
        if (m.pending) return std::nullopt;
        if (m.typing) return e.text.empty() || static_cast<unsigned char>(e.text[0]) < 0x20 ? std::nullopt : std::optional<Msg>{TypeText{e.text}};
        if (e.text == "/") return change([](Model& x) { open_filter(x); });
        if (e.text.size() == 1 && e.text[0] >= '1' && e.text[0] < '1' + kPages)
            return change([p = static_cast<Page>(e.text[0] - '1')](Model& x) { x.page = p; });
        return std::nullopt;
    }
    static std::optional<Msg> on(const Model&, const CloseRequest&) { return Quit{}; }

    static void sort_by(Model& m, SortKey by) {
        if (m.sort == by) m.desc = !m.desc;
        else { m.sort = by; m.desc = by != SortKey::Name && by != SortKey::Pid; }   // names A-Z, pids ascending
        m.scroll.offset = {};
    }
    static ui::OrderedProcs order(const Model& m) { return ui::order_procs(m.snap.procs, m.filter.text, m.sort, m.desc, m.tree, {}); }

    // ── view ────────────────────────────────────────────────────────────────

    static constexpr float kGap = 12;

    static auto pick_pid() { return [](int pid) { return change([pid](Model& x) { select(x, pid); }); }; }

    static Tone level_tone(const Theme& t, Health l) {
        return l == Health::Calm ? t.success : l == Health::Busy ? t.accent : l == Health::Stressed ? t.warning : t.danger;
    }

    static Node nav(const Model& m, bool labels) {
        const Theme& t = th();
        struct Item { Icon icon; const char* name; };
        static constexpr Item kItems[kPages] = {{Icon::home, "Overview"}, {Icon::layout, "Apps"}, {Icon::list_tree, "Processes"}, {Icon::globe, "Network"}, {Icon::server, "Hardware"}};
        std::vector<Node> items;
        items.push_back((h(node(dot(level_tone(t, m.snap.verdict.level), 10)),
                           labels ? node(txt("rockbottom", Tier::body, t.text_primary, true)) : node(box().build()))
                         | gap(10) | align(Align::center) | height(40) | pad(0, 12)).build());
        for (int i = 0; i < kPages; ++i) {
            const Page p = static_cast<Page>(i);
            const bool on = m.page == p;
            std::vector<Node> in;
            in.push_back(icon_node(kItems[i].icon, 16, on ? t.accent : t.text_secondary));
            if (labels) {
                in.push_back(txt(kItems[i].name, Tier::body, on ? t.text_primary : t.text_secondary, on));
                in.push_back(spacer().build());
                in.push_back(txt(std::to_string(i + 1), Tier::fine, t.text_disabled));
            }
            items.push_back((h(std::move(in)) | gap(10) | align(Align::center) | height(34) | pad(0, 12) | width(pct(100)) | radius(8)
                             | bg(on ? t.accent.fade(0.14f) : t.surface.fade(0.0f)) | hovered(bg(t.accent.fade(on ? 0.18f : 0.07f)))
                             | pointer_cursor | label(kItems[i].name) | id_of("nav", static_cast<std::size_t>(i))
                             | on_click(change([p](Model& x) { x.page = p; }))).build());
        }
        items.push_back(spacer().build());
        const auto tool = [&](Icon ic, const char* name, Change c) {
            std::vector<Node> in;
            in.push_back(icon_node(ic, 15, t.text_secondary));
            if (labels) in.push_back(txt(name, Tier::small, t.text_secondary));
            return (h(std::move(in)) | gap(10) | align(Align::center) | height(30) | pad(0, 12) | width(pct(100)) | radius(8)
                    | hovered(bg(t.text_primary.fade(0.06f))) | pointer_cursor | label(name) | on_click(std::move(c))).build();
        };
        items.push_back(tool(Icon::clock, m.paused ? "Resume" : "Pause", change([](Model& x) { x.paused = !x.paused; })));
        items.push_back(tool(Icon::palette, m.dark ? "Light theme" : "Dark theme", change([](Model& x) { x.dark = !x.dark; })));
        if (labels) {
            items.push_back((v(node(txt(m.snap.hostname, Tier::small, t.text_secondary, true)),
                               node(txt("up " + ui::fmt::age(m.snap.uptime_sec), Tier::fine, t.text_disabled))) | gap(1) | pad(8, 12)).build());
        }
        return (v(std::move(items)) | gap(3) | width(labels ? 176.0f : 44.0f) | shrink(0) | height(pct(100))).build();
    }

    static Node banner(const Model& m) {
        const Theme& t = th();
        const Verdict& vd = m.snap.verdict;
        const Tone c = level_tone(t, vd.level);
        std::vector<Node> in;
        in.push_back(dot(c, 10));
        in.push_back((h(node(txt(m.have ? vd.headline : "Taking the first sample\u2026", Tier::body, t.text_primary, true))) | shrink(0)).build());
        in.push_back((h(node(txt(vd.detail, Tier::small, t.text_secondary))) | grow(1) | width(0) | min_size(0, 0)).build());
        if (!m.toast.empty()) in.push_back(txt(m.toast, Tier::small, t.readable(m.toast_error ? t.danger : t.success), true));
        else if (m.paused) in.push_back(txt("paused", Tier::small, t.readable(t.warning), true));
        else in.push_back(txt("load " + ui::fmt::fixed2(m.snap.cpu.loadavg[0]), Tier::small, t.text_secondary));
        return (h(std::move(in)) | gap(12) | align(Align::center) | pad(0, 16) | height(44) | shrink(0) | width(pct(100)) | radius(t.radius_medium)
                | bg(mix(t.surface, c, vd.level == Health::Calm ? 0.05f : 0.13f)) | border(1, mix(t.border, c, 0.35f))).build();
    }

    static Node by_switch(const Model& m) {
        return node(segmented(ctx(), "mapby", {"CPU", "Memory"}, m.map_by_memory ? 1 : 0,
                              [](std::size_t i) { return change([i](Model& x) { x.map_by_memory = i == 1; }); })).build();
    }
    static Node none() { return box().build(); }

    static Node overview(const Model& m, float w, float tall) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const Snapshot& s = m.snap;
        std::vector<Node> dials;
        const std::string temp = s.cpu.temp_c > 0 ? ui::fmt::fixed1(static_cast<double>(s.cpu.temp_c)) + "\u00b0" : std::to_string(s.cpu.logical) + " cores";
        const float d = std::clamp((w - 100) / 5.0f, 84.0f, 116.0f);
        dials.push_back(dial("CPU", s.cpu.total.v, temp, hue.cpu, d));
        dials.push_back(dial("MEMORY", s.mem.usage().v, humanize_bytes(s.mem.used) + " of " + humanize_bytes(s.mem.total), hue.mem, d));
        if (!s.gpus.empty() && s.gpus.front().usage_known) dials.push_back(dial("GPU", s.gpus.front().usage.v, ui::fmt::clip(s.gpus.front().name, 18), hue.gpu, d));
        if (const DiskInfo* disk = main_disk(s))
            dials.push_back(dial("DISK", disk->usage().v, humanize_bytes(disk->total.value - std::min(disk->used.value, disk->total.value)) + " free", hue.disk, d));
        if (s.battery.present) dials.push_back(battery_dial(s.battery, d));

        const float half = (w - kGap) / 2;
        const float flow_h = 74;
        const float map_h = std::max(150.0f, tall - (d + 24 + 58) - 200 - (flow_h + 28 + 60) - 3 * kGap - 60);
        return (v(node(card("Right now", level_tone(t, s.verdict.level), none(), (h(std::move(dials)) | width(pct(100))).build())),
                  node(hour_card(m, 74)),
                  node(card("Apps", hue.cpu, by_switch(m), treemap(m.apps, m.map_by_memory, w - 30, map_h, pick_pid()))),
                  h(v(node(card("Network", hue.rx, none(), flow("down", m.rx.v, hue.rx, "up", m.tx.v, hue.tx, Series::kKeep, flow_h)))) | width(half),
                    v(node(card("Disk activity", hue.disk, none(), flow("read", m.rd.v, hue.disk, "write", m.wr.v, hue.write, Series::kKeep, flow_h)))) | width(half))
                      | gap(kGap))
                | gap(kGap) | width(pct(100))).build();
    }

    static Node hour_card(const Model& m, float tall) {
        const Theme& t = th();
        return card("Last hour", hues(t).cpu, txt("click a moment to pin it", Tier::fine, t.text_disabled),
                    timeline(m.hour, moment_index(m.hour, m.moment), tall, [](int i) {
                        return change([i](Model& x) {
                            const auto* s = x.hour.at(i);
                            x.moment = !s || s->id == x.moment ? -1 : s->id;
                        });
                    }));
    }

    static const DiskInfo* main_disk(const Snapshot& s) {
        const DiskInfo* best = nullptr;
        for (const auto& d : s.disks) if (d.total.value && (!best || d.used.value > best->used.value)) best = &d;
        return best;
    }
    static Node battery_dial(const Battery& b, float d) {
        const Theme& t = th();
        const double f = b.percent / 100.0;
        return (v(node(ring_gauge(t, static_cast<float>(f), {.size = d, .thickness = 9, .value = std::to_string(b.percent) + "%", .label = "BATTERY", .note = {},
                                                             .tone = f <= 0.1 && !b.charging ? t.danger : t.success, .surface = t.surface})),
                  node(txt(b.charging ? "charging" : b.cycles > 0 ? std::to_string(b.cycles) + " cycles" : "", Tier::small, t.text_secondary)))
                | gap(4) | align(Align::center) | grow(1) | min_size(0, 0)).build();
    }

    static Node apps_page(const Model& m, float w, float tall) {
        const Theme& t = th();
        return card("Every app, sized by " + std::string(m.map_by_memory ? "memory" : "CPU"), hues(t).cpu, by_switch(m),
                    treemap(m.apps, m.map_by_memory, w - 30, tall - 64, pick_pid()));
    }

    static Node processes(const Model& m, float w) {
        const Theme& t = th();
        const auto rows = order(m);
        auto field = h(node(icon_node(Icon::search, 14, t.text_disabled)),
                       h(node(text_field(t, m.filter, m.typing, node_id("filter"), "Filter: name, pid, user:me, cpu:>20, mem:>1g, !not", t.type(Tier::small)))) | grow(1))
                   | gap(8) | align(Align::center) | grow(1) | on_click(change([](Model& x) { x.typing = true; }));
        auto tree = push_button(m.tree ? "Tree" : "Flat", t.accent, false, change([](Model& x) { x.tree = !x.tree; }));
        return (v(h(std::move(field), node(std::move(tree)), node(txt(std::to_string(rows.procs.size()) + " shown", Tier::small, t.text_secondary)))
                      | gap(12) | align(Align::center) | width(pct(100)) | shrink(0),
                  node(process_table(rows, m.sort, m.desc, m.selected, m.scroll, w - 30,
                                     [](SortKey k) { return change([k](Model& x) { sort_by(x, k); }); }, pick_pid(),
                                     [](ScrollOp op) { return change([op](Model& x) { op(x.scroll); }); })))
                | gap(10) | pad(14) | grow(1) | width(pct(100)) | min_size(0, 0) | bg(t.surface) | border(1, t.border) | radius(t.radius_medium) | clip).build();
    }

    static Node network(const Model& m, float w) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const Snapshot& s = m.snap;
        std::vector<const NetIface*> ifs;
        for (const auto& n : s.nets) if (n.rx_total.value + n.tx_total.value > 0) ifs.push_back(&n);
        std::stable_sort(ifs.begin(), ifs.end(), [](auto* a, auto* b) { return a->rx_total.value + a->tx_total.value > b->rx_total.value + b->tx_total.value; });
        const int per = w > 900 ? 3 : w > 560 ? 2 : 1;
        const float cw = (w - kGap * static_cast<float>(per - 1)) / static_cast<float>(per);
        std::vector<Node> lines, line;
        for (std::size_t i = 0; i < ifs.size() && i < 9; ++i) {
            const NetIface& n = *ifs[i];
            auto body = v(node(flow("down", ring_values(n.rx_history, n.hist_len), hue.rx, "up", ring_values(n.tx_history, n.hist_len), hue.tx, 48, 64)),
                          node(fact("Address", n.ip4.empty() ? "\u2013" : n.ip4)),
                          node(fact("Received", humanize_bytes(n.rx_total))), node(fact("Sent", humanize_bytes(n.tx_total))),
                          node(fact("Errors", std::to_string(n.rx_errs + n.tx_errs), n.rx_errs + n.tx_errs ? std::optional<Tone>{t.readable(t.warning)} : std::nullopt)))
                      | gap(4) | width(pct(100));
            line.push_back((v(node(card(n.name, n.up ? t.success : t.text_disabled, none(), std::move(body).build()))) | width(cw)).build());
            if (static_cast<int>(line.size()) == per || i + 1 == ifs.size() || i == 8) {
                lines.push_back((h(std::move(line)) | gap(kGap)).build());
                line.clear();
            }
        }
        std::string sockets = std::to_string(s.conns_established) + " connected, " + std::to_string(s.conns_listening) + " listening";
        return (v(node(card("All traffic", hue.rx, txt(std::move(sockets), Tier::small, t.text_secondary),
                            flow("down", m.rx.v, hue.rx, "up", m.tx.v, hue.tx, Series::kKeep, 150))),
                  v(std::move(lines)) | gap(kGap)) | gap(kGap) | width(pct(100))).build();
    }

    static Node hardware(const Model& m, float w) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const Snapshot& s = m.snap;
        std::string cpu_note = ui::fmt::short_model(s.cpu.model);
        if (s.cpu.temp_c > 0) cpu_note += " \u00b7 " + ui::fmt::fixed1(static_cast<double>(s.cpu.temp_c)) + "\u00b0";
        if (s.cpu.package_w > 0) cpu_note += " \u00b7 " + ui::fmt::fixed1(s.cpu.package_w) + " W";
        const float half = (w - kGap) / 2;

        std::vector<Node> gpu;
        for (const auto& g : s.gpus) {
            if (&g == &s.gpus.front())
                gpu.push_back(area_chart(t, {.series = {{m.gpu.v, hue.gpu}}, .capacity = Series::kKeep, .max = 1, .grid = 1, .height = 70, .surface = t.surface}));
            gpu.push_back(fact(ui::fmt::clip(g.name, 28), g.usage_known ? ui::fmt::pct(g.usage.v) : "\u2013"));
            if (g.mem_used.value) gpu.push_back(fact("Memory", humanize_bytes(g.mem_used)));
            if (g.temp_c > 0) gpu.push_back(fact("Temperature", ui::fmt::fixed1(static_cast<double>(g.temp_c)) + "\u00b0"));
            if (g.power_w > 0) gpu.push_back(fact("Power", ui::fmt::fixed1(g.power_w) + " W"));
        }
        if (gpu.empty()) gpu.push_back(txt("no GPU readings on this machine", Tier::small, t.text_disabled));

        std::vector<Node> disks;
        for (std::size_t i = 0; i < s.disks.size() && i < 5; ++i) {
            const auto& d = s.disks[i];
            const auto f = static_cast<float>(d.usage().v);
            disks.push_back((v(node(fact(ui::fmt::clip(d.mount, 34), humanize_bytes(d.used) + " of " + humanize_bytes(d.total))),
                               node(meter(t, f, {.height = 6, .tone = f > 0.9f ? t.danger : hue.disk, .glow = false, .ramp = {}}))) | gap(3) | width(pct(100))).build());
        }

        std::vector<const Sensor*> hot;
        for (const auto& x : s.sensors) if (x.temp_c > 0) hot.push_back(&x);
        std::stable_sort(hot.begin(), hot.end(), [](auto* a, auto* b) { return a->temp_c > b->temp_c; });
        std::vector<Node> temps;
        for (std::size_t i = 0; i < hot.size() && i < 8; ++i)
            temps.push_back(fact(ui::fmt::clip(hot[i]->label, 30), ui::fmt::fixed1(static_cast<double>(hot[i]->temp_c)) + "\u00b0",
                                 hot[i]->temp_c > 85 ? std::optional<Tone>{t.readable(t.danger)} : std::nullopt));
        if (temps.empty()) temps.push_back(txt("no temperature sensors readable", Tier::small, t.text_disabled));

        const auto pair = [&](Node a, Node b) {
            return (h(v(node(std::move(a))) | width(half), v(node(std::move(b))) | width(half)) | gap(kGap)).build();
        };
        const auto stack = [](std::vector<Node> k) { return (v(std::move(k)) | gap(6) | width(pct(100))).build(); };
        const float cores_h = std::clamp(static_cast<float>(s.cpu.cores.size()) * 20.0f, 60.0f, 260.0f);
        return (v(node(card("Cores, over the last 48 seconds", hue.cpu, txt(cpu_note, Tier::small, t.text_secondary), core_matrix(s.cpu, cores_h))),
                  node(card("Memory", hue.mem, txt(humanize_bytes(s.mem.used) + " of " + humanize_bytes(s.mem.total), Tier::small, t.text_secondary), memory_makeup(s.mem))),
                  node(pair(card("Graphics", hue.gpu, none(), stack(std::move(gpu))), card("Storage", hue.disk, none(), stack(std::move(disks))))),
                  node(card("Hottest sensors", t.warning, none(), stack(std::move(temps)))))
                | gap(kGap) | width(pct(100))).build();
    }

    static void ask(const Model& m) {
        if (!m.pending) return;
        const Theme& t = th();
        const PendingKill& k = *m.pending;
        const bool hard = k.sig == SIGKILL;
        const std::string verb = hard ? (os::kWindows ? "End task" : "Force kill") : k.sig == SIGTERM ? (os::kWindows ? "Close" : "End")
                               : k.sig == SIGSTOP ? "Pause" : "Resume";
        const std::string note = hard ? "It stops at once. Unsaved work is lost." : k.sig == SIGTERM ? "It is asked to exit and may save first."
                               : k.sig == SIGSTOP ? "It freezes until you resume it." : "It carries on where it stopped.";
        ctx().overlay(Overlay{
            .content = (v(node(txt(verb + " " + ui::fmt::clip(k.name, 32) + "?", Tier::title, t.text_primary, true)),
                          node(txt("pid " + std::to_string(k.pid) + ". " + note, Tier::small, t.text_secondary)),
                          h(spacer(), node(push_button("Cancel  n", t.text_secondary, false, change([](Model& x) { x.pending.reset(); }))),
                            node(push_button(verb + "  y", hard ? t.danger : t.accent, true, Confirm{}))) | gap(8) | width(pct(100)))
                        | gap(12) | pad(20) | width(400) | bg(t.overlay) | border(1, t.border_strong) | radius(t.radius_large) | elevation(t.lift(24))).build(),
            .id = node_id("ask"), .placement = Placement::centered, .dismiss = Dismiss::modal, .layer = 20});
    }

    static Node view(const Model& m) {
        const Ctx& c = ctx();
        const Theme& t = c.theme;
        const float W = c.size.x > 0 ? c.size.x : 1280, H = c.size.y > 0 ? c.size.y : 860;
        constexpr float kPad = 14;
        const bool labels = W >= 1100;
        const ProcInfo* sel = nullptr;
        if (m.selected) for (const auto& p : m.snap.procs) if (p.pid == m.selected) { sel = &p; break; }
        const float side = labels ? 176 : 44, drawer = sel ? 300 : 0;
        const float w = W - 2 * kPad - side - kGap - (sel ? drawer + kGap : 0), tall = H - 2 * kPad - 44 - kGap;

        Node page = m.page == Page::Overview ? overview(m, w, tall) : m.page == Page::Apps ? apps_page(m, w, tall)
                  : m.page == Page::Processes ? processes(m, w) : m.page == Page::Network ? network(m, w) : hardware(m, w);
        std::vector<Node> across;
        across.push_back(nav(m, labels));
        across.push_back((v(node(banner(m)), v(node(std::move(page))) | grow(1) | width(pct(100)) | min_size(0, 0) | clip)
                          | gap(kGap) | width(w) | height(pct(100)) | shrink(0)).build());
        if (sel) across.push_back(inspector(*sel, drawer, [pid = sel->pid](int sig) { return Arm{pid, sig}; }, change([](Model& x) { select(x, 0); })));
        ask(m);
        return (h(std::move(across)) | gap(kGap) | pad(kPad) | width(pct(100)) | height(pct(100)) | bg(t.background) | fg(t.text_primary)).build();
    }
};

static_assert(mayag::Program<App>);

}  // namespace rockbottom::gui
