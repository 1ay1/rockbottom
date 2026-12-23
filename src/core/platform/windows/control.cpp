// platform/windows/control.cpp — acting on processes: the kill/renice seam.
//
// Windows has no signals, so signal_process() maps each catalog signal (see
// core/signals.hpp and model/state.hpp) onto the native action that means the
// same thing, and refuses the rest with a sentence rather than substituting:
//
//   SIGTERM  "ask it to exit": WM_CLOSE to each of its top-level windows —
//            what clicking X, or `taskkill` without /F, does. A process with
//            no window (a service, a console tool) can't be ASKED on Windows;
//            we say so and point at force-terminate instead of silently
//            killing it, because kill_plan.hpp tells the user TERM only asked.
//   SIGKILL  TerminateProcess — `taskkill /F`.
//   SIGSTOP / SIGTSTP  NtSuspendProcess (Process Explorer's "Suspend").
//   SIGCONT  NtResumeProcess.
//
// The pid-reuse guard is the caller's (kill_plan.hpp revalidates start_sec
// against a fresh snapshot right before calling here), identical to POSIX.

#include "win_util.hpp"

#include <intrin.h>

#include <cstdlib>

namespace rockbottom {

namespace {

std::string open_error(DWORD err) {
    if (err == ERROR_ACCESS_DENIED) return "permission denied — not your process (or protected)";
    if (err == ERROR_INVALID_PARAMETER) return "process no longer exists";
    return "could not open process (error " + std::to_string(err) + ")";
}

struct CloseCtx {
    DWORD pid;
    int   posted = 0;
    int   denied = 0;
};

BOOL CALLBACK close_windows_of(HWND hwnd, LPARAM lp) {
    auto* c = reinterpret_cast<CloseCtx*>(lp);
    DWORD owner = 0;
    ::GetWindowThreadProcessId(hwnd, &owner);
    if (owner != c->pid) return TRUE;
    // Only windows a user could close: visible, unowned top-levels. Posting
    // WM_CLOSE to hidden message windows asks for nothing the app expects.
    if (!::IsWindowVisible(hwnd) || ::GetWindow(hwnd, GW_OWNER)) return TRUE;
    if (::PostMessageW(hwnd, WM_CLOSE, 0, 0)) ++c->posted;
    else if (::GetLastError() == ERROR_ACCESS_DENIED) ++c->denied;   // UIPI: elevated target
    return TRUE;
}

}  // namespace

std::string signal_process(int pid, int sig) {
    // Same refusal as POSIX: never a pid that isn't one real, listed process.
    // 4 is the System process; 0 the idle pseudo-process.
    if (pid <= 4) return "invalid process id";

    switch (sig) {
        case SIGKILL: {
            win::Handle h(::OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid)));
            if (!h) return open_error(::GetLastError());
            if (::TerminateProcess(h.get(), 1)) return {};
            const DWORD e = ::GetLastError();
            return e == ERROR_ACCESS_DENIED ? "permission denied — protected process" : "terminate failed";
        }
        case SIGTERM: {
            // Confirm it exists (and distinguish "gone" from "no windows").
            win::Handle h(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid)));
            if (!h && ::GetLastError() == ERROR_INVALID_PARAMETER) return "process no longer exists";
            CloseCtx c{static_cast<DWORD>(pid)};
            ::EnumWindows(close_windows_of, reinterpret_cast<LPARAM>(&c));
            if (c.posted > 0) return {};
            if (c.denied > 0) return "permission denied — it runs elevated; run rb as administrator";
            return "it has no window to close — Windows can't ask it to exit; use K to force-terminate";
        }
        case SIGSTOP:
        case SIGTSTP:
        case SIGCONT: {
            const auto& nt = win::Ntdll::get();
            const auto fn = sig == SIGCONT ? nt.resume : nt.suspend;
            if (!fn) return "suspend/resume is not available on this Windows";
            win::Handle h(::OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, static_cast<DWORD>(pid)));
            if (!h) return open_error(::GetLastError());
            if (win::nt_ok(fn(h.get()))) return {};
            return sig == SIGCONT ? "resume failed" : "suspend failed";
        }
        default:
            return "that signal has no Windows equivalent";
    }
}

std::string renice_process(int pid, int nice) {
    if (pid <= 4) return "invalid process id";
    win::Handle h(::OpenProcess(PROCESS_SET_INFORMATION, FALSE, static_cast<DWORD>(pid)));
    if (!h) return open_error(::GetLastError());
    if (::SetPriorityClass(h.get(), win::priority_class_of_nice(nice))) return {};
    const DWORD e = ::GetLastError();
    if (e == ERROR_ACCESS_DENIED || e == ERROR_PRIVILEGE_NOT_HELD)
        return "permission denied — raising priority needs administrator";
    return "renice failed";
}

int self_pid() { return static_cast<int>(::GetCurrentProcessId()); }

// GetProcessTimes only advances on the 15.6 ms clock tick, too coarse for a
// few-ms sample. On x86 the process cycle count runs at the invariant TSC
// rate, so TSC ticks per ms (timed across a short sleep, which a busy
// machine can't distort) convert it exactly.
double self_cpu_ms() {
#if defined(_M_X64) || defined(_M_IX86)
    static const double cycles_per_ms = [] {
        LARGE_INTEGER f{}, q0{}, q1{};
        ::QueryPerformanceFrequency(&f);
        ::QueryPerformanceCounter(&q0);
        const unsigned long long t0 = __rdtsc();
        ::Sleep(30);
        const unsigned long long t1 = __rdtsc();
        ::QueryPerformanceCounter(&q1);
        const double ms = static_cast<double>(q1.QuadPart - q0.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
        return ms > 0 && t1 > t0 ? static_cast<double>(t1 - t0) / ms : 0.0;
    }();
    ULONG64 c = 0;
    if (cycles_per_ms > 0 && ::QueryProcessCycleTime(::GetCurrentProcess(), &c))
        return static_cast<double>(c) / cycles_per_ms;
#endif
    FILETIME cr{}, ex{}, k{}, u{};
    if (!::GetProcessTimes(::GetCurrentProcess(), &cr, &ex, &k, &u)) return 0;
    return static_cast<double>(win::u64(k) + win::u64(u)) / 1e4;
}

namespace {
UINT g_orig_out_cp = 0;
void restore_cp() { if (g_orig_out_cp) ::SetConsoleOutputCP(g_orig_out_cp); }
}  // namespace

// The console's code page outlives rb (it belongs to the console, not the
// process), so put back whatever the user had on a normal exit.
void init_console_io() {
    const UINT cp = ::GetConsoleOutputCP();
    if (cp == 0 || cp == CP_UTF8) return;   // no console, or already UTF-8
    if (::SetConsoleOutputCP(CP_UTF8)) {
        g_orig_out_cp = cp;
        std::atexit(restore_cp);
    }
}

}  // namespace rockbottom
