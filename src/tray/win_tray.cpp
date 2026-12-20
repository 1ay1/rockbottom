// tray/win_tray.cpp — rockbottom as a Windows notification-area companion.
//
// What it is: a hidden window that owns one notification icon and samples the
// machine every 2 s with the same Sampler and verdict engine the TUI uses.
//
//   icon     drawn live at the taskbar's real pixel size: a CPU history chart
//            coloured by the verdict (calm → critical), a RAM gauge beside it,
//            and a tile that matches the light/dark taskbar. Nothing is a
//            stock bitmap, so it is crisp at 100–300% scaling.
//   tooltip  health, CPU, RAM and the top process (or the verdict, when the
//            machine is in trouble).
//   click    opens rb in the user's default terminal, or brings the window
//            it opened before back to the front instead of stacking copies.
//   menu     live readings, "Notify when critical", "Start with Windows",
//            Exit. Follows the system's dark mode.
//   alerts   one notification when the verdict has been Critical for three
//            samples in a row, then silence until the machine calms down
//            (and at most one per 10 minutes). Clicking it opens rb.
//
// Process model: `rb --tray` relaunches the binary detached (no console) as
// `rb --tray-host` and returns the prompt. "Start with Windows" registers the
// host under HKCU\...\Run through `conhost.exe --headless`: rb is a console
// program, and launched directly at sign-in Windows would open a terminal
// window for it. A headless console host gives it a console nobody sees;
// the host drops it on its first line. A named mutex keeps one instance per
// session; a second `rb --tray` just pokes the first.
//
// Cost: one sample ≈ 7 ms of CPU every 2 s (~0.4% of one core), on a process
// marked for EcoQoS so Windows schedules it on efficiency cores where it can.

#include "tray.hpp"

#if MAYA_PLATFORM_WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>

#include "../core/sampler.hpp"
#include "../core/units.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rockbottom::tray {
namespace {

using clock_t_ = std::chrono::steady_clock;

constexpr wchar_t kClass[]     = L"rockbottom.tray";
constexpr wchar_t kMutex[]     = L"Local\\rockbottom.tray";
constexpr wchar_t kRunKey[]    = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[]  = L"rockbottom";
constexpr wchar_t kPrefsKey[]  = L"Software\\rockbottom";
constexpr wchar_t kAlertsPref[] = L"TrayAlerts";

constexpr UINT     kMsgNotify = WM_APP + 1;   // notification-icon callback
constexpr UINT     kMsgHello  = WM_APP + 2;   // a second `rb --tray` was run
constexpr UINT     kIconId    = 1;
constexpr UINT_PTR kTimerId   = 1;
constexpr UINT     kSampleMs  = 2000;

enum : UINT { kCmdOpen = 100, kCmdAlerts, kCmdAutostart, kCmdExit };

// ── strings ─────────────────────────────────────────────────────────────────

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(std::max(n, 0)), L'\0');
    if (n > 0) ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// Copy into a fixed shell buffer, ending in "…" when it doesn't fit.
template <std::size_t N>
void put(wchar_t (&dst)[N], std::wstring s) {
    if (s.size() >= N) { s.resize(N - 2); s += L'\u2026'; }
    std::wmemcpy(dst, s.c_str(), s.size() + 1);
}

std::wstring clip(std::wstring s, std::size_t n) {
    if (s.size() > n) { s.resize(n - 1); s += L'\u2026'; }
    return s;
}

// Menu text treats '&' as a mnemonic marker; a process named "R&D.exe" must
// not lose its ampersand or underline the D.
std::wstring menu_text(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) { if (c == L'&') o += L'&'; o += c; }
    return o;
}

std::wstring pct(double fraction) {
    return std::to_wstring(static_cast<int>(std::lround(std::clamp(fraction, 0.0, 9.99) * 100))) + L"%";
}

const wchar_t* health_word(Health h) {
    switch (h) {
        case Health::Calm:     return L"calm";
        case Health::Busy:     return L"busy";
        case Health::Stressed: return L"stressed";
        case Health::Critical: return L"critical";
    }
    return L"";
}

