// gui/main.cpp — rb-gui: rockbottom in a window.
//
//   rb-gui                    open the window
//   rb-gui --png DIR          sample briefly, draw every page to DIR, exit
//          [--size W H] [--samples N]

#include "app.hpp"

#include <maya/platform/detect.hpp>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#if MAYA_PLATFORM_WIN32
extern "C" __declspec(dllimport) int __stdcall AttachConsole(unsigned long pid);
#endif

namespace {

using namespace rockbottom;
using namespace rockbottom::gui;

// A window app has no console on Windows; --png run from a shell still wants
// to say where it wrote.
void speak_to_parent_console() {
#if MAYA_PLATFORM_WIN32
    if (AttachConsole(static_cast<unsigned long>(-1))) {
        std::FILE* f = nullptr;
        (void)freopen_s(&f, "CONOUT$", "w", stdout);
        (void)freopen_s(&f, "CONOUT$", "w", stderr);
    }
#endif
}

std::shared_ptr<typo::FontStack> fonts() {
    return typo::system::default_stack(typo::FontConfig{.mode = typo::RenderMode::hybrid, .atlas_size = 1024});
}

int render_pages(const std::string& dir, Vec2 size, int samples) {
    App::Model m;
    {
        Sampler sampler;
        sampler.set_want_accounts(false);
        (void)App::update(m, App::Sampled{sampler.sample(SortKey::Cpu, true)});
        for (int i = 0; i < samples; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            (void)App::update(m, App::Sampled{sampler.sample(SortKey::Cpu)});
        }
    }
    const auto stack = fonts();
    const auto shot = [&](const char* name) {
        const Theme theme = App::theme(m);
        const Ctx c{size, 2.0f, 0.0, theme, nullptr};
        typo::StackMeasurer measure{*stack};
        const Node root = settled_view<App>(m, c, size, measure);
        RenderOptions ro;
        ro.background = theme.background;
        ro.theme = theme;
        ro.dpi_scale = 2.0f;
        ro.fonts = stack;
        const std::string path = dir + "/rb-gui-" + name + ".png";
        const bool ok = render_to_png(root, size, path, ro);
        std::fprintf(ok ? stdout : stderr, ok ? "%s\n" : "rb-gui: could not write %s\n", path.c_str());
        return ok;
    };
    bool ok = true;
    static constexpr const char* kNames[kPages] = {"overview", "apps", "processes", "network", "hardware"};
    for (int i = 0; i < kPages; ++i) {
        m.page = static_cast<Page>(i);
        ok &= shot(kNames[i]);
    }
    // the other theme, with the inspector open on the busiest process
    m.dark = false;
    m.page = Page::Processes;
    if (!m.snap.procs.empty()) m.selected = m.snap.procs.front().pid;
    ok &= shot("light");
    return ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    std::string dir;
    Vec2 size{1280, 860};
    int samples = 20;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--png" && i + 1 < argc) dir = argv[++i];
        else if (a == "--size" && i + 2 < argc) { size.x = std::strtof(argv[++i], nullptr); size.y = std::strtof(argv[++i], nullptr); }
        else if (a == "--samples" && i + 1 < argc) samples = std::atoi(argv[++i]);
        else { speak_to_parent_console(); std::printf("usage: rb-gui [--png DIR] [--size W H] [--samples N]\n"); return a == "--help" || a == "-h" ? 0 : 2; }
    }
    if (!dir.empty()) {
        speak_to_parent_console();
        return render_pages(dir, size, samples);
    }
    AppConfig cfg;
    cfg.title = "rockbottom";
    cfg.size = size;
    cfg.min_size = {820, 620};
    cfg.theme = look(true);
    cfg.font_loader = &fonts;
    cfg.log_renderer = false;
    cfg.rollback_on_fault = false;   // it copies the model, process table and all, before every message
    return mayag::run<App>(std::move(cfg));
}
