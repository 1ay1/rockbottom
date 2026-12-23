// mac/launch.cpp — see launch.hpp.

#include "launch.hpp"

#include "../tray/mac_ui.h"
#include "app.h"
#include "core/version.hpp"

#if RB_HAS_GUI
#include "../gui/desk.hpp"
#endif

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include <crt_externs.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <pwd.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace rockbottom::mac {

namespace fs = std::filesystem;

namespace {

std::string home_dir() {
    if (const char* h = std::getenv("HOME"); h && *h == '/') return h;
    const passwd* pw = ::getpwuid(::getuid());
    return pw && pw->pw_dir ? pw->pw_dir : "";
}

constexpr const char* kAppName = "Rockbottom.app";
constexpr const char* kInApp = "/Contents/MacOS/";

/// Tells one build of rb from another, so a stale app isn't opened in place of
/// the rb that was typed.
std::string mark_of(const std::string& exe) {
    struct stat st{};
    if (::stat(exe.c_str(), &st) != 0) return {};
    return std::to_string(st.st_size) + ":" + std::to_string(st.st_mtimespec.tv_sec);
}

/// The binary to be the window: the one in Rockbottom.app if that was made from
/// this very rb, since the Dock knows an app by its bundle.
std::string window_exe() {
    const std::string own = exe_path();
    if (own.empty() || bundled()) return own;
    const std::string want = mark_of(own);
    for (const std::string& dir : {std::string("/Applications"), home_dir() + "/Applications"}) {
        const std::string app = dir + "/" + kAppName;
        std::ifstream f(app + "/Contents/Resources/made-from");
        std::string mark;
        if (std::getline(f, mark) && mark == want) return app + kInApp + "rockbottom";
    }
    return own;
}

int run_quietly(const char* exe, std::vector<std::string> args) {
    std::vector<char*> argv = {const_cast<char*>(exe)};
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t files;
    ::posix_spawn_file_actions_init(&files);
    for (int fd = 0; fd < 3; ++fd) ::posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_RDWR, 0);
    pid_t pid = 0;
    const int err = ::posix_spawn(&pid, exe, &files, nullptr, argv.data(), *::_NSGetEnviron());
    ::posix_spawn_file_actions_destroy(&files);
    int status = 0;
    if (err != 0 || ::waitpid(pid, &status, 0) != pid) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/// Where the menu-bar item answers; false if the path is too long for a socket.
bool past_address(sockaddr_un& a) {
    const std::string dir = support_dir(), path = dir + "/past.sock";
    a = {};
    a.sun_family = AF_UNIX;
    if (dir.empty() || path.size() >= sizeof a.sun_path) return false;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    return true;
}
/// Neither end may keep the other waiting, or be killed by its going away.
void hurry(int fd) {
    const timeval most{0, 250'000};
    const int on = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &most, sizeof most);
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &most, sizeof most);
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
}
bool same_user(int fd) {
    uid_t uid = 0;
    gid_t gid = 0;
    return ::getpeereid(fd, &uid, &gid) == 0 && uid == ::geteuid();
}

}  // namespace

bool can_show() { return ::geteuid() != 0 && rb_tray_ui_available(); }

std::string support_dir() {
    const std::string home = home_dir();
    if (home.empty()) return {};
    const std::string dir = home + "/Library/Application Support/rockbottom";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return fs::is_directory(dir, ec) ? dir : std::string{};
}

std::string exe_path() {
    std::uint32_t len = 0;
    (void)::_NSGetExecutablePath(nullptr, &len);
    std::string raw(len, '\0');
    if (::_NSGetExecutablePath(raw.data(), &len) != 0) return {};
    raw.resize(std::strlen(raw.c_str()));
    const fs::path p(raw);
    std::error_code ec;
    const auto dir = fs::canonical(p.has_parent_path() ? p.parent_path() : ".", ec);
    return ec ? std::string{} : (dir / p.filename()).string();
}

bool bundled() { return exe_path().find(std::string(".app") + kInApp) != std::string::npos; }

// ── locks ───────────────────────────────────────────────────────────────────
// The kernel drops a lock with the process that held it, however it died.

int g_window_lock = -1;

bool hold_lock(const char* name) {
    const std::string dir = support_dir();
    if (dir.empty()) return true;   // nowhere to keep one: better two than none
    const int fd = ::open((dir + "/" + name).c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return true;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) { ::close(fd); return false; }
    const std::string pid = std::to_string(::getpid()) + "\n";
    (void)::ftruncate(fd, 0);
    (void)!::write(fd, pid.data(), pid.size());
    if (std::string_view(name) == kWindowLock) g_window_lock = fd;
    return true;   // left open on purpose
}