std::wstring exe_path() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) { buf.resize(n); return buf; }
        buf.resize(buf.size() * 2);
    }
}

// ── registry: preferences + sign-in launch ──────────────────────────────────

bool read_pref(const wchar_t* name, bool fallback) {
    DWORD v = 0, sz = sizeof v;
    if (::RegGetValueW(HKEY_CURRENT_USER, kPrefsKey, name, RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS)
        return fallback;
    return v != 0;
}

void write_pref(const wchar_t* name, bool on) {
    const DWORD v = on ? 1 : 0;
    ::RegSetKeyValueW(HKEY_CURRENT_USER, kPrefsKey, name, REG_DWORD, &v, sizeof v);
}

std::wstring autostart_command(const std::wstring& exe) {
    wchar_t sys[MAX_PATH];
    const UINT n = ::GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring conhost = (n > 0 && n < MAX_PATH ? std::wstring(sys, n) : L"C:\\Windows\\System32")
                               + L"\\conhost.exe";
    return L"\"" + conhost + L"\" --headless \"" + exe + L"\" --tray-host";
}

std::wstring read_run_value() {
    wchar_t buf[2048];
    DWORD sz = sizeof buf;
    if (::RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, buf, &sz) != ERROR_SUCCESS)
        return {};
    return buf;
}

bool autostart_enabled() { return !read_run_value().empty(); }

void set_autostart(const std::wstring& exe, bool on) {
    if (on) {
        const std::wstring cmd = autostart_command(exe);
        ::RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, REG_SZ, cmd.c_str(),
                          static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        ::RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
    }
}

// Light or dark taskbar ("Choose your default Windows mode"). Absent → dark,
// which is what Windows 10 shipped with.
bool taskbar_is_light() {
    DWORD v = 0, sz = sizeof v;
    if (::RegGetValueW(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                       L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS)
        return false;
    return v != 0;
}

// ── process-wide setup ──────────────────────────────────────────────────────

DWORD os_build() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW vi{};
    vi.dwOSVersionInfoSize = sizeof vi;
    if (HMODULE nt = ::GetModuleHandleW(L"ntdll.dll"))
        if (auto f = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(::GetProcAddress(nt, "RtlGetVersion"))))
            if (f(&vi) == 0) return vi.dwBuildNumber;
    return 0;
}

// Per-monitor-v2 DPI awareness, so the icon is drawn at the taskbar's real
// pixel size instead of being bitmap-stretched by the shell.
void enable_dpi_awareness() {
    using Fn = BOOL(WINAPI*)(HANDLE);
    if (HMODULE u = ::GetModuleHandleW(L"user32.dll"))
        if (auto f = reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(u, "SetProcessDpiAwarenessContext"))))
            f(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4)));   // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
}

// Context menus follow the system's dark mode. Win32 has no public switch for
// this; uxtheme's SetPreferredAppMode (ordinal 135, since 1903) is the one
// every shell-integrated app uses. Gated on the build where the ordinal means
// that, and harmless if it's gone.
void enable_dark_menus() {
    if (os_build() < 18362) return;
    HMODULE ux = ::LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    using SetMode = int(WINAPI*)(int);
    using Flush = void(WINAPI*)();
    auto set = reinterpret_cast<SetMode>(reinterpret_cast<void*>(::GetProcAddress(ux, MAKEINTRESOURCEA(135))));
    auto flush = reinterpret_cast<Flush>(reinterpret_cast<void*>(::GetProcAddress(ux, MAKEINTRESOURCEA(136))));
    if (set) set(1);   // AllowDark: follow the system setting
    if (flush) flush();
}

// EcoQoS: tell the scheduler this process is background work, so on hybrid
// CPUs it lands on efficiency cores at efficient clocks. Ignored before 11.
void enable_eco_qos() {
    struct PowerThrottlingState { ULONG Version, ControlMask, StateMask; };
    PowerThrottlingState s{1, 0x1, 0x1};   // PROCESS_POWER_THROTTLING_EXECUTION_SPEED
    ::SetProcessInformation(::GetCurrentProcess(), static_cast<PROCESS_INFORMATION_CLASS>(4),   // ProcessPowerThrottling
                            &s, sizeof s);
}

