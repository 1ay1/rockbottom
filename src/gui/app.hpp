#pragma once
// gui/app.hpp — rockbottom in a window, drawn on the GPU by mayag.
//
// The same collectors, verdict and process logic as the terminal rb (src/core,
// src/model); only the drawing differs. One sample a second on a stream of its
// own; between samples and input the window draws nothing. This file is the state
// and what changes it; pages.hpp draws it.
//
//   Overview   verdict, dials, recent history, apps, top processes, network, disk
//   Apps       every app as a tile, by CPU or memory
//   Processes  the table: filter, sort, tree, pin
//   CPU, Memory, Disks, Network, Graphics, Sensors, Users
//              one subject each: what it means in a sentence, then everything
//              the terminal rb's detail pane knows about it
//
// Pressing a process anywhere opens its window over the page (manage.cpp): what
// it is doing, its family, its connections, and everything that can be done to
// it. The other mouse button opens a menu of the same actions. Several can be
// ticked in the table and dealt with together. Ending anything asks first, and
// what was asked to exit is watched until it has. T opens the theme gallery,
// ? the list of keys. A page taller than the window scrolls.

#include "../core/sampler.hpp"
#include "../model/apps.hpp"
#include "../model/hour.hpp"
#include "../model/kill_plan.hpp"
#include "../model/proc_order.hpp"
#include "../model/state.hpp"
#include "../model/user_stats.hpp"
#include "desk.hpp"
#include "look.hpp"
#include "widgets/basics.hpp"

#include <mayag/core/text_edit.hpp>
#include <mayag/font/system.hpp>
#include <mayag/widget/virtual_list.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <tuple>
#include <variant>
#include <vector>

namespace rockbottom::gui {

/// The process whose costly details the sampler should read (0: none). The one
/// thing the window tells the sampling thread.
inline std::atomic<int> g_inspected{0};
/// Goes up when something was just done that the next sample should show soon.
inline std::atomic<int> g_nudge{0};
/// Nobody can see the window (another workspace, minimised, the screen off):
/// it is sampled as seldom as the hour allows, and not drawn.
inline std::atomic<bool> g_unseen{false};
inline constexpr std::chrono::milliseconds kUnseen{10'000};
/// The sampling thread sleeps on this until it is time, or until one of the
/// above changes.
inline std::mutex g_sampler_lock;
inline std::condition_variable_any g_sampler_bell;
inline void ring_sampler() {
    { const std::lock_guard hold(g_sampler_lock); }   // it is either asleep by now or has yet to look
    g_sampler_bell.notify_all();
}

/// The theme the window opens in, an index into all_looks(). main() sets it.
inline int g_first_look = 0;
/// The text size it opens with, 1 being the window's own.
inline float g_first_zoom = 1.0f;
/// The fonts it opens with; empty: rb's own choice. main() has loaded them.
inline std::string g_first_font, g_first_figures;
/// The window as last drawn, in pixels.
inline Vec2 g_window{1280, 860};
/// Wear the system's light or dark instead of g_first_look.
inline bool g_first_follow = false;
/// --sort, --filter and --tree: the Processes page, set up so.
struct FirstView { SortKey sort = SortKey::Cpu; bool tree = false, chosen = false; std::string filter; };
inline FirstView g_first_view;

/// The small panel a tray icon opens, in place of the window (Linux; panel.cpp
/// draws it). It goes nowhere itself: following anything in it closes it, and
/// leaves here where the window is to open.
inline bool g_panel = false;
inline std::optional<std::string> g_panel_left;
inline constexpr const char* kToTerminal = "terminal!";
/// The CPU over the last minute as the tray icon saw it, one figure in two seconds.
inline std::vector<float> g_first_recent;
struct Series {
    static constexpr std::size_t kKeep = 120;   // two minutes at one a second
    std::vector<float> v;
    void push(double x, int times = 1) {
        const auto n = std::min(static_cast<std::size_t>(std::max(times, 1)), kKeep);
        if (v.size() + n > kKeep) v.erase(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() + n - kKeep));
        v.insert(v.end(), n, static_cast<float>(x));
    }
    /// The same past at another rate, `by` times as many samples, so that a
    /// chart's time still holds when the refresh changes.
    void stretch(float by) {
        if (v.size() < 2) return;
        const auto n = std::clamp<std::size_t>(static_cast<std::size_t>(std::lround(static_cast<float>(v.size() - 1) * by)) + 1, 2, kKeep);
        std::vector<float> out(n);
        for (std::size_t back = 0; back < n; ++back) {
            const float at = std::max(0.0f, static_cast<float>(v.size() - 1) - static_cast<float>(back) / by);
            const auto i = std::min(static_cast<std::size_t>(at), v.size() - 2);
            out[n - 1 - back] = v[i] + (v[i + 1] - v[i]) * (at - static_cast<float>(i));
        }
        v = std::move(out);
    }
};

enum class Page { Overview, Apps, Processes, Cpu, Memory, Disks, Network, Graphics, Sensors, Users };
inline constexpr int kPages = 10;   // keys 1-9, then 0

/// The page on screen, for the sampler: some collectors cost too much to run
/// for a page nobody is looking at.
inline std::atomic<int> g_page{0};

/// What "Show all" can show all of: every list that a page cuts short.
enum class All { None, Cpu, Memory, Disk, User, Family, Apps, Connections, Ports, Interfaces, Drives, Sensors, Gpu, Users, Findings };

/// How long the About scene moves before it comes to rest, in seconds, and how
/// much longer when it is played with: a monitor has no business animating
/// behind your back.
inline constexpr float kAboutRuns = 20, kAboutRunsPlain = 5, kAboutStirs = 6;   // `Plain`: where a CPU has to draw it
/// A blow to the scene: where, in shares of its size, and how long ago.
struct Blast { Vec2 at; float age = 0; };

/// The parts of a process's window.
enum class Tab { Overview, Family, Network, Control };
inline constexpr int kTabs = 4;
/// How far an action on a process goes.
enum class Reach { One, Tree, Namesakes, App };

struct App {
    struct Model {
        Snapshot snap;
        bool     have = false, paused = false;
        int      look = 0;             // index into all_looks()
        int      look_before = 0;      // what Esc in the gallery goes back to
        bool     picking = false, help = false;
        float    zoom = 1.0f;          // the user's text size, on top of the window's
        TextEditState look_query;      // the theme gallery's search
        int      look_kind = 0;        // 0 all, 1 dark, 2 light
        ScrollState look_scroll;
        std::string font, figures;     // the families worn; empty: rb's own choice
        std::string font_before, figures_before;   // what Esc in the font drawer goes back to
        bool     fonts = false;        // that drawer is open
        bool     figuring = false;     // it is choosing for the numbers
        TextEditState font_query;
        int      font_kind = 0;        // 0 suggested, 1 all, 2 fixed width
        ScrollState font_scroll;
        std::array<std::string, custom_family_count> font_asked, font_in;   // the rows' own faces: asked for, and there
        bool     rates = false;        // the refresh menu is open
        Page     page = Page::Overview;
        ScrollState page_scroll;
        std::vector<model::AppUse> apps;
        Series   cpu, sys, mem, gpu, bat, io, rx, tx, rd, wr, heat;
        tray::Hour hour;
        std::int64_t moment = -1;      // pinned on the timeline, by slot id: it stays put as time moves on
        bool     map_by_memory = false;
        SortKey  sort = SortKey::Cpu;
        bool     desc = true, tree = false;
        TextEditState filter;
        bool     typing = false;
        ScrollState scroll;
        std::set<int> folded;          // tree rows whose children are hidden
        bool     planted = false;      // the tree has been shown before
        int      self_folded = 0;      // the one rb folded by itself
        int      pinned = 0;           // pid held at the top of the list
        int      selected = 0;         // pid of the row the keys act on, 0 = none
        std::map<int, std::uint64_t> ticked;   // several rows to deal with together, and when each began
        int      opened = 0;           // pid whose window is open, 0 = none
        ProcInfo seen;                 // that process as it last was: its window outlives it
        bool     gone = false;         // it has exited
        std::chrono::steady_clock::time_point opened_at;
        Tab      tab = Tab::Overview;
        Reach    reach = Reach::One;
        ScrollState open_scroll;
        Series   open_mem, open_io;    // since its window opened
        int      menu = 0;             // pid the menu is open for, 0 = closed
        Vec2     menu_at, pressed_at;  // in window pixels
        // The keyboard's side of the same: the control last pressed with Enter
        // or Space (0 after a press of the mouse), the one a menu hangs from
        // when a key opened it, and where focus goes as the next sheet opens.
        std::uint64_t acted = 0, menu_anchor = 0, focus_to = 0;
        bool     drop_focus = false;   // let go of it: Esc was pressed, or typing began (a Space is then a space)
        All      all = All::None;      // the list shown whole, over the page
        int      all_pid = 0;          // of this process only, 0 = everyone's
        std::string all_user;          // of this user only
        TextEditState all_query;
        ScrollState all_scroll;
        int      all_at = -1;          // the row the arrow keys are on
        int      all_sort = -1;        // the column it is sorted by, -1 = the list's own
        bool     all_desc = true;
        bool     ask_all = false;      // the question lists every process it is about
        ScrollState ask_scroll;
        bool     about = false;
        float    about_t = 0;          // seconds into its scene
        float    about_end = 0;        // when that comes to rest
        float    about_drift = 0;      // the time of what wanders in it, which slows to a stop
        float    about_since = 0;      // since the last sample
        std::chrono::steady_clock::time_point about_drawn;   // its last tick
        unsigned samples = 0;          // how many there have been
        unsigned changes = 0;          // of anything but the About scene: while that plays, the page under it is only drawn anew when this moves
        Vec2     about_tilt, about_lean;   // toward the pointer: as it is, and as it is going to be
        std::vector<Blast> blasts;
        bool     follow = false;       // wear the system's light or dark
        std::string want;              // a place to go once there is a sample to show it with
        std::string user;              // the one shown on the Users page, empty = the first
        ui::UserSort user_sort = ui::UserSort::Cpu;
        std::optional<PendingKill> pending;
        std::optional<PendingKill> asked;      // told to exit, and being watched until it has
        int      patience = 0;         // samples until that is worth a word
        std::optional<PendingKill> stubborn;   // still running: the toast offers to force it
        std::vector<ProcInfo> fresh;   // while paused: what is really running, for acting on it
        std::string toast;
        bool     toast_error = false;
        int      toast_ttl = 0;
    };

