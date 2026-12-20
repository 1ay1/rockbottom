// gui/main.cpp — rb-gui: rockbottom in a window, drawn by mayag.
//
//   rb-gui                    open the window
//   rb-gui --png out.png      sample for a few seconds, render one frame, exit
//          [--size W H] [--dpi S] [--samples N]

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

// A window app has no console; a --png run from a shell still wants to say
// where it wrote.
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

int render_png(const std::string& path, Vec2 size, float dpi, int samples) {
    App::Model m;
    {
        Sampler sampler;
        App::Sampled first{sampler.sample(SortKey::Cpu, true)};
        (void)App::update(m, first);
        for (int i = 0; i < samples; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            App::Sampled e{sampler.sample(SortKey::Cpu)};
            (void)App::update(m, e);
        }
    }
    (void)App::update(m, App::Tick{1.0});

    auto stack = fonts();
    const Theme theme = kLook;
    Ctx ctx{size, dpi, 0.0, theme, nullptr};
    Node root = [&] {
        typo::StackMeasurer sm{*stack};
        return settled_view<App>(m, ctx, size, sm);
    }();
    RenderOptions ro;
    ro.background = theme.background;
    ro.theme = theme;
    ro.dpi_scale = dpi;
    ro.fonts = stack;
    if (!render_to_png(root, size, path, ro)) {
        std::fprintf(stderr, "rb-gui: could not write %s\n", path.c_str());
        return 1;
    }
    std::printf("rb-gui: wrote %s (%dx%d)\n", path.c_str(), static_cast<int>(size.x * dpi), static_cast<int>(size.y * dpi));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string png;
    Vec2 size{1440, 980};
    float dpi = 1.0f;
    int samples = 40;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--png" && i + 1 < argc) png = argv[++i];
        else if (a == "--size" && i + 2 < argc) { size.x = std::strtof(argv[++i], nullptr); size.y = std::strtof(argv[++i], nullptr); }
        else if (a == "--dpi" && i + 1 < argc) dpi = std::strtof(argv[++i], nullptr);
        else if (a == "--samples" && i + 1 < argc) samples = std::atoi(argv[++i]);
    }
    init_console_io();
    if (!png.empty()) {
        speak_to_parent_console();
        return render_png(png, size, dpi, samples);
    }

    AppConfig cfg;
    cfg.title = "rockbottom";
    cfg.size = size;
    cfg.min_size = {980, 720};
    cfg.theme = kLook;
    cfg.font_loader = &fonts;
    cfg.log_renderer = false;
    return mayag::run<App>(std::move(cfg));
}