int small_icon_px() {
    using DpiFn = UINT(WINAPI*)();
    using MetricFn = int(WINAPI*)(int, UINT);
    if (HMODULE u = ::GetModuleHandleW(L"user32.dll")) {
        auto dpi = reinterpret_cast<DpiFn>(reinterpret_cast<void*>(::GetProcAddress(u, "GetDpiForSystem")));
        auto met = reinterpret_cast<MetricFn>(reinterpret_cast<void*>(::GetProcAddress(u, "GetSystemMetricsForDpi")));
        if (dpi && met) return std::clamp(met(SM_CXSMICON, dpi()), 16, 64);
    }
    return std::clamp(::GetSystemMetrics(SM_CXSMICON), 16, 64);
}

// ── the icon ────────────────────────────────────────────────────────────────

struct Rgb { std::uint8_t r, g, b; };

struct Palette {
    Rgb tile, border, track, ram;
    Rgb level[4];   // Calm, Busy, Stressed, Critical
};

// GitHub Primer's semantic colours: tuned for contrast on exactly these two
// grounds, and familiar.
constexpr Palette kDark{
    {0x1c, 0x1c, 0x1c}, {0x5c, 0x5c, 0x5c}, {0x3a, 0x3a, 0x3a}, {0xa3, 0x71, 0xf7},
    {{0x3f, 0xb9, 0x50}, {0xd2, 0x99, 0x22}, {0xf0, 0x88, 0x3e}, {0xf8, 0x51, 0x49}}};
constexpr Palette kLight{
    {0xfa, 0xfa, 0xfa}, {0x8c, 0x8c, 0x8c}, {0xd8, 0xd8, 0xd8}, {0x82, 0x50, 0xdf},
    {{0x1a, 0x7f, 0x37}, {0x9a, 0x67, 0x00}, {0xbc, 0x4c, 0x00}, {0xcf, 0x22, 0x2e}}};

struct Canvas {
    int n;
    std::vector<std::uint32_t> px;   // straight-alpha BGRA, top-down
    explicit Canvas(int size) : n(size), px(static_cast<std::size_t>(size) * static_cast<std::size_t>(size), 0) {}

    // Source-over with straight alpha.
    void blend(int x, int y, Rgb c, double a) {
        if (x < 0 || y < 0 || x >= n || y >= n || a <= 0) return;
        a = std::min(a, 1.0);
        std::uint32_t& d = px[static_cast<std::size_t>(y) * static_cast<std::size_t>(n) + static_cast<std::size_t>(x)];
        const double da = static_cast<double>(d >> 24) / 255.0;
        const double oa = a + da * (1 - a);
        auto ch = [&](double s, std::uint32_t dv) {
            return static_cast<std::uint32_t>(std::lround((s * a + static_cast<double>(dv) * da * (1 - a)) / oa));
        };
        const std::uint32_t b = ch(c.b, d & 0xff), g = ch(c.g, (d >> 8) & 0xff), r = ch(c.r, (d >> 16) & 0xff);
        d = (static_cast<std::uint32_t>(std::lround(oa * 255)) << 24) | (r << 16) | (g << 8) | b;
    }
};

// Coverage of pixel (x, y) by a rounded rectangle: signed distance, 1-px ramp.
double rrect_cover(int x, int y, double x0, double y0, double x1, double y1, double r) {
    const double px = x + 0.5, py = y + 0.5;
    const double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    const double dx = std::abs(px - cx) - ((x1 - x0) / 2 - r);
    const double dy = std::abs(py - cy) - ((y1 - y0) / 2 - r);
    const double outside = std::hypot(std::max(dx, 0.0), std::max(dy, 0.0));
    const double inside = std::min(std::max(dx, dy), 0.0);
    return std::clamp(0.5 - (outside + inside - r), 0.0, 1.0);
}

