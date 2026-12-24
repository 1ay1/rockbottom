// gui/main.cpp — the window: rockbottom's face when there is a screen to show it on.
//
//   rb [--theme ID] [--zoom N]      open it (in ID instead of the last theme used)
//      [--sort=KEY] [--filter=Q] [--tree]   on the Processes page, set up so
//      [--show=PLACE]               on a page, or a process: cpu, pid:123, about
//      [--window]                   and stay in this process (macOS: rb alone lets go of the shell)
//   rb --themes                     list the themes
//   rb --png DIR                    sample briefly, draw every page to DIR, exit
//      [--size W H] [--samples N]
//      [--all-themes]               the overview in each designed theme instead
//      [--demo]                     with made-up history, so the timeline isn't empty
//      [--tray-panel]               the tray icon's panel instead (Linux)
//   rb --tray-panel                 that panel, beside the pointer; again: away (Linux)

#include "app.hpp"
#include "../core/config.hpp"
#include "../entry.hpp"
#include "../tray/tray.hpp"
#include "panel.hpp"

#include <maya/platform/detect.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#if MAYA_PLATFORM_MACOS
#include "../mac/launch.hpp"
#elif !MAYA_PLATFORM_WIN32
#include "../linux/launch.hpp"
#endif

#if MAYA_PLATFORM_WIN32
extern "C" __declspec(dllimport) int __stdcall FreeConsole();
extern "C" __declspec(dllimport) unsigned long __stdcall GetConsoleProcessList(unsigned long* pids, unsigned long n);
#endif

