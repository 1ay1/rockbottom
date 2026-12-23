#pragma once
// model/app_group.hpp — which macOS app does an executable belong to?
//
// A browser is dozens of processes named "Helper (Renderer)". The question a
// person asks is "what is Chrome using", so the tray adds a bundle's processes
// up. These are pure functions over paths; tests/core_logic_test.cpp pins them.

#include <string>
#include <string_view>

namespace rockbottom::tray {

// The outermost .app bundle containing `exe`, or empty if it isn't part of an
// app. Two things live inside a bundle without being the app:
//   - developer tools: clang in Xcode.app/Contents/Developer is your build,
//     not Xcode (an app nested further in, like Simulator, still counts);
//   - bundles inside a framework: every python script runs from
//     Python.framework/…/Python.app, and they aren't one program.
inline std::string_view app_bundle_of(std::string_view exe) {
    constexpr std::string_view kApp = ".app/";
    constexpr std::string_view kDeveloper = "Contents/Developer/";
    for (std::size_t at = exe.find(kApp); at != std::string_view::npos; at = exe.find(kApp, at + 1)) {
        const std::string_view bundle = exe.substr(0, at + kApp.size() - 1);
        const std::string_view inside = exe.substr(at + kApp.size());
        if (inside.starts_with(kDeveloper)) continue;
        if (bundle.find(".framework/") != std::string_view::npos) return {};
        return bundle;
    }
    return {};
}

// "/Applications/Google Chrome.app" -> "Google Chrome"; "/usr/bin/ssh" -> "ssh"
inline std::string_view display_name_of(std::string_view path) {
    if (const std::size_t slash = path.rfind('/'); slash != std::string_view::npos) path.remove_prefix(slash + 1);
    if (path.size() > 4 && path.ends_with(".app")) path.remove_suffix(4);
    return path;
}

// Is `exe` a helper that works on behalf of some app but lives outside its
// bundle? Safari's and Mail's web content run from WebKit.framework.
inline bool is_xpc_service(std::string_view exe) { return exe.find(".xpc/") != std::string_view::npos; }

// Chrome (and others built on it) run their main process from a temporary copy,
// …/com.google.Chrome.code_sign_clone/…/Google Chrome.app.bundle/…, so an update
// can replace the app underneath. The command line still names the real one.
inline bool is_code_sign_clone(std::string_view exe) { return exe.find(".code_sign_clone/") != std::string_view::npos; }

// Interfaces that carry the machine's real traffic. VPN tunnels (utun), VM
// bridges and loopback repeat bytes that also cross one of these, so adding
// them up would count the same download twice.
inline bool is_physical_interface(std::string_view name) {
    return name.starts_with("en") || name.starts_with("pdp_ip") || name.starts_with("ppp");
}

}  // namespace rockbottom::tray