    struct Sampled { Snapshot snap; };
    struct Seen { bool now; };         // whether anyone can see the window
    struct Move { int by; bool tick = false; };
    struct Confirm {};
    struct Copy { std::string text; std::string what; };
    struct Press { Vec2 at; };         // a mouse button went down there
    struct Keyed { std::uint64_t node; };   // a control was pressed with Enter or Space
    struct Focus { int step; };        // focus to the next control (+1) or the one before, as Tab moves it
    struct Zoom {};                    // the top was double-clicked: as large as the screen, and back
    struct Wm { WindowAction::Kind what; };   // of a title bar the window draws itself
    struct Tick { float dt; };         // a frame, while something moves
    struct Point { Vec2 at; };         // the pointer, over the About scene
    struct FontIn { int slot; std::string name; };   // a row's own face has been read; -1: one to wear
    struct Told { std::string what; }; // from the desktop: a place, or a command
    struct Past { std::string packed; };   // the hour somebody else watched, tray::Hour::pack()ed
    struct Paste {};                   // asked for, into the field being typed in
    struct Pasted { std::string text; };
    struct TypeKey { Key key; Mods mods; };
    struct TypeText { std::string text; };
    struct Quit {};
    using Change = Edit<Model>;
    using Msg = std::variant<Sampled, Seen, Move, Confirm, Copy, Press, Zoom, Wm, Tick, Point, FontIn, Told, Past, Paste, Pasted, TypeKey, TypeText, Quit, Keyed, Focus, Change>;
    using Cmd = mayag::Cmd<Msg, set_title, write_clipboard, focus, read_clipboard, window_action, load_font>;
    using Sub = mayag::Sub<Msg>;

    static Cmd init(Model& m) {
        m.look = g_first_look;
        m.zoom = g_first_zoom;
        m.font = g_first_font;
        m.figures = g_first_figures;
        for (const float x : g_first_recent) { m.cpu.push(static_cast<double>(x)); m.cpu.push(static_cast<double>(x)); }
        m.sort = g_first_view.sort;
        m.desc = m.sort != SortKey::Name && m.sort != SortKey::Pid && m.sort != SortKey::Port;
        m.tree = g_first_view.tree;
        if (g_first_view.chosen) go(m, Page::Processes);
        if (!g_first_view.filter.empty()) set_filter(m, g_first_view.filter);
        m.want = g_first_place;
        if (g_desk.opened) g_desk.opened();
        m.follow = g_first_follow;
        if (m.follow) m.look = system_look();
        dress(m);
        return SetTitle{"rockbottom"};
    }
    /// Tell the desktop what colours the window wears now.
    static void dress(const Model& m) {
        if (!g_desk.dress) return;
        const auto& k = all_looks()[static_cast<std::size_t>(m.look)];
        g_desk.dress(k.dark(), k.theme.background.c0, k.theme.background.c1, k.theme.background.c2);
    }
    static int system_look() { return std::max(0, look_index(!g_desk.dark || g_desk.dark() ? "dark" : "light")); }
    static void follow_system(Model& m, bool on) {
        m.follow = on;
        if (on) { m.look = m.look_before = system_look(); show_look(m, true); }
        save(m);
    }
    static void save(const Model& m) {
        save_look(m.follow ? -1 : m.picking ? m.look_before : m.look,
                  {m.zoom, g_refresh.load(std::memory_order_relaxed), m.fonts ? m.font_before : m.font, m.fonts ? m.figures_before : m.figures});
    }
    static Theme theme(const Model& m) {
        Theme t = all_looks()[static_cast<std::size_t>(m.look)].theme;
        if (g_panel) t.window_opacity = 0;   // it has round corners and a shadow of its own
        return t;
    }

    // ── update ──────────────────────────────────────────────────────────────

    static bool carries_traffic(const NetIface& n) {
#if MAYA_PLATFORM_MACOS
        return tray::is_physical_interface(n.name);
#else
        return n.name != "lo";
#endif
    }

    static Cmd update(Model& m, Sampled e) {
        ++m.changes;
        if (m.paused && m.have) {   // the picture stands still, what was asked of processes doesn't
            m.fresh = std::move(e.snap.procs);
            follow_up(m);
            return {};
        }
        m.fresh.clear();
        m.snap = std::move(e.snap);
        const bool primed = m.have;   // rates need two samples: the first one reads as zero
        m.have = true;
        ++m.samples;
        m.about_since = 0;
        if (m.tree) plant(m);
        const Snapshot& s = m.snap;
        follow_up(m);
        watch_opened(m);
        if (g_desk.load) g_desk.load(s.cpu.total_history.data(), std::clamp<int>(s.cpu.total_hist_len, 0, static_cast<int>(s.cpu.total_history.size())), static_cast<int>(model::read_all(s).level));
        double rx = 0, tx = 0;
        for (const auto& n : s.nets) if (carries_traffic(n)) { rx += n.rx.per_sec; tx += n.tx.per_sec; }
        if (primed) {
            float hottest = 0;
            for (const auto& x : s.sensors) hottest = std::max(hottest, x.temp_c);
            m.heat.push(static_cast<double>(hottest), s.hist_times);
            m.cpu.push(s.cpu.total.v, s.hist_times);
            m.sys.push(s.cpu.system.v, s.hist_times);
            m.mem.push(memory_share(s.mem), s.hist_times);
            m.bat.push(s.battery.percent / 100.0, s.hist_times);
            m.io.push(s.disk_io.read.per_sec + s.disk_io.write.per_sec, s.hist_times);
            m.rx.push(rx, s.hist_times);
            m.tx.push(tx, s.hist_times);
            m.rd.push(s.disk_io.read.per_sec, s.hist_times);
            m.wr.push(s.disk_io.write.per_sec, s.hist_times);
            m.gpu.push(s.gpus.empty() ? 0.0 : s.gpus.front().usage.v, s.hist_times);
        }
        m.apps = model::group_apps(s.procs);
        std::vector<tray::Hour::Load> loads;
        loads.reserve(m.apps.size());
        for (const auto& a : m.apps) loads.push_back({a.key, a.name, a.cpu});
        m.hour.add(wall_clock(), s.cpu.total.v, loads);
        arrive(m);
        return {};
    }
    static Cmd update(Model&, Seen e) {
        g_unseen.store(!e.now, std::memory_order_relaxed);
        ring_sampler();   // what it comes back to is up to ten seconds old
        return {};
    }
    static std::optional<Msg> on(const Model&, const SightEvent& e) { return Seen{e.seen}; }
    static double wall_clock() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }
    static Cmd update(Model& m, Move e) {
        if (m.all != All::None && m.opened) {   // the window came from that list, so the arrows walk it
            if (const int pid = step_all(m, e.by)) step_window(m, pid);
            return {};
        }
        const auto rows = order(m);
        const int n = static_cast<int>(rows.procs.size());
        if (n == 0) return {};
        const int was = row_of(rows, m.selected);
        const int at = was < 0 ? (e.by >= 0 ? 0 : n - 1) : std::clamp(was + e.by, 0, n - 1);
        if (e.tick) {   // the row it leaves and the one it comes to
            if (was >= 0) tick(m, m.selected, true);
            tick(m, rows.procs[static_cast<std::size_t>(at)]->pid, true);
        }
        land(m, rows, at);
        return {};
    }
    static Cmd update(Model& m, Copy e) {
        m.menu = 0;
        say(m, "Copied " + e.what, false);
        return WriteClipboard{std::move(e.text)};
    }
    static Cmd update(Model& m, Confirm) {
        if (!m.pending) return {};
        const PendingKill k = std::move(*m.pending);
        m.pending.reset();
        // The pid may have been reused while the question was on screen.
        const auto targets = ui::resolve_targets(k.pids, k.starts, running(m));
        int ok = 0, failed = 0;
        std::string first;
        for (const int pid : targets.signalable) {
            const std::string err = signal_process(pid, k.sig);
            if (err.empty()) ++ok;
            else { ++failed; if (first.empty()) first = err; }
        }
        auto r = ui::describe_outcome(k.sig, k.name, k.pid, k.pids.size(), ok, failed, targets.recycled, first);
        if (!r.text.empty() && r.text[0] >= 'a' && r.text[0] <= 'z') r.text[0] = static_cast<char>(r.text[0] - 'a' + 'A');
        say(m, std::move(r.text), r.error);
        if (ok > 0) {
            m.ticked.clear();
            g_nudge.fetch_add(1, std::memory_order_relaxed);
            ring_sampler();
            if (k.sig == SIGTERM || k.sig == SIGKILL) { m.asked = k; m.patience = samples_in(5); }
        }
        return {};
    }
    static Cmd update(Model& m, TypeKey e) { (void)m.filter.handle_key(e.key, e.mods); m.scroll.offset = {}; return {}; }
    static Cmd update(Model& m, TypeText e) { m.filter.insert(e.text); m.scroll.offset = {}; return {}; }
    static Cmd update(Model&, Quit) {
        if (g_desk.closing) g_desk.closing();
        return Cmd::quit();
    }
    // Whatever has the focus gets Enter and Space before the keys below do. So a
    // press doesn't leave it behind, nor does it stay on something a sheet now
    // covers, or Enter would press that instead of answering the question.
    static Cmd update(Model& m, Press e) { m.pressed_at = e.at; m.acted = 0; return FocusNode{0}; }
    static Cmd update(Model& m, Keyed e) { m.acted = e.node; return {}; }
    static Cmd update(Model&, Focus e) { return FocusNode{0, e.step}; }
    static Cmd update(Model&, Wm e) { return WindowAction{e.what}; }
    static Cmd update(Model&, Zoom) {
        if (!g_desk.zoom) return WindowAction{WindowAction::Kind::toggle_maximize};
        g_desk.zoom();
        return {};
    }
    static Cmd update(Model& m, Change e) {
        ++m.changes;
        const auto sheets = [&] { return std::tuple{m.pending.has_value(), m.menu, m.opened, m.help, m.about, m.all, m.rates, m.picking, m.fonts}; };
        const auto before = sheets();
        const int worn_before = m.look;
        const std::string font = m.font, figures = m.figures;
        e(m);
        if (m.look != worn_before) dress(m);
        if (g_panel) {
            if (!g_panel_left) if (std::string at = place_in(m); !at.empty()) g_panel_left = std::move(at);
            if (g_panel_left) return Cmd::quit();
        }
        std::vector<Cmd> out;
        // What has the keyboard changed: focus starts over in it, at nothing,
        // or at what the key that opened it asked for (a menu's first entry).
        if (sheets() != before) out.push_back(FocusNode{std::exchange(m.focus_to, 0)});
        else if (m.drop_focus) out.push_back(FocusNode{0});
        m.focus_to = 0;
        m.drop_focus = false;
        if (m.font != font) out.push_back(wear_font(FontFamily::ui, m.font));
        // numbers go with the words until they have a family of their own
        const auto numbers = [](const std::string& f, const std::string& n) { return n.empty() ? f : n; };
        if (numbers(m.font, m.figures) != numbers(font, figures)) out.push_back(wear_font(FontFamily::mono, numbers(m.font, m.figures)));
        if (m.fonts) show_faces(m, out);
        return out.empty() ? Cmd{} : Cmd::batch(std::move(out));
    }
    static Cmd update(Model& m, Tick e) {
        // decided once it plays: as the window opens, no GPU is ready yet
        if (m.about_end == kAboutRuns && m.about_t > kAboutRunsPlain - 3 && g_desk.plain && g_desk.plain()) m.about_end = std::max(m.about_t, kAboutRunsPlain);
        // drawn by the CPU it says no time, for a frame may take longer than was asked: then the clock does
        const auto now = std::chrono::steady_clock::now();
        const float dt = e.dt > 0 ? std::min(e.dt, 0.05f) : std::clamp(std::chrono::duration<float>(now - m.about_drawn).count(), 0.0f, 0.15f), slow = std::clamp((m.about_end - m.about_t) / 3, 0.0f, 1.0f);
        m.about_drawn = now;
        m.about_t = std::min(m.about_end, m.about_t + dt);
        m.about_drift += dt * slow * slow * (3 - 2 * slow);
        m.about_since += dt;
        m.about_tilt = m.about_tilt + (m.about_lean - m.about_tilt) * std::min(1.0f, dt * 5);
        for (Blast& b : m.blasts) b.age += dt;
        std::erase_if(m.blasts, [](const Blast& b) { return b.age > kAboutStirs - 1; });
        return {};
    }
    /// Playing with the scene keeps it going a little longer.
    static bool stir(Model& m) {
        if (g_desk.still && g_desk.still()) return false;
        m.about_end = std::max(m.about_end, m.about_t + kAboutStirs);
        return true;
    }
    static Cmd update(Model& m, Point e) {
        const Vec2 s = g_window;
        if (m.about && stir(m)) m.about_lean = {std::clamp(e.at.x / s.x * 2 - 1, -1.0f, 1.0f), std::clamp(e.at.y / s.y * 2 - 1, -1.0f, 1.0f)};
        return {};
    }
    static Cmd update(Model& m, FontIn e) {
        ++m.changes;
        if (e.slot >= 0) m.font_in[static_cast<std::size_t>(e.slot)] = e.name.empty() ? "-" : std::move(e.name);
        return {};
    }
    static Cmd update(Model& m, Past e) { ++m.changes; m.hour.merge(e.packed, wall_clock()); return {}; }
    static Cmd update(Model& m, Told e) {
        if (e.what == "paste") return update(m, Paste{});
        if (e.what.starts_with("raise:")) return WindowAction{WindowAction::Kind::activate, e.what.substr(6)};   // Linux: only the window itself can
        return update(m, change([what = std::move(e.what)](Model& x) { if (!obey(x, what)) { x.want = what; if (x.have) arrive(x); } }));
    }