namespace {

using namespace rockbottom;
using namespace rockbottom::gui;

// rb is a console program on Windows, for --tui. Opened from Explorer it gets a
// console of its own, which the window has no use for.
void leave_own_console() {
#if MAYA_PLATFORM_WIN32
    unsigned long pids[2];
    if (GetConsoleProcessList(pids, 2) == 1) FreeConsole();
#endif
}

std::shared_ptr<typo::FontStack> fonts() {
    auto stack = typo::system::default_stack(typo::FontConfig{.mode = typo::RenderMode::hybrid, .atlas_size = 1024});
    // the user's own, before the first frame is measured
    const auto wear = [&](FontFamily role, const std::string& name) {
        const std::array<std::string_view, 1> one{name};
        if (!name.empty()) (void)typo::system::attach_family(*stack, role, one);
    };
    wear(FontFamily::ui, g_first_font);
    wear(FontFamily::mono, g_first_figures.empty() ? g_first_font : g_first_figures);
    return stack;
}

/// An hour that never happened, for screenshots: a quiet machine, two builds
/// and a video call.
void make_up_history(App::Model& m) {
    const double now = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    for (int s = 3600; s > 5; s -= 5) {
        const double at = 3600 - s, wave = 0.5 + 0.5 * std::sin(at / 47.0) * std::cos(at / 113.0);
        const bool build = (at > 700 && at < 1150) || (at > 2500 && at < 2800), call = at > 1500 && at < 2300;
        const double cpu = 0.06 + 0.08 * wave + (build ? 0.68 + 0.14 * wave : 0) + (call ? 0.24 : 0);
        std::vector<tray::Hour::Load> loads = {{"e", "Zed", 9 + 6 * wave}, {"b", "Safari", 6 + 8 * wave}};
        if (build) loads.push_back({"c", "clang", 520});
        if (call) loads.push_back({"z", "FaceTime", 130});
        m.hour.add(now - s, cpu, loads);
    }
}

int render_pages(const std::string& dir, Vec2 size, int samples, int look, float zoom, bool all_themes, bool demo) {
    App::Model m;
    m.look = look;
    m.zoom = zoom;
    if (demo) make_up_history(m);
    {
        Sampler sampler;
        sampler.set_want_histories(true);
        sampler.set_want_gpu_procs(true);
        sampler.set_want_battery_health(true);
        (void)App::update(m, App::Sampled{sampler.sample(SortKey::Cpu, true)});
        for (int i = 0; i < samples; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            (void)App::update(m, App::Sampled{sampler.sample(SortKey::Cpu)});
        }
    }
    const auto stack = fonts();
    const auto shot = [&](const std::string& name, Vec2 pointer = {}) {
        m.page_scroll = {};
        const Theme theme = App::theme(m);
        Ctx c{size, 2.0f, 0.0, theme, nullptr};
        typo::StackMeasurer measure{*stack};
        Node root = settled_view<App>(m, c, size, measure);
        Interaction input;
        if (pointer.x > 0) {   // draw it again as if pointed at there
            (void)input.handle(Event{MouseMove{.position = pointer}}, root, 0.0);
            c.input = &input;
            root = settled_view<App>(m, c, size, measure);
        }
        RenderOptions ro;
        ro.background = theme.background;
        ro.theme = theme;
        ro.dpi_scale = 2.0f;
        ro.fonts = stack;
        const std::string path = dir + "/rb-gui-" + name + ".png";
        const bool ok = render_to_png(root, size, path, ro);
        std::fprintf(ok ? stdout : stderr, ok ? "%s\n" : "rb: could not write %s\n", path.c_str());
        return ok;
    };
    bool ok = true;
    if (g_panel) {
        ok &= shot("panel");
        ok &= shot("panel-pointed", {size.x * 0.4f, size.y - 90});
        if (m.apps.empty()) return ok ? 0 : 1;
        const int pid = std::max_element(m.apps.begin(), m.apps.end(), [](const auto& a, const auto& b) { return a.cpu < b.cpu; })->pid;
        m.pressed_at = {size.x * 0.3f, size.y * 0.55f};
        App::open_menu(m, pid);
        ok &= shot("panel-menu");
        m.menu = 0;
        App::act(m, pid, Reach::App, SIGTERM);
        ok &= shot("panel-ask");
        return ok ? 0 : 1;
    }
    if (all_themes) {
        for (std::size_t i = 0; i < all_looks().size(); ++i) {
            if (!all_looks()[i].designed) break;   // the rest are palettes: --theme NAME draws any of them
            m.look = static_cast<int>(i);
            ok &= shot(std::string("theme-") + all_looks()[i].id);
        }
        return ok ? 0 : 1;
    }
    static constexpr const char* kNames[kPages] = {"overview", "apps", "processes", "cpu", "memory", "disks", "network", "graphics", "sensors", "users"};
    for (int i = 0; i < kPages; ++i) {
        m.page = static_cast<Page>(i);
        ok &= shot(kNames[i]);
    }
    m.page = Page::Processes;
    App::set_tree(m, true);
    ok &= shot("tree");
    ok &= shot("tree-pointed", {size.x * 0.45f, size.y * 0.5f});
    m.scroll.offset.y = to_px(kRow) * 12;
    ok &= shot("tree-scrolled");
    m.scroll.offset = {};
    App::prune(m, App::Prune::Quiet);
    ok &= shot("tree-folded");
    App::prune(m, App::Prune::None);
    m.tree = false;
    m.page = Page::Memory;
    ok &= shot("pointed", {size.x * 0.8f, 300});
    m.page = Page::Overview;
    ok &= shot("card-pointed", {size.x * 0.3f, 120});
    m.menu_at = {190, size.y * 0.5f};
    m.rates = true;
    ok &= shot("refresh");
    m.rates = false;
    // the faces of the rows on screen, which a window reads by and by
    App::open_fonts(m);
    for (std::size_t i = 0; const auto* f : App::shown_fonts(m)) {
        const std::size_t slot = i++;
        if (slot >= custom_family_count) break;
        if (!f) continue;
        const std::array<std::string_view, 1> one{f->name};
        if (typo::system::attach_family(*stack, custom_family(slot), one)) m.font_in[slot] = f->name;
    }
    ok &= shot("fonts");
    App::leave_fonts(m);
    App::open_gallery(m);
    ok &= shot("gallery");
    m.picking = false;
    m.help = true;
    ok &= shot("keys");
    m.help = false;
    // about, as the letters fall and once they lie
    App::open_about(m);
    m.about_t = m.about_drift = 0.62f;
    ok &= shot("about-falling");
    m.about_t = m.about_drift = 2.9f;
    ok &= shot("about");
    m.blasts.push_back({{0.42f, 0.42f}, 0.34f});
    m.about_tilt = {0.7f, -0.4f};
    ok &= shot("about-blast");
    m.blasts.clear();
    m.about = false;
    // under a Mac's title bar, whose buttons stand over the sidebar
    g_desk.inset = [] { return 28.0f; };
    ok &= shot("titled");
    g_desk.inset = nullptr;
    // every list shown whole
    struct Whole { const char* name; All what; };
    for (const Whole k : {Whole{"all-processes", All::Cpu}, Whole{"all-apps", All::Apps}, Whole{"all-connections", All::Connections}, Whole{"all-interfaces", All::Interfaces}, Whole{"all-sensors", All::Sensors}, Whole{"all-findings", All::Findings}}) {
        App::show_all(m, k.what);
        ok &= shot(k.name);
    }
    m.all = All::None;
    // managing processes: the window's parts, the menu, the question, several at
    // once; the first in a light theme, on the busiest process
    m.page = Page::Processes;
    if (m.snap.procs.empty()) return ok ? 0 : 1;
    const auto rows = App::order(m).procs;
    const int busiest = rows.front()->pid;
    m.look = look_index("light");
    App::open(m, busiest);
    ok &= shot("light");
    m.look = look;
    ok &= shot("window");
    // a process with relatives has more to show
    int parent = busiest;
    std::size_t most = 0;
    for (const auto& p : m.snap.procs)
        if (const std::size_t n = p.pid > 1 ? ui::plan_subtree(m.snap.procs, p.pid).size() : 0; n > most) { most = n; parent = p.pid; }
    App::open(m, parent, Tab::Family);
    ok &= shot("family");
    App::show_tab(m, Tab::Control);
    ok &= shot("control");
    for (const auto& c : m.snap.connections) if (c.pid && c.state == "ESTABLISHED") { App::open(m, c.pid, Tab::Network); break; }
    App::show_tab(m, Tab::Network);
    ok &= shot("network-of");
    App::open(m, parent);
    App::act(m, parent, Reach::Tree, SIGTERM);
    ok &= shot("ask");
    m.ask_all = true;
    ok &= shot("ask-all");
    m.pending.reset();
    App::close(m);
    m.pressed_at = {size.x * 0.4f, size.y * 0.25f};
    App::open_menu(m, parent);
    ok &= shot("menu");
    m.menu = 0;
    ok &= shot("hover", {size.x * 0.4f, size.y * 0.5f});
    for (std::size_t i = 1; i < rows.size() && i < 5; ++i) App::tick(m, rows[i]->pid, true);
    App::say(m, "clang is still running", true);
    m.stubborn = PendingKill{};
    ok &= shot("several", {size.x * 0.4f, size.y * 0.5f});
    return ok ? 0 : 1;
}

}  // namespace

