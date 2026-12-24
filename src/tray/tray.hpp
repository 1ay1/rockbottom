#pragma once
// tray/tray.hpp — rb next to the clock: the Windows notification area, the
// macOS menu bar, the tray of a Linux desktop.
//
//   rb --tray        start the tray companion and return the prompt
//   rb --tray-host   the companion itself; started by the above or at sign-in
//
// On Windows a plain `rb` also makes sure the companion is running (`rb
// --no-tray` skips it). On macOS it is opt-in: menu bar space is scarce, and
// apps there don't add themselves to it unasked.
//
// On Linux the window brings it along, where something shows tray icons
// (StatusNotifierItem: KDE, waybar, GNOME with an extension).

#include <maya/platform/detect.hpp>

namespace rockbottom::tray {

// Launch the companion detached from this console and return an exit status.
// Prints one line saying what happened.
int start();

// Run the companion's event loop until Exit.
int host();

#if MAYA_PLATFORM_WIN32
// Start the companion if it isn't running. Silent, never fails loudly: the
// TUI is what the user asked for, the tray is a bonus.
void ensure_running();
#elif MAYA_PLATFORM_MACOS
// Draw the panel and every icon style to PNGs in `dir` without showing
// anything on screen (`rb --tray-render=DIR`, a development and CI aid).
int render(const char* dir);
#endif

}  // namespace rockbottom::tray