struct IconInput {
    const float* cpu = nullptr;   // history, oldest first
    int          cpu_len = 0;
    double       ram = 0;         // used fraction
    Health       level = Health::Calm;
    bool         light = false;
};

HICON draw_icon(int n, const IconInput& in) {
    const Palette& pal = in.light ? kLight : kDark;
    const Rgb lvl = pal.level[static_cast<int>(in.level)];
    Canvas cv(n);

    // Tile + border. The border takes the verdict colour once the machine is
    // stressed, so trouble shows even when the chart happens to be low.
    const double bw = std::max(1.0, std::floor(n / 16.0));
    const double rad = n / 5.0;
    const Rgb edge = in.level >= Health::Stressed ? lvl : pal.border;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const double outer = rrect_cover(x, y, 0, 0, n, n, rad);
            const double inner = rrect_cover(x, y, bw, bw, n - bw, n - bw, std::max(0.0, rad - bw));
            cv.blend(x, y, pal.tile, inner * 0.94);
            cv.blend(x, y, edge, outer - inner);
        }

    // Layout: [pad | cpu chart | gap | ram bar | pad], inside the border.
    const int pad = static_cast<int>(bw) + std::max(1, n / 16);
    const int ram_w = std::max(2, n / 8);
    const int gap = std::max(1, n / 16);
    const int top = pad, bottom = n - pad;            // [top, bottom)
    const int h = bottom - top;
    const int chart_x0 = pad, chart_x1 = n - pad - ram_w - gap;
    const int ram_x0 = chart_x1 + gap, ram_x1 = ram_x0 + ram_w;

    // A vertical bar filled to `v` (0..1) from the bottom, anti-aliased top.
    auto bar = [&](int x0, int x1, double v, Rgb c, double body, double cap) {
        const double hh = std::clamp(v, 0.0, 1.0) * h;
        const int full = static_cast<int>(hh);
        const double frac = hh - full;
        const int cap_px = std::max(1, n / 16);
        for (int x = x0; x < x1; ++x) {
            for (int k = 0; k < full; ++k) {
                const int y = bottom - 1 - k;
                cv.blend(x, y, c, (full - k <= cap_px) ? cap : body);
            }
            if (frac > 0) cv.blend(x, bottom - 1 - full, c, frac * cap);
        }
    };

    // CPU: newest sample at the right edge; each sample is `col` px wide so
    // the icon covers the same time span at every DPI.
    const int col = std::max(1, n / 16);
    const int cols = std::max(0, (chart_x1 - chart_x0) / col);
    for (int i = 0; i < cols; ++i) {
        const int j = in.cpu_len - cols + i;
        if (j < 0) continue;
        double v = in.cpu[j];
        if (v > 0.01) v = std::max(v, 1.0 / h);   // a busy-but-low core still shows
        const int x1 = chart_x1 - (cols - 1 - i) * col;
        bar(x1 - col, x1, v, lvl, 0.62, 1.0);
    }

    // RAM gauge: track, then fill.
    for (int x = ram_x0; x < ram_x1; ++x)
        for (int y = top; y < bottom; ++y) cv.blend(x, y, pal.track, 1.0);
    bar(ram_x0, ram_x1, in.ram, pal.ram, 1.0, 1.0);

    // Hand it to the shell: a 32-bpp DIB (alpha honoured) + an all-zero mask.
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof bi;
    bi.bV5Width = n;
    bi.bV5Height = -n;   // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00ff0000;
    bi.bV5GreenMask = 0x0000ff00;
    bi.bV5BlueMask = 0x000000ff;
    bi.bV5AlphaMask = 0xff000000;
    void* bits = nullptr;
    HDC dc = ::GetDC(nullptr);
    HBITMAP color = ::CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ::ReleaseDC(nullptr, dc);
    if (!color || !bits) return nullptr;
    std::memcpy(bits, cv.px.data(), cv.px.size() * sizeof(std::uint32_t));
    std::vector<std::uint8_t> zeros(static_cast<std::size_t>((n + 15) / 16 * 2) * static_cast<std::size_t>(n), 0);
    HBITMAP mask = ::CreateBitmap(n, n, 1, 1, zeros.data());
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON icon = ::CreateIconIndirect(&ii);
    ::DeleteObject(color);
    if (mask) ::DeleteObject(mask);
    return icon;
}

