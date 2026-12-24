// main.cpp — `rb`: opens the window where there is one to open, the terminal
// interface with --tui, over ssh, and in a build without the window.

#include "entry.hpp"

#include <maya/platform/detect.hpp>

#include <cstdlib>
#include <string_view>
#include <vector>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

#if RB_HAS_GUI && MAYA_PLATFORM_MACOS
#include "mac/launch.hpp"
#endif
#if RB_HAS_GUI && !MAYA_PLATFORM_MACOS && !MAYA_PLATFORM_WIN32
#include "linux/launch.hpp"
#endif

namespace {

#if RB_HAS_GUI
bool can_show() {
    const auto set = [](const char* name) { const char* v = std::getenv(name); return v && *v; };
    if (set("SSH_CONNECTION") || set("SSH_TTY")) return false;
#if MAYA_PLATFORM_MACOS
    return rockbottom::mac::can_show();
#elif MAYA_PLATFORM_WIN32
    return true;
#else
    return rockbottom::freedesktop::can_show();
#endif
}
#endif

}  // namespace

int main(int argc, char** argv) {
    using namespace rockbottom;
#if defined(__GLIBC__)
    // One heap. glibc gives each thread one of its own to save them waiting
    // on each other, and a sample is taken on a thread that then ends: that was
    // a megabyte and a half held for a wait that never happens.
    ::mallopt(M_ARENA_MAX, 1);
#endif
#if RB_HAS_GUI
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    const bool screen = can_show();
    if (face_for(args, screen) == Face::Window) {
        // From a shell the window is a process of its own, so the prompt comes
        // back and closing the terminal doesn't close it.
#if MAYA_PLATFORM_MACOS
        if (const int done = mac::hand_over(argc, argv); done >= 0) return done;
#elif !MAYA_PLATFORM_WIN32
        if (const int done = freedesktop::hand_over(argc, argv); done >= 0) return done;
#endif
        return gui_main(argc, argv);
    }
    if (!screen) {
        std::vector<char*> rest = {argv[0]};
        for (const std::string_view a : without_window_args(args)) rest.push_back(const_cast<char*>(a.data()));   // argv's own strings
        rest.push_back(nullptr);
        return tui_main(static_cast<int>(rest.size()) - 1, rest.data());
    }
#endif
    return tui_main(argc, argv);
}
