// linux/launch.cpp — see launch.hpp.

#include "launch.hpp"

#include "dbus.hpp"

#if RB_HAS_GUI
#include "../gui/desk.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <pwd.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace rockbottom::freedesktop {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPastSocket = "past.sock";
constexpr const char* kWindowSocket = "window.sock";

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}
std::string home_dir() {
    if (std::string h = env("HOME"); h.starts_with('/')) return h;
    return {};
}
/// One of the XDG base directories, which must be absolute to count.
std::string base_dir(const char* name, const char* otherwise) {
    if (std::string d = env(name); d.starts_with('/')) return d;
    const std::string home = home_dir();
    return home.empty() ? std::string{} : home + otherwise;
}

std::string on_path(std::string_view program) {
    if (program.empty()) return {};
    if (program.find('/') != std::string_view::npos) return ::access(std::string(program).c_str(), X_OK) == 0 ? std::string(program) : std::string{};
    const std::string all = env("PATH");
    for (std::string_view rest = all; !rest.empty();) {
        const std::string_view dir = rest.substr(0, rest.find(':'));
        rest.remove_prefix(std::min(rest.size(), dir.size() + 1));
        if (!dir.starts_with('/')) continue;
        std::string at = std::string(dir) + "/" + std::string(program);
        if (::access(at.c_str(), X_OK) == 0) return at;
    }
    return {};
}

// ── sockets ─────────────────────────────────────────────────────────────────

bool address(const char* name, sockaddr_un& a) {
    const std::string dir = runtime_dir(), path = dir + "/" + name;
    a = {};
    a.sun_family = AF_UNIX;
    if (dir.empty() || path.size() >= sizeof a.sun_path) return false;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    return true;
}
/// Neither end may keep the other waiting.
void hurry(int fd) {
    const timeval most{0, 250'000};
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &most, sizeof most);
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &most, sizeof most);
}
bool same_user(int fd) {
    ucred who{};
    socklen_t len = sizeof who;
    return ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &len) == 0 && who.uid == ::geteuid();
}
void write_all(int fd, std::string_view b) {
    while (!b.empty()) {
        const ssize_t n = ::send(fd, b.data(), b.size(), MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        b.remove_prefix(static_cast<std::size_t>(n));
    }
}
std::string read_all(int fd) {
    std::string all;
    char b[8192];
    while (all.size() < (1u << 20)) {
        const ssize_t n = ::recv(fd, b, sizeof b, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        all.append(b, static_cast<std::size_t>(n));
    }
    return all;
}
/// Answer on a socket in the runtime directory, for as long as we live. Only
/// the holder of the matching lock does, so what is there already is a leftover.
void serve(const char* name, std::function<void(int)> each) {
    sockaddr_un at;
    if (!address(name, at)) return;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    (void)::unlink(at.sun_path);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) != 0 || ::chmod(at.sun_path, 0600) != 0 || ::listen(fd, 8) != 0) {
        ::close(fd);
        return;
    }
    std::thread([fd, each = std::move(each)] {
        for (;;) {
            const int peer = ::accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (peer < 0) {
                if (errno == EINTR || errno == ECONNABORTED) continue;
                return;
            }
            hurry(peer);
            if (same_user(peer)) each(peer);
            ::close(peer);
        }
    }).detach();
}
int reach(const char* name) {
    sockaddr_un at;
    if (!address(name, at)) return -1;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    hurry(fd);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0 && same_user(fd)) return fd;
    ::close(fd);
    return -1;
}

#if RB_HAS_GUI
constexpr auto kStep = std::chrono::milliseconds(15);

/// Ask the running window to come forward and go to `where`.
bool ask_window(const std::string& where, const std::string& token) {
    // it holds the lock a moment before it listens
    for (int i = 0; i < 130 && lock_holder(kWindowLock); ++i) {
        if (const int fd = reach(kWindowSocket); fd >= 0) {
            write_all(fd, token + "\n" + where + "\n");
            ::close(fd);
            return true;
        }
        std::this_thread::sleep_for(kStep);
    }
    return false;
}
#endif

}  // namespace