int lock_holder(const char* name) {
    const std::string dir = support_dir();
    const int fd = dir.empty() ? -1 : ::open((dir + "/" + name).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    int pid = 0;
    if (::flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
        char b[24] = {};
        (void)!::read(fd, b, sizeof b - 1);
        pid = std::max(1, std::atoi(b));   // held, if by an rb too old to say who
    }
    ::close(fd);
    return pid;
}

// ── starting things ─────────────────────────────────────────────────────────

void serve_past(std::string (*pack)()) {
    sockaddr_un at;
    if (!past_address(at)) return;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    (void)::unlink(at.sun_path);   // left by one that was killed; the lock says it is gone
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) != 0 || ::chmod(at.sun_path, 0600) != 0 || ::listen(fd, 4) != 0) {
        ::close(fd);
        return;
    }
    // hurry() can't mark a socket whose other end has already gone, and a write
    // there signals the process, not the thread. Handled rather than ignored:
    // what we start would inherit "ignored".
    std::signal(SIGPIPE, [](int) {});
    std::thread([fd, pack] {
        for (;;) {
            const int peer = ::accept(fd, nullptr, nullptr);
            if (peer < 0) {
                if (errno == EINTR || errno == ECONNABORTED) continue;
                return;
            }
            hurry(peer);
            if (same_user(peer)) {
                const std::string all = pack();
                for (std::size_t sent = 0; sent < all.size();) {
                    const ssize_t n = ::write(peer, all.data() + sent, all.size() - sent);
                    if (n < 0 && errno == EINTR) continue;
                    if (n <= 0) break;
                    sent += static_cast<std::size_t>(n);
                }
            }
            ::close(peer);
        }
    }).detach();
}

std::string ask_past() {
    sockaddr_un at;
    if (!past_address(at)) return {};
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return {};
    hurry(fd);
    std::string all;
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0 && same_user(fd)) {
        char b[8192];
        while (all.size() < (1u << 20)) {
            const ssize_t n = ::read(fd, b, sizeof b);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            all.append(b, static_cast<std::size_t>(n));
        }
    }
    ::close(fd);
    return all;
}

int spawn_detached(const std::string& exe, const std::vector<std::string>& args) {
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    ::posix_spawn_file_actions_init(&files);
    ::posix_spawnattr_init(&attr);
    for (int fd = 0; fd < 3; ++fd) ::posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_RDWR, 0);
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_CLOEXEC_DEFAULT);
    std::vector<std::string> all = {exe};
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int err = ::posix_spawn(&pid, exe.c_str(), &files, &attr, argv.data(), *::_NSGetEnviron());
    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&files);
    return err;
}

int open_window(const std::string& where, const std::vector<std::string>& more) {
    if (const int pid = lock_holder(kWindowLock)) {
        rb_mac_ask(pid, where.c_str());
        return 0;
    }
    // It would claim to be the terminal. The menu-bar item, which the window
    // starts, wants to know which one that was: rb --tui opens there.
    if (const char* id = std::getenv("__CFBundleIdentifier"); id && !std::string_view(id).starts_with("io.github.1ay1.rockbottom")) ::setenv("RB_TRAY_TERMINAL", id, 1);
    ::unsetenv("__CFBundleIdentifier");
    std::vector<std::string> args = {"--window"};
    if (!where.empty()) args.push_back("--show=" + where);
    args.insert(args.end(), more.begin(), more.end());
    return spawn_detached(window_exe(), args);
}

int hand_over(int argc, char** argv) {
    std::string where;
    std::vector<std::string> more;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--png" || a == "--themes") return -1;   // these print and leave
        if (a == "--window") {
            if (hold_lock(kWindowLock)) return -1;
            break;   // lost a race: go to the one that won
        }
        if (a.starts_with("--show=")) where = a.substr(7);
        else more.emplace_back(a);
    }
    // opened from Finder or the Dock: launchd's child, and already the app
    if (bundled() && ::getppid() == 1 && hold_lock(kWindowLock)) return -1;
    if (const int err = open_window(where, more)) {
        std::fprintf(stderr, "rb: couldn't open the window (%s); rb --tui is the terminal version\n", std::strerror(err));
        return 1;
    }
    return 0;
}

// ── Rockbottom.app ──────────────────────────────────────────────────────────

