#pragma once
// tray/tray.hpp — rb in the Windows notification area.
//
//   rb --tray        start the tray companion (detached) and return the prompt
//   rb --tray-host   the companion itself; started by --tray or at sign-in
//
// Windows only: the notification area is a Windows shell concept, and the
// other platforms have their own idioms (a menu-bar extra, an indicator) that
// this deliberately doesn't pretend to cover.

#include <maya/platform/detect.hpp>

#if MAYA_PLATFORM_WIN32
namespace rockbottom::tray {

// Launch the companion detached from this console (or poke the running one)
// and return an exit status. Prints one line saying what happened.
int start();

// Run the companion's message loop until Exit. `announce` shows a one-time
// "I'm down here" notification (set by start(); not by the sign-in launch).
int host(bool announce);

}  // namespace rockbottom::tray
#endif
