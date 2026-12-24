#pragma once
// tray/tray.hpp — rb next to the clock: the Windows notification area, the
// macOS menu bar, the tray of a Linux desktop.
//
//   rb --tray        start the tray companion and return the prompt
//   rb --tray-host   the companion itself; started by the above or at sign-in
//
// A plain `rb` starts it when no rb is running, and opens the window when one
// is. The window brings it along too (on Windows so does the terminal version,
// unless --no-tray). On Linux something has to show tray icons
// (StatusNotifierItem: KDE, waybar, GNOME with an extension).

#include <maya/platform/detect.hpp>

namespace rockbottom::tray {

// Launch the companion detached from this console and return an exit status.
// Prints one line saying what happened.
int start();

// Run the companion's event loop until Exit.
int host();

// For a plain `rb`: go into the background as the companion, and say so. False
// if rb is running already or can't have an icon here: then the window opens.
bool start_first();

#if MAYA_PLATFORM_WIN32
// Start the companion if it isn't running. Silent, never fails loudly: the
// TUI is what the user asked for, the tray is a bonus.
void ensure_running();
// Bring the window forward if it is open.
bool raise_window();
// rb --tui in a console of its own.
bool open_terminal();
#elif MAYA_PLATFORM_MACOS
// Draw the panel and every icon style to PNGs in `dir` without showing
// anything on screen (`rb --tray-render=DIR`, a development and CI aid).
int render(const char* dir);
#endif

}  // namespace rockbottom::tray