    /// The field that typing goes to, if there is one.
    static TextEditState* field(Model& m) {
        if (m.picking) return &m.look_query;
        if (m.fonts) return &m.font_query;
        if (m.pending || m.menu || m.rates || m.opened || m.help || m.about) return nullptr;
        return m.all != All::None ? &m.all_query : m.typing ? &m.filter : nullptr;
    }
    static bool has_field(const Model& m) { return field(const_cast<Model&>(m)) != nullptr; }
    static Cmd update(Model& m, Paste) {
        if (!field(m)) return {};
        return ReadClipboard<Msg>{[](std::string s) -> Msg { return Pasted{std::move(s)}; }};
    }
    static Cmd update(Model& m, Pasted e) {
        TextEditState* f = field(m);
        // these are one line high, and what is copied often ends in a line break
        e.text.resize(std::min(e.text.size(), e.text.find_first_of("\r\n")));
        if (!f || e.text.empty()) return {};
        f->insert(e.text);
        m.scroll.offset = m.all_scroll.offset = m.look_scroll.offset = m.font_scroll.offset = {};
        m.all_at = -1;
        std::vector<Cmd> out;
        if (m.fonts) show_faces(m, out);
        return out.empty() ? Cmd{} : Cmd::batch(std::move(out));
    }

    /// Everything that lies over the page goes: whatever opens next is seen.
    static void put_away(Model& m) {
        close(m);
        m.all = All::None;
        m.help = m.about = m.typing = m.rates = false;
        m.pending.reset();
    }

    // ── told from outside: the menus, the Dock, the menu-bar item, --show ──

    static bool obey(Model& m, std::string_view what) {
        if (what == "dark" || what == "light") { if (m.follow) m.look = m.look_before = system_look(); }
        else if (what == "auto") follow_system(m, !m.follow);
        else if (what == "themes") { if (!m.picking) open_gallery(m); }
        else if (what == "fonts") { if (!m.fonts) open_fonts(m); }
        else if (what == "slower") step_refresh(m, 1);
        else if (what == "faster") step_refresh(m, -1);
        else if (what == "keys") open_help(m);
        else if (what == "about") open_about(m);
        else if (what == "find") open_filter(m);
        else if (what == "all") show_all(m, all_of(m));
        else if (what == "pause") m.paused = !m.paused;
        else if (what == "larger") resize_text(m, 1);
        else if (what == "smaller") resize_text(m, -1);
        else if (what == "normal") resize_text(m, 0);
        else return false;
        return true;
    }
    /// A page by name, "pid:N", "app:N" (the app that process is part of),
    /// "all-apps" or "findings". Anything else leaves things as they are.
    static constexpr const char* kPlaces[kPages] = {"overview", "apps", "processes", "cpu", "memory", "disks", "network", "graphics", "sensors", "users"};
    /// Where the model has gone from the overview, as show_place() takes it; "" if nowhere.
    static std::string place_in(const Model& m) {
        if (m.opened) return (m.reach == Reach::App ? "app:" : "pid:") + std::to_string(m.opened);
        if (m.all != All::None) return m.all == All::Findings ? "findings" : "all-apps";
        return m.page == Page::Overview ? "" : kPlaces[static_cast<int>(m.page)];
    }
    static void show_place(Model& m, std::string_view where) {
        for (int i = 0; i < kPages; ++i) if (where == kPlaces[i]) { go(m, static_cast<Page>(i)); return; }
        if (where == "all-apps") { go(m, Page::Apps); show_all(m, All::Apps); }
        else if (where == "findings") { go(m, Page::Overview); show_all(m, All::Findings); }
        else if (where.starts_with("pid:") || where.starts_with("app:")) {
            const int pid = std::atoi(std::string(where.substr(4)).c_str());
            go(m, Page::Processes);
            if (!find(m, pid)) say(m, "That process has exited", true);
            else if (where[0] == 'a') open_app(m, pid);
            else open(m, pid);
        }
    }
    static void arrive(Model& m) {
        if (m.want.empty()) return;
        const std::string where = std::exchange(m.want, {});
        if (!obey(m, where)) show_place(m, where);
    }

    static void open_help(Model& m) { put_away(m); m.help = true; }
    static void open_about(Model& m) { put_away(m); m.about = true; replay(m); }
    static void replay(Model& m) {
        const bool still = g_desk.still && g_desk.still();
        m.about_end = kAboutRuns;
        m.about_t = still ? m.about_end : 0.0f;
        m.about_drift = 0;
        m.about_tilt = m.about_lean = {};
        m.blasts.clear();
    }

    // ── how often ──

    /// So many seconds in samples, and at least one.
    static int samples_in(int seconds) { return std::max(1, static_cast<int>(std::ceil(static_cast<float>(seconds) / sample_seconds()))); }
    static void set_refresh(Model& m, int ms) {
        const int was = g_refresh.load(std::memory_order_relaxed);
        ms = std::clamp(ms, kFastest, kSlowest);
        if (ms == was) return;
        const float by = static_cast<float>(was) / static_cast<float>(ms);
        for (Series* s : {&m.cpu, &m.sys, &m.mem, &m.gpu, &m.bat, &m.io, &m.rx, &m.tx, &m.rd, &m.wr, &m.heat, &m.open_mem, &m.open_io}) s->stretch(by);
        g_refresh.store(ms, std::memory_order_relaxed);
        ring_sampler();
        save(m);
    }
    /// A quarter of a second slower or faster, as in the terminal version.
    static void step_refresh(Model& m, int by) {
        set_refresh(m, g_refresh.load(std::memory_order_relaxed) + by * 250);
        say(m, "Refreshing every " + period_text(g_refresh.load(std::memory_order_relaxed)), false);
    }

