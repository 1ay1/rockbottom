// main.cpp — `rb`: opens the window where there is one to open, the terminal
// interface with --tui, over ssh, and in a build without the window.

#include "entry.hpp"

#include <maya/platform/detect.hpp>

#include <cstdlib>
#include <string_view>
#include <vector>

#if RB_HAS_GUI && MAYA_PLATFORM_MACOS
#include "mac/launch.hpp"
#endif
#if RB_HAS_GUI && !MAYA_PLATFORM_MACOS && !MAYA_PLATFORM_WIN32
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace {

#if RB_HAS_GUI
#if !MAYA_PLATFORM_MACOS && !MAYA_PLATFORM_WIN32
/// A compositor that answers. The variable alone outlives it: in tmux, in a
/// service, after a crash.
bool wayland_answers() {
    const char* name = std::getenv("WAYLAND_DISPLAY");
    const char* dir = std::getenv("XDG_RUNTIME_DIR");
    if (!name || !*name || (*name != '/' && !(dir && *dir))) return false;
    const std::string path = *name == '/' ? name : std::string(dir) + "/" + name;
    sockaddr_un at{};
    at.sun_family = AF_UNIX;
    if (path.size() >= sizeof at.sun_path) return false;
    std::memcpy(at.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    const bool ok = ::connect(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0;
    ::close(fd);
    return ok;
}
#endif

bool can_show() {
    const auto set = [](const char* name) { const char* v = std::getenv(name); return v && *v; };
    if (set("SSH_CONNECTION") || set("SSH_TTY")) return false;
#if MAYA_PLATFORM_MACOS
    return rockbottom::mac::can_show();
#elif MAYA_PLATFORM_WIN32
    return true;
#else
    return wayland_answers();
#endif
}
#endif

}  // namespace

int main(int argc, char** argv) {
    using namespace rockbottom;
#if RB_HAS_GUI
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    const bool screen = can_show();
    if (face_for(args, screen) == Face::Window) {
#if MAYA_PLATFORM_MACOS
        // From a shell the window is a process of its own, so the prompt comes
        // back and closing the terminal doesn't close it.
        if (const int done = mac::hand_over(argc, argv); done >= 0) return done;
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