bool can_show() {
    if (::geteuid() == 0) return false;
    // The variable alone outlives the compositor: in tmux, in a service, after
    // a crash.
    const std::string name = env("WAYLAND_DISPLAY"), dir = env("XDG_RUNTIME_DIR");
    if (name.empty() || (name[0] != '/' && dir.empty())) return false;
    const std::string path = name[0] == '/' ? name : dir + "/" + name;
    sockaddr_un at{};
    at.sun_family = AF_UNIX;
    if (path.size() >= sizeof at.sun_path) return false;
    std::memcpy(at.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    const bool ok = ::connect(fd, reinterpret_cast<const sockaddr*>(&at), sizeof at) == 0;
    ::close(fd);
    return ok;
}

std::string runtime_dir() {
    const std::string base = env("XDG_RUNTIME_DIR");
    const std::string dir = base.starts_with('/') ? base + "/rockbottom" : base_dir("XDG_STATE_HOME", "/.local/state") + "/rockbottom";
    if (!dir.starts_with('/') || dir == "/rockbottom") return {};
    std::error_code ec;
    if (!base.starts_with('/')) fs::create_directories(fs::path(dir).parent_path(), ec);
    (void)::mkdir(dir.c_str(), 0700);
    struct stat st{};
    return ::lstat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid() ? dir : std::string{};
}

std::string exe_path() {
    std::error_code ec;
    std::string real = fs::read_symlink("/proc/self/exe", ec).string();
    if (ec) return {};
    // replaced by an update while running: the new one is where the old one was
    if (constexpr std::string_view kGone = " (deleted)"; real.ends_with(kGone)) real.resize(real.size() - kGone.size());
    const std::string known = on_path("rb");
    if (!known.empty() && fs::equivalent(known, real, ec) && !ec) return known;
    return real;
}

// ── locks ───────────────────────────────────────────────────────────────────
// The kernel drops a lock with the process that held it, however it died.

namespace { int g_window_lock = -1; }

bool hold_lock(const char* name) {
    const std::string dir = runtime_dir();
    if (dir.empty()) return true;   // nowhere to keep one: better two than none
    const int fd = ::open((dir + "/" + name).c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return true;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) { ::close(fd); return false; }
    const std::string pid = std::to_string(::getpid()) + "\n";
    (void)!::ftruncate(fd, 0);
    (void)!::write(fd, pid.data(), pid.size());
    if (std::string_view(name) == kWindowLock) g_window_lock = fd;
    return true;   // left open on purpose
}

int lock_holder(const char* name) {
    const std::string dir = runtime_dir();
    const int fd = dir.empty() ? -1 : ::open((dir + "/" + name).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    int pid = 0;
    if (::flock(fd, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
        char b[24] = {};
        (void)!::read(fd, b, sizeof b - 1);
        pid = std::max(1, std::atoi(b));
    }
    ::close(fd);
    return pid;
}

// ── starting things ─────────────────────────────────────────────────────────

void serve_past(std::string (*pack)()) {
    serve(kPastSocket, [pack](int fd) { write_all(fd, pack()); });
}
std::string ask_past() {
    const int fd = reach(kPastSocket);
    if (fd < 0) return {};
    std::string all = read_all(fd);
    ::close(fd);
    return all;
}

int spawn_detached(const std::string& exe, const std::vector<std::string>& args, int* pid_out) {
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    ::posix_spawn_file_actions_init(&files);
    ::posix_spawnattr_init(&attr);
    for (int fd = 0; fd < 3; ++fd) ::posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_RDWR, 0);
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
    std::vector<std::string> all = {exe};
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int err = ::posix_spawnp(&pid, exe.c_str(), &files, &attr, argv.data(), environ);
    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&files);
    if (err != 0) return err;
    if (pid_out) *pid_out = pid;
    else std::thread([pid] { int status = 0; while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {} }).detach();   // or it stays a zombie, in a process list of all places
    return 0;
}

int open_window(const std::string& where, const std::vector<std::string>& more, const std::string& token) {
#if RB_HAS_GUI
    if (lock_holder(kWindowLock) && ask_window(where, token)) return 0;
    std::vector<std::string> args = {"--window"};
    if (!where.empty()) args.push_back("--show=" + where);
    args.insert(args.end(), more.begin(), more.end());
    int pid = 0;
    if (const int err = spawn_detached(exe_path(), args, &pid)) return err;
    // Nobody would see it fail. Wait until it has a window or has given up.
    for (int i = 0; i < 300; ++i) {
        int status = 0;
        if (::waitpid(pid, &status, WNOHANG) == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : ENODEV;
        if (lock_holder(kWindowLock) == pid)
            if (const int fd = reach(kWindowSocket); fd >= 0) { ::close(fd); break; }
        std::this_thread::sleep_for(kStep);
    }
    std::thread([pid] { int status = 0; while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {} }).detach();
    return 0;
#else
    (void)where; (void)more; (void)token;
    return open_terminal() ? 0 : ENOENT;
#endif
}

bool open_terminal() {
    // The user's choice, the desktop's, then whatever there is.
    struct Terminal { std::string name; std::vector<std::string> before; };
    std::vector<Terminal> all;
    if (const std::string own = env("TERMINAL"); !own.empty()) all.push_back({own, {"-e"}});
    all.push_back({"xdg-terminal-exec", {}});
    for (const char* t : {"ghostty", "kitty", "alacritty", "foot", "konsole"}) all.push_back({t, {"-e"}});
    all.push_back({"wezterm", {"start", "--"}});
    all.push_back({"ptyxis", {"--"}});
    all.push_back({"gnome-terminal", {"--"}});
    all.push_back({"xfce4-terminal", {"-x"}});
    all.push_back({"x-terminal-emulator", {"-e"}});
    all.push_back({"xterm", {"-e"}});
    const std::string exe = exe_path();
    for (auto& t : all) {
        const std::string at = on_path(t.name);
        if (at.empty()) continue;
        // $TERMINAL may name one that wants its own way of being told
        if (&t == &all.front())
            for (const auto& known : all) if (&known != &t && fs::path(at).filename() == known.name) t.before = known.before;
        t.before.insert(t.before.end(), {exe, "--tui"});
        if (spawn_detached(at, t.before) == 0) return true;
    }
    return false;
}

void open_url(const char* url) { (void)spawn_detached("xdg-open", {url}); }

bool open_window_or_terminal(const std::string& where, const std::string& token) {
    return open_window(where, {}, token) == 0 || open_terminal();
}

int hand_over(int argc, char** argv) {
    std::string where;
    std::vector<std::string> more;
    const std::string token = env("XDG_ACTIVATION_TOKEN");
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--png" || a == "--themes") return -1;   // these print and leave
        if (a == "--tray-panel") {   // asked for again, from a key say, it goes away
            if (const int pid = lock_holder(kPanelLock); pid > 1) { (void)::kill(pid, SIGTERM); return 0; }
            return hold_lock(kPanelLock) ? -1 : 0;
        }
        if (a == "--window") {
            if (hold_lock(kWindowLock)) return -1;
            for (int k = i + 1; k < argc; ++k) if (std::string_view(argv[k]).starts_with("--show=")) where = argv[k] + 7;
            break;   // there is one already: go to it
        }
        if (a.starts_with("--show=")) where = a.substr(7);
        else more.emplace_back(a);
    }
    return open_window(where, more, token) == 0 ? 0 : kNoWindow;
}

// ── among the applications ──────────────────────────────────────────────────

std::string exec_quoted(const std::string& path) {
    std::string out = "\"";
    for (const char c : path) {
        // quoted once for the argument, and the backslashes again for the file
        if (c == '\\') out += "\\\\\\\\";
        else if (c == '"' || c == '`' || c == '$') { out += "\\\\"; out += c; }
        else if (c == '%') out += "%%";
        else out += c;
    }
    return out + "\"";
}

namespace {

/// Written beside the old one and moved over it, so a failure leaves that alone.
bool put_file(const fs::path& to, const std::string& text) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    const fs::path tmp = to.string() + "." + std::to_string(::getpid());
    { std::ofstream f(tmp, std::ios::binary); f << text; f.close(); if (!f) { fs::remove(tmp, ec); return false; } }
    fs::rename(tmp, to, ec);
    if (!ec) return true;
    std::error_code e;
    fs::remove(tmp, e);
    return false;
}

// docs/icon.svg, on a transparent margin as desktop icons have
constexpr const char* kIcon =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"-4 -4 72 72\" width=\"128\" height=\"128\">\n"
    "  <rect width=\"64\" height=\"64\" rx=\"14\" fill=\"#0e0f10\"/>\n"
    "  <rect x=\"10\" y=\"40\" width=\"8\" height=\"14\" rx=\"1.5\" fill=\"#87d64b\"/>\n"
    "  <rect x=\"22\" y=\"30\" width=\"8\" height=\"24\" rx=\"1.5\" fill=\"#f2b53d\"/>\n"
    "  <rect x=\"34\" y=\"20\" width=\"8\" height=\"34\" rx=\"1.5\" fill=\"#f0883c\"/>\n"
    "  <rect x=\"46\" y=\"10\" width=\"8\" height=\"44\" rx=\"1.5\" fill=\"#f0546a\"/>\n"
    "</svg>\n";

std::string desktop_entry(const std::string& exe) {
    const std::string run = exec_quoted(exe);
#if RB_HAS_GUI
    // a click there wants to see something: the window, wherever it is
    const std::string main = "Exec=" + run + " --show=\nTerminal=false\nStartupWMClass=" + kAppId + "\n";
    const std::string actions =
        "Actions=processes;terminal;\n\n"
        "[Desktop Action processes]\nName=Processes\nExec=" + run + " --show=processes\n\n"
        "[Desktop Action terminal]\nName=Open in Terminal\nExec=" + run + " --open-terminal\n";
#else
    const std::string main = "Exec=" + run + "\nTerminal=true\n", actions;
#endif
    return "[Desktop Entry]\nType=Application\nName=Rockbottom\nGenericName=System Monitor\n"
           "Comment=What is slowing this machine down, in a sentence\nIcon=" + std::string(kAppId) + "\n" + main +
           "StartupNotify=false\nCategories=System;Monitor;\nKeywords=system;monitor;process;task;manager;cpu;memory;kill;rb;\n" + actions;
}

fs::path autostart_file() {
    const std::string dir = base_dir("XDG_CONFIG_HOME", "/.config");
    return dir.empty() ? fs::path{} : fs::path(dir) / "autostart/rockbottom-tray.desktop";
}

}  // namespace

