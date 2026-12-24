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
//   click    opens the window, or brings it back to the front. In a build
//            without one, rb in the user's default terminal.
//   menu     live CPU/load, memory, GPU, network and disk; the busiest
//            processes (and a Memory hogs submenu), each with End task,
//            Open file location and Copy command line; the icon style;
//            "Start with Windows", Quit, which closes the window too. Follows
//            the system's dark mode.
//   styles   CPU history + memory gauge, CPU % as a number, or CPU / memory
//            / GPU meters (remembered in HKCU\Software\rockbottom).
//   quiet    never a notification or toast: the icon is the status. A
//            failed menu action answers with a dialog, nothing else.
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
#include <tlhelp32.h>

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
constexpr UINT     kMsgNotify = WM_APP + 1;   // notification-icon callback
constexpr UINT     kIconId    = 1;
constexpr UINT_PTR kTimerId   = 1;
constexpr UINT     kSampleMs  = 2000;

enum : UINT { kCmdOpen = 100, kCmdAutostart, kCmdExit,
              kCmdStyleGraph, kCmdStyleNumber, kCmdStyleMeters, kCmdTerminal,
              kCmdProcBase = 1000 };   // + index * 4 + ProcAction
enum ProcAction : UINT { kActEnd = 0, kActLocate = 1, kActCopy = 2 };
constexpr wchar_t kStylePref[] = L"TrayIconStyle";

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

