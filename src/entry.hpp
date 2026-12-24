#pragma once
// entry.hpp — one binary, two faces: the window (src/gui) and the terminal
// (src/tui). Which one a command line asks for is decided here, purely, so
// tests/core_logic_test.cpp can pin it.

#include <string_view>
#include <vector>

namespace rockbottom {

int tui_main(int argc, char** argv);
int gui_main(int argc, char** argv);   // only in a build with the window (RB_HAS_GUI)

enum class Face { Window, Terminal };

/// `can_show`: there is a screen to open a window on. Without one it is the
/// terminal, whatever was asked of the window, except by --window (insists) and
/// --png (needs none). What the window doesn't know goes to the terminal's
/// parser, which also owns --help and the errors.
[[nodiscard]] inline Face face_for(const std::vector<std::string_view>& args, bool can_show) {
    bool insists = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--tui") return Face::Terminal;
        if (a == "--window" || a == "--png" || a == "--size" || a == "--samples" || a == "--zoom" || a == "--theme" || a == "--all-themes" || a == "--demo" || a == "--tray-panel" || a.starts_with("--show=") || a.starts_with("--font=") || a.starts_with("--recent=")) {
            insists = insists || a == "--window" || a == "--png";
            const int takes = a == "--size" ? 2 : a == "--png" || a == "--samples" || a == "--zoom" || a == "--theme" ? 1 : 0;
            i += static_cast<std::size_t>(takes);
            continue;
        }
        if (a == "--tree" || a == "--themes" || a.starts_with("--sort=") || a.starts_with("--filter=") || a.starts_with("--theme=") || a.starts_with("--refresh=")) continue;   // both know these
        return Face::Terminal;
    }
    return insists || can_show ? Face::Window : Face::Terminal;
}

/// The same command line for the terminal version when it stands in for the
/// window: without what only a window can do.
[[nodiscard]] inline std::vector<std::string_view> without_window_args(const std::vector<std::string_view>& args) {
    std::vector<std::string_view> out;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--zoom" || a == "--theme" || a == "--samples") ++i;
        else if (a == "--size") i += 2;
        else if (a != "--window" && a != "--all-themes" && a != "--demo" && a != "--tray-panel" && !a.starts_with("--show=") && !a.starts_with("--font=") && !a.starts_with("--recent=")) out.push_back(a);
    }
    return out;
}

/// Whether it only draws to files: then no window is no reason for a terminal.
[[nodiscard]] inline bool draws(const std::vector<std::string_view>& args) {
    for (const std::string_view a : args) if (a == "--png") return true;
    return false;
}

}  // namespace rockbottom