    // ── fonts ──

    using Family = typo::system::FamilyInfo;
    /// The families the drawer lists. Not every one is made for reading small
    /// text and figures, so it opens on those known to be, as far as installed.
    static std::vector<const Family*> shown_fonts(const Model& m) {
        static constexpr std::string_view kGood[] = {
            "Adwaita Sans", "Adwaita Mono", "Atkinson Hyperlegible", "Atkinson Hyperlegible Next", "Avenir Next", "Cantarell", "Cascadia Code", "Cascadia Mono", "Comic Mono", "Commit Mono", "DejaVu Sans", "DejaVu Sans Mono",
            "DM Mono", "DM Sans", "Exo 2", "Fantasque Sans Mono", "Figtree", "Fira Code", "Fira Mono", "Fira Sans", "Geist", "Geist Mono", "Hack", "Helvetica Neue", "IBM Plex Mono", "IBM Plex Sans", "Inconsolata", "Inter",
            "Inter Display", "Inter Variable", "Iosevka", "JetBrains Mono", "Lato", "Lexend", "Liberation Sans", "Manrope", "Maple Mono", "Menlo", "Monaspace Argon", "Monaspace Krypton", "Monaspace Neon", "Montserrat",
            "Noto Sans", "Noto Sans Mono", "Nunito", "Open Sans", "Outfit", "Overpass", "Poppins", "Public Sans", "Quicksand", "Recursive", "Roboto", "Roboto Mono", "Rubik", "SF Mono", "SF Pro", "Segoe UI", "Consolas",
            "Source Code Pro", "Source Sans 3", "Space Grotesk", "Space Mono", "Ubuntu", "Ubuntu Mono", "Ubuntu Sans", "Verdana", "Victor Mono", "Work Sans"};
        const std::string& q = m.font_query.text;
        std::vector<const Family*> out;
        if (q.empty()) out.push_back(nullptr);   // rb's own choice
        for (const int kind : {q.empty() ? m.font_kind : std::max(1, m.font_kind), 1}) {
            for (const Family& f : typo::system::Database::instance().families()) {
                if ((m.figuring || kind == 2) && !f.monospace) continue;
                if (kind == 0 && std::find(std::begin(kGood), std::end(kGood), f.name) == std::end(kGood)) continue;
                if (q.empty() || ui::query_detail::contains_ci(f.name, q)) out.push_back(&f);
            }
            if (out.size() > 4 || kind != 0) break;   // hardly any of them here: all, then
            out.resize(q.empty() ? 1 : 0);
        }
        return out;
    }
    static std::string& worn_font(Model& m) { return m.figuring ? m.figures : m.font; }
    static int font_row(const Model& m, const std::vector<const Family*>& shown) {
        const std::string& worn = m.figuring ? m.figures : m.font;
        for (std::size_t i = 0; i < shown.size(); ++i) if (shown[i] ? shown[i]->name == worn : worn.empty()) return static_cast<int>(i);
        return -1;
    }
    static void show_font(Model& m, bool centre) {
        const int at = font_row(m, shown_fonts(m));
        if (at < 0) { m.font_scroll.offset = {}; return; }
        const float line = to_px(kFontRow), top = static_cast<float>(at) * line, view = std::max(m.font_scroll.viewport.y, line);
        if (centre) m.font_scroll.offset.y = std::max(0.0f, top - 2 * line);
        else if (top < m.font_scroll.offset.y) m.font_scroll.offset.y = top;
        else if (top + line > m.font_scroll.offset.y + view) m.font_scroll.offset.y = top + line - view;
    }
    static void step_font(Model& m, int by) {
        const auto shown = shown_fonts(m);
        if (shown.empty()) return;
        const int at = font_row(m, shown), to = at < 0 ? 0 : std::clamp(at + by, 0, static_cast<int>(shown.size()) - 1);
        const Family* f = shown[static_cast<std::size_t>(to)];
        worn_font(m) = f ? f->name : "";
        show_font(m, false);
    }
    static void open_fonts(Model& m) {
        put_away(m);
        if (m.picking) keep_look(m);
        m.fonts = true;
        m.figuring = false;
        m.font_before = m.font;
        m.figures_before = m.figures;
        m.font_query = {};
        m.font_kind = 0;
        show_font(m, true);
    }
    static void keep_font(Model& m) { m.fonts = false; m.font_before = m.font; m.figures_before = m.figures; save(m); }
    static void leave_fonts(Model& m) { m.font = m.font_before; m.figures = m.figures_before; m.fonts = false; }
    /// Whichever drawer is open closes on what it shows.
    static void keep_drawer(Model& m) { if (m.picking) keep_look(m); if (m.fonts) keep_font(m); }
    static Cmd wear_font(FontFamily role, const std::string& name) {
        // no family has the first name, which leaves the role to rb's own
        return LoadFont<Msg>{role, name.empty() ? "\x01" : name, true, [](std::string got) -> Msg { return FontIn{-1, std::move(got)}; }};
    }
    /// Every row in sight is set in its own face. There are more families than
    /// roles to give them, so the rows take turns.
    static void show_faces(Model& m, std::vector<Cmd>& out) {
        const auto shown = shown_fonts(m);
        ScrollState s = m.font_scroll;
        if (s.viewport.y < 1) s.viewport.y = 900;   // not laid out yet
        const VisibleRange r = visible_rows(s, static_cast<int>(shown.size()), to_px(kFontRow));
        for (int i = r.first; i < r.last && i < r.first + static_cast<int>(custom_family_count); ++i) {
            const Family* f = shown[static_cast<std::size_t>(i)];
            const auto slot = static_cast<std::size_t>(i) % custom_family_count;
            if (!f || m.font_asked[slot] == f->name) continue;
            m.font_asked[slot] = f->name;
            m.font_in[slot].clear();
            out.push_back(LoadFont<Msg>{custom_family(slot), f->name, false, [slot](std::string got) -> Msg { return FontIn{static_cast<int>(slot), std::move(got)}; }});
        }
    }

    // ── show all ──

    /// What "Show all" means on the page that is open.
    static All all_of(const Model& m) {
        switch (m.page) {
            case Page::Overview:  return All::Findings;
            case Page::Apps:      return All::Apps;
            case Page::Processes: case Page::Cpu: return All::Cpu;
            case Page::Memory:    return All::Memory;
            case Page::Disks:     return All::Disk;
            case Page::Network:   return All::Connections;
            case Page::Graphics:  return m.snap.gpus.empty() ? All::Cpu : All::Gpu;
            case Page::Sensors:   return All::Sensors;
            case Page::Users:     return All::Users;
        }
        return All::Cpu;
    }
    static void show_all(Model& m, All what, int pid = 0, std::string user = {}) {
        put_away(m);
        m.all = what;
        m.all_pid = pid;
        m.all_user = std::move(user);
        m.all_query = {};
        m.all_scroll = {};
        m.all_at = -1;
        m.all_sort = -1;
        m.all_desc = true;
        m.opened_at = std::chrono::steady_clock::now();
    }
    // everything.cpp, which knows the rows
    /// Moves the arrow keys' row by `by` and brings it into view. Its pid, or 0.
    static int  step_all(Model& m, int by);
    /// What pressing that row does; the first row when none is chosen.
    static void press_all(Model& m);

    static const ProcInfo* find(const Model& m, int pid) {
        for (const auto& p : m.snap.procs) if (p.pid == pid) return &p;
        return nullptr;
    }
    static void say(Model& m, std::string text, bool error) { m.toast = std::move(text); m.toast_error = error; m.toast_ttl = samples_in(5); m.stubborn.reset(); }
    static void hush(Model& m) { m.toast.clear(); m.toast_ttl = 0; m.stubborn.reset(); }

    /// What is running as far as anyone knows, also while the picture is paused.
    static const std::vector<ProcInfo>& running(const Model& m) { return m.paused && !m.fresh.empty() ? m.fresh : m.snap.procs; }

    /// Once a sample: did what was told to exit do so? A process may ignore it,
    /// and then the toast says so and offers to force it.
    static void follow_up(Model& m) {
        if (m.toast_ttl > 0 && --m.toast_ttl == 0) hush(m);
        if (!m.ticked.empty()) {
            std::vector<int> pids;
            std::vector<std::uint64_t> starts;
            for (const auto& [pid, start] : m.ticked) { pids.push_back(pid); starts.push_back(start); }
            const auto still = ui::resolve_targets(pids, starts, running(m)).signalable;
            std::erase_if(m.ticked, [&](const auto& one) { return std::find(still.begin(), still.end(), one.first) == still.end(); });
        }
        if (!m.asked) return;
        const auto& procs = running(m);
        auto left = ui::resolve_targets(m.asked->pids, m.asked->starts, procs).signalable;
        std::erase_if(left, [&](int pid) { return std::any_of(procs.begin(), procs.end(), [&](const ProcInfo& p) { return p.pid == pid && p.state == 'Z'; }); });
        const std::size_t all = m.asked->pids.size();
        if (left.empty()) {
            say(m, all > 1 ? "All " + std::to_string(all) + " processes have exited" : m.asked->name + " has exited", false);
            m.asked.reset();
        } else if (--m.patience <= 0) {
            PendingKill k = std::move(*m.asked);
            m.asked.reset();
            const bool forced = k.sig == SIGKILL;
            say(m, (all > 1 ? std::to_string(left.size()) + " of " + std::to_string(all) + " are" : k.name + " is") + " still running" + (forced ? ", stuck in the system" : ""), true);
            m.toast_ttl = samples_in(12);
            if (forced) return;
            std::vector<std::uint64_t> starts;   // as they were when first asked about
            for (const int pid : left)
                starts.push_back(k.starts[static_cast<std::size_t>(std::find(k.pids.begin(), k.pids.end(), pid) - k.pids.begin())]);
            m.stubborn = PendingKill{left.front(), std::move(k.name), SIGKILL, std::move(left), std::move(starts)};
        }
    }
    static void watch_opened(Model& m) {
        if (!m.opened) return;
        const ProcInfo* p = find(m, m.opened);
        // a start time nobody could read says nothing about whose pid this is
        m.gone = !p || (p->start_sec && m.seen.start_sec && !ui::start_matches(m.seen.start_sec, p->start_sec));
        if (m.gone) return;
        m.seen = *p;
        for (int i = m.open_mem.v.empty() ? 0 : 1; i < 2; ++i) {   // the first twice: one point draws no line
            m.open_mem.push(static_cast<double>(p->rss.value), m.snap.hist_times);
            m.open_io.push(p->io_read.per_sec + p->io_write.per_sec, m.snap.hist_times);
        }
    }