DWORD read_dword(const wchar_t* name, DWORD fallback) {
    DWORD v = 0, sz = sizeof v;
    if (::RegGetValueW(HKEY_CURRENT_USER, kPrefsKey, name, RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS)
        return fallback;
    return v;
}

void write_dword(const wchar_t* name, DWORD v) {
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

enum class IconStyle : DWORD { Graph = 0, Number = 1, Meters = 2 };

struct IconInput {
    const float* cpu = nullptr;   // history, oldest first
    int          cpu_len = 0;
    double       cpu_now = 0;     // current busy fraction
    double       ram = 0;         // used fraction
    double       gpu = -1;        // busy fraction, <0 = no GPU reading
    Health       level = Health::Calm;
    bool         light = false;
    IconStyle    style = IconStyle::Graph;
};

// Coverage mask (0..255 per pixel) of `s` drawn centred in an n x n square,
// in the largest bold Segoe UI that fits. GDI renders grayscale-antialiased
// white-on-black into a DIB; the green channel is the coverage. (No
// ClearType: sub-pixel colour fringes would turn into coloured alpha.)
std::vector<std::uint8_t> text_mask(int n, RECT box, const std::wstring& s) {
    const int box_w = box.right - box.left, box_h = box.bottom - box.top;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(n) * static_cast<std::size_t>(n), 0);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = n;
    bi.bmiHeader.biHeight = -n;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = ::CreateCompatibleDC(nullptr);
    if (!dc) return out;
    void* bits = nullptr;
    HBITMAP bm = ::CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bm || !bits) { ::DeleteDC(dc); return out; }
    HGDIOBJ old_bm = ::SelectObject(dc, bm);
    ::SetBkMode(dc, TRANSPARENT);
    ::SetTextColor(dc, RGB(255, 255, 255));
    HFONT font = nullptr;
    for (int px = box_h + box_h / 4; px >= 6; --px) {   // digits sit below the em box: start big
        if (font) ::DeleteObject(font);
        font = ::CreateFontW(-px, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                             CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        ::SelectObject(dc, font);
        SIZE ext{};
        TEXTMETRICW tm{};
        ::GetTextExtentPoint32W(dc, s.c_str(), static_cast<int>(s.size()), &ext);
        ::GetTextMetricsW(dc, &tm);
        if (ext.cx <= box_w && tm.tmAscent - tm.tmInternalLeading <= box_h) break;
    }
    ::DrawTextW(dc, s.c_str(), -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    ::GdiFlush();
    const auto* px = static_cast<const std::uint32_t*>(bits);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<std::uint8_t>((px[i] >> 8) & 0xff);
    ::SelectObject(dc, old_bm);
    if (font) ::DeleteObject(font);
    ::DeleteObject(bm);
    ::DeleteDC(dc);
    return out;
}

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

    const int pad = static_cast<int>(bw) + std::max(1, n / 16);
    const int ram_w = std::max(2, n / 8);
    const int gap = std::max(1, n / 16);
    const int top = pad, bottom = n - pad;            // [top, bottom)
    const int h = bottom - top;
    const Rgb gpu_c = in.light ? Rgb{0x1b, 0x7c, 0x83} : Rgb{0x39, 0xc5, 0xcf};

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

    auto gauge = [&](int x0, int x1, double v, Rgb c) {   // track, then fill
        for (int x = x0; x < x1; ++x)
            for (int y = top; y < bottom; ++y) cv.blend(x, y, pal.track, 1.0);
        bar(x0, x1, v, c, 1.0, 1.0);
    };

    switch (in.style) {
    case IconStyle::Graph: {
        // [pad | cpu chart | gap | ram bar | pad]. Newest sample at the right
        // edge; each sample is `col` px wide so the icon covers the same time
        // span at every DPI.
        const int chart_x0 = pad, chart_x1 = n - pad - ram_w - gap;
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
        gauge(chart_x1 + gap, chart_x1 + gap + ram_w, in.ram, pal.ram);
        break;
    }
    case IconStyle::Number: {
        // CPU % as digits in the verdict colour, a RAM strip underneath.
        // Two digits max: "100" is unreadable at 16 px, and 99 vs 100 is not
        // a distinction anyone acts on.
        const int strip = std::max(2, n / 8);
        const int v = std::min(99, static_cast<int>(std::lround(std::clamp(in.cpu_now, 0.0, 1.0) * 100)));
        const int ib = static_cast<int>(bw);
        const int sy1 = n - ib - std::max(1, n / 32), sy0 = sy1 - strip;
        const RECT box{ib + 1, ib, n - ib - 1, sy0 - std::max(1, n / 32)};
        const auto mask = text_mask(n, box, std::to_wstring(v));
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x) {
                const std::uint8_t a = mask[static_cast<std::size_t>(y) * static_cast<std::size_t>(n) + static_cast<std::size_t>(x)];
                if (a) cv.blend(x, y, lvl, a / 255.0);
            }
        const int sx0 = pad, sx1 = n - pad;
        const int fill = sx0 + static_cast<int>(std::lround(std::clamp(in.ram, 0.0, 1.0) * (sx1 - sx0)));
        for (int y = sy0; y < sy1; ++y)
            for (int x = sx0; x < sx1; ++x) cv.blend(x, y, x < fill ? pal.ram : pal.track, 1.0);
        break;
    }
    case IconStyle::Meters: {
        // Three gauges: CPU (verdict colour), RAM, GPU (or two when there's
        // no GPU reading, so nothing pretends to be a 0% GPU).
        const int k = in.gpu >= 0 ? 3 : 2;
        const int span = n - 2 * pad;
        const int w = (span - (k - 1) * gap) / k;
        const int x0 = pad + (span - (k * w + (k - 1) * gap)) / 2;
        gauge(x0, x0 + w, std::max(in.cpu_now, in.cpu_now > 0.01 ? 1.0 / h : 0.0), lvl);
        gauge(x0 + w + gap, x0 + 2 * w + gap, in.ram, pal.ram);
        if (k == 3) gauge(x0 + 2 * (w + gap), x0 + 3 * w + 2 * gap, in.gpu, gpu_c);
        break;
    }
    }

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

    clock_t_::time_point last_launch{};   // when we last opened an rb window

    IconStyle style = IconStyle::Graph;

    // The processes listed in the open menu, frozen when it opened: a click
    // acts on what the user SAW, identified by (pid, start time).
    struct MenuProc {
        int           pid = 0;
        std::uint64_t start_sec = 0;
        std::wstring  name, cmd;
    };
    std::vector<MenuProc> menu_procs;

    ~Tray() {
        if (icon) ::DestroyIcon(icon);
    }

    // ── sampling ──
    void sample() {
        snap = sampler.sample(SortKey::Cpu);
        have_snap = true;
        refresh_icon();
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

    std::pair<double, double> net_rates() const {   // rx, tx bytes/s over every interface
        double rx = 0, tx = 0;
        for (const NetIface& n : snap.nets) { rx += n.rx.per_sec; tx += n.tx.per_sec; }
        return {rx, tx};
    }
    static std::wstring rate(double bps) { return widen(std::string(humanize_rate(ByteRate{bps}))); }

    std::wstring tooltip() const {
        if (!have_snap) return L"rockbottom";
        std::wstring t = L"rockbottom \u00b7 " + std::wstring(health_word(snap.verdict.level));
        t += L"\nCPU " + pct(snap.cpu.total.v) + L" \u00b7 RAM " + pct(snap.mem.usage().v);
        if (!snap.gpus.empty() && snap.gpus.front().usage_known) t += L" \u00b7 GPU " + pct(snap.gpus.front().usage.v);
        const auto [rx, tx] = net_rates();
        t += L"\n\u2193 " + rate(rx) + L"  \u2191 " + rate(tx);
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
            in.cpu_now = snap.cpu.total.v;
            in.ram = snap.mem.usage().v;
            if (!snap.gpus.empty() && snap.gpus.front().usage_known) in.gpu = snap.gpus.front().usage.v;
            in.level = snap.verdict.level;
        }
        in.style = style;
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

    // The tray never raises a notification: the icon IS the status. The only
    // message it ever shows is the answer to something the user just clicked
    // that didn't work, and that is a dialog, not a toast.
    void report(const std::wstring& title, const std::wstring& body) const {
        const std::wstring text = title + L"\n\n" + body;
        ::MessageBoxW(hwnd, text.c_str(), L"rockbottom", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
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
        // A pseudo-console with no owning window (a terminal embedded in
        // an editor, a headless host): nothing to bring forward.
        if (top == w && !::IsWindowVisible(w)) return false;
        if (::IsIconic(top)) ::ShowWindow(top, SW_RESTORE);
        ::SetForegroundWindow(top);
        return true;
    }

    // An rb TUI already running from this same binary (any of them: opened
    // from here, the Start menu or a shell). The tray host is the only other
    // long-lived rb, and it's us.
    DWORD running_tui() const {
        const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return 0;
        const std::wstring base = exe.substr(exe.find_last_of(L"\\/") + 1);
        const DWORD self = ::GetCurrentProcessId();
        DWORD found = 0;
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof pe;
        for (BOOL ok = ::Process32FirstW(snapshot, &pe); ok && !found; ok = ::Process32NextW(snapshot, &pe)) {
            if (pe.th32ProcessID == self || ::_wcsicmp(pe.szExeFile, base.c_str()) != 0) continue;
            if (HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
                wchar_t path[MAX_PATH * 4];
                DWORD len = static_cast<DWORD>(std::size(path));
                if (::QueryFullProcessImageNameW(h, 0, path, &len) && ::_wcsicmp(path, exe.c_str()) == 0)
                    found = pe.th32ProcessID;
                ::CloseHandle(h);
            }
        }
        ::CloseHandle(snapshot);
        return found;
    }

    // Windows Terminal, if installed. Its App Execution Alias lives in
    // %LOCALAPPDATA%\Microsoft\WindowsApps, which a process started at
    // sign-in doesn't always have on PATH, so look there explicitly too.
    static std::wstring windows_terminal() {
        wchar_t buf[MAX_PATH];
        if (::SearchPathW(nullptr, L"wt.exe", nullptr, MAX_PATH, buf, nullptr)) return buf;
        wchar_t la[MAX_PATH];
        const DWORD n = ::GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            const std::wstring p = std::wstring(la, n) + L"\\Microsoft\\WindowsApps\\wt.exe";
            if (::GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
        }
        return {};
    }

    // Did the user pick a specific third-party terminal as Windows' "Default
    // terminal application"? Then a new console goes there and we leave it
    // alone. Unset, "Let Windows decide" and the console host all mean "no
    // preference", and Windows Terminal is the better place for rb.
    static bool custom_default_terminal() {
        wchar_t guid[64];
        DWORD sz = sizeof guid;
        if (::RegGetValueW(HKEY_CURRENT_USER, L"Console\\%%Startup", L"DelegationTerminal",
                           RRF_RT_REG_SZ, nullptr, guid, &sz) != ERROR_SUCCESS)
            return false;
        static constexpr const wchar_t* kNoPreference[] = {
            L"{00000000-0000-0000-0000-000000000000}",   // Let Windows decide
            L"{B23D10C0-E52E-411E-9D5B-C09FDF709C7D}",   // Windows Console Host
            L"{E12CFF52-A866-4C77-9A90-F570A7AA2C6B}",   // Windows Terminal
            L"{86633F1F-6454-40EC-89CE-DA4EBA977EE2}",   // Windows Terminal Preview
            L"{06EC847C-C0A5-46B8-92CB-7C92F6E35CD5}",   // Windows Terminal Canary
        };
        for (const wchar_t* g : kNoPreference)
            if (::_wcsicmp(guid, g) == 0) return false;
        return guid[0] != L'\0';
    }

    // What a click opens: the window, in a build that has it.
#if RB_HAS_GUI
    static HWND running_window() { return ::FindWindowW(L"mayag.window", L"Rockbottom"); }

    void open() {
        if (const HWND w = running_window()) {
            if (::IsIconic(w)) ::ShowWindow(w, SW_RESTORE);
            ::SetForegroundWindow(w);
            return;
        }
        if (clock_t_::now() - last_launch < std::chrono::seconds(3)) return;   // a double click is one request
        std::wstring cmd = L"\"" + exe + L"\" --window";
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
            report(L"Couldn't open rockbottom.", L"Windows error " + std::to_wstring(::GetLastError()) + L".");
            return;
        }
        ::AllowSetForegroundWindow(pi.dwProcessId);
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
        last_launch = clock_t_::now();
    }
#else
    void open() { open_tui(); }
#endif

    void open_tui() {
        // A double click is two selects, and a window that was just launched
        // has no console to find yet: hold off.
        if (clock_t_::now() - last_launch < std::chrono::seconds(3)) return;
#if !RB_HAS_GUI
        // Here this is what a click on the icon does, and it goes to the rb
        // that's already open. Asked for by name in the menu, it opens a new
        // one: the old may be in a tab nobody is looking at.
        if (const DWORD pid = running_tui(); pid && focus_console_of(pid)) return;
#endif

        wchar_t home_buf[MAX_PATH];
        const DWORD hl = ::GetEnvironmentVariableW(L"USERPROFILE", home_buf, MAX_PATH);
        const std::wstring home = (hl > 0 && hl < MAX_PATH) ? std::wstring(home_buf, hl) : std::wstring{};

        // In the terminal the user lives in: Windows Terminal unless they
        // chose another default, in which case a new console is routed to
        // their choice by Windows itself. Starts in the profile directory,
        // not wherever the tray happened to be launched from.
        std::wstring app, cmd;
        DWORD flags = 0;
        const std::wstring wt = custom_default_terminal() ? std::wstring{} : windows_terminal();
        if (!wt.empty()) {
            app = wt;
            cmd = L"\"" + wt + L"\" -w new new-tab --title rockbottom"
                + (home.empty() ? L"" : L" -d \"" + home + L"\"") + L" \"" + exe + L"\" --tui";
            flags = CREATE_NO_WINDOW;
        } else {
            app = exe;
            cmd = L"\"" + exe + L"\" --tui";
            flags = CREATE_NEW_CONSOLE;
        }
        STARTUPINFOW si{};
        si.cb = sizeof si;
        wchar_t title[] = L"rockbottom";
        si.lpTitle = title;
        PROCESS_INFORMATION pi{};
        const wchar_t* cwd = home.empty() ? nullptr : home.c_str();
        BOOL ok = ::CreateProcessW(app.c_str(), cmd.data(), nullptr, nullptr, FALSE, flags, nullptr, cwd, &si, &pi);
        if (!ok && !wt.empty()) {   // Terminal present but unlaunchable: a plain console still works
            cmd = L"\"" + exe + L"\" --tui";
            ok = ::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE,
                                  nullptr, cwd, &si, &pi);
        }
        if (!ok) {
            report(L"Couldn't open rockbottom.", L"Windows error " + std::to_wstring(::GetLastError()) + L".");
            return;
        }
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
        last_launch = clock_t_::now();
        ::AllowSetForegroundWindow(ASFW_ANY);
    }

    // ── process actions ──

    // Is `h` still the process the menu showed? A pid can be reused between
    // the menu opening and the click; the start time can't.
    static bool same_process(HANDLE h, std::uint64_t start_sec) {
        FILETIME c{}, e{}, k{}, u{};
        if (!::GetProcessTimes(h, &c, &e, &k, &u)) return false;
        const std::uint64_t ft = (static_cast<std::uint64_t>(c.dwHighDateTime) << 32) | c.dwLowDateTime;
        const std::uint64_t unix_s = ft > 116444736000000000ull ? (ft - 116444736000000000ull) / 10000000ull : 0;
        return start_sec == 0 || (unix_s + 1 >= start_sec && unix_s <= start_sec + 1);
    }

    void end_task(const MenuProc& p) {
        const std::wstring who = p.name + L" (PID " + std::to_wstring(p.pid) + L")";
        if (p.pid <= 4) { report(L"Can't end " + who + L".", L"It's part of Windows."); return; }
        const std::wstring q = L"End " + who + L"?\n\nAny unsaved work in it will be lost.";
        if (::MessageBoxW(hwnd, q.c_str(), L"rockbottom",
                          MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND | MB_TOPMOST) != IDYES)
            return;
        HANDLE h = ::OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 static_cast<DWORD>(p.pid));
        if (!h) {
            const DWORD err = ::GetLastError();
            report(L"Couldn't end " + who + L".",
                   err == ERROR_ACCESS_DENIED ? L"It belongs to another user or to Windows: "
                                                L"that needs rb running as administrator."
                                              : L"It has already exited.");
            return;
        }
        std::wstring fail;
        BOOL critical = FALSE;
        if (!same_process(h, p.start_sec))
            fail = L"It already exited (its PID now belongs to another process).";
        else if (::IsProcessCritical(h, &critical) && critical)
            fail = L"Windows marks it critical: ending it would crash the system.";
        else if (!::TerminateProcess(h, 1))
            fail = L"Windows refused (error " + std::to_wstring(::GetLastError()) + L").";
        ::CloseHandle(h);
        if (!fail.empty()) report(L"Couldn't end " + who + L".", fail);
        else sample();   // drop it from the icon and tooltip now, not in 2 s
    }

    void open_location(const MenuProc& p) {
        std::wstring path;
        if (HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(p.pid))) {
            wchar_t buf[MAX_PATH * 4];
            DWORD len = static_cast<DWORD>(std::size(buf));
            if (same_process(h, p.start_sec) && ::QueryFullProcessImageNameW(h, 0, buf, &len)) path.assign(buf, len);
            ::CloseHandle(h);
        }
        if (path.empty()) {
            report(L"Can't locate " + p.name + L".",
                   L"Windows won't reveal this process's file without administrator rights.");
            return;
        }
        const std::wstring args = L"/select,\"" + path + L"\"";
        ::ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    }

    void copy_text(const std::wstring& s) {
        if (!::OpenClipboard(hwnd)) return;
        ::EmptyClipboard();
        const std::size_t bytes = (s.size() + 1) * sizeof(wchar_t);
        if (HGLOBAL g = ::GlobalAlloc(GMEM_MOVEABLE, bytes)) {
            if (void* dst = ::GlobalLock(g)) {
                std::memcpy(dst, s.c_str(), bytes);
                ::GlobalUnlock(g);
                if (!::SetClipboardData(CF_UNICODETEXT, g)) ::GlobalFree(g);
            } else {
                ::GlobalFree(g);
            }
        }
        ::CloseClipboard();
    }

    // ── the menu ──

    // One process row: "name<TAB>figure", opening a submenu of actions.
    void append_proc(HMENU parent, const ProcInfo& p, const std::wstring& figure) {
        const UINT idx = static_cast<UINT>(menu_procs.size());
        menu_procs.push_back({p.pid, p.start_sec, widen(p.name), widen(p.cmd)});
        HMENU sub = ::CreatePopupMenu();
        if (!sub) return;
        const UINT base_id = kCmdProcBase + idx * 4;
        ::AppendMenuW(sub, MF_STRING, base_id + kActEnd, L"End task");
        ::AppendMenuW(sub, MF_STRING, base_id + kActLocate, L"Open file location");
        ::AppendMenuW(sub, MF_STRING, base_id + kActCopy, L"Copy command line");
        ::AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
        const std::wstring meta = L"PID " + std::to_wstring(p.pid) + (p.user.empty() ? L"" : L"  \u00b7  " + widen(p.user));
        ::AppendMenuW(sub, MF_STRING | MF_GRAYED, 0, menu_text(clip(meta, 48)).c_str());
        const std::wstring label = menu_text(clip(widen(p.name), 30)) + L"\t" + figure;
        ::AppendMenuW(parent, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), label.c_str());
    }

    void show_menu(int x, int y) {
        HMENU m = ::CreatePopupMenu();
        if (!m) return;
        menu_procs.clear();
        auto info = [&](const std::wstring& s) { ::AppendMenuW(m, MF_STRING | MF_GRAYED, 0, s.c_str()); };

        ::AppendMenuW(m, MF_STRING, kCmdOpen, L"Open rockbottom");
        ::SetMenuDefaultItem(m, kCmdOpen, FALSE);
#if RB_HAS_GUI
        ::AppendMenuW(m, MF_STRING, kCmdTerminal, L"Open in a terminal");
#endif
        if (have_snap) {
            ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            if (snap.verdict.level >= Health::Busy && !snap.verdict.headline.empty())
                info(menu_text(clip(widen(snap.verdict.headline), 64)));
            wchar_t load[32];
            std::swprintf(load, 32, L"%.2f", snap.cpu.loadavg[0]);
            info(L"CPU\t" + pct(snap.cpu.total.v) + L"  \u00b7  load " + load);
            info(L"Memory\t" + ram_line());
            if (!snap.gpus.empty() && snap.gpus.front().usage_known)
                info(L"GPU\t" + pct(snap.gpus.front().usage.v) + L"  \u00b7  "
                     + menu_text(clip(widen(snap.gpus.front().name), 28)));
            const auto [rx, tx] = net_rates();
            info(L"Network\t\u2193 " + rate(rx) + L"   \u2191 " + rate(tx));
            info(L"Disk\tread " + rate(snap.disk_io.read.per_sec) + L"   write " + rate(snap.disk_io.write.per_sec));

            // The busiest processes inline (what you'd reach for), the
            // biggest memory users one level down.
            bool any = false;
            for (std::size_t i = 0; i < 4; ++i) {
                const ProcInfo* p = top_proc(i);
                if (!p || p->cpu < 1) break;
                if (!any) { ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr); any = true; }
                append_proc(m, *p, std::to_wstring(std::lround(p->cpu)) + L"% CPU");
            }
            std::vector<const ProcInfo*> by_mem;
            const DWORD self = ::GetCurrentProcessId();
            for (const ProcInfo& p : snap.procs)
                if (static_cast<DWORD>(p.pid) != self) by_mem.push_back(&p);
            const std::size_t k = std::min<std::size_t>(6, by_mem.size());
            std::partial_sort(by_mem.begin(), by_mem.begin() + static_cast<std::ptrdiff_t>(k), by_mem.end(),
                              [](const ProcInfo* a, const ProcInfo* b) { return a->rss.value > b->rss.value; });
            if (k > 0) {
                if (!any) ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
                if (HMENU mem = ::CreatePopupMenu()) {
                    for (std::size_t i = 0; i < k; ++i)
                        append_proc(mem, *by_mem[i], widen(humanize_bytes(by_mem[i]->rss)));
                    ::AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(mem), L"Memory hogs");
                }
            }
        }
        ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        if (HMENU st = ::CreatePopupMenu()) {
            ::AppendMenuW(st, MF_STRING, kCmdStyleGraph, L"CPU history + memory");
            ::AppendMenuW(st, MF_STRING, kCmdStyleNumber, L"CPU % as a number");
            ::AppendMenuW(st, MF_STRING, kCmdStyleMeters, L"CPU, memory and GPU meters");
            ::CheckMenuRadioItem(st, kCmdStyleGraph, kCmdStyleMeters,
                                 kCmdStyleGraph + static_cast<UINT>(style), MF_BYCOMMAND);
            ::AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(st), L"Icon");
        }
        ::AppendMenuW(m, MF_STRING | (autostart_enabled() ? MF_CHECKED : 0), kCmdAutostart, L"Start with Windows");
        ::AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        ::AppendMenuW(m, MF_STRING, kCmdExit, L"Quit rockbottom");

        // The documented dance: foreground first or the menu won't dismiss on
        // an outside click; a posted no-op after so a second click works.
        ::SetForegroundWindow(hwnd);
        const UINT align = ::GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
        const UINT cmd = static_cast<UINT>(::TrackPopupMenuEx(
            m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | align, x, y, hwnd, nullptr));
        ::PostMessageW(hwnd, WM_NULL, 0, 0);
        ::DestroyMenu(m);

        switch (cmd) {
            case kCmdOpen: open(); break;
            case kCmdTerminal: open_tui(); break;
            case kCmdStyleGraph:
            case kCmdStyleNumber:
            case kCmdStyleMeters:
                style = static_cast<IconStyle>(cmd - kCmdStyleGraph);
                write_dword(kStylePref, static_cast<DWORD>(style));
                refresh_icon();
                break;
            case kCmdAutostart: set_autostart(exe, !autostart_enabled()); break;
            case kCmdExit:   // all of it: the window is asked to close, then this goes
#if RB_HAS_GUI
                if (const HWND w = running_window()) ::PostMessageW(w, WM_CLOSE, 0, 0);
#endif
                ::DestroyWindow(hwnd);
                break;
            default:
                if (cmd >= kCmdProcBase) {
                    const UINT idx = (cmd - kCmdProcBase) / 4, act = (cmd - kCmdProcBase) % 4;
                    if (idx < menu_procs.size()) {
                        const MenuProc p = menu_procs[idx];
                        if (act == kActEnd) end_task(p);
                        else if (act == kActLocate) open_location(p);
                        else if (act == kActCopy) copy_text(p.cmd.empty() ? p.name : p.cmd);
                    }
                }
                break;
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
                    t->open();
                    break;
                case WM_CONTEXTMENU:
                    t->show_menu(static_cast<short>(LOWORD(wp)), static_cast<short>(HIWORD(wp)));
                    break;
                default: break;
            }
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