int install_app(const std::string& to) {
    const std::string exe = exe_path(), dir = to.empty() ? base_dir("XDG_DATA_HOME", "/.local/share") : to;
    if (exe.empty() || dir.empty()) { std::fputs("rb: couldn't find myself, or your home directory\n", stderr); return 1; }
    const fs::path entry = fs::path(dir) / "applications" / (std::string(kAppId) + ".desktop"), icons = fs::path(dir) / "icons/hicolor";
    if (!put_file(icons / "scalable/apps" / (std::string(kAppId) + ".svg"), kIcon) || !put_file(entry, desktop_entry(exe))) {
        std::fprintf(stderr, "rb: couldn't write in %s (%s)\n", dir.c_str(), std::strerror(errno));
        return 1;
    }
    std::error_code ec;
    fs::last_write_time(icons, fs::file_time_type::clock::now(), ec);   // or an icon cache that is there is believed
    std::printf("%s\n", entry.c_str());
    return 0;
}

bool starts_at_login() {
    std::error_code ec;
    const fs::path f = autostart_file();
    return !f.empty() && fs::exists(f, ec);
}
bool start_at_login(bool on) {
    const fs::path f = autostart_file();
    if (f.empty()) return false;
    if (!on) { std::error_code ec; fs::remove(f, ec); return !ec; }
    return put_file(f, "[Desktop Entry]\nType=Application\nName=Rockbottom\nComment=rockbottom in the tray\nIcon=" + std::string(kAppId) +
                           "\nExec=" + exec_quoted(exe_path()) + " --tray-host\nTerminal=false\nX-GNOME-Autostart-enabled=true\n");
}