    /// Ask before sending `sig` to `pids`. When each began is noted now, so a
    /// pid that changes hands while the question waits is left alone.
    static void arm(Model& m, int pid, std::string name, int sig, std::vector<int> pids) {
        std::erase(pids, self_pid());
        if (pids.empty()) { say(m, "Nothing there that rb may signal", true); return; }
        std::vector<std::uint64_t> starts;
        for (const int one : pids) { const ProcInfo* p = find(m, one); starts.push_back(p ? p->start_sec : 0); }
        m.menu = 0;
        m.ask_all = false;
        m.ask_scroll = {};
        m.pending = PendingKill{pid, std::move(name), sig, std::move(pids), std::move(starts)};
    }

    /// The processes an action on `p` goes to.
    static std::vector<int> reached(const std::vector<ProcInfo>& procs, const ProcInfo& p, Reach r) {
        switch (r) {
            case Reach::Tree:      return ui::plan_subtree(procs, p.pid);
            case Reach::Namesakes: return ui::plan_by_name(procs, p.name);
            case Reach::App:       if (auto all = model::pids_of_app(procs, p); !all.empty()) return all; break;
            case Reach::One:       break;
        }
        return {p.pid};
    }
    static std::string reach_name(const std::vector<ProcInfo>& procs, const ProcInfo& p, Reach r) {
        if (r == Reach::Tree) return p.name + " and its children";
        if (r == Reach::App) return model::Programs::name_of(model::Programs(procs).key_of(p));
        return p.name;
    }
    static void act(Model& m, int pid, Reach r, int sig) {
        const ProcInfo* p = find(m, pid);
        if (!p) return;
        arm(m, pid, reach_name(m.snap.procs, *p, r), sig, reached(m.snap.procs, *p, r));
    }
    /// Pauses a process, or resumes one that is.
    static void freeze(Model& m, int pid, Reach r) {
        if (const ProcInfo* p = find(m, pid)) act(m, pid, r, p->state == 'T' ? SIGCONT : SIGSTOP);
    }
    static void act_on_ticked(Model& m, int sig) {
        std::vector<int> pids;
        for (const auto& [pid, start] : m.ticked) pids.push_back(pid);
        if (pids.empty()) return;
        const ProcInfo* p = find(m, pids.front());
        arm(m, pids.front(), pids.size() == 1 && p ? p->name : "selected processes", sig, pids);
    }
    /// Takes effect at once: unlike a signal it can't lose anyone's work.
    static void set_priority(Model& m, int pid, Reach r, int nice) {
        const ProcInfo* p = find(m, pid);
        if (!p) return;
        const std::string name = reach_name(m.snap.procs, *p, r);
        const auto pids = reached(m.snap.procs, *p, r);
        const auto targets = ui::resolve_targets(pids, ui::starts_of(m.snap.procs, pids), running(m));
        int ok = 0;
        std::string first = targets.signalable.empty() ? "It has exited, or its details can't be read" : "";
        for (const int one : targets.signalable) {
            const std::string err = renice_process(one, nice);
            if (!err.empty()) { if (first.empty()) first = err; continue; }
            ++ok;
            for (auto& q : m.snap.procs) if (q.pid == one) q.nice = nice;
            if (one == m.opened) m.seen.nice = nice;
        }
        if (ok == 0) { say(m, std::move(first), true); return; }
        say(m, name + (ok > 1 ? ": priority of " + std::to_string(ok) + " processes is now " : "'s priority is now ") + priority_word(nice)
                   + (first.empty() ? "" : ", but not for all of them"), !first.empty());
        g_nudge.fetch_add(1, std::memory_order_relaxed);
        ring_sampler();
    }
    static std::string priority_word(int nice) {
        if (os::kWindows) return os::priority_class(nice);
        return nice >= 15 ? "lowest" : nice >= 5 ? "low" : nice > -5 ? "normal" : nice > -15 ? "high" : "highest";
    }

    static int row_of(const ui::OrderedProcs& rows, int pid) {
        for (std::size_t i = 0; i < rows.procs.size(); ++i) if (rows.procs[i]->pid == pid) return static_cast<int>(i);
        return -1;
    }
    /// The keys come to row `at`: bring it into view, and into the window if one is open.
    static void land(Model& m, const ui::OrderedProcs& rows, int at) {
        const int pid = rows.procs[static_cast<std::size_t>(at)]->pid;
        if (m.opened) step_window(m, pid);
        else m.selected = pid;
        const float line = to_px(kRow), top = static_cast<float>(at) * line, view = std::max(m.scroll.viewport.y, line);
        if (top < m.scroll.offset.y) m.scroll.offset.y = top;
        else if (top + line > m.scroll.offset.y + view) m.scroll.offset.y = top + line - view;
    }
    static void go_to(Model& m, int pid) {
        const auto rows = order(m);
        if (const int at = row_of(rows, pid); at >= 0) land(m, rows, at);
    }
    static void to_end(Model& m, bool last) {
        const auto rows = order(m);
        if (!rows.procs.empty()) land(m, rows, last ? static_cast<int>(rows.procs.size()) - 1 : 0);
    }
    static void show_in_tree(Model& m, int pid) {
        go(m, Page::Processes);
        m.tree = true;
        m.folded.clear();
        m.filter = {};
        const auto rows = order(m);
        if (const int at = row_of(rows, pid); at >= 0) land(m, rows, at);
    }

    static void tick(Model& m, int pid, bool on) {
        const ProcInfo* p = find(m, pid);
        if (!on) m.ticked.erase(pid);
        else if (p && pid != self_pid()) m.ticked[pid] = p->start_sec;
    }
    /// Ticks every row from the last one chosen to this one.
    static void tick_to(Model& m, int pid) {
        const auto rows = order(m);
        int a = row_of(rows, m.selected), b = row_of(rows, pid);
        if (b < 0) return;
        if (a < 0) a = b;
        for (int i = std::min(a, b); i <= std::max(a, b); ++i) tick(m, rows.procs[static_cast<std::size_t>(i)]->pid, true);
        m.selected = pid;
    }
    static void fold(Model& m, int pid) { if (pid == m.self_folded) m.self_folded = 0; if (!m.folded.erase(pid)) m.folded.insert(pid); }
    static void set_tree(Model& m, bool on) { m.tree = on; if (on) plant(m); }
    /// The first time the tree is shown: Linux's kernel threads, hundreds that
    /// say nothing about who is busy, start out folded into their parent.
    static void plant(Model& m) {
        if (m.planted || !m.have) return;
        m.planted = true;
        if (const ProcInfo* p = find(m, 2); p && p->name == "kthreadd") m.folded.insert(m.self_folded = 2);
    }
    enum class Prune { None, Quiet, All };
    /// Folds every branch, or those that are doing next to nothing. The roots stay open.
    static void prune(Model& m, Prune which) {
        m.folded.clear();
        m.self_folded = 0;
        m.scroll.offset = {};
        if (which == Prune::None) return;
        const auto all = ui::order_procs(m.snap.procs, "", m.sort, m.desc, true, {});
        for (std::size_t i = 0; i < all.procs.size(); ++i)
            if (all.has_kids[i] && all.depth[i] > 0 && (which == Prune::All || all.sub_cpu[i] < 1.0)) m.folded.insert(all.procs[i]->pid);
    }
    static void pin(Model& m, int pid) { m.pinned = m.pinned == pid ? 0 : pid; }
    /// Left and right, as in every tree: fold it, or go to its parent; unfold
    /// it, or go to its first child.
    static void along_tree(Model& m, bool in) {
        const auto rows = order(m);
        const int at = row_of(rows, m.selected);
        if (at < 0) return;
        const ProcInfo& p = *rows.procs[static_cast<std::size_t>(at)];
        const bool heads = m.tree && rows.has_kids[static_cast<std::size_t>(at)], folded = heads && rows.collapsed[static_cast<std::size_t>(at)];
        if (in && folded) fold(m, p.pid);
        else if (in) { if (heads) land(m, rows, at + 1); }
        else if (heads && !folded) fold(m, p.pid);
        else if (const int up = row_of(rows, p.ppid); up >= 0) land(m, rows, up);
    }

