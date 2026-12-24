#pragma once
// mac/launch.hpp — how rb's processes find and start each other on macOS.
//
// There are up to three: the window, the menu-bar item (rb --tray-host), and
// any number of terminals. All are the same binary. The window and the menu-bar
// item each hold a lock in the support directory for as long as they live, so
// there is one of each, and whoever wants the window tells the running one
// where to go instead of opening a second.

#include <string>
#include <vector>

namespace rockbottom::mac {

/// A login session with a screen, and not as root: the desktop belongs to a person.
[[nodiscard]] bool can_show();

/// ~/Library/Application Support/rockbottom, made if missing; "" if it can't be.
[[nodiscard]] std::string support_dir();
/// This binary's absolute path with a final symlink left alone: Homebrew and
/// friends keep the link stable and move what it points at.
[[nodiscard]] std::string exe_path();

/// Take a lock for the rest of this process's life, writing our pid in it.
/// False if another process has it.
[[nodiscard]] bool hold_lock(const char* name);
/// The pid holding a lock, 0 if nobody does.
[[nodiscard]] int lock_holder(const char* name);
inline constexpr const char* kWindowLock = "window.lock";
inline constexpr const char* kTrayLock = "tray.lock";

/// The last hour lives in the menu-bar item's memory and is never written to
/// disk. A window that opens asks for it over a socket only this user can
/// reach. `pack` runs on a thread of its own.
void serve_past(std::string (*pack)());
/// What the menu-bar item remembers, "" if there is none or it doesn't answer.
[[nodiscard]] std::string ask_past();

/// Start `exe` in a session of its own with nothing attached. 0, or an errno.
int spawn_detached(const std::string& exe, const std::vector<std::string>& args);

/// Bring the window forward, starting it if need be, and take it to `where`
/// (see App::show_place; "" is wherever it is). 0, or an errno.
int open_window(const std::string& where, const std::vector<std::string>& more = {});

/// For main(): the exit status when the window is now someone else's job, -1
/// when this process is to be the window itself, kNoWindow if it won't open.
int hand_over(int argc, char** argv);
inline constexpr int kNoWindow = -2;

/// Rockbottom.app, made out of this binary: `dir`, or "" for /Applications, or
/// ~/Applications where that isn't writable. Prints where it went.
int install_app(const std::string& dir);
/// Whether we run from inside it.
[[nodiscard]] bool bundled();

/// Give the window its place on the desktop: menus, Dock, title bar, system
/// appearance. Before the window opens.
void set_up_desk();

}  // namespace rockbottom::mac