// ── the desk ────────────────────────────────────────────────────────────────

#if RB_HAS_GUI
namespace {

/// What the desktop's settings say, kept up to date by a thread of its own. The
/// portal answers on every desktop; asking GNOME's or KDE's own store wouldn't.
class Wishes {
public:
    void watch() { std::thread([this] { follow(); }).detach(); }
    bool dark() { settle(); return dark_; }
    bool still() { settle(); return still_; }

private:
    static constexpr const char* kPortal = "org.freedesktop.portal.Desktop";
    static constexpr const char* kSettings = "org.freedesktop.portal.Settings";
    static constexpr const char* kLook = "org.freedesktop.appearance";
    static constexpr const char* kGnome = "org.gnome.desktop.interface";

    /// The first answer is worth a moment's wait: without it the window would
    /// open in the wrong colours and change them.
    void settle() {
        std::unique_lock hold(lock_);
        told_.wait_for(hold, std::chrono::milliseconds(300), [this] { return known_.load(); });
    }
    static std::optional<std::uint32_t> ask(dbus::Bus& bus, const char* space, const char* key) {
        dbus::Message m = dbus::to(kPortal, "/org/freedesktop/portal/desktop", kSettings, "Read");
        m.signature = "ss";
        dbus::Writer w;
        w.str(space);
        w.str(key);
        m.body = std::move(w.out);
        const auto got = bus.call(std::move(m), 2000);   // the portal may have to be started
        if (!got || got->type != dbus::Message::Return) return std::nullopt;
        return dbus::Reader(got->body).number_in_variant();
    }
    void take(std::string_view space, std::string_view key, std::uint32_t v) {
        if (space == kLook && key == "color-scheme") {
            const bool dark = v != 2 && (v == 1 || !prefers_light_);
            if (dark_.exchange(dark) != dark && known_) gui::desk_say(dark ? "dark" : "light");
        } else if (space == kLook && key == "reduced-motion") still_ = v == 1;
        else if (space == kGnome && key == "enable-animations") still_ = v == 0;
    }
    void follow() {
        dbus::Bus bus;
        const bool open = bus.open();
        if (open) {
            bus.match("type='signal',interface='org.freedesktop.portal.Settings',member='SettingChanged',path='/org/freedesktop/portal/desktop'");
            struct { const char* space; const char* key; } static constexpr kAsk[] = {{kLook, "color-scheme"}, {kGnome, "enable-animations"}, {kLook, "reduced-motion"}};
            for (const auto& q : kAsk) if (const auto v = ask(bus, q.space, q.key)) take(q.space, q.key, *v);
        }
        { const std::lock_guard hold(lock_); known_ = true; }
        told_.notify_all();
        while (bus.alive()) {
            const auto m = bus.next(60'000);
            if (!m || !m->is(kSettings, "SettingChanged")) continue;
            dbus::Reader r(m->body);
            const std::string space = r.str(), key = r.str();
            if (const auto v = r.number_in_variant()) take(space, key, *v);
        }
    }

    std::mutex              lock_;
    std::condition_variable told_;
    std::atomic<bool>       known_ = false, dark_ = true, still_ = false;
    // "no preference" is what GNOME calls its light style
    const bool              prefers_light_ = env("XDG_CURRENT_DESKTOP").find("GNOME") != std::string::npos;
};
Wishes& wishes() { static Wishes* w = new Wishes; return *w; }   // its thread outlives main()

/// A line from another rb: whose click it was, and where to go.
void obey_visitor(int fd) {
    const std::string all = read_all(fd);
    const auto nl = all.find('\n');
    if (nl == std::string::npos) return;   // only knocking
    gui::desk_say("raise:" + all.substr(0, nl));
    std::string where = all.substr(nl + 1);
    where.resize(std::min(where.size(), where.find('\n')));
    if (!where.empty()) gui::desk_say(std::move(where));
}

}  // namespace
#endif

void set_up_desk() {
#if RB_HAS_GUI
    gui::Desk& d = gui::g_desk;
    wishes().watch();
    d.opened = [] {
        ::unsetenv("XDG_ACTIVATION_TOKEN");   // good for one window, and this was it
        ::unsetenv("DESKTOP_STARTUP_ID");
        serve(kWindowSocket, &obey_visitor);
        // The window comes and goes; the tray icon stays. A second one would
        // find the lock taken and leave.
        if (!lock_holder(kTrayLock)) (void)spawn_detached(exe_path(), {"--tray-host"});
    };
    d.dark = [] { return wishes().dark(); };
    d.still = [] { return wishes().still(); };
    if (!on_path("xdg-open").empty()) d.browse = &open_url;
    // The window takes a moment to go. Asked for again meanwhile, a new one
    // opens, rather than this one being told to come forward.
    d.closing = [] { if (g_window_lock >= 0) ::close(std::exchange(g_window_lock, -1)); };
    d.past = &ask_past;
#endif
}

}  // namespace rockbottom::freedesktop
