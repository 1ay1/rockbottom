// tests/gui_manage_test.cpp — the window, used as a user does it.
//
// The real host (layout, hit testing, sheets, keys) under simulated time, fed
// made-up samples in which one or two processes are real children of this test,
// so that "End" is seen to end something. The made-up ones are only ever asked
// about, never confirmed.

#include "../src/gui/app.hpp"
#include "../src/gui/kit.hpp"
#include "../src/gui/panel.hpp"

#include <mayag/app/simulate.hpp>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <type_traits>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace rockbottom;
using namespace rockbottom::gui;
using namespace std::chrono_literals;

namespace {

int fails = 0;
void check(bool c, const char* what) {
    std::printf("  %s %s\n", c ? "ok  " : "FAIL", what);
    if (!c) ++fails;
}

constexpr int kFirst = 900001, kSecond = 900002, kLone = 900003;

ProcInfo proc(int pid, int ppid, const char* name, double cpu, std::uint64_t start = 1000) {
    ProcInfo p;
    p.pid = pid; p.ppid = ppid; p.name = name; p.cmd = std::string("/opt/") + name; p.user = "someone";
    p.cpu = cpu; p.rss = Bytes{std::uint64_t{50} << 20}; p.state = 'S'; p.threads = 2; p.start_sec = start;
    return p;
}

using Sim = simulated_app<App>;

/// A window with one sample in it.
struct Bench {
    std::vector<ProcInfo> procs;
    Sim app;

    explicit Bench(std::vector<ProcInfo> list, Vec2 size = {1280, 800}) : procs(std::move(list)), app(config(size), 1) {
        app.window().set_raster(false);   // laid out and hit-tested as ever, but nobody looks at the pixels
        feed(); feed();
        app.type("3");   // the Processes page
        app.settle(2s);
        app.settle(2s);
    }
    static AppConfig config(Vec2 size) { AppConfig c; c.size = size; c.log_renderer = false; c.keyboard_navigation = true; return c; }   // as main.cpp has it

    // ── the keyboard ──
    [[nodiscard]] std::uint64_t focus() { return app.input().focused(); }
    /// The node with that id, in the page or in a sheet over it.
    [[nodiscard]] const Node* node_of(std::uint64_t id) {
        if (id == 0) return nullptr;
        if (const Node* n = app.host().tree().find(id)) return n;
        for (const auto& o : app.host().overlays().items()) if (const Node* n = o.content.find(id)) return n;
        return nullptr;
    }
    /// Whether focus is on something inside the sheet of that name.
    [[nodiscard]] bool focus_in(const char* sheet) {
        for (const auto& o : app.host().overlays().items()) if (o.id == node_id(sheet)) return focus() != 0 && o.content.find(focus()) != nullptr;
        return false;
    }
    [[nodiscard]] static bool says(const Node& n, const std::string& words) {
        if (n.kind() == NodeKind::text && n.text() == words) return true;
        for (const auto& k : n.children()) if (says(k, words)) return true;
        return false;
    }
    /// Tab until focus is on the control with these words; false if it never is.
    bool tab_to(const std::string& words) {
        for (int i = 0; i < 80; ++i) {
            key(Key::tab);
            if (const Node* n = node_of(focus()); n && says(*n, words)) return true;
        }
        return false;
    }
    /// Every stop Tab makes from where focus is now until it is back at the first.
    std::vector<std::uint64_t> stops() {
        std::vector<std::uint64_t> all;
        for (int i = 0; i < 200; ++i) {
            key(Key::tab);
            if (!all.empty() && focus() == all.front()) break;
            all.push_back(focus());
        }
        return all;
    }