    /// Another process in the window that is open, on the tab it is on.
    static void step_window(Model& m, int pid) {
        const ProcInfo* p = find(m, pid);
        if (!p) return;
        if (m.opened != pid) { m.open_scroll = {}; m.open_mem = {}; m.open_io = {}; m.reach = Reach::One; }
        m.opened = m.selected = pid;
        m.gone = false;
        m.menu = 0;
        m.seen = *p;
        if (m.open_mem.v.empty()) watch_opened(m);
        g_inspected.store(pid, std::memory_order_relaxed);
        ring_sampler();
    }
    static void open(Model& m, int pid, Tab tab = Tab::Overview) {
        m.tab = tab;
        m.opened_at = std::chrono::steady_clock::now();
        step_window(m, pid);
    }
    /// An app's tile stands for all of it, so that is what the window acts on.
    static void open_app(Model& m, int pid) {
        open(m, pid);
        if (model::pids_of_app(m.snap.procs, m.seen).size() > 1) m.reach = Reach::App;
        else if (ui::plan_by_name(m.snap.procs, m.seen.name).size() > 1) m.reach = Reach::Namesakes;
    }
    static void close(Model& m) {
        m.opened = m.menu = 0;
        g_inspected.store(0, std::memory_order_relaxed);
        ring_sampler();
    }
    static void show_tab(Model& m, Tab t) { if (m.tab != t) m.open_scroll = {}; m.tab = t; }
    static void open_menu(Model& m, int pid) {
        if (!m.opened) m.selected = pid;
        m.menu = pid;
        place_menu(m);
    }
    /// A menu opens where it was asked for: at the pointer, or hanging from
    /// the control a key pressed.
    static void place_menu(Model& m) {
        m.menu_at = m.pressed_at;
        m.menu_anchor = m.acted;
    }
    /// The Menu key, on the Processes page: the chosen row's menu, under it,
    /// with its first entry ready for Enter.
    static void key_menu(Model& m) {
        if (!m.selected) to_end(m, false);
        if (!m.selected) return;
        m.acted = node_id("proc", static_cast<std::size_t>(m.selected));
        open_menu(m, m.selected);
        m.focus_to = node_id("menu", std::size_t{0});
    }
    /// In the window: to the parent, or to the child doing the most.
    static void relative(Model& m, bool up) {
        if (up) { if (m.seen.ppid > 0) step_window(m, m.seen.ppid); return; }
        const ProcInfo* best = nullptr;
        for (const auto& q : m.snap.procs) if (q.ppid == m.opened && q.pid != m.opened && (!best || q.cpu > best->cpu)) best = &q;
        if (best) step_window(m, best->pid);
    }
    static void go(Model& m, Page p) {
        put_away(m);
        m.page = p;
        m.page_scroll = {};
        g_page.store(static_cast<int>(p), std::memory_order_relaxed);
        ring_sampler();
    }
    static void open_filter(Model& m) { go(m, Page::Processes); m.typing = m.drop_focus = true; }
    static void set_filter(Model& m, std::string_view q) { m.filter = {}; m.filter.insert(q); m.scroll.offset = {}; }
    /// The looks the gallery lists: a search looks through all of them.
    static std::vector<int> shown_looks(const Model& m) {
        std::vector<int> out;
        const auto& all = all_looks();
        for (std::size_t i = 0; i < all.size(); ++i) {
            if (m.look_kind && all[i].dark() != (m.look_kind == 1)) continue;
            if (ui::query_detail::contains_ci(all[i].name, m.look_query.text)) out.push_back(static_cast<int>(i));
        }
        return out;
    }
    /// Bring the row of the look being worn into view.
    static void show_look(Model& m, bool centre) {
        const auto shown = shown_looks(m);
        const auto at = std::find(shown.begin(), shown.end(), m.look);
        if (at == shown.end()) { m.look_scroll.offset = {}; return; }
        const float line = to_px(kLookRow), top = static_cast<float>((at - shown.begin()) / kGalleryColumns) * line, view = std::max(m.look_scroll.viewport.y, line);
        if (centre) m.look_scroll.offset.y = std::max(0.0f, top - 2 * line);
        else if (top < m.look_scroll.offset.y) m.look_scroll.offset.y = top;
        else if (top + line > m.look_scroll.offset.y + view) m.look_scroll.offset.y = top + line - view;
    }
    static void open_gallery(Model& m) { put_away(m); if (m.fonts) keep_font(m); m.picking = true; m.look_before = m.look; m.look_query = {}; m.look_kind = 0; show_look(m, true); }
    /// Close the gallery on the theme now showing, and remember it.
    static void keep_look(Model& m) { m.picking = false; if (m.look != m.look_before) m.follow = false; m.look_before = m.look; save(m); }
    /// Larger or smaller text, a step at a time; 0 goes back to the window's own.
    static void resize_text(Model& m, int by) {
        m.zoom = by ? std::clamp(std::round(m.zoom * 10 + static_cast<float>(by)) / 10, 0.8f, 1.8f) : 1.0f;
        m.scroll.offset = m.look_scroll.offset = m.font_scroll.offset = {};   // their rows have a new height
        m.all_scroll.offset = {};
        save(m);
    }
    static void step_look(Model& m, int by) {
        const auto shown = shown_looks(m);
        if (shown.empty()) return;
        const auto at = std::find(shown.begin(), shown.end(), m.look);
        const int n = static_cast<int>(shown.size()), to = at == shown.end() ? 0 : std::clamp(static_cast<int>(at - shown.begin()) + by, 0, n - 1);
        m.look = shown[static_cast<std::size_t>(to)];
        show_look(m, false);
    }
    template <class F>
    static Change change(F f) { return Change{std::move(f)}; }

    static Sub subscribe(const Model& m) {
        std::vector<Sub> all;
        all.push_back(sampling());
        if (g_desk.opened) all.push_back(listening());
        if (m.about && m.about_t < m.about_end) {
            // a CPU draws it at a third of the rate, or it would take all of its cores
            if (g_desk.plain && g_desk.plain()) all.push_back(Sub::every(std::chrono::milliseconds(50), Tick{0}));
            else all.push_back(Sub::on_frame([](float dt) { return Tick{dt}; }));
        }
        return Sub::batch(std::move(all));
    }
    /// The desktop's line in: open for as long as the window is.
    static Sub listening() {
        return Sub::stream("desk", [](mayag::Sink<Msg> out, std::stop_token st) {
            desk_listen([out](std::string what) mutable { out.send(Told{std::move(what)}); });
            std::mutex m;
            std::condition_variable_any quiet;
            std::unique_lock hold(m);
            quiet.wait(hold, st, [] { return false; });
            desk_listen(nullptr);
        });
    }
    static Sub sampling() {
        return Sub::stream("sampler", [](mayag::Sink<Msg> out, std::stop_token st) {
            using namespace std::chrono_literals;
            Sampler sampler;
            const auto want = [&] {
                sampler.set_hist_step(std::chrono::milliseconds(g_refresh.load(std::memory_order_relaxed)));
                const bool seen = !g_unseen.load(std::memory_order_relaxed);
                sampler.set_gpu_use(seen ? Sampler::GpuUse::Watch : Sampler::GpuUse::Glance);
                const Page p = static_cast<Page>(g_page.load(std::memory_order_relaxed));
                sampler.set_want_histories(p == Page::Processes);
                sampler.set_want_gpu_procs(seen && p == Page::Graphics);
                sampler.set_want_gpu_detail(p == Page::Graphics || p == Page::Sensors);   // fan and power limit
                sampler.set_want_accounts(p == Page::Users);
                sampler.set_want_disk_usage(seen && p == Page::Users);   // walks every home folder
                sampler.set_want_battery_health(p == Page::Sensors);
                // open connections show on the Network page and in a process's window
                sampler.set_want_connections(p == Page::Network || g_inspected.load(std::memory_order_relaxed) != 0);
            };
            want();
            out.send(Sampled{sampler.sample(SortKey::Cpu, true)});
            // the menu-bar item may have been watching all along (a Change can't be sent from here: it is for the loop's own thread)
            if (g_desk.past)
                if (std::string past = g_desk.past(); !past.empty()) out.send(Past{std::move(past)});
            while (!st.stop_requested()) {
                const auto now_on = [] { return std::tuple{g_page.load(std::memory_order_relaxed), g_inspected.load(std::memory_order_relaxed), g_nudge.load(std::memory_order_relaxed), g_unseen.load(std::memory_order_relaxed)}; };
                const auto every = [] {
                    const std::chrono::milliseconds chosen(g_refresh.load(std::memory_order_relaxed));
                    return g_unseen.load(std::memory_order_relaxed) ? std::max(chosen, kUnseen) : chosen;
                };
                const auto was = now_on();
                const auto began = std::chrono::steady_clock::now();
                {
                    std::unique_lock hold(g_sampler_lock);
                    for (;;) {
                        // a new page or process is worth an early sample: what it shows may not be
                        // collected yet. So is coming back into sight; going out of it is not.
                        const auto is = now_on();
                        const bool early = is != was && !std::get<3>(is);
                        const auto period = every();   // read each time: a new rate counts at once
                        const auto until = began + (early ? std::min(period, 300ms) : period);
                        if (st.stop_requested() || std::chrono::steady_clock::now() >= until) break;
                        (void)g_sampler_bell.wait_until(hold, st, until, [&] { return now_on() != is || every() != period; });
                    }
                }
                if (st.stop_requested()) break;
                want();
                sampler.set_detail_pid(g_inspected.load(std::memory_order_relaxed));
                out.send(Sampled{sampler.sample(SortKey::Cpu)});
            }
        });
    }

    // ── input ───────────────────────────────────────────────────────────────

