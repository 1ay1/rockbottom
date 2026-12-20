#pragma once
// core/os_terms.hpp — the words rb uses for OS concepts, per platform.
//
// The metrics are shared; the vocabulary isn't. A Windows user has a page
// file, not swap; handles, not open files; priority classes, not nice
// values; SYSTEM, not root; and no OOM killer. Every label that names one of
// these comes from here, so the panes and the verdict read in the reader's
// own terms without #if blocks scattered through the UI.

#include <maya/platform/detect.hpp>

#include <algorithm>

namespace rockbottom::os {

#if MAYA_PLATFORM_WIN32
inline constexpr bool kWindows = true;
#else
inline constexpr bool kWindows = false;
#endif

inline constexpr const char* kSwap       = kWindows ? "page file" : "swap";
inline constexpr const char* kSwapUpper  = kWindows ? "PAGE FILE" : "SWAP";
inline constexpr const char* kSwapShort  = kWindows ? "PGF" : "SWP";     // 3-cell panel label
inline constexpr const char* kHandles    = kWindows ? "handles" : "open files";
// Windows processes routinely hold thousands of handles (explorer ~3k,
// browsers more); 512 open fds is already unusual on Linux.
inline constexpr int         kHandlesHot = kWindows ? 10000 : 512;
inline constexpr const char* kSuperUser  = kWindows ? "SYSTEM" : "root";
inline constexpr const char* kUid        = kWindows ? "RID" : "uid";
inline constexpr const char* kIoRead     = kWindows ? "io read" : "disk read";    // NT counts ALL I/O
inline constexpr const char* kIoWrite    = kWindows ? "io write" : "disk write";
inline constexpr const char* kFootprint  = kWindows ? "private" : "footprint";
inline constexpr const char* kPageins    = kWindows ? "hard faults" : "disk pageins";
inline constexpr const char* kStopped    = kWindows ? "suspended" : "stopped";
inline constexpr const char* kRenice     = kWindows ? "priority" : "renice";
// Process actions. Windows has no signals: TERM closes the process's windows,
// KILL is Task Manager's "End task", and the picker is a list of actions.
inline constexpr const char* kEndVerb    = kWindows ? "close" : "end";          // x (TERM)
inline constexpr const char* kKillVerb   = kWindows ? "end task" : "kill";      // K (KILL)
inline constexpr const char* kKilledVerb = kWindows ? "ended " : "force-killed ";
inline constexpr const char* kSignals    = kWindows ? "actions" : "signal";      // l (picker)
inline constexpr const char* kNiceShort  = kWindows ? "priority" : "nice";
inline constexpr const char* kNoSwap = kWindows
    ? "no page file \xe2\x80\x94 when RAM runs out, Windows can't commit more memory and apps start failing"
    : "no swap configured \xe2\x80\x94 when RAM runs out, the OOM killer decides who dies";
inline constexpr const char* kOutOfMemory = kWindows
    ? "Nearly out of memory \xe2\x80\x94 apps will start failing to allocate"
    : "Nearly out of memory \xe2\x80\x94 OOM killer is close";
inline constexpr const char* kSwapping = kWindows
    ? "Memory pressure \xe2\x80\x94 Windows is paging to disk"
    : "Memory pressure \xe2\x80\x94 actively swapping";

// ── priority: nice on POSIX, the priority CLASS on Windows ─────────────────
// The sampler maps each class onto a representative nice value
// (platform/windows/win_util.hpp): Idle 19, Below normal 10, Normal 0,
// Above normal -10, High -15, Realtime -20.

inline const char* priority_class(int nice) {
    if (nice >= 15)  return "Idle";
    if (nice >= 5)   return "Below normal";
    if (nice >= -4)  return "Normal";
    if (nice >= -14) return "Above normal";
    if (nice >= -19) return "High";
    return "Realtime";
}

// Move the priority dial `dir` (+1 nicer / -1 greedier) by `mag` steps.
// POSIX: nice units, clamped to -20..19. Windows: whole classes — 40 nice
// values over 5 settable classes would be 35 dead keypresses. Realtime is
// not on the dial (rb never sets it; see priority_class_of_nice).
inline int priority_step(int val, int dir, int mag = 1) {
    if constexpr (!kWindows) {
        return std::clamp(val + dir * mag, -20, 19);
    } else {
        constexpr int kClasses[] = {-15, -10, 0, 10, 19};   // High .. Idle
        if (val < kClasses[0]) return kClasses[0];          // Realtime: any move lands on High
        int i = 0;   // index of the class `val` belongs to
        while (i < 4 && val > (kClasses[i] + kClasses[i + 1]) / 2) ++i;
        i = std::clamp(i + (dir > 0 ? 1 : -1) * std::min(mag, 1), 0, 4);
        return kClasses[i];
    }
}

}  // namespace rockbottom::os