int rockbottom::gui_main(int argc, char** argv) {
    std::string dir;
    Vec2 size{1280, 860};
    int samples = 20, look = saved_look();
    float zoom = 0;   // 0: the one saved
    int refresh = 0;  // likewise
    std::string font;
    bool all_themes = false, demo = false, follow = saved_follow();
    FirstView& view = g_first_view;
    const auto wear = [&](const char* name) {
        const int i = find_look(name);
        if (i < 0) { std::fprintf(stderr, "rb: no theme \"%s\"; rb --themes lists them\n", name); return false; }
        look = i;
        follow = false;
        return true;
    };
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--png" && i + 1 < argc) dir = argv[++i];
        else if (a == "--size" && i + 2 < argc) { size.x = std::strtof(argv[++i], nullptr); size.y = std::strtof(argv[++i], nullptr); }
        else if (a == "--samples" && i + 1 < argc) samples = std::atoi(argv[++i]);
        else if (a == "--zoom" && i + 1 < argc) zoom = std::clamp(std::strtof(argv[++i], nullptr), 0.8f, 1.8f);
        else if (a == "--all-themes") all_themes = true;
        else if (a == "--demo") demo = true;
        else if (a == "--window") {}
        else if (a == "--tray-panel") g_panel = true;
        else if (a.starts_with("--recent=")) {
            for (std::string_view rest = a.substr(9); !rest.empty() && g_first_recent.size() < 30; rest.remove_prefix(std::min(rest.size(), rest.find(',') == rest.npos ? rest.size() : rest.find(',') + 1)))
                g_first_recent.push_back(std::clamp(static_cast<float>(std::atoi(std::string(rest.substr(0, rest.find(','))).c_str())) / 100.0f, 0.0f, 1.0f));
        }
        else if (a == "--tree") view.tree = view.chosen = true;
        else if (a.starts_with("--show=")) g_first_place = a.substr(7);
        else if (a.starts_with("--font=")) font = a.substr(7);
        else if (a.starts_with("--refresh=")) {
            refresh = std::atoi(argv[i] + 10);
            if (refresh < kFastest || refresh > kSlowest) { std::fprintf(stderr, "rb: --refresh is in milliseconds, %d to %d\n", kFastest, kSlowest); return 2; }
        }
        else if (a.starts_with("--filter=")) { view.filter = a.substr(9); view.chosen = true; }
        else if (a.starts_with("--sort=")) {
            const auto key = Config::parse_sort(std::string(a.substr(7)));
            if (!key) { std::fprintf(stderr, "rb: unknown sort key \"%s\": cpu, mem, io, pid, name or port\n", argv[i] + 7); return 2; }
            view.sort = *key;
            view.chosen = true;
        }
        else if (a == "--themes") {
            for (const auto& k : all_looks()) std::printf("%s\n", k.name.c_str());
            return 0;
        }
        else if (a == "--theme" && i + 1 < argc) { if (!wear(argv[++i])) return 2; }
        else if (a.starts_with("--theme=")) { if (!wear(argv[i] + 8)) return 2; }
        else { std::fprintf(stderr, "rb: %s needs something after it; rb --help\n", argv[i]); return 2; }
    }
    const Kept kept = dir.empty() ? saved_rest() : Kept{};
    if (zoom <= 0) zoom = kept.zoom;
    g_refresh.store(refresh ? refresh : kept.refresh, std::memory_order_relaxed);
    g_first_font = font.empty() ? kept.font : font;
    g_first_figures = kept.figures;
    if (g_panel) size = panel_size(look, zoom);
    if (!dir.empty()) return render_pages(dir, size, samples, look, zoom, all_themes, demo);
    leave_own_console();