    void feed() {
        Snapshot s;
        s.procs = procs;
        s.cpu.logical = 8;
        s.mem.total = Bytes{std::uint64_t{16} << 30};
        app.send(App::Sampled{std::move(s)});
        app.settle(2s);
    }
    [[nodiscard]] const App::Model& m() const { return app.model(); }
    [[nodiscard]] bool open(const char* sheet) {
        for (const auto& o : app.host().overlays().items()) if (o.id == node_id(sheet)) return true;
        return false;
    }
    [[nodiscard]] Vec2 row(int pid) { return app.host().center_of(node_id("proc", static_cast<std::size_t>(pid))); }
    void click(Vec2 at, MouseButton b = MouseButton::left, Mods mods = {}) {
        app.window().timed_clicks(at, 1, 0.12, mods, b);
        app.wait(1s);   // apart from the next one: not a double click
    }
    void key(Key k, Mods mods = {}) { app.press_key(k, mods); app.settle(2s); }
    void type(const char* s) { app.type(s); app.settle(2s); }
    /// Whether the topmost sheet has these words in it.
    [[nodiscard]] bool sees(const std::string& says) {
        const auto find = [&](const auto& self, const Node& n) -> bool {
            if (n.kind() == NodeKind::text && n.text() == says) return true;
            for (const auto& k : n.children()) if (self(self, k)) return true;
            return false;
        };
        const auto& over = app.host().overlays().items();
        return !over.empty() && find(find, over.back().content);
    }
    /// Presses the words `says`, in the topmost sheet that has them.
    bool press(const std::string& says) {
        const Node* hit = nullptr;
        const auto find = [&](const auto& self, const Node& n) -> bool {
            if (n.kind() == NodeKind::text && n.text() == says) { hit = &n; return true; }
            for (const auto& k : n.children()) if (self(self, k)) return true;
            return false;
        };
        const auto& over = app.host().overlays().items();
        for (std::size_t i = over.size(); i-- > 0 && !hit;) (void)find(find, over[i].content);
        if (!hit) (void)find(find, app.host().tree());
        if (!hit) return false;
        click(hit->frame().center());
        return true;
    }
};

std::vector<ProcInfo> family(int parent) {
    return {proc(1, 0, "launchd", 0.1), proc(parent, 1, "hog", 90), proc(kFirst, parent, "helper", 20), proc(kSecond, parent, "helper", 10), proc(kLone, 1, "bystander", 5)};
}

void test_window() {
    std::printf("the window of a process\n");
    Bench b(family(900000));
    b.click(b.row(900000));
    check(b.m().opened == 900000 && b.open("sheet-process"), "pressing a row opens its window over the page");
    check(b.m().page == Page::Processes, "and leaves the page where it was");
    b.type("2");
    check(b.m().tab == Tab::Family, "a digit goes to a tab, not to a page");
    b.key(Key::right);
    check(b.m().opened == kFirst, "right goes to the busiest child");
    b.key(Key::left);
    check(b.m().opened == 900000 && b.m().tab == Tab::Family, "left goes to the parent, on the same tab");
    b.key(Key::down);
    check(b.m().opened == kFirst, "down goes to the next in the list");
    check(b.press("bystander") == false || b.m().opened != kLone, "what is under the window can't be pressed");
    b.key(Key::escape);
    check(b.m().opened == 0 && !b.open("sheet-process"), "Esc closes it");

    b.click(b.row(kLone));
    b.click({3, 3});
    check(b.m().opened == kLone, "the second press of a double click doesn't close what the first opened");
    std::this_thread::sleep_for(450ms);   // that guard goes by the real clock
    b.click({3, 3});
    check(b.m().opened == 0, "a press beside it does");
}

void test_menu() {
    std::printf("the menu\n");
    Bench b(family(900000));
    b.click(b.row(kLone), MouseButton::right);
    check(b.m().menu == kLone && b.m().opened == 0 && b.open("sheet-menu"), "the other button opens a menu, not the window");
    check(b.press("Open") && b.m().opened == kLone && b.m().menu == 0, "Open opens the window and closes the menu");
    b.key(Key::escape);
    b.click(b.row(900000), MouseButton::right);
    b.click({3, 3});
    check(b.m().menu == 0 && b.m().opened == 0, "a press beside the menu only closes it");
    b.click(b.row(900000), MouseButton::right);
    b.key(Key::x);
    check(b.m().pending && b.m().pending->pids == std::vector<int>{900000}, "its keys work while it is open");
    b.key(Key::escape);
    check(!b.m().pending, "and Esc takes the question back");
}

void test_reach() {
    std::printf("how far an action goes\n");
    Bench b(family(900000));
    b.click(b.row(900000));
    check(b.press("With 2 children"), "a parent offers its children");
    b.key(Key::x);
    check(b.m().pending && b.m().pending->pids.size() == 3, "and End then means all three");
    check(!b.press("Overview") || b.m().tab == Tab::Overview, "the window can't be used under the question");
    check(b.m().pending.has_value(), "which waits for an answer");
    b.key(Key::n);
    b.key(Key::escape);

    b.click(b.row(1));
    b.key(Key::k, {.shift = true});
    check(b.m().pending && App::risk_of(b.m(), *b.m().pending).level == 2, "pid 1 is known to be the system");
    b.key(Key::enter);
    check(b.m().pending.has_value(), "and Enter, pressed out of habit, isn't enough for it");
    b.key(Key::escape);
    check(!b.m().pending && b.m().opened == 1, "Esc goes back one step");
}

void test_focus() {
    std::printf("who gets the keys\n");
    Bench b(family(900000));
    b.click(b.row(kLone));
    b.key(Key::escape);
    b.key(Key::space);
    check(b.m().paused && b.m().opened == 0, "Space freezes the picture; it doesn't press the row clicked last");
    b.key(Key::space);
    b.key(Key::enter);
    check(b.m().opened == kLone, "Enter opens the row chosen");
    b.key(Key::x);
    b.key(Key::escape);
    check(!b.m().pending && b.m().opened == kLone, "a question can be taken back from the keyboard alone");
}

void test_show_all() {
    std::printf("show all\n");
    Bench b(family(900000));
    b.type("4");
    check(b.press("Show all 5") && b.m().all == All::Cpu && b.open("sheet-all"), "a list that is cut short offers all of it");
    b.type("help");
    check(b.m().all_query.text == "help" && b.m().page == Page::Cpu, "typing searches it");
    b.key(Key::down);
    b.key(Key::enter);
    check(b.m().opened == kFirst, "arrows and Enter open what was found, the busiest first");
    b.key(Key::down);
    check(b.m().opened == kSecond, "in its window the arrows go on along the list");
    b.key(Key::escape);
    check(b.m().opened == 0 && b.m().all == All::Cpu, "Esc goes back to the list");
    b.key(Key::escape);
    check(b.m().all == All::Cpu && b.m().all_query.text.empty(), "then clears the search");
    b.type("cpu:>15");
    check(!b.sees("bystander") && b.press("hog") && b.m().opened == 900000, "processes are found by the table's own words");
    b.key(Key::escape);
    b.key(Key::escape);
    b.key(Key::escape);
    check(b.m().all == All::None, "and Esc again closes it");
    for (const char* page : {"1", "2", "5", "6", "7", "8", "9", "0"}) {
        b.type(page);
        b.type("A");
        check(b.open("sheet-all"), (std::string("A shows all on page ") + page).c_str());
        b.key(Key::escape);
    }
}

void test_one_sheet() {
    std::printf("what opens is what is seen\n");
    Bench b(family(900000));
    const Mods cmd = Mods::cmd();
    b.click(b.row(900000));
    b.key(Key::a, Mods::cmd(true));
    check(b.m().all == All::Cpu && b.m().opened == 0, "Show all puts the process's window away instead of opening under it");
    b.key(Key::slash, cmd);
    check(b.m().help && b.m().all == All::None, "so do the shortcuts");
    b.key(Key::slash, cmd);
    check(!b.m().help, "which the same keys close");
    b.click(b.row(900000));
    b.key(Key::x);
    b.app.send(App::Told{"memory"});
    b.app.settle(2s);
    check(b.m().page == Page::Memory && !b.m().pending, "going elsewhere from a menu drops the question");
    check(b.m().selected == 900000, "the row chosen is remembered");
    b.key(Key::x);
    check(!b.m().pending, "but x does nothing to it from a page that doesn't show it");
    b.key(Key::f, cmd);
    b.type("hog");
    b.key(Key::n5, cmd);
    check(b.m().page == Page::Memory && !b.m().typing, "and leaving the filter leaves off typing");
}

void test_fields() {
    std::printf("typing\n");
    Bench b(family(900000));
    const Mods cmd = Mods::cmd();
    if (cmd.mac()) {
        Mods both = cmd;
        both.ctrl = true;
        b.key(Key::f, both);
        check(!b.m().typing, "full screen doesn't open the filter");
    }
    b.app.window().set_clipboard("hog\nand more");
    b.key(Key::v, cmd);
    check(b.m().filter.text.empty(), "paste does nothing with no field to paste into");
    b.key(Key::f, cmd);
    b.key(Key::v, cmd);
    check(b.m().filter.text == "hog", "into the filter goes the first line");
    b.key(Key::escape);
    b.key(Key::a, Mods::cmd(true));
    b.key(Key::v, cmd);
    check(b.m().all_query.text == "hog", "and into the search of a list");
    b.key(Key::a, cmd);
    b.key(Key::backspace);
    check(b.m().all_query.text.empty() && b.m().all == All::Cpu, "which can be selected and deleted as anywhere");
}

void test_about() {
    std::printf("about\n");
    Bench b(family(900000));
    check(b.press("About") && b.open("sheet-about"), "the sidebar opens it");
    b.app.wait(1s);
    const float early = b.m().about_t;
    check(early > 0.5f && early < kAboutRuns, "its scene plays");
    b.app.wait(30s);
    check(b.m().about_t >= kAboutRuns && b.app.settle(2s), "and comes to rest, after which nothing is drawn");
    b.key(Key::space);
    check(b.m().about_t < 5, "Space plays it again");
    b.app.wait(3s);
    b.click(b.app.host().center_of(node_id("about-scene")));
    check(b.m().blasts.size() == 1, "a click blows the letters apart");
    b.app.wait(30s);
    check(b.m().blasts.empty() && b.app.settle(2s), "they come home, and it rests again");
    b.key(Key::escape);
    check(!b.m().about, "Esc closes it");
}

void test_refresh() {
    std::printf("how often it looks\n");
    Bench b(family(900000));
    b.app.type("<");
    check(g_refresh.load() == 1250 && b.m().toast == "Refreshing every 1.25 s", "< is slower, and says so");
    b.app.type(">");
    b.app.type(">");
    check(g_refresh.load() == 750, "> is faster");
    for (int i = 0; i < 9; ++i) b.app.type(">");
    check(g_refresh.load() == kFastest, "down to a quarter of a second");
    check(saved_rest().refresh == kFastest, "it is remembered");
    check(b.press("Refresh") && b.open("sheet-rates"), "the sidebar has a menu for it");
    b.key(Key::escape);
    check(!b.m().rates, "which Esc closes");
    App::Model m;
    for (int i = 0; i <= 10; ++i) m.cpu.push(i / 10.0);
    App::set_refresh(m, 500);
    check(m.cpu.v.size() == 6 && m.cpu.v.front() < 0.01f && m.cpu.v.back() > 0.99f, "what charts show keeps its length in time");
    App::set_refresh(m, 1000);
    check(period_text(250) == "0.25 s" && period_text(1500) == "1.5 s" && period_text(5000) == "5 s", "periods read well");
}

void test_fonts() {
    std::printf("fonts\n");
    Bench b(family(900000));
    b.app.type("F");
    check(b.m().fonts && App::has_field(b.m()), "F opens them, ready to search");
    const auto shown = App::shown_fonts(b.m());
    check(!shown.empty() && shown.front() == nullptr, "rb's own choice comes first");
    if (shown.size() > 2) {
        b.key(Key::down);
        check(b.m().font == shown[1]->name, "an arrow wears the next at once");
        b.key(Key::escape);
        check(!b.m().fonts && b.m().font.empty(), "Esc goes back to the one before");
        b.app.type("F");
        b.key(Key::down);
        b.key(Key::enter);
        check(!b.m().fonts && b.m().font == shown[1]->name && saved_rest().font == shown[1]->name, "Enter keeps it, for next time too");
        b.app.type("F");
        b.key(Key::up);
        b.key(Key::enter);
        check(b.m().font.empty() && saved_rest().font.empty(), "and there is a way back");
    }
    b.app.type("F");
    b.app.type("no such font");
    check(App::shown_fonts(b.m()).empty(), "a search can find nothing");
    b.key(Key::escape);
    check(b.m().fonts && b.m().font_query.text.empty(), "Esc clears it first");
    b.key(Key::escape);
}

/// The whole window without a mouse: Tab goes to every button and to nothing
/// else, stays in what is open, and brings what it lands on into sight; menus
/// and dialogs take the arrows; and what a key opens is where the key was.
void test_keyboard() {
    std::printf("the keyboard\n");
    Bench b(family(900000));
    const auto is_button = [&](std::uint64_t id) {
        const Node* n = b.node_of(id);
        if (!n || !n->cascade()) return false;
        for (const auto& h : n->cascade()->handlers) if (h.on == On::click) return true;
        return false;
    };
    {
        const auto all = b.stops();
        bool buttons = !all.empty(), rows = false;
        for (const auto id : all) {
            buttons &= is_button(id);
            for (const int pid : {1, 900000, kFirst, kSecond, kLone}) rows |= id == node_id("proc", static_cast<std::size_t>(pid));
        }
        check(all.size() >= 16 && all.size() < 60, "Tab goes round the window's buttons, and comes back");
        check(buttons, "it stops at nothing that can't be pressed");
        check(!rows, "and passes the rows by: those are the arrows'");
    }
    b.key(Key::escape);
    check(b.tab_to("Memory"), "Tab reaches the sidebar");
    b.key(Key::enter);
    check(b.m().page == Page::Memory, "Enter presses what has focus");
    b.key(Key::tab, {.shift = true});
    b.key(Key::space);
    check(b.m().page == Page::Cpu, "Shift+Tab goes back, and Space presses too");
    b.type("3");
    check(b.tab_to("Mine") && b.focus() != 0, "Tab reaches the filters");
    b.key(Key::escape);
    check(b.focus() == 0, "Esc lets go of focus, so Space is the pause again");
    check(b.tab_to("Mine"), "and it is found again");
    b.type("/");
    check(b.m().typing && b.focus() == 0, "typing a filter lets go of it too");
    b.key(Key::escape);

    // a sheet has the keyboard while it is open
    b.type("?");
    check(b.open("sheet-keys"), "? opens the shortcuts");
    b.key(Key::tab);
    check(b.focus_in("sheet-keys"), "Tab stays inside an open sheet");
    b.key(Key::tab);
    check(b.focus_in("sheet-keys"), "and goes round in it");
    b.key(Key::enter);
    check(!b.m().help, "Enter on its close button closes it");
    b.key(Key::f1);
    check(b.m().help, "F1 opens them too");
    b.key(Key::f1);
    check(!b.m().help, "and puts them away");

    // the row's menu, by key
    b.key(Key::down);
    const int chosen = b.m().selected;
    b.key(Key::menu);
    check(chosen && b.m().menu == chosen && b.open("sheet-menu"), "the Menu key opens the chosen row's menu");
    check(b.m().menu_anchor == node_id("proc", static_cast<std::size_t>(chosen)), "under its row, not where the pointer last was");
    check(b.focus() == node_id("menu", std::size_t{0}), "with its first entry ready");
    b.key(Key::down);
    check(b.focus() == node_id("menu", std::size_t{1}), "the arrows move in it");
    b.key(Key::up);
    b.key(Key::enter);
    check(b.m().opened == chosen && !b.m().menu, "and Enter does what the entry says");
    b.key(Key::tab);
    check(b.focus_in("sheet-process"), "Tab moves in a process's window");
    b.key(Key::escape);
    check(!b.m().opened, "Esc closes it");
    b.key(Key::f10, {.shift = true});
    check(b.m().menu == chosen, "Shift+F10 is the Menu key where there is none");
    b.key(Key::escape);
    check(!b.m().menu, "Esc closes a menu");

    // a dialog
    b.key(Key::x);
    check(b.m().pending.has_value(), "x asks before ending");
    b.key(Key::right);
    check(b.focus_in("sheet-ask"), "the arrows move between a dialog's buttons");
    b.key(Key::escape);
    check(!b.m().pending, "Esc takes the question back");

    // a menu opened from a button hangs from the button
    check(b.tab_to("Refresh"), "Tab reaches the tools");
    const std::uint64_t tool = b.focus();
    b.key(Key::enter);
    check(b.m().rates && b.m().menu_anchor == tool, "a menu a key opens hangs from its button");
    const int before = g_refresh.load();
    b.key(Key::down);
    check(b.focus_in("sheet-rates"), "the arrows go into it");
    b.key(Key::enter);
    check(g_refresh.load() != before, "and Enter picks");
    b.app.send(App::Msg{App::change([before](App::Model& x) { App::set_refresh(x, before); x.rates = false; })});
    b.app.settle(2s);
    b.click(b.row(900000), MouseButton::right);
    check(b.m().menu == 900000 && b.m().menu_anchor == 0, "one the mouse opens is at the pointer");
    b.key(Key::escape);

    // a drawer has the keyboard as a sheet has
    b.type("T");
    check(b.m().picking, "T opens the themes");
    {
        const auto all = b.stops();
        const Node* drawer = b.app.host().tree().find(node_id("gallery"));   // of the tree as it is now
        bool inside = drawer != nullptr && !all.empty();
        for (const auto id : all) inside &= drawer->find(id) != nullptr;
        check(inside && all.size() < 12, "Tab stays in an open drawer, at its few buttons");
        check(b.tab_to("Light"), "its kinds among them");
        b.key(Key::enter);
        check(b.m().look_kind == 2, "which Enter picks");
    }
    b.key(Key::escape);
    check(!b.m().picking, "Esc leaves it");

    // the arrows scroll a page, and Tab brings what it lands on into sight
    Bench low(family(900000), {900, 460});
    low.type("1");
    low.app.settle(2s);
    const auto& page = low.m().page_scroll;
    check(page.max_offset.y > 40 && page.offset.y == 0, "a page taller than its window");
    low.key(Key::down);
    check(page.offset.y > 0, "the down arrow goes down it");
    low.key(Key::up);
    check(page.offset.y == 0, "and up goes back");
    low.key(Key::page_down);
    check(page.offset.y > 100, "Page Down by a screen");
    low.key(Key::home);
    {
        const Node* port = low.app.host().tree().find(node_id("page"));
        bool seen = port != nullptr, moved = false;
        int in_page = 0;
        for (int i = 0; i < 80 && seen; ++i) {
            low.key(Key::tab);
            low.app.settle(2s);
            port = low.app.host().tree().find(node_id("page"));
            const Node* at = port ? port->find(low.focus()) : nullptr;
            if (!at) continue;
            ++in_page;
            moved |= page.offset.y > 0;
            const Rect f = at->frame(), v = port->frame();
            if (f.size.y < v.size.y) seen &= f.top() >= v.top() - 1 && f.bottom() <= v.bottom() + 1;
        }
        check(in_page > 3, "Tab goes into the page");
        check(seen, "what it lands on is in sight");
        check(moved, "scrolled there if it wasn't");
    }
}

void test_tree() {
    std::printf("the tree\n");
    auto procs = family(900000);
    procs.push_back(proc(2, 0, "kthreadd", 0));
    procs.push_back(proc(3, 2, "kworker", 0));
    Bench b(procs);
    b.key(Key::t);
    check(b.m().tree && b.m().folded.contains(2), "kernel threads start out folded");
    b.click(b.app.host().center_of(node_id("fold", 2)));
    check(!b.m().folded.contains(2), "pressing a node unfolds it");
    b.app.type("-");
    check(!b.m().folded.contains(kFirst), "- leaves a busy branch open");
    b.app.type("+");
    check(b.m().folded.empty(), "+ opens everything");
    App::Model m;
    m.snap.procs = procs;
    m.have = m.tree = true;
    App::plant(m);
    m.filter.insert("kworker");
    const auto found = App::order(m);
    check(std::any_of(found.procs.begin(), found.procs.end(), [](const ProcInfo* p) { return p->pid == 3; }), "a search looks into what rb folded itself");
    m.filter = {};
    m.selected = 900000;
    App::along_tree(m, true);
    check(m.selected == kFirst && !m.folded.contains(900000), "right goes in, to the first of its children");
    App::along_tree(m, false);
    check(m.selected == 900000, "left goes back out");
    App::along_tree(m, false);
    check(m.selected == 900000 && m.folded.contains(900000), "and then folds it");
    App::along_tree(m, true);
    check(m.selected == 900000 && !m.folded.contains(900000), "which right undoes first");
    App::go_to(m, 1);
    check(m.selected == 1 && m.scroll.offset.y == 0, "a name in the heading's path leads to its row");
}

/// A sample is one frame: figures change, nothing fades or slides to them. The
/// difference is one frame a second or a dozen, for as long as the window is open.
void test_quiet() {
    std::printf("at rest\n");
    Bench b(family(900000));
    const auto sample = [&](bool busy) {
        Snapshot s;
        s.procs = family(900000);
        for (std::size_t i = 0; i < s.procs.size(); ++i) {
            s.procs[i].cpu = busy ? 170.0 / static_cast<double>(i + 1) : 3.0 * static_cast<double>(i + 1);
            s.procs[i].rss = Bytes{std::uint64_t{busy ? 900u : 60u} << 20};
        }
        s.cpu.logical = 8;
        s.cpu.total = Ratio{busy ? 0.97 : 0.04};
        s.cpu.temp_c = busy ? 95.0f : 41.0f;
        s.cpu.cores.resize(8);
        for (auto& c : s.cpu.cores) c.usage = Ratio{busy ? 0.95 : 0.05};
        s.mem.total = Bytes{std::uint64_t{16} << 30};
        s.mem.used = s.mem.app = Bytes{std::uint64_t{busy ? 15u : 4u} << 30};
        s.disks.push_back({});
        s.disks.back().mount = "/";
        s.disks.back().total = Bytes{std::uint64_t{400} << 30};
        s.disks.back().used = Bytes{std::uint64_t{busy ? 395u : 90u} << 30};
        s.battery.present = true;
        s.battery.percent = busy ? 7 : 80;
        return s;
    };
    for (const char* page : {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"}) {
        b.type(page);
        b.app.send(App::Sampled{sample(false)});
        b.app.settle(3s);
        b.app.send(App::Sampled{sample(true)});
        b.app.tick();
        const std::string why = b.app.host().frame_reason();
        check(why.empty(), (std::string("page ") + page + " draws a sample once" + (why.empty() ? "" : ", but goes on for a " + why)).c_str());
        b.app.settle(3s);
    }
    b.app.type("?");
    b.app.tick();
    check(*b.app.host().frame_reason() != '\0', "while a sheet does slide in: this would have been seen");
}

/// The scrollbar stands in the window's margin, outside the page it belongs to.
void test_scrollbar() {
    std::printf("the page's scrollbar\n");
    Bench b(family(900000), {760, 480});
    b.type("1");
    b.feed();
    check(b.m().page_scroll.max_offset.y > 1 && b.m().page_scroll.offset.y == 0, "a page taller than its window scrolls");
    b.click({760 - 7, 480 - 24});
    check(b.m().page_scroll.offset.y > 1, "and its scrollbar can be pressed");

    b.type("3");
    b.click(b.row(900000));
    b.type("r");   // the tab that is longest
    b.feed();
    check(b.m().opened == 900000 && b.m().open_scroll.max_offset.y > 1, "so does a process's window");
    // its bar: past the right edge of what scrolls, near the foot, where the thumb isn't
    const Vec2 mid = b.app.host().center_of(node_id("window")), half = b.m().open_scroll.viewport * 0.5f;
    b.click({mid.x + half.x + 8, mid.y + half.y - 8});
    check(b.m().open_scroll.offset.y > 1, "and that one can be pressed too");
}

/// What the menu-bar item watched arrives from the sampler's thread, where only
/// plain messages may be sent: a callable there stops the program.
void test_past() {
    std::printf("the hour, taken over\n");
    static_assert(std::is_aggregate_v<App::Past> && std::is_same_v<decltype(App::Past::packed), std::string>);
    Bench b(family(900000));
    const double now = App::wall_clock();
    tray::Hour watched;
    for (int s = 1200; s >= 0; --s) watched.add(now - s, 0.7, {{"/x", "Xcode", 400}});
    b.app.send(App::Past{watched.pack()});
    b.app.settle(2s);
    const auto* then = b.m().hour.at(tray::Hour::kSlots - 1 - 40);
    check(then && then->napps == 1 && then->apps[0].name == "Xcode", "ten minutes ago is known at once");
    b.app.send(App::Past{"nonsense"});
    b.app.settle(2s);
    check(b.m().hour.at(tray::Hour::kSlots - 1 - 40) != nullptr, "and nonsense changes nothing");
}

/// Two presses near the top make the window as large as the screen. Not on a
/// button there, not further down, and not through a sheet.
void test_zoom() {
    std::printf("double-clicking the top\n");
    static int zooms;
    zooms = 0;
    g_desk.zoom = [] { ++zooms; };
    Bench b(family(900000));
    const auto twice = [&](Vec2 at) { b.app.window().timed_clicks(at, 2, 0.1, {}, MouseButton::left); b.app.wait(1s); };
    b.click({600, 36});
    check(zooms == 0, "one press is only a press");
    twice({600, 36});
    check(zooms == 1, "two on the banner");
    twice({100, 40});
    check(zooms == 2, "or on the logo");
    twice({700, 400});
    check(zooms == 2, "but not on what is below");
    b.key(Key::escape);
    b.type("?");
    twice({600, 36});
    check(zooms == 2, "nor when a sheet lies over it");
    g_desk.zoom = nullptr;
}

/// On a desktop that draws no title bars the window has its own.
void test_bare() {
    std::printf("a title bar of its own\n");
    g_desk.bare = [] { return true; };
    {
        Bench b(family(900000));
        b.app.wait(1s);
        const float right = b.app.window().size().x - 14;
        const auto moves = [&] { return b.app.window().moves(); };
        b.click({600, 16});
        check(moves() == 1, "pressing the strip moves the window");
        b.click({600, 60});
        check(moves() == 1, "pressing the banner doesn't");
        b.click({right - 78, 18});
        check(b.app.window().minimizes() == 1 && moves() == 1, "the first button minimizes it, and is no handle");
        b.click({right - 46, 18});
        check(b.app.window().maximized(), "the second makes it as large as the screen");
        b.type("?");
        b.click({600, 16});
        check(moves() == 1, "under a sheet the strip is covered");
    }
    g_desk.bare = nullptr;
}

void test_power() {
    std::printf("battery wording\n");
    Battery held;
    held.present = true;
    held.percent = 80;
    held.plug = "AC";
    check(Kit::power_state(held) == "Plugged in" && Kit::power_note(held) == "not charging", "held at 80% isn't charging");
    Battery filling = held;
    filling.charging = true;
    filling.minutes_left = 62;
    check(Kit::power_state(filling) == "Charging" && Kit::power_note(filling) == "1h 02m to full", "filling says for how long");
    Battery away = held;
    away.plug.clear();
    away.minutes_left = 45;
    check(Kit::power_state(away) == "On battery" && Kit::power_note(away) == "45 min left", "and so does running down");
    away.minutes_left = -1;
    away.cycles = 404;
    check(Kit::power_note(away) == "404 cycles", "until the system has an estimate, its age");
}

void test_told() {
    std::printf("told from the desktop\n");
    Bench b(family(900000));
    const auto told = [&](const char* what) { b.app.send(App::Told{what}); b.app.settle(2s); };
    told("memory");
    check(b.m().page == Page::Memory, "a page by name");
    told(("pid:" + std::to_string(kLone)).c_str());
    check(b.m().opened == kLone, "a process by pid");
    told("all-apps");
    check(b.m().all == All::Apps && b.m().opened == 0 && b.m().page == Page::Apps, "every app");
    told("about");
    check(b.m().about, "about");
    told("cpu");
    check(b.m().page == Page::Cpu && !b.m().about, "and a page puts away what lay over it");
    told("pause");
    check(b.m().paused, "a command");
    told("nonsense");
    check(b.m().page == Page::Cpu, "and nothing for what it doesn't know");
    told("pid:1234567");
    check(b.m().opened == 0 && b.m().toast_error, "a process that is gone is said to be");
}

void test_several() {
    std::printf("several at once\n");
    Bench b(family(900000));
    b.click(b.row(kFirst), MouseButton::left, Mods::cmd());
    b.click(b.row(kSecond), MouseButton::left, Mods::cmd());
    check(b.m().ticked.size() == 2 && b.m().opened == 0, "with Ctrl or Command, rows are ticked");
    b.key(Key::x);
    check(b.m().pending && b.m().pending->pids == std::vector<int>{kFirst, kSecond}, "x asks about all of them");
    b.key(Key::escape);
    b.key(Key::escape);
    check(b.m().ticked.empty(), "Esc lets go of them");
    b.click(b.row(900000), MouseButton::left, Mods::cmd());
    b.click(b.row(kSecond), MouseButton::left, {.shift = true});
    check(b.m().ticked.size() == 3, "Shift takes the rows between");
    std::erase_if(b.procs, [](const ProcInfo& p) { return p.pid == kFirst; });
    b.feed();
    check(b.m().ticked.size() == 2, "one that exits is no longer among them");
    b.key(Key::escape);
    b.key(Key::down, {.shift = true});
    check(b.m().ticked.size() >= 1, "Shift and an arrow does it from the keyboard");
}

void test_small() {
    std::printf("in the smallest window\n");
    Bench b(family(900000), {480, 400});
    b.click(b.row(900000));
    check(b.open("sheet-process"), "the window opens");
    for (const auto& o : b.app.host().overlays().items())
        check(o.content.frame().left() >= 0 && o.content.frame().top() >= 0 && o.content.frame().right() <= 480 && o.content.frame().bottom() <= 400, "and is all on screen");
    check(b.press(os::kWindows ? "Close" : "End") && b.m().pending.has_value(), "with End within reach");
}

#if !defined(_WIN32)

/// A child that sleeps; with `stubborn`, one that ignores being asked to exit.
int spawn(bool stubborn) {
    int ready[2];
    if (::pipe(ready) != 0) return -1;
    const pid_t pid = ::fork();
    if (pid == 0) {
        if (stubborn) ::signal(SIGTERM, SIG_IGN);
        (void)!::write(ready[1], "x", 1);
        for (;;) ::pause();
    }
    char c;
    (void)!::read(ready[0], &c, 1);
    ::close(ready[0]);
    ::close(ready[1]);
    return pid;
}
/// The signal that ended it, 0 if it still runs after a moment.
int ended_by(int pid) {
    for (int i = 0; i < 200; ++i) {
        int status = 0;
        if (::waitpid(pid, &status, WNOHANG) == pid) return WIFSIGNALED(status) ? WTERMSIG(status) : -1;
        std::this_thread::sleep_for(5ms);
    }
    return 0;
}

void test_ending() {
    std::printf("ending a process\n");
    const int pid = spawn(false);
    Bench b(family(pid));
    b.click(b.row(pid));
    check(b.press("End"), "the window has an End");
    check(b.m().pending && b.m().pending->sig == SIGTERM && ended_by(pid) == 0, "which only asks at first");
    b.key(Key::enter);
    check(!b.m().pending && ended_by(pid) == SIGTERM, "and after Enter the process is asked to exit");
    check(b.m().asked.has_value(), "it is watched until it does");
    std::erase_if(b.procs, [&](const ProcInfo& p) { return p.pid == pid; });
    b.feed();
    check(b.m().gone && b.m().opened == pid && b.m().toast == "hog has exited", "when it has, the window stays and says so");
    b.key(Key::x);
    check(!b.m().pending, "and offers nothing more to do to it");
    check(b.press("Done") && b.m().opened == 0, "Done closes it");
}

void test_stubborn() {
    std::printf("one that won't exit\n");
    const int pid = spawn(true);
    Bench b(family(pid));
    b.click(b.row(pid));
    b.key(Key::x);
    b.key(Key::enter);
    for (int i = 0; i < 6; ++i) b.feed();
    check(b.m().stubborn && b.m().toast == "hog is still running", "after a few samples it says so");
    check(b.press("Force kill") && b.m().pending && b.m().pending->sig == SIGKILL && b.m().pending->pids == std::vector<int>{pid}, "and offers force, which asks too");
    b.key(Key::y);
    check(ended_by(pid) == SIGKILL, "and works");
}

void test_reuse() {
    std::printf("a pid that changes hands\n");
    const int pid = spawn(false);
    Bench b(family(pid));
    b.click(b.row(pid));
    b.key(Key::x);
    for (auto& p : b.procs) if (p.pid == pid) { p.start_sec = 5000; p.name = "innocent"; }
    b.feed();
    check(b.m().gone && b.m().seen.name == "hog", "the window doesn't take the new process for the old one");
    b.key(Key::enter);
    check(ended_by(pid) == 0, "and the new one isn't signalled");
    check(b.m().toast_error, "which the user is told");
    ::kill(pid, SIGKILL);
    (void)ended_by(pid);
}

#endif

/// The tray icon's panel: the same App, which leads to the window.
void test_panel() {
    std::printf("the panel of the tray icon\n");
    const auto left = [] { return std::exchange(g_panel_left, std::nullopt).value_or("(nowhere)"); };
    const auto app_row = [](Bench& b, int pid) { return b.app.host().center_of(node_id("panel-app", static_cast<std::size_t>(pid))); };
    g_panel = true;
    const Vec2 size = panel_size(0, 1.0f);
    {
        Bench b(family(900000), size);
        check(b.m().page == Page::Overview, "digits go to no page in it");
        b.click(app_row(b, kLone), MouseButton::right);
        check(b.m().menu == kLone && b.open("sheet-menu"), "the other button opens the menu of a process");
        b.key(Key::escape);
        check(b.m().menu == 0 && !g_panel_left, "which Esc closes, and not the panel");
        b.click(app_row(b, kLone) + Vec2{size.x * 0.5f - 47, 0});
        check(b.m().pending && b.m().pending->pids == std::vector<int>{kLone}, "the cross asks before it ends an app");
        b.key(Key::escape);
        check(!b.m().pending && !g_panel_left, "and Esc is no");
        b.key(Key::enter);
        check(left().empty(), "Enter leads to the window");
    }
    {
        Bench b(family(900000), size);
        b.click(app_row(b, kLone));
        check(left().ends_with(":" + std::to_string(kLone)), "an app leads to the window of it");
    }
    {
        Bench b(family(900000), size);
        b.press("Memory");
        check(left() == "memory", "a dial to its page");
    }
    g_panel = false;
#if defined(__linux__)
    using mayag::platform::place_popover;
    const Vec2 full{1400, 900}, want{400, 700};
    const auto at = [&](Vec2 usable, std::optional<Vec2> p) { return place_popover(full, usable, p, want); };
    check(at({1400, 866}, Vec2{700, 17}) == Rect{500, 34, 400, 700}, "below a bar at the top, centred on the pointer");
    check(at({1400, 866}, Vec2{1390, 883}) == Rect{1000, 166, 400, 700}, "above one at the bottom, inside the screen");
    check(at({1360, 900}, Vec2{20, 880}) == Rect{40, 200, 400, 700} && at({1360, 900}, Vec2{1380, 20}) == Rect{960, 0, 400, 700}, "beside one at either side");
    check(at(full, Vec2{700, 15}) == Rect{500, 30, 400, 700}, "clear of a bar that keeps no room for itself");
    check(at({1400, 866}, Vec2{700, 450}) == Rect{1000, 34, 400, 700} && at({1400, 866}, std::nullopt) == Rect{1000, 34, 400, 700}, "in the corner when it wasn't the bar that asked");
    check(place_popover({1024, 600}, {1024, 570}, Vec2{500, 10}, want) == Rect{300, 30, 400, 570}, "no taller than the screen has room for");
#endif
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // what it saves is not the user's
    const auto home = std::filesystem::temp_directory_path() / ("rb-gui-tests-" + std::to_string(self_pid()));
#if defined(_WIN32)
    _putenv_s("APPDATA", home.string().c_str());
#else
    ::setenv("XDG_CONFIG_HOME", home.string().c_str(), 1);
    ::setenv("HOME", home.string().c_str(), 1);
#endif
    test_window();
    test_menu();
    test_reach();
    test_focus();
    test_show_all();
    test_one_sheet();
    test_fields();
    test_about();
    test_refresh();
    test_fonts();
    test_tree();
    test_keyboard();
    test_told();
    test_quiet();
    test_scrollbar();
    test_past();
    test_zoom();
    test_bare();
    test_panel();
    test_power();
    test_several();
    test_small();
#if !defined(_WIN32)
    test_ending();
    test_stubborn();
    test_reuse();
#endif
    std::error_code gone;
    std::filesystem::remove_all(home, gone);
    std::printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