// ── the companion ───────────────────────────────────────────────────────────

struct Tray {
    HWND         hwnd = nullptr;
    UINT         taskbar_created = 0;
    std::wstring exe;
    Sampler      sampler;
    Snapshot     snap;
    bool         have_snap = false;

    HICON icon = nullptr;
    int   icon_px = 16;
    bool  light = false;
    bool  icon_added = false;

    bool  alerts = true;
    int   critical_streak = 0;
    bool  alerted_this_episode = false;
    std::optional<clock_t_::time_point> last_alert;

    HANDLE child = nullptr;   // the rb window we opened, if any
    DWORD  child_pid = 0;
    clock_t_::time_point child_started{};

    ~Tray() {
        if (icon) ::DestroyIcon(icon);
        if (child) ::CloseHandle(child);
    }

    // ── sampling ──
    void sample() {
        snap = sampler.sample(SortKey::Cpu);
        have_snap = true;
        refresh_icon();
        check_alert();
    }

    const ProcInfo* top_proc(std::size_t rank) const {
        const DWORD self = ::GetCurrentProcessId();
        std::size_t seen = 0;
        for (const ProcInfo& p : snap.procs) {
            if (static_cast<DWORD>(p.pid) == self) continue;
            if (seen++ == rank) return &p;
        }
        return nullptr;
    }

    std::wstring ram_line() const {
        return widen(humanize_bytes(snap.mem.used)) + L" / " + widen(humanize_bytes(snap.mem.total))
             + L"  (" + pct(snap.mem.usage().v) + L")";
    }

    std::wstring tooltip() const {
        if (!have_snap) return L"rockbottom";
        std::wstring t = L"rockbottom \u00b7 " + std::wstring(health_word(snap.verdict.level));
        t += L"\nCPU " + pct(snap.cpu.total.v) + L" \u00b7 RAM " + pct(snap.mem.usage().v);
        if (snap.verdict.level >= Health::Stressed && !snap.verdict.headline.empty())
            t += L"\n" + clip(widen(snap.verdict.headline), 60);
        else if (const ProcInfo* p = top_proc(0); p && p->cpu >= 1)
            t += L"\n" + clip(widen(p->name), 40) + L" " + std::to_wstring(std::lround(p->cpu)) + L"% CPU";
        return t;
    }

    // ── the notification icon ──
    NOTIFYICONDATAW base(UINT flags) const {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof nid;
        nid.hWnd = hwnd;
        nid.uID = kIconId;
        nid.uFlags = flags;
        return nid;
    }

    void refresh_icon() {
        IconInput in;
        if (have_snap) {
            in.cpu = snap.cpu.total_history.data();
            in.cpu_len = snap.cpu.total_hist_len;
            in.ram = snap.mem.usage().v;
            in.level = snap.verdict.level;
        }
        in.light = light;
        HICON next = draw_icon(icon_px, in);
        if (!next) return;

        NOTIFYICONDATAW nid = base(NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP);
        nid.uCallbackMessage = kMsgNotify;
        nid.hIcon = next;
        put(nid.szTip, tooltip());
        if (!icon_added) {
            if (::Shell_NotifyIconW(NIM_ADD, &nid)) {
                icon_added = true;
                nid.uVersion = NOTIFYICON_VERSION_4;
                ::Shell_NotifyIconW(NIM_SETVERSION, &nid);
            }
        } else if (!::Shell_NotifyIconW(NIM_MODIFY, &nid)) {
            icon_added = false;   // explorer lost it; re-add next time round
        }
        if (icon) ::DestroyIcon(icon);
        icon = next;
    }