bool tray_running() { return ::FindWindowW(kClass, L"rockbottom") != nullptr; }

// Start the host detached: no console, so closing this terminal doesn't take
// the tray with it. Break away from the terminal's job object where allowed
// (some hosts kill their whole job on close); retry inside it if not.
DWORD spawn_host() {
    const std::wstring exe = exe_path();
    if (exe.empty()) return ERROR_FILE_NOT_FOUND;
    std::wstring cmd = L"\"" + exe + L"\" --tray-host";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const DWORD base = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP;
    BOOL ok = ::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                               base | CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr, &si, &pi);
    if (!ok)
        ok = ::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, base,
                              nullptr, nullptr, &si, &pi);
    if (!ok) return ::GetLastError();
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return 0;
}

}  // namespace

void ensure_running() {
    if (!tray_running()) (void)spawn_host();
}

bool raise_window() {
    const HWND w = ::FindWindowW(L"mayag.window", L"Rockbottom");
    if (!w) return false;
    if (::IsIconic(w)) ::ShowWindow(w, SW_RESTORE);
    ::SetForegroundWindow(w);
    return true;
}

bool open_terminal() {
    const std::wstring exe = exe_path();
    std::wstring cmd = L"\"" + exe + L"\" --tui";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi)) return false;
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return true;
}

