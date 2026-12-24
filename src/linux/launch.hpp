#pragma once
// linux/launch.hpp — how rb's processes find and start each other on Linux, and
// how the window belongs to the desktop it is on. The counterpart of
// mac/launch.hpp.
//
// There are up to three: the window, the tray icon (rb --tray-host), and any
// number of terminals. All are the same binary. The window and the tray icon
// each hold a lock in the runtime directory for as long as they live, so there
// is one of each, and whoever wants the window tells the running one where to
// go instead of opening a second.
//
// (Not `namespace linux`: GCC defines that word as 1.)

#include <string>
#include <vector>

namespace rockbottom::freedesktop {

/// What the desktop knows us by: the window's app id, the .desktop file, the
/// icon and the tray item.
inline constexpr const char* kAppId = "rockbottom";

/// A compositor that answers, and not as root: the desktop belongs to a person.
[[nodiscard]] bool can_show();

/// A private directory that goes with the login session; "" if there is none.
[[nodiscard]] std::string runtime_dir();
/// The path to start this binary by: what PATH calls it if that is us, since a
/// package manager keeps the link stable and moves what it points at.
[[nodiscard]] std::string exe_path();

/// Take a lock for the rest of this process's life, writing our pid in it.
/// False if another process has it.
[[nodiscard]] bool hold_lock(const char* name);
/// The pid holding a lock, 0 if nobody does.
[[nodiscard]] int lock_holder(const char* name);
inline constexpr const char* kWindowLock = "window.lock";
inline constexpr const char* kTrayLock = "tray.lock";
inline constexpr const char* kPanelLock = "panel.lock";   // rb --tray-panel

/// The last hour lives in the tray icon's memory and is never written to disk. A
/// window that opens asks for it over a socket only this user can reach. `pack`
/// runs on a thread of its own.
void serve_past(std::string (*pack)());
/// What the tray icon remembers, "" if there is none or it doesn't answer.
[[nodiscard]] std::string ask_past();

/// Start `exe` in a session of its own with nothing attached. 0, or an errno.
/// The caller waits for it if it asks for the pid; otherwise that is seen to.
int spawn_detached(const std::string& exe, const std::vector<std::string>& args, int* pid = nullptr);

/// Bring the window forward, starting it if need be, and take it to `where`
/// (see App::show_place; "" is wherever it is). `token` is the xdg-activation
/// token of the click that asked. 0, or an errno. In a build without the window
/// it is the terminal version that opens.
int open_window(const std::string& where, const std::vector<std::string>& more = {}, const std::string& token = {});
/// rb --tui in the user's terminal. False if none was found.
bool open_terminal();
/// The window, or the terminal version where it won't open.
bool open_window_or_terminal(const std::string& where, const std::string& token);
void open_url(const char* url);

/// For main(): the exit status when the window is now someone else's job, -1
/// when this process is to be the window itself, kNoWindow if it won't open.
int hand_over(int argc, char** argv);
inline constexpr int kNoWindow = -2;

/// Put rb among the applications: a .desktop file and an icon, in `dir` or the
/// user's own ~/.local/share. Prints where it went.
int install_app(const std::string& dir);

[[nodiscard]] bool starts_at_login();
bool start_at_login(bool on);

/// `path` as one argument of a .desktop file's Exec line.
[[nodiscard]] std::string exec_quoted(const std::string& path);

/// Give the window its place on the desktop. Before the window opens.
void set_up_desk();

}  // namespace rockbottom::freedesktop