    void remove_icon() {
        if (!icon_added) return;
        NOTIFYICONDATAW nid = base(0);
        ::Shell_NotifyIconW(NIM_DELETE, &nid);
        icon_added = false;
    }

    // Re-read everything the icon's look depends on (after a theme, DPI or
    // explorer restart) and redraw.
    void restyle() {
        light = taskbar_is_light();
        icon_px = small_icon_px();
        refresh_icon();
    }

    void notify(const std::wstring& title, const std::wstring& body, DWORD kind) {
        NOTIFYICONDATAW nid = base(NIF_INFO);
        put(nid.szInfoTitle, title);
        put(nid.szInfo, body);
        nid.dwInfoFlags = kind;
        ::Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    // One notification per bad episode: Critical for three samples (6 s) in a
    // row, never again until the machine is back to calm or busy, and never
    // twice in 10 minutes. Respects Focus assist (quiet time).
    void check_alert() {
        const Health lv = snap.verdict.level;
        if (lv == Health::Critical) ++critical_streak;
        else critical_streak = 0;
        if (lv <= Health::Busy) alerted_this_episode = false;
        if (!alerts || alerted_this_episode || critical_streak < 3) return;
        const auto now = clock_t_::now();
        if (last_alert && now - *last_alert < std::chrono::minutes(10)) return;
        alerted_this_episode = true;
        last_alert = now;
        std::wstring body = widen(snap.verdict.detail);
        body = clip(body, 200) + (body.empty() ? L"" : L"\n") + L"Click to open rockbottom.";
        notify(widen(snap.verdict.headline), body, NIIF_ERROR | NIIF_RESPECT_QUIET_TIME);
    }

    // ── opening rb ──

    // Bring the console window of `pid` to the front. Under conhost that's
    // the console window itself; under Windows Terminal GetConsoleWindow is a
    // hidden pseudo-window owned by the terminal's real window, so climb to
    // the root owner.
    static bool focus_console_of(DWORD pid) {
        if (!::AttachConsole(pid)) return false;
        HWND w = ::GetConsoleWindow();
        ::FreeConsole();
        if (!w) return false;
        HWND top = ::GetAncestor(w, GA_ROOTOWNER);
        if (!top) top = w;
        if (::IsIconic(top)) ::ShowWindow(top, SW_RESTORE);
        else if (!::IsWindowVisible(top)) ::ShowWindow(top, SW_SHOW);
        ::SetForegroundWindow(top);
        return true;
    }

    void open_tui() {
        if (child && ::WaitForSingleObject(child, 0) == WAIT_TIMEOUT) {
            // Just launched (a double click is two selects): its console may
            // not exist yet. Don't start a second one.
            if (clock_t_::now() - child_started < std::chrono::seconds(3)) return;
            if (focus_console_of(child_pid)) return;
        }
        if (child) { ::CloseHandle(child); child = nullptr; child_pid = 0; }

        // A new console: Windows hands it to the user's default terminal
        // (Windows Terminal, conhost, ...), exactly as if rb were started
        // from the Start menu. Start in the profile directory, not wherever
        // the tray happened to be launched from.
        std::wstring cmd = L"\"" + exe + L"\"";
        wchar_t home[MAX_PATH];
        const DWORD hl = ::GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
        STARTUPINFOW si{};
        si.cb = sizeof si;
        wchar_t title[] = L"rockbottom";
        si.lpTitle = title;
        PROCESS_INFORMATION pi{};
        if (!::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE,
                              nullptr, (hl > 0 && hl < MAX_PATH) ? home : nullptr, &si, &pi)) {
            notify(L"rockbottom", L"Couldn't start rb: error " + std::to_wstring(::GetLastError()), NIIF_WARNING);
            return;
        }
        ::CloseHandle(pi.hThread);
        child = pi.hProcess;
        child_pid = pi.dwProcessId;
        child_started = clock_t_::now();
        ::AllowSetForegroundWindow(pi.dwProcessId);
    }