bool start_first() {
    if (tray_running() || ::FindWindowW(L"mayag.window", L"Rockbottom") || spawn_host() != 0) return false;
    // until it is up, so that an rb right after this one finds it
    for (int i = 0; i < 200 && !tray_running(); ++i) ::Sleep(10);
    if (!tray_running()) return false;
    std::puts("rockbottom is in the notification area. rb again opens the window, rb --tui the terminal version.");
    return true;
}

int start() {
    if (tray_running()) {
        std::puts("rockbottom is already running in the notification area.");
        return 0;
    }
    if (const DWORD err = spawn_host()) {
        std::fprintf(stderr, "rb: couldn't start the tray (error %lu)\n", err);
        return 1;
    }
    std::puts("rockbottom is now in the notification area: click its icon to open it,\n"
              "right-click for live readings and \"Start with Windows\".");
    return 0;
}

int host() {
    // Started through a headless console at sign-in (or detached by start()):
    // either way there is nobody to talk to on a console.
    ::FreeConsole();

    HANDLE mutex = ::CreateMutexW(nullptr, FALSE, kMutex);
    if (mutex && ::GetLastError() == ERROR_ALREADY_EXISTS) {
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
    tray->style = static_cast<IconStyle>(std::min<DWORD>(read_dword(kStylePref, 0), 2));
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

    // Prime the deltas (the first sample has no interval), then draw. The
    // tray shows no ports, connections or accounts: don't collect them.
    tray->sampler.set_want_ports(false);
    tray->sampler.set_want_accounts(false);
    (void)tray->sampler.sample(SortKey::Cpu, /*fast=*/true);
    tray->light = taskbar_is_light();
    tray->icon_px = small_icon_px();
    tray->sample();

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
