// core/config.hpp — CLI flags + persisted user preferences.
//
// One small struct carries the knobs rockbottom remembers between runs (sort
// column + direction, tree vs flat, refresh cadence, an optional startup
// filter). Precedence: built-in defaults < config file < CLI flags. On a clean
// exit the *current* view state is written back, so the tool reopens the way
// you left it — the thing every long-lived monitor should do and few do.
//
// The config file is a trivial key=value text file at
//   $XDG_CONFIG_HOME/rockbottom/config   (falls back to ~/.config/rockbottom/config)
// so it's inspectable and editable by hand.

#pragma once

#include "sampler.hpp"   // SortKey
#include "core/version.hpp"   // kVersionLine — GENERATED into the build dir
                              // from src/core/version.hpp.in by CMake.

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <maya/platform/detect.hpp>

namespace rockbottom {

// A UTF-8 path string as a filesystem path. On Windows a narrow std::string
// handed to fstream is read in the ANSI code page, so a profile like
// C:\Users\Zoë would silently miss its own config; going through char8_t
// keeps it UTF-8 end to end. A no-op conversion on POSIX.
inline std::filesystem::path fs_path(const std::string& utf8) {
    return std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

struct Config {
    SortKey     sort = SortKey::Cpu;
    bool        sort_desc = true;
    bool        tree = false;          // flat is the default view
    int         refresh_ms = 1000;
    std::string filter;                // startup filter query ("" = none)
    std::string theme = "native";      // active palette name (see tui/theme.hpp)
    // Recently-used theme NAMES, most recent first. Names rather than deck
    // indices on purpose: an index is only meaningful against one version of
    // maya's registry, so a maya bump that inserts a scheme would silently
    // repoint every remembered slot at the wrong theme. A name that no longer
    // resolves is simply dropped on load.
    std::vector<std::string> recent_themes;
    bool        show_help_on_exit = false;   // never persisted; reserved

    // ── SortKey <-> name ──
    static const char* sort_name(SortKey k) {
        switch (k) {
            case SortKey::Cpu:  return "cpu";
            case SortKey::Mem:  return "mem";
            case SortKey::Io:   return "io";
            case SortKey::Pid:  return "pid";
            case SortKey::Name: return "name";
            case SortKey::Port: return "port";
        }
        return "cpu";
    }
    static std::optional<SortKey> parse_sort(const std::string& s) {
        if (s == "cpu")  return SortKey::Cpu;
        if (s == "mem" || s == "memory") return SortKey::Mem;
        if (s == "io" || s == "i/o" || s == "disk") return SortKey::Io;
        if (s == "pid")  return SortKey::Pid;
        if (s == "name") return SortKey::Name;
        if (s == "port") return SortKey::Port;
        return std::nullopt;
    }

    // ── file path ──
    // POSIX: $XDG_CONFIG_HOME/rockbottom, else ~/.config/rockbottom.
    // Windows: %APPDATA%\rockbottom — the roaming per-user config root, which
    // is what maya's own config_dir() resolves to there.
    static std::string dir_path() {
#if MAYA_PLATFORM_WIN32
        std::filesystem::path base;
        if (const wchar_t* ad = ::_wgetenv(L"APPDATA"); ad && *ad)
            base = ad;
        else if (const wchar_t* up = ::_wgetenv(L"USERPROFILE"); up && *up)
            base = std::filesystem::path(up) / "AppData" / "Roaming";
        else
            base = ".";
        // Hand back UTF-8, the encoding every other string in rb carries.
        const std::u8string u8 = (base / "rockbottom").u8string();
        return std::string(u8.begin(), u8.end());
#else
        const char* xdg = std::getenv("XDG_CONFIG_HOME");
        std::string base;
        if (xdg && *xdg) base = xdg;
        else {
            const char* home = std::getenv("HOME");
            base = std::string(home ? home : ".") + "/.config";
        }
        return base + "/rockbottom";
#endif
    }
    static std::string file_path() {
#if MAYA_PLATFORM_WIN32
        return dir_path() + "\\config";
#else
        return dir_path() + "/config";
#endif
    }

    // ── load: defaults, then overlay the file if present ──
    static Config load() {
        Config c;
        std::ifstream f(fs_path(file_path()));
        if (!f) return c;
        std::string line;
        while (std::getline(f, line)) {
            // Strip comments — but only a # that starts the line or follows
            // whitespace, so a # INSIDE a value (filter queries can carry one)
            // survives the round-trip with save() below.
            for (std::size_t i = 0; i < line.size(); ++i) {
                if (line[i] == '#' && (i == 0 || line[i-1] == ' ' || line[i-1] == '\t')) {
                    line.resize(i);
                    break;
                }
            }
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = trim(line.substr(0, eq));
            std::string val = trim(line.substr(eq + 1));
            if (key.empty()) continue;
            if (key == "sort") { if (auto s = parse_sort(val)) c.sort = *s; }
            else if (key == "sort_desc") c.sort_desc = (val == "1" || val == "true");
            else if (key == "tree")      c.tree = (val == "1" || val == "true");
            else if (key == "refresh_ms") { int v = std::atoi(val.c_str()); if (v >= 250 && v <= 5000) c.refresh_ms = v; }
            else if (key == "filter")    c.filter = val;
            else if (key == "theme")     c.theme = val;
            else if (key == "recent_themes") {
                // Comma-separated names. A theme name can't contain a comma
                // (maya's registry uses spaces, dashes and parens), so a
                // plain split is safe and keeps the file hand-editable.
                c.recent_themes.clear();
                std::size_t start = 0;
                while (start <= val.size()) {
                    const std::size_t comma = val.find(',', start);
                    const std::size_t end = comma == std::string::npos ? val.size() : comma;
                    std::string one = val.substr(start, end - start);
                    while (!one.empty() && one.front() == ' ') one.erase(one.begin());
                    while (!one.empty() && one.back() == ' ')  one.pop_back();
                    if (!one.empty()) c.recent_themes.push_back(one);
                    if (comma == std::string::npos) break;
                    start = comma + 1;
                }
            }
        }
        return c;
    }

    // ── save: best-effort, never throws; creates the dir (recursively — on a
    //    fresh account even ~/.config may not exist yet) ──
    void save() const {
        // mkdir -p. Errors are ignored (EEXIST is the common case); the
        // ofstream open below is the real success test.
        std::error_code ec;
        std::filesystem::create_directories(fs_path(dir_path()), ec);
        std::ofstream f(fs_path(file_path()), std::ios::trunc);
        if (!f) return;
        f << "# rockbottom preferences — edit freely; overwritten on clean exit\n";
        f << "sort=" << sort_name(sort) << "\n";
        f << "sort_desc=" << (sort_desc ? 1 : 0) << "\n";
        f << "tree=" << (tree ? 1 : 0) << "\n";
        f << "refresh_ms=" << refresh_ms << "\n";
        f << "filter=" << filter << "\n";
        f << "theme=" << theme << "\n";
        f << "recent_themes=";
        for (std::size_t i = 0; i < recent_themes.size(); ++i)
            f << (i ? "," : "") << recent_themes[i];
        f << "\n";
    }

    // ── CLI parsing: returns false + fills `exit_msg` for --help/--version or
    //    a bad flag, so main() can print and exit. `exit_ok` distinguishes the
    //    benign exits (--help/--version → status 0, stdout) from parse errors
    //    (→ nonzero status, stderr) — scripts rely on the status code, so a
    //    rejected flag value must never exit 0. Flags override the file. ──
    static bool parse_args(int argc, char** argv, Config& c, std::string& exit_msg,
                           bool& exit_ok) {
        auto usage = [] {
            return std::string(
                "rockbottom — a calmer system monitor\n\n"
                "usage: rb [options]\n\n"
#if RB_HAS_GUI
                "  (nothing)         start in the background, as an icon in the menu bar or\n"
                "                    tray; if rb is running already, open the window; where\n"
                "                    there can't be one (ssh, a console), the terminal version\n"
                "  --tui             the terminal version, right here\n"
#if MAYA_PLATFORM_MACOS
                "  --install-app     add Rockbottom to your Applications\n"
#elif !MAYA_PLATFORM_WIN32
                "  --install-app     add Rockbottom to your applications menu\n"
#endif
                "\nboth:\n"
#endif
                "  --sort=KEY        cpu|mem|io|pid|name|port   (default: cpu)\n"
                "  --tree            open in the flow-tree view\n"
                "  --filter=QUERY    startup filter, e.g. --filter='cpu:>5'\n"
                "  --theme=NAME      color theme, 616 from maya's registry (native,\n"
                "                    Catppuccin Mocha, Gruvbox Dark, TokyoNight, Nord,\n"
                "                    Dracula, …). Matched loosely: --theme=cmocha works.\n"
                "  --themes          list every theme name, one per line\n"
                "  --refresh=MS      time between samples, 250 to 5000 (default: 1000)\n"
#if RB_HAS_GUI
                "\nthe window:\n"
                "  --show=PLACE      open on overview, cpu, memory, …, about or pid:N\n"
                "  --zoom N          text size, 0.8 to 1.8\n"
                "  --font=NAME       an installed font to show it in, e.g. --font=Inter\n"
                "  --png DIR         draw every page to DIR and exit\n"
                "\nthe terminal version:\n"
#endif
                "  --flat            open in the flat list view (default)\n"
                "  --no-config       ignore ~/.config/rockbottom/config this run\n"
#if RB_HAS_GUI
                "\nprint something and leave:\n"
#endif
                "  --topology        print the detected CPU topology and exit\n"

                "  --bench           time the sampler and exit (no UI)\n"
                "  --selfcheck       verify the sampler produces sane data, then exit\n"
                "  --doctor          report every collector's status (and why one is\n"
                "                    empty), then exit — include this in bug reports\n"
#if MAYA_PLATFORM_WIN32
                "  --tray            start only the notification-area icon (rb also\n"
                "                    starts it whenever it opens): live CPU/RAM, click\n"
                "                    to open rb, right-click for processes and options\n"
                "  --no-tray         open rb without starting the tray icon\n"
#elif MAYA_PLATFORM_MACOS
                "  --tray            only the menu-bar item, no window: a live icon, a panel with\n"
                "                    CPU, memory, GPU, network, disk, battery and the\n"
                "                    top apps; right-click for options\n"
#else
                "  --tray            only the tray icon: live CPU, and a menu with the\n"
                "                    verdict, the levels and the top apps\n"
#if RB_HAS_GUI
                "  --tray-panel      the panel a click on that icon opens: verdict, levels,\n"
                "                    last hour, top apps; again closes it (for a key binding)\n"
#endif
#endif
                "  -h, --help        show this help and exit\n"
                "  -v, --version     show version and exit\n\n"
                "in-app: ? for the full key reference. state persists between runs.\n");
        };
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            auto val = [&](const std::string& pfx) -> std::optional<std::string> {
                if (a.rfind(pfx, 0) == 0) return a.substr(pfx.size());
                return std::nullopt;
            };
            if (a == "-h" || a == "--help")    { exit_msg = usage(); exit_ok = true; return false; }
            if (a == "-v" || a == "--version") { exit_msg = std::string(kVersionLine) + "\n"; exit_ok = true; return false; }
            if (a == "--tui") { continue; }          // decided in src/main.cpp
            if (a == "--tree") { c.tree = true; continue; }
            if (a == "--flat") { c.tree = false; continue; }
            if (a == "--no-config") { continue; }   // handled before load in main
            if (a == "--topology") { continue; }    // handled before boot in main
            if (a == "--bench") { continue; }        // handled before boot in main
            if (a == "--selfcheck") { continue; }    // handled before boot in main
            if (a == "--doctor") { continue; }       // handled before boot in main
            if (a == "--no-tray") { continue; }      // handled before boot in main (Windows)
            if (auto s = val("--sort=")) {
                if (auto k = parse_sort(*s)) c.sort = *k;
                else { exit_msg = "unknown sort key: " + *s + "\n" + usage(); return false; }
                continue;
            }
            if (auto r = val("--refresh=")) {
                int v = std::atoi(r->c_str());
                if (v < 250 || v > 5000) { exit_msg = "refresh must be 250..5000ms\n"; return false; }
                c.refresh_ms = v; continue;
            }
            if (auto q = val("--filter=")) { c.filter = *q; continue; }
            if (auto th = val("--theme=")) { c.theme = *th; continue; }
            exit_msg = "unknown option: " + a + "\n" + usage();
            return false;
        }
        return true;
    }

private:
    static std::string trim(std::string s) {
        auto a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return "";
        auto b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    }
};

}  // namespace rockbottom