    // ── the menu ──
    void show_menu(int x, int y) {
        HMENU m = ::CreatePopupMenu();
        if (!m) return;
        auto info = [&](const std::wstring& s) { ::AppendMenuW(m, MF_STRING | MF_GRAYED, 0, menu_text(s).c_str()); };

        ::AppendMenuW(m, MF_STRING, kCmdOpen, L"Open rockbottom");
        ::SetMenuDefaultItem(m, kCmdOpen, FALSE);
        if (have_snap) {
            ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            if (snap.verdict.level >= Health::Busy && !snap.verdict.headline.empty())
                info(clip(widen(snap.verdict.headline), 64));
            wchar_t load[32];
            std::swprintf(load, 32, L"%.2f", snap.cpu.loadavg[0]);
            info(L"CPU  " + pct(snap.cpu.total.v) + L"    load " + load);
            info(L"RAM  " + ram_line());
            if (!snap.gpus.empty() && snap.gpus.front().usage_known)
                info(L"GPU  " + pct(snap.gpus.front().usage.v) + L"    " + clip(widen(snap.gpus.front().name), 32));
            for (std::size_t i = 0; i < 3; ++i) {
                const ProcInfo* p = top_proc(i);
                if (!p || p->cpu < 1) break;
                info((i == 0 ? L"Top  " : L"        ") + clip(widen(p->name), 28) + L"  "
                     + std::to_wstring(std::lround(p->cpu)) + L"% CPU");
            }
        }
        ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        ::AppendMenuW(m, MF_STRING | (alerts ? MF_CHECKED : 0), kCmdAlerts, L"Notify when critical");
        ::AppendMenuW(m, MF_STRING | (autostart_enabled() ? MF_CHECKED : 0), kCmdAutostart, L"Start with Windows");
        ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        ::AppendMenuW(m, MF_STRING, kCmdExit, L"Exit");

        // The documented dance: foreground first or the menu won't dismiss on
        // an outside click; a posted no-op after so a second click works.
        ::SetForegroundWindow(hwnd);
        const UINT align = ::GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
        const UINT cmd = static_cast<UINT>(::TrackPopupMenuEx(
            m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | align, x, y, hwnd, nullptr));
        ::PostMessageW(hwnd, WM_NULL, 0, 0);
        ::DestroyMenu(m);

        switch (cmd) {
            case kCmdOpen: open_tui(); break;
            case kCmdAlerts:
                alerts = !alerts;
                write_pref(kAlertsPref, alerts);
                break;
            case kCmdAutostart: set_autostart(exe, !autostart_enabled()); break;
            case kCmdExit: ::DestroyWindow(hwnd); break;
            default: break;
        }
    }
};

Tray* g_tray = nullptr;

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Tray* t = g_tray;
    if (t && msg == t->taskbar_created && msg != 0) {   // explorer restarted
        t->icon_added = false;
        t->restyle();
        return 0;
    }
    switch (msg) {
        case WM_TIMER:
            if (t && wp == kTimerId) t->sample();
            return 0;
        case kMsgNotify:
            if (!t) return 0;
            switch (LOWORD(lp)) {
                case NIN_SELECT:
                case NIN_KEYSELECT:
                case NIN_BALLOONUSERCLICK:
                    t->open_tui();
                    break;
                case WM_CONTEXTMENU:
                    t->show_menu(static_cast<short>(LOWORD(wp)), static_cast<short>(HIWORD(wp)));
                    break;
                default: break;
            }
            return 0;
        case kMsgHello:
            if (t) t->notify(L"rockbottom is already running",
                             L"It's in the notification area. Click the icon to open it.", NIIF_INFO);
            return 0;
        case WM_SETTINGCHANGE:
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED:
            if (t) t->restyle();
            return 0;
        case WM_ENDSESSION:
            if (t && wp) t->remove_icon();
            return 0;
        case WM_DESTROY:
            if (t) t->remove_icon();
            ::PostQuitMessage(0);
            return 0;
        default:
            return ::DefWindowProcW(hwnd, msg, wp, lp);
    }
}

}  // namespace

