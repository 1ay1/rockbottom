#pragma once
// gui/desk.hpp — the desktop around the window, as far as the window knows it:
// a few hooks the platform fills in (mac/launch.cpp), all optional, and a line
// back for what the user does out there (a menu, the Dock, the menu-bar item).

#include <functional>
#include <mutex>
#include <string>
#include <utility>

namespace rockbottom::gui {

struct Desk {
    void  (*opened)() = nullptr;                                 // the window exists
    void  (*load)(const float* cpu, int n, int health) = nullptr;   // each sample
    void  (*dress)(bool dark, float r, float g, float b) = nullptr; // the look changed
    bool  (*dark)() = nullptr;                                   // the system is in dark mode
    bool  (*still)() = nullptr;                                  // it asks for no motion
    float (*inset)() = nullptr;                                  // pixels at the top left that are the title bar's
    bool  (*bare)() = nullptr;                                   // nobody draws the window a title bar: it does itself
    bool  (*plain)() = nullptr;                                  // the CPU draws the window: go easy on it
    void  (*browse)(const char* url) = nullptr;
    void  (*zoom)() = nullptr;                                   // the top was double-clicked
    void  (*closing)() = nullptr;                                // the window is going; another may open
    std::string (*past)() = nullptr;                             // the last hour, tray::Hour::pack()ed, from whoever watched it
};
inline Desk g_desk;

/// Where to go once open: a place as App::show_place takes it.
inline std::string g_first_place;

namespace desk_detail {
inline std::mutex lock;
inline std::function<void(std::string)> line;
}  // namespace desk_detail

/// Tell the window something, from any thread. Lost if it isn't listening.
inline void desk_say(std::string command) {
    const std::lock_guard hold(desk_detail::lock);
    if (desk_detail::line) desk_detail::line(std::move(command));
}
inline void desk_listen(std::function<void(std::string)> f) {
    const std::lock_guard hold(desk_detail::lock);
    desk_detail::line = std::move(f);
}

}  // namespace rockbottom::gui