    static std::optional<Msg> on(const Model& m, const KeyEvent& k) {
        const auto say = [](auto f) { return std::optional<Msg>{change(f)}; };
        // In a menu or a dialog the arrows move as Tab does, from one thing to
        // press to the next.
        const auto arrows = [&](bool across) -> std::optional<Msg> {
            if (k.key == Key::down || (across && k.key == Key::right)) return Focus{1};
            if (k.key == Key::up || (across && k.key == Key::left)) return Focus{-1};
            return std::nullopt;
        };
        if (g_panel && !m.pending && !m.menu) {
            if (k.key == Key::escape) return Quit{};
            if (k.key == Key::enter) return say([](Model&) { g_panel_left = ""; });
            if (k.key == Key::t) return say([](Model&) { g_panel_left = kToTerminal; });
            return std::nullopt;
        }
        if (k.key == Key::f1 && !m.pending && !g_panel) return say([](Model& x) { if (x.help) x.help = false; else open_help(x); });
        if (k.mods.primary()) {
            if (k.mods.mac() && k.mods.ctrl) return std::nullopt;   // the system's: full screen, lock
            if (k.key == Key::w && m.opened) return say([](Model& x) { close(x); });
            if (k.key == Key::w && (m.all != All::None || m.about || m.help)) return say([](Model& x) { x.all = All::None; x.about = x.help = false; });
            if (!m.pending) {
                if (k.key == Key::a && k.mods.shift) return say([](Model& x) { show_all(x, all_of(x)); });
                if (k.key == Key::comma) return say([](Model& x) { if (!x.picking) open_gallery(x); });
                if (k.key == Key::slash) return say([](Model& x) { if (x.help) x.help = false; else open_help(x); });
                if (k.key == Key::f) return say([](Model& x) { open_filter(x); });
                static constexpr Key kPageKeys[] = {Key::n1, Key::n2, Key::n3, Key::n4, Key::n5, Key::n6, Key::n7, Key::n8, Key::n9};
                for (int i = 0; i < 9; ++i) if (k.key == kPageKeys[i]) return say([i](Model& x) { keep_drawer(x); go(x, static_cast<Page>(i)); });
            }
            if (k.key == Key::q || k.key == Key::w) return Quit{};
            if (k.key == Key::equal) return say([](Model& x) { resize_text(x, 1); });
            if (k.key == Key::minus) return say([](Model& x) { resize_text(x, -1); });
            if (k.key == Key::n0) return say([](Model& x) { resize_text(x, 0); });
            if (!has_field(m)) return std::nullopt;
            if (k.key == Key::v) return Paste{};
        }
        if (m.picking) {
            switch (k.key) {
                case Key::left:   return say([](Model& x) { step_look(x, -1); });
                case Key::right:  return say([](Model& x) { step_look(x, 1); });
                case Key::up:     return say([](Model& x) { step_look(x, -kGalleryColumns); });
                case Key::down:   return say([](Model& x) { step_look(x, kGalleryColumns); });
                case Key::enter:  return say([](Model& x) { keep_look(x); });
                case Key::escape: return say([](Model& x) { if (!x.look_query.text.empty()) { x.look_query = {}; show_look(x, true); } else { x.look = x.look_before; x.picking = false; } });
                case Key::backspace: case Key::del: case Key::a:
                    if (k.key == Key::a && !k.mods.primary()) return std::nullopt;
                    return say([key = k.key, mods = k.mods](Model& x) { (void)x.look_query.handle_key(key, mods); x.look_scroll.offset = {}; });
                default: return std::nullopt;
            }
        }
        if (m.fonts) {
            switch (k.key) {
                case Key::up:        return say([](Model& x) { step_font(x, -1); });
                case Key::down:      return say([](Model& x) { step_font(x, 1); });
                case Key::page_up:   return say([](Model& x) { step_font(x, -8); });
                case Key::page_down: return say([](Model& x) { step_font(x, 8); });
                case Key::enter:     return say([](Model& x) { keep_font(x); });
                case Key::escape:    return say([](Model& x) { if (!x.font_query.text.empty()) { x.font_query = {}; show_font(x, true); } else leave_fonts(x); });
                case Key::backspace: case Key::del: case Key::left: case Key::right: case Key::a:
                    if (k.key == Key::a && !k.mods.primary()) return std::nullopt;
                    return say([key = k.key, mods = k.mods](Model& x) { (void)x.font_query.handle_key(key, mods); x.font_scroll.offset = {}; });
                default: return std::nullopt;
            }
        }
        if (m.rates) {
            if (k.key == Key::escape || k.key == Key::enter) return say([](Model& x) { x.rates = false; });
            return arrows(true);
        }
        if (m.help || m.about) {
            if (k.key == Key::escape || k.key == Key::enter || k.key == Key::q) return say([](Model& x) { x.help = x.about = false; });
            if (m.about && k.key == Key::space) return say([](Model& x) { replay(x); });
            return arrows(true);
        }
        if (m.pending) {
            // Enter is pressed out of habit; what ends the session takes a y
            if (k.key == Key::y || (k.key == Key::enter && risk_of(m, *m.pending).level < 2)) return Confirm{};
            if (k.key == Key::n || k.key == Key::escape) return say([](Model& x) { x.pending.reset(); });
            return arrows(true);
        }
        if (m.menu) {   // the menu's own keys work while it is open
            if (k.key == Key::escape) return say([](Model& x) { x.menu = 0; });
            if (const auto moved = arrows(false)) return moved;
            return m.ticked.size() > 1 && m.ticked.contains(m.menu) ? act_key(m, 0, k) : act_key(m, m.menu, k);
        }
        if (m.opened) {
            switch (k.key) {
                case Key::escape: case Key::q: return say([](Model& x) { close(x); });
                case Key::down:  return Move{1};
                case Key::up:    return Move{-1};
                case Key::left:  return say([](Model& x) { relative(x, true); });
                case Key::right: return say([](Model& x) { relative(x, false); });
                case Key::page_down: return say([](Model& x) { x.open_scroll.scroll_by({0, -std::max(to_px(60), x.open_scroll.viewport.y * 0.9f)}); });
                case Key::page_up:   return say([](Model& x) { x.open_scroll.scroll_by({0, std::max(to_px(60), x.open_scroll.viewport.y * 0.9f)}); });
                case Key::home:      return say([](Model& x) { x.open_scroll.scroll_to_top(); });
                case Key::end:       return say([](Model& x) { x.open_scroll.scroll_to_bottom(); });
                default: return m.gone ? std::nullopt : act_key(m, m.opened, k);
            }
        }
        if (m.all != All::None) {   // letters go to its search
            const auto move = [&](int by) { return say([by](Model& x) { (void)step_all(x, by); }); };
            switch (k.key) {
                case Key::escape: return say([](Model& x) { if (x.all_query.text.empty()) x.all = All::None; else { x.all_query = {}; x.all_scroll.offset = {}; } });
                case Key::enter:  return say([](Model& x) { press_all(x); });
                case Key::down:   return move(1);
                case Key::up:     return move(-1);
                case Key::page_down: return move(15);
                case Key::page_up:   return move(-15);
                case Key::home:   return move(-1000000);
                case Key::end:    return move(1000000);
                case Key::backspace: case Key::del: case Key::left: case Key::right: case Key::a:
                    if (k.key == Key::a && !k.mods.primary()) return std::nullopt;
                    return say([key = k.key, mods = k.mods](Model& x) { (void)x.all_query.handle_key(key, mods); x.all_scroll.offset = {}; x.all_at = -1; });
                default: return std::nullopt;
            }
        }
        if (m.page != Page::Processes) {   // no rows here: keys that act on one would act unseen
            const auto scroll = [&](float by) { return say([by](Model& x) { x.page_scroll.scroll_by({0, -by}); }); };   // as a wheel: turned up is down the page
            const float line = to_px(60), screen = std::max(line, m.page_scroll.viewport.y * 0.9f);
            const bool switches = m.page == Page::Overview || m.page == Page::Apps;
            switch (k.key) {
                case Key::down: case Key::j:    return scroll(line);
                case Key::up:                   return scroll(-line);
                case Key::k:                    return k.mods.shift ? std::nullopt : scroll(-line);
                case Key::page_down:            return scroll(screen);
                case Key::page_up:              return scroll(-screen);
                case Key::home:                 return say([](Model& x) { x.page_scroll.scroll_to_top(); });
                case Key::end:                  return say([](Model& x) { x.page_scroll.scroll_to_bottom(); });
                case Key::g:                    return say([last = k.mods.shift](Model& x) { if (last) x.page_scroll.scroll_to_bottom(); else x.page_scroll.scroll_to_top(); });
                case Key::c: case Key::m:       return switches ? say([mem = k.key == Key::m](Model& x) { x.map_by_memory = mem; }) : std::nullopt;
                case Key::space:                return say([](Model& x) { x.paused = !x.paused; });
                case Key::escape:               return say([](Model& x) { hush(x); x.drop_focus = true; });
                case Key::q:                    return Quit{};
                default:                        return std::nullopt;
            }
        }
        if (k.key == Key::down) return Move{1, k.mods.shift};
        if (k.key == Key::up) return Move{-1, k.mods.shift};
        if (k.key == Key::page_down) return Move{15};
        if (k.key == Key::page_up) return Move{-15};
        if (!m.typing && (k.key == Key::menu || (k.key == Key::f10 && k.mods.shift))) return say([](Model& x) { key_menu(x); });
        if (m.typing) {
            switch (k.key) {
                case Key::escape: return say([](Model& x) { x.typing = false; x.filter = {}; });
                case Key::enter:  return say([](Model& x) { x.typing = false; if (row_of(order(x), x.selected) < 0) to_end(x, false); });
                case Key::backspace: case Key::del: case Key::left: case Key::right: case Key::home: case Key::end:
                    return TypeKey{k.key, k.mods};
                case Key::a: if (k.mods.primary()) return TypeKey{k.key, k.mods}; break;
                default: break;
            }
            return std::nullopt;
        }
        const auto sort = [&](SortKey by) { return say([by](Model& x) { sort_by(x, by); }); };
        switch (k.key) {
            case Key::escape: return say([](Model& x) { x.drop_focus = true; if (!x.toast.empty()) hush(x); else if (!x.ticked.empty()) x.ticked.clear(); else if (x.selected) x.selected = 0; else x.filter = {}; });
            case Key::q:      return Quit{};
            case Key::space:  return say([](Model& x) { x.paused = !x.paused; });
            case Key::t:      return k.mods.shift ? std::nullopt : say([](Model& x) { set_tree(x, !x.tree); });   // "T" is read as text
            case Key::c:      return sort(SortKey::Cpu);
            case Key::m:      return sort(SortKey::Mem);
            case Key::i:      return sort(SortKey::Io);
            case Key::n:      return sort(SortKey::Name);
            case Key::o:      return sort(SortKey::Port);
            case Key::p:      return sort(SortKey::Pid);
            case Key::left:   return say([](Model& x) { along_tree(x, false); });
            case Key::right:  return say([](Model& x) { along_tree(x, true); });
            case Key::enter:  return m.selected ? say([](Model& x) { open(x, x.selected); }) : std::nullopt;
            case Key::home:   return say([](Model& x) { to_end(x, false); });
            case Key::end:    return say([](Model& x) { to_end(x, true); });
            case Key::g:      return say([last = k.mods.shift](Model& x) { to_end(x, last); });
            case Key::j:      return Move{1};
            case Key::k:      if (!k.mods.shift) return Move{-1}; break;
            case Key::r:      if (k.mods.shift) return say([](Model& x) { x.desc = !x.desc; x.scroll.offset = {}; }); break;
            default: break;
        }
        return act_key(m, m.ticked.empty() ? m.selected : 0, k);
    }
    /// The keys that do something to a process; `pid` 0 stands for the ticked ones.
    static std::optional<Msg> act_key(const Model& m, int pid, const KeyEvent& k) {
        const auto say = [](auto f) { return std::optional<Msg>{change(f)}; };
        const auto send = [&](Reach r, int sig) { return say([pid, r, sig](Model& x) { if (pid) act(x, pid, r, sig); else act_on_ticked(x, sig); }); };
        if (!pid && m.ticked.empty()) return std::nullopt;
        const Reach own = pid == m.opened ? m.reach : Reach::One;
        switch (k.key) {
            case Key::x: return send(k.mods.shift && pid ? Reach::Namesakes : own, SIGTERM);
            case Key::del: case Key::backspace: return send(own, SIGTERM);
            case Key::k: return k.mods.shift ? send(own, SIGKILL) : std::nullopt;
            case Key::z: return pid ? say([pid, own](Model& x) { freeze(x, pid, own); }) : send(own, SIGSTOP);
            case Key::l: case Key::r: return pid ? say([pid](Model& x) { if (x.opened != pid) step_window(x, pid); x.menu = 0; show_tab(x, Tab::Control); }) : std::nullopt;
            case Key::enter: return pid && pid != m.opened ? say([pid](Model& x) { open(x, pid); }) : std::nullopt;
            default: return std::nullopt;
        }
    }
    /// The gravest thing ending all of these would do.
    static ui::Risk risk_of(const Model& m, const PendingKill& k) {
        ui::Risk worst;
        if (k.sig == SIGCONT) return worst;
        for (const auto& p : m.snap.procs)
            if (std::find(k.pids.begin(), k.pids.end(), p.pid) != k.pids.end())
                if (const auto r = ui::ending_risk(p); r.level > worst.level) worst = r;
        return worst;
    }
    // The filter key and the page digits are read as text, so they work on
    // layouts where "/" is a shifted key.
    static std::optional<Msg> on(const Model& m, const TextEvent& e) {
        if (g_panel) return std::nullopt;
        if (m.pending || m.menu) return std::nullopt;
        if (m.opened) {
            if (e.text.size() == 1 && e.text[0] >= '1' && e.text[0] < '1' + kTabs) return change([t = static_cast<Tab>(e.text[0] - '1')](Model& x) { show_tab(x, t); });
            if (e.text == "T" && !m.gone) return change([](Model& x) { act(x, x.opened, Reach::Tree, SIGTERM); });
            if (e.text == "*") return change([](Model& x) { pin(x, x.opened); });
            return std::nullopt;
        }
        const bool printable = !e.text.empty() && static_cast<unsigned char>(e.text[0]) >= 0x20;
        if (m.about) return std::nullopt;
        if (m.all != All::None && !m.picking && !m.fonts) return printable ? std::optional<Msg>{change([s = e.text](Model& x) { x.all_query.insert(s); x.all_scroll.offset = {}; x.all_at = -1; })} : std::nullopt;
        if (m.picking) return printable ? std::optional<Msg>{change([s = e.text](Model& x) { x.look_query.insert(s); x.look_scroll.offset = {}; })} : std::nullopt;
        if (m.fonts) return printable ? std::optional<Msg>{change([s = e.text](Model& x) { x.font_query.insert(s); x.font_scroll.offset = {}; })} : std::nullopt;
        if (!m.typing && e.text == "?") return change([](Model& x) { x.help = !x.help; });
        if (m.help) return std::nullopt;
        if (m.typing) return e.text.empty() || static_cast<unsigned char>(e.text[0]) < 0x20 ? std::nullopt : std::optional<Msg>{TypeText{e.text}};
        if (e.text == "/") return change([](Model& x) { open_filter(x); });
        if (e.text == "T") return change([](Model& x) { open_gallery(x); });
        if (e.text == "F") return change([](Model& x) { open_fonts(x); });
        if (e.text == "<" || e.text == ">") return change([by = e.text == "<" ? 1 : -1](Model& x) { step_refresh(x, by); });
        if (m.tree && m.page == Page::Processes && (e.text == "+" || e.text == "-")) return change([open = e.text == "+"](Model& x) { prune(x, open ? Prune::None : Prune::Quiet); });
        if (e.text == "A") return change([](Model& x) { show_all(x, all_of(x)); });
        if (e.text == "*" && m.selected) return change([](Model& x) { pin(x, x.selected); });
        if (e.text.size() == 1 && e.text[0] >= '0' && e.text[0] <= '9')
            return change([p = static_cast<Page>((e.text[0] - '0' + 9) % 10)](Model& x) { go(x, p); });
        return std::nullopt;
    }
    static std::optional<Msg> on(const Model&, const CloseRequest&) { return Quit{}; }
    // Enter or Space on the control that has focus: its own on_click answers,
    // and this, which comes first, says that it was a key and on what.
    static std::optional<Msg> on(const Model&, const Activated& a) { return Keyed{a.node}; }
    // A press outside a sheet arrives as that overlay being left.
    static std::optional<Msg> on(const Model& m, const Left& l) {
        if (m.help && l.node == node_id("sheet-keys")) return change([](Model& x) { x.help = false; });
        if (m.about && l.node == node_id("sheet-about")) return change([](Model& x) { x.about = false; });
        const bool window = m.opened && l.node == node_id("sheet-process"), all = m.all != All::None && l.node == node_id("sheet-all");
        if (window || all) {   // not by the second press of a double click
            if (std::chrono::steady_clock::now() - m.opened_at < std::chrono::milliseconds(400)) return std::nullopt;
            return change([window](Model& x) { if (window) close(x); else x.all = All::None; });
        }
        if (m.rates && l.node == node_id("sheet-rates")) return change([](Model& x) { x.rates = false; });
        if (m.menu && l.node == node_id("sheet-menu")) return change([](Model& x) { x.menu = 0; });
        return std::nullopt;
    }
    /// How far down the window counts as its top: the banner and the logo.
    static constexpr float kTop = 70;
    static std::optional<Msg> on(const Model& m, const MouseMove& p) {
        if (!m.about || p.position.x < 0) return std::nullopt;
        return Point{p.position};
    }
    static std::optional<Msg> on(const Model& m, const MouseDown& d) {
        if (g_panel) return Press{d.position};
        const bool covered = m.help || m.about || m.opened || m.menu || m.rates || m.pending || m.all != All::None;
        if (d.click_count == 2 && d.button == MouseButton::left && !d.control && !covered && d.position.y < kTop * g_unit) return Zoom{};
        if (d.click_count == 1 && d.button == MouseButton::left && !d.control && !covered && bare() && d.position.y < kTitle * g_unit) return Wm{WindowAction::Kind::move};
        return Press{d.position};
    }