#if MAYA_PLATFORM_MACOS
    mac::set_up_desk();
#elif MAYA_PLATFORM_WIN32
    tray::ensure_running();
#else
    freedesktop::set_up_desk();
    if (g_panel && !platform::has_popovers()) {   // GNOME: no panel, so the window itself
        const char* token = std::getenv("XDG_ACTIVATION_TOKEN");
        return freedesktop::open_window("", {}, token ? token : "") == 0 ? 0 : 1;
    }
    if (g_panel) g_desk.opened = nullptr, g_desk.closing = nullptr;   // those are the window's
    else g_desk.bare = [] { return mayag::platform::bare_window().load(std::memory_order_relaxed); };
    g_desk.plain = [] { return mayag::platform::on_cpu().load(std::memory_order_relaxed); };
#endif
    g_first_look = look;
    g_first_follow = follow;
    g_first_zoom = zoom;
    AppConfig cfg;
    cfg.title = "Rockbottom";
#if !MAYA_PLATFORM_MACOS && !MAYA_PLATFORM_WIN32
    cfg.app_id = freedesktop::kAppId;
#endif
    cfg.size = size;
    cfg.min_size = {480, 400};
    cfg.theme = all_looks()[static_cast<std::size_t>(look)].theme;
    cfg.font_loader = &fonts;
    cfg.log_renderer = false;
    cfg.keyboard_navigation = true;    // Tab to every button, inside whatever sheet is open, with a ring to show where
    cfg.continuous_animation = true;   // About plays for a while: no word about that in the terminal
    cfg.rollback_on_fault = false;   // it copies the model, process table and all, before every message
#if !MAYA_PLATFORM_MACOS && !MAYA_PLATFORM_WIN32
    if (g_panel) {
        cfg.popover = cfg.transparent = true;
        cfg.resizable = cfg.decorated = false;
        // Small, and gone again in a moment: starting the graphics driver for
        // it would take longer than everything the CPU will ever draw of it.
        const bool mine = std::getenv("MAYAG_BACKEND") == nullptr;
        if (mine) ::setenv("MAYAG_BACKEND", "software", 1);
        const int done = mayag::run<App>(std::move(cfg));
        if (!g_panel_left) return done;
        if (mine) ::unsetenv("MAYAG_BACKEND");   // the window's own choice
        if (*g_panel_left == kToTerminal) return freedesktop::open_terminal() ? 0 : 1;
        const char* token = std::getenv("XDG_ACTIVATION_TOKEN");
        return freedesktop::open_window(*g_panel_left, {}, token ? token : "") == 0 ? 0 : 1;
    }
#endif
    return mayag::run<App>(std::move(cfg));
}
