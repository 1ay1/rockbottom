// main.cpp — `rb`, one binary. On its own it goes into the background as the tray
// icon, and once it is there opens the window. The terminal interface is --tui,
// and what you get wherever the window can't open.

#include "entry.hpp"
#include "tray/tray.hpp"

#include <maya/platform/detect.hpp>

#include <cstdio>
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
#if RB_HAS_GUI && !MAYA_PLATFORM_WIN32
#include <unistd.h>
#endif
#if RB_HAS_GUI && MAYA_PLATFORM_WIN32
extern "C" __declspec(dllimport) unsigned int __stdcall GetConsoleCP();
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

/// The terminal version, in place of a window there can't be.
int stand_in(char* self, const std::vector<std::string_view>& args) {
    std::vector<char*> rest = {self};
    for (const std::string_view a : rockbottom::without_window_args(args)) rest.push_back(const_cast<char*>(a.data()));   // argv's own strings
    rest.push_back(nullptr);
    return rockbottom::tui_main(static_cast<int>(rest.size()) - 1, rest.data());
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
        if (args.empty() && tray::start_first()) return 0;
#if MAYA_PLATFORM_WIN32
        if (args.empty() && tray::raise_window()) return 0;
        const int done = gui_main(argc, argv);
        if (done != 1 || draws(args)) return done;
        // Opened from the tray or Explorer there is no console to stand in on.
        return GetConsoleCP() != 0 ? stand_in(argv[0], args) : tray::open_terminal() ? 0 : 1;
#else
        // From a shell the window is a process of its own, so the prompt comes
        // back and closing the terminal doesn't close it.
#if MAYA_PLATFORM_MACOS
        const int done = mac::hand_over(argc, argv);
        const bool none = done == mac::kNoWindow;
#else
        const int done = freedesktop::hand_over(argc, argv);
        const bool none = done == freedesktop::kNoWindow;
#endif
        if (none) {
            if (::isatty(STDIN_FILENO) && ::isatty(STDOUT_FILENO)) return stand_in(argv[0], args);
#if !MAYA_PLATFORM_MACOS
            if (freedesktop::open_terminal()) return 0;
#endif
            std::fputs("rb: couldn't open the window; rb --window says why\n", stderr);
            return 1;
        }
        return done >= 0 ? done : gui_main(argc, argv);
#endif
    }
    if (!screen) return stand_in(argv[0], args);
#endif
    return tui_main(argc, argv);
}