    static void sort_by(Model& m, SortKey by) {
        if (m.sort == by) m.desc = !m.desc;
        else { m.sort = by; m.desc = by != SortKey::Name && by != SortKey::Pid && by != SortKey::Port; }   // names A-Z, numbers from the lowest
        m.scroll.offset = {};
    }
    static ui::OrderedProcs order(const Model& m) {
        // a search opens what rb folded by itself: it may be in there
        std::set<int> open;
        const bool looks_in = m.self_folded && !m.filter.text.empty();
        if (looks_in) { open = m.folded; open.erase(m.self_folded); }
        auto o = ui::order_procs(m.snap.procs, m.filter.text, m.sort, m.desc, m.tree, looks_in ? open : m.folded);
        if (m.pinned && !m.tree) {
            const auto at = std::find_if(o.procs.begin(), o.procs.end(), [&](const ProcInfo* p) { return p->pid == m.pinned; });
            if (at != o.procs.end()) std::rotate(o.procs.begin(), at, at + 1);
        }
        return o;
    }

    static constexpr int   kGalleryColumns = 3;   // the theme gallery's, which the arrow keys walk
    static constexpr float kLookRow = 104, kFontRow = 58;

    /// Room for the window's own buttons, over the sidebar.
    static float title_room() { return g_desk.inset ? g_desk.inset() / g_unit : 0.0f; }
    /// Whether the window draws its title bar, and how high that is.
    static bool bare() { return g_desk.bare && g_desk.bare(); }
    static constexpr float kTitle = 36;

    static Node view(const Model& m);   // pages.cpp, so that a change to the drawing leaves main.cpp alone
};

}  // namespace rockbottom::gui
