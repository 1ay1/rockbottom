#pragma once
// tray/tray.hpp — rb in the Windows notification area.
//
//   rb               on Windows, also makes sure the tray companion is running
//                    (silently; `rb --no-tray` skips it)
//   rb --tray        start only the tray companion and return the prompt
//   rb --tray-host   the companion itself; started by the above or at sign-in
//
// Windows only: the notification area is a Windows shell concept, and the
// other platforms have their own idioms (a menu-bar extra, an indicator) that
// this deliberately doesn't pretend to cover.

#include <maya/platform/detect.hpp>

#if MAYA_PLATFORM_WIN32
namespace rockbottom::tray {

// Launch the companion detached from this console and return an exit status.
// Prints one line saying what happened.
int start();

// Start the companion if it isn't running. Silent, never fails loudly: the
// TUI is what the user asked for, the tray is a bonus.
void ensure_running();

// Run the companion's message loop until Exit.
int host();

}  // namespace rockbottom::tray
#endif