int install_app(const std::string& to) {
    const std::string exe = exe_path();
    std::error_code ec;
    std::string dir = to;
    if (dir.empty()) dir = ::access("/Applications", W_OK) == 0 ? "/Applications" : home_dir() + "/Applications";
    fs::create_directories(dir, ec);
    const auto fail = [&](const std::string& why) {
        std::fprintf(stderr, "rb: couldn't make %s in %s (%s)\n", kAppName, dir.c_str(), why.c_str());
        return 1;
    };
    if (exe.empty() || bundled()) return fail(exe.empty() ? "can't find myself" : "this is it already");

    // built beside the old one and swapped in, so a failure leaves that alone
    const fs::path app = fs::path(dir) / kAppName, tmp = fs::path(dir) / (".Rockbottom-" + std::to_string(::getpid()) + ".app");
    const auto undo = [&](const std::string& why) { std::error_code e; fs::remove_all(tmp, e); return fail(why); };
    fs::create_directories(tmp / "Contents/MacOS", ec);
    fs::create_directories(tmp / "Contents/Resources", ec);
    if (ec) return undo(ec.message());
    fs::copy_file(exe, tmp / "Contents/MacOS/rockbottom", fs::copy_options::overwrite_existing, ec);
    if (ec) return undo(ec.message());
    std::ofstream(tmp / "Contents/PkgInfo") << "APPL????";
    std::ofstream(tmp / "Contents/Resources/made-from") << mark_of(exe) << "\n";
    std::ofstream(tmp / "Contents/Info.plist") <<
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>\n"
        "  <key>CFBundleName</key><string>Rockbottom</string>\n"
        "  <key>CFBundleDisplayName</key><string>Rockbottom</string>\n"
        "  <key>CFBundleIdentifier</key><string>io.github.1ay1.rockbottom</string>\n"
        "  <key>CFBundleExecutable</key><string>rockbottom</string>\n"
        "  <key>CFBundleIconFile</key><string>Rockbottom</string>\n"
        "  <key>CFBundlePackageType</key><string>APPL</string>\n"
        "  <key>CFBundleShortVersionString</key><string>" << kVersion << "</string>\n"
        "  <key>CFBundleVersion</key><string>" << kVersion << "</string>\n"
        "  <key>LSMinimumSystemVersion</key><string>11.0</string>\n"
        "  <key>LSApplicationCategoryType</key><string>public.app-category.utilities</string>\n"
        "  <key>NSHighResolutionCapable</key><true/>\n"
        "  <key>NSSupportsAutomaticGraphicsSwitching</key><true/>\n"
        "  <key>NSHumanReadableCopyright</key><string>\u00a9 2026 Ayush Bhat. MIT License.</string>\n"
        "</dict></plist>\n";
    if (!rb_mac_write_icon((tmp / "Contents/Resources/Rockbottom.icns").c_str())) return undo("the icon couldn't be drawn");
    // Signed as a whole, ad hoc: macOS treats a sealed bundle as one thing.
    if (run_quietly("/usr/bin/codesign", {"--force", "--sign", "-", tmp.string()}) != 0) std::fputs("rb: the app couldn't be signed; it still works on this Mac\n", stderr);

    if (fs::exists(app, ec)) {
        const fs::path old = fs::path(dir) / (".Rockbottom-old-" + std::to_string(::getpid()) + ".app");
        fs::rename(app, old, ec);
        if (ec) return undo(ec.message());
        fs::rename(tmp, app, ec);
        if (ec) { std::error_code e; fs::rename(old, app, e); return undo(ec.message()); }
        fs::remove_all(old, ec);
    } else {
        fs::rename(tmp, app, ec);
        if (ec) return undo(ec.message());
    }
    rb_mac_register_app(app.c_str());
    std::printf("%s\n", app.c_str());
    return 0;
}

// ── the desk ────────────────────────────────────────────────────────────────

void set_up_desk() {
#if RB_HAS_GUI
    gui::Desk& d = gui::g_desk;
    d.opened = [] {
        static const std::string exe = exe_path(), dir = support_dir();
        static const RbMacHooks hooks = {
            .say = [](const char* s) { gui::desk_say(s); },
            .install = [] { return install_app("") == 0; },
            .bundled = bundled(),
            .exe = exe.c_str(),
            .support_dir = dir.c_str(),
        };
        rb_mac_opened(&hooks);
        // Rockbottom is the menu-bar item; the window comes and goes. A second
        // item would find the lock taken and leave.
        if (!lock_holder(kTrayLock)) {
            ::unsetenv("__CFBundleIdentifier");
            (void)spawn_detached(exe, {"--tray-host"});
        }
    };
    d.load = &rb_mac_load;
    d.dress = &rb_mac_dress;
    d.dark = &rb_mac_dark;
    d.still = &rb_mac_still;
    d.inset = &rb_mac_inset;
    d.browse = &rb_mac_browse;
    d.zoom = &rb_mac_title_clicked_twice;
    // The window takes a moment to go. Asked for again meanwhile, a new one
    // opens, rather than this one being told to come forward.
    d.closing = [] { if (g_window_lock >= 0) ::close(std::exchange(g_window_lock, -1)); };
    d.past = &ask_past;
#endif
}

}  // namespace rockbottom::mac