int start() {
    if (HWND w = ::FindWindowW(kClass, nullptr)) {
        ::PostMessageW(w, kMsgHello, 0, 0);
        std::puts("rockbottom is already running in the notification area.");
        return 0;
    }
    const std::wstring exe = exe_path();
    if (exe.empty()) { std::fputs("rb: can't find its own executable\n", stderr); return 1; }

    // Detached: no console, so closing this terminal doesn't take the tray
    // with it. Break away from the terminal's job object where allowed (some
    // hosts kill their whole job on close); retry inside it if not.
    std::wstring cmd = L"\"" + exe + L"\" --tray-host --announce";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const DWORD base = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP;
    BOOL ok = ::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                               base | CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr, &si, &pi);
    if (!ok)
        ok = ::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, base,
                              nullptr, nullptr, &si, &pi);
    if (!ok) {
        std::fprintf(stderr, "rb: couldn't start the tray (error %lu)\n", ::GetLastError());
        return 1;
    }
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    std::puts("rockbottom is now in the notification area: click its icon to open it,\n"
              "right-click for live readings and \"Start with Windows\".");
    return 0;
}

int host(bool announce) {
    // Started through a headless console at sign-in (or detached by start()):
    // either way there is nobody to talk to on a console.
    ::FreeConsole();

    HANDLE mutex = ::CreateMutexW(nullptr, FALSE, kMutex);
    if (mutex && ::GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND w = ::FindWindowW(kClass, nullptr)) ::PostMessageW(w, kMsgHello, 0, 0);
        ::CloseHandle(mutex);
        return 0;
    }

    enable_dpi_awareness();
    enable_dark_menus();
    enable_eco_qos();

    const HINSTANCE inst = ::GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.lpszClassName = kClass;
    if (!::RegisterClassExW(&wc)) { if (mutex) ::CloseHandle(mutex); return 1; }

    auto tray = std::make_unique<Tray>();
    tray->exe = exe_path();
    tray->alerts = read_pref(kAlertsPref, true);
    // A stale sign-in entry (rb moved or reinstalled elsewhere) is repointed
    // at this binary rather than left launching nothing.
    if (const std::wstring run = read_run_value(); !run.empty() && run != autostart_command(tray->exe))
        set_autostart(tray->exe, true);
    g_tray = tray.get();

    // A real (never shown) top-level window, not a message-only one: only
    // top-level windows hear the TaskbarCreated broadcast after explorer
    // restarts, and without it the icon would silently vanish.
    tray->hwnd = ::CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"rockbottom", WS_POPUP,
                                   0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!tray->hwnd) { g_tray = nullptr; if (mutex) ::CloseHandle(mutex); return 1; }
    tray->taskbar_created = ::RegisterWindowMessageW(L"TaskbarCreated");
    // Let a non-elevated explorer / `rb --tray` reach us if we run elevated.
    ::ChangeWindowMessageFilterEx(tray->hwnd, tray->taskbar_created, MSGFLT_ALLOW, nullptr);
    ::ChangeWindowMessageFilterEx(tray->hwnd, kMsgHello, MSGFLT_ALLOW, nullptr);

    // Prime the deltas (the first sample has no interval), then draw.
    (void)tray->sampler.sample(SortKey::Cpu, /*fast=*/true);
    tray->light = taskbar_is_light();
    tray->icon_px = small_icon_px();
    tray->sample();
    if (announce)
        tray->notify(L"rockbottom is running",
                     L"Click the icon to open it; right-click for live readings and options.", NIIF_INFO);

    // Coalescable: the 2 s tick may slide by up to 250 ms to share a wakeup
    // with other timers, which is free battery for a number nobody times.
    if (!::SetCoalescableTimer(tray->hwnd, kTimerId, kSampleMs, nullptr, 250))
        ::SetTimer(tray->hwnd, kTimerId, kSampleMs, nullptr);

    MSG msg;
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    g_tray = nullptr;
    tray.reset();
    if (mutex) ::CloseHandle(mutex);
    return 0;
}

}  // namespace rockbottom::tray

#endif  // MAYA_PLATFORM_WIN32
