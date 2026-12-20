// signals.hpp — the signal NUMBERS the UI speaks, on every OS.
//
// The kill/confirm/picker flow is written in POSIX signal vocabulary
// (SIGTERM = "ask it to exit", SIGKILL = "force it", SIGSTOP/SIGCONT =
// suspend/resume), and that vocabulary is the right one for the UI: it is
// what the user types, reads in the confirm strip, and what kill_plan.hpp's
// wording is pinned against.
//
// Windows' <csignal> defines only the C-standard six (INT, ILL, FPE, SEGV,
// TERM, ABRT); there is no SIGKILL, SIGSTOP, … because there is no kill(2).
// Rather than fork the UI, the missing names are given their Linux numbers
// here and the Windows signal_process() translates each into the native
// action it actually means (TerminateProcess, NtSuspendProcess, a WM_CLOSE).
// Signals with no honest Windows meaning are refused there with a message,
// never silently mapped onto something else.

#pragma once

#include <csignal>

#include <maya/platform/detect.hpp>

#if MAYA_PLATFORM_WIN32
#  ifndef SIGHUP
#    define SIGHUP  1
#  endif
#  ifndef SIGQUIT
#    define SIGQUIT 3
#  endif
#  ifndef SIGKILL
#    define SIGKILL 9
#  endif
#  ifndef SIGUSR1
#    define SIGUSR1 10
#  endif
#  ifndef SIGUSR2
#    define SIGUSR2 12
#  endif
#  ifndef SIGCONT
#    define SIGCONT 18
#  endif
#  ifndef SIGSTOP
#    define SIGSTOP 19
#  endif
#  ifndef SIGTSTP
#    define SIGTSTP 20
#  endif
#  ifndef SIGWINCH
#    define SIGWINCH 28
#  endif
#endif
