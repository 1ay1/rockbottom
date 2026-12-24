// tray/linux_tray.cpp — rb in the tray of a Linux desktop.
//
// A StatusNotifierItem: what KDE, waybar, and GNOME with the AppIndicator
// extension all show. The bar draws the icon we send it and the menu we
// describe to it (com.canonical.dbusmenu), so both look at home there. A click
// opens the panel beside the icon (rb --tray-panel, gui/panel.cpp), a process of
// its own that is gone when it closes, so this one stays small. The menu has the
// same in words, for desktops that show nothing else. One thread does
// everything: it answers the bus, and samples when it is time to.

#include "tray.hpp"

#include "../core/sampler.hpp"
#include "../linux/dbus.hpp"
#include "../linux/launch.hpp"
#include "../model/apps.hpp"
#include "../model/hour.hpp"
#include "tray_icon.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace rockbottom::tray {
namespace {

using freedesktop::kAppId;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr const char* kItem = "org.kde.StatusNotifierItem";
constexpr const char* kItemPath = "/StatusNotifierItem";
constexpr const char* kWatcher = "org.kde.StatusNotifierWatcher";
constexpr const char* kMenu = "com.canonical.dbusmenu";
constexpr const char* kMenuPath = "/MenuBar";
constexpr const char* kProps = "org.freedesktop.DBus.Properties";

// ── the last hour, for a window that opens ──────────────────────────────────

std::mutex g_hour_lock;
Hour       g_hour;
std::string pack_hour() {
    const std::lock_guard hold(g_hour_lock);
    return g_hour.pack();
}

// ── what the user chose ─────────────────────────────────────────────────────

std::filesystem::path style_file() {
    const char* c = std::getenv("XDG_CONFIG_HOME");
    const char* h = std::getenv("HOME");
    if (c && *c == '/') return std::filesystem::path(c) / "rockbottom/tray";
    return h && *h == '/' ? std::filesystem::path(h) / ".config/rockbottom/tray" : std::filesystem::path{};
}
IconStyle saved_style() {
    std::ifstream f(style_file());
    std::string name;
    std::getline(f, name);
    for (int i = 0; i < kIconStyles; ++i) if (name == kIconStyleIds[i]) return static_cast<IconStyle>(i);
    return IconStyle::History;
}
void save_style(IconStyle s) {
    const auto at = style_file();
    if (at.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(at.parent_path(), ec);
    std::ofstream(at) << kIconStyleIds[static_cast<int>(s)] << "\n";
}

// ── words ───────────────────────────────────────────────────────────────────

std::string percent(double v) { return std::to_string(std::lround(std::clamp(v, 0.0, 1.0) * 100)) + "%"; }
std::string rate(double v) { return humanize_bytes(Bytes{static_cast<std::uint64_t>(std::max(0.0, v))}) + "/s"; }

// ── the item ────────────────────────────────────────────────────────────────

class Item {
public:
    int run() {
        if (!bus_.open()) { std::fputs("rb: no session bus, so no tray\n", stderr); return 1; }
        // The spec wants a name per item; the watcher drops the icon with it.
        (void)bus_.own(std::string(kItem) + "-" + std::to_string(::getpid()) + "-1");
        bus_.match("type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='" + std::string(kWatcher) + "'");
        style_ = saved_style();
        login_ = freedesktop::starts_at_login();
        sampler_.set_want_ports(false);
        sampler_.set_want_accounts(false);
        sampler_.set_gpu_use(Sampler::GpuUse::OnAsk);   // only the menu shows it
        sampler_.ask_gpu();                             // whether there is one, for its line there
        (void)sampler_.sample(SortKey::Cpu, /*fast=*/true);   // prime the deltas
        freedesktop::serve_past(&pack_hour);
        redraw();   // a bar asks for the icon the moment it hears of the item
        enlist();

        auto due = Clock::now() + 500ms;
        while (bus_.alive() && !quit_) {
            const auto now = Clock::now();
            if (now >= due) {
                sample();
                due = Clock::now() + 2s;
            }
            // Without a tray to be in there would be no way to see it or quit
            // it. A bar being restarted, or still starting, is back sooner.
            if (!listed_ && now - alone_since_ > 30s) return 0;
            if (gpu_asked_ && sampler_.gpu_told()) {
                gpu_asked_ = false;
                gpu_at_ = now;
                rebuild();
            }
            const auto wait = std::chrono::ceil<std::chrono::milliseconds>(due - Clock::now()).count();
            if (const auto m = bus_.next(static_cast<int>(std::clamp<std::int64_t>(wait, 0, gpu_asked_ ? 20 : 2000)))) answer(*m);
        }
        return 0;
    }

private:
    // ── sampling ────────────────────────────────────────────────────────

    /// The levels every two seconds, the processes every ten, or at once when
    /// the load jumps: a machine that got busy is worth asking who.
    void sample() {
        const auto now = Clock::now();
        const bool full = jumped_ || now >= full_due_;
        sampler_.set_gauges_only(!full);
        sampler_.set_sensor_period(std::chrono::seconds(30));
        Snapshot s = sampler_.sample(SortKey::Cpu);
        const double secs = std::chrono::duration<double>(now - at_).count();
        if (at_ != Clock::time_point{} && secs < 12) { busy_ += s.cpu.total.v * secs; span_ += secs; }
        at_ = now;
        cpu_ = s.cpu.total.v;
        mem_ = s.mem.total.value ? static_cast<double>(s.mem.used.value) / static_cast<double>(s.mem.total.value) : 0;
        history_.push_back(static_cast<float>(cpu_));
        if (history_.size() > 30) history_.erase(history_.begin());   // a minute
        rx_ = tx_ = 0;
        for (const auto& n : s.nets) if (n.name != "lo") { rx_ += n.rx.per_sec; tx_ += n.tx.per_sec; }
        jumped_ = !full && std::abs(cpu_ - cpu_then_) > 0.25;
        if (full) {
            full_due_ = now + 10s;
            cpu_then_ = cpu_;
            seen_ = std::move(s);
            apps_ = model::group_apps(seen_.procs);
            std::sort(apps_.begin(), apps_.end(), [](const auto& a, const auto& b) { return a.cpu > b.cpu; });
            if (span_ > 0) {
                std::vector<Hour::Load> loads;
                for (const auto& a : apps_) loads.push_back({a.key, a.name, a.cpu});
                const std::lock_guard hold(g_hour_lock);
                g_hour.add(std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(), busy_ / span_, loads);
            }
            busy_ = span_ = 0;
        }
        // In trouble, and still so ten seconds later: bars that hide icons
        // bring this one out, and most make it stand out.
        const bool alarm = seen_.verdict.level == Health::Critical;
        if (full) {
            if (!alarm) calm_at_ = now;
            if (const bool urgent = alarm && now - calm_at_ > 9s; urgent != urgent_) {
                urgent_ = urgent;
                dbus::Writer w;
                w.str(status());
                bus_.signal(kItemPath, kItem, "NewStatus", "s", std::move(w.out));
            }
        }
        redraw();
        if (full) rebuild();
    }
    const char* status() const { return urgent_ ? "NeedsAttention" : "Active"; }

    void redraw() {
        std::string icon;
        for (const int size : {22, 44}) icon += draw_icon(size, style_, history_, cpu_, mem_, static_cast<int>(seen_.verdict.level));
        if (icon != icon_) {
            icon_ = std::move(icon);
            bus_.signal(kItemPath, kItem, "NewIcon");
            if (urgent_) bus_.signal(kItemPath, kItem, "NewAttentionIcon");
        }
        if (history_.empty()) return;   // nothing measured yet
        std::string tip = "CPU " + percent(cpu_) + ", memory " + percent(mem_);
        if (!apps_.empty() && apps_.front().cpu >= 1) tip += ", " + apps_.front().name + " busiest";
        if (tip != tip_) {
            tip_ = std::move(tip);
            bus_.signal(kItemPath, kItem, "NewToolTip");
        }
    }

    // ── the menu ────────────────────────────────────────────────────────

    struct Entry {
        int         id = 0, parent = 0;
        std::string label;             // empty: a line between groups
        std::string where;             // the window goes there
        bool        enabled = true, opens = false;
        const char* toggle = nullptr;  // "checkmark" or "radio"
        bool        on = false;
        friend bool operator==(const Entry&, const Entry&) = default;
    };
    enum : int { kOpen = 100, kTerminal, kStyles, kLogin, kQuit, kStyle0 = 120, kApp0 = 40, kLine0 = 200 };

    void rebuild() {
        std::vector<Entry> all;
        int line = kLine0;
        const auto rule = [&] { all.push_back({.id = line++}); };
        const auto go = [&](int id, std::string label, std::string where) { all.push_back({.id = id, .label = std::move(label), .where = std::move(where)}); };

        go(1, seen_.verdict.headline.empty() ? "Looking\u2026" : seen_.verdict.headline, "findings");
        rule();
        go(2, "CPU  " + percent(cpu_) + (seen_.cpu.temp_c > 0 ? "  \u00b7  " + std::to_string(std::lround(seen_.cpu.temp_c)) + " \u00b0C" : ""), "cpu");
        go(3, "Memory  " + percent(mem_) + "  \u00b7  " + humanize_bytes(seen_.mem.used) + " of " + humanize_bytes(seen_.mem.total), "memory");
        // read when the menu opens; the line is there before the figure is, so that nothing moves under the pointer
        if (const auto& g = sampler_.gpus(); !g.empty() && g.front().usage_known) go(4, "Graphics" + (Clock::now() - gpu_at_ < 30s ? "  " + percent(g.front().usage.v) : ""), "graphics");
        for (const auto& d : seen_.disks) if (d.mount == "/") { go(5, "Disk  " + percent(d.usage().v) + "  \u00b7  " + humanize_bytes(Bytes{d.total.value - std::min(d.total.value, d.used.value)}) + " free", "disks"); break; }
        go(6, "Network  \u2193 " + rate(rx_) + "  \u2191 " + rate(tx_), "network");
        if (seen_.battery.present) go(7, "Battery  " + std::to_string(seen_.battery.percent) + "%", "sensors");
        rule();
        for (int i = 0; i < std::min<int>(5, static_cast<int>(apps_.size())); ++i) {
            const auto& a = apps_[static_cast<std::size_t>(i)];
            go(kApp0 + i, a.name + "  " + std::to_string(std::lround(a.cpu)) + "%  \u00b7  " + humanize_bytes(Bytes{a.mem}), "app:" + std::to_string(a.pid));
        }
        go(kApp0 + 9, "Show all apps", "all-apps");
        rule();
#if RB_HAS_GUI
        go(kOpen, "Open Rockbottom", "");
#endif
        all.push_back({.id = kTerminal, .label = "Open in Terminal"});
        rule();
        all.push_back({.id = kStyles, .label = "Icon", .opens = true});
        for (int i = 0; i < kIconStyles; ++i) all.push_back({.id = kStyle0 + i, .parent = kStyles, .label = kIconStyleNames[i], .toggle = "radio", .on = static_cast<int>(style_) == i});
        all.push_back({.id = kLogin, .label = "Start at Login", .toggle = "checkmark", .on = login_});
        rule();
        all.push_back({.id = kQuit, .label = "Quit Rockbottom"});
        if (all == menu_) return;
        menu_ = std::move(all);
        dbus::Writer w;
        w.u32(++revision_);
        w.i32(0);
        bus_.signal(kMenuPath, kMenu, "LayoutUpdated", "ui", std::move(w.out));
    }

    /// Up to date, if not at once then in a moment.
    void menu_opens() {
        full_due_ = {};
        if (Clock::now() - gpu_at_ < 1s) return;   // said twice, or by another bar
        sampler_.ask_gpu();
        gpu_asked_ = true;
    }
    void chosen(int id) {
        if (id == kQuit) {   // both of them, as the menu says
            if (const int pid = freedesktop::lock_holder(freedesktop::kWindowLock); pid > 1) (void)::kill(pid, SIGTERM);
            quit_ = true;
        } else if (id == kTerminal) (void)freedesktop::open_terminal();
        else if (id == kLogin) { (void)freedesktop::start_at_login(!login_); login_ = freedesktop::starts_at_login(); rebuild(); }
        else if (id >= kStyle0 && id < kStyle0 + kIconStyles) { style_ = static_cast<IconStyle>(id - kStyle0); save_style(style_); redraw(); rebuild(); }
        else for (const auto& e : menu_) if (e.id == id && !e.label.empty()) return open(e.where);
    }
    void open(const std::string& where) { (void)freedesktop::open_window_or_terminal(where, std::exchange(token_, {})); }

    /// Beside the pointer, which is on the icon. It is told of the last minute,
    /// and asks for the last hour itself.
    void open_panel() {
        if (!freedesktop::can_show()) { (void)freedesktop::open_terminal(); return; }
        std::string recent = "--recent=";
        for (const float x : history_) recent += std::to_string(std::lround(x * 100)) + ",";
        const std::string token = std::exchange(token_, {});   // for the window, if that is where it leads
        if (!token.empty()) ::setenv("XDG_ACTIVATION_TOKEN", token.c_str(), 1);
        (void)freedesktop::spawn_detached(freedesktop::exe_path(), {"--tray-panel", recent});
        if (!token.empty()) ::unsetenv("XDG_ACTIVATION_TOKEN");
    }

    // ── the bus ─────────────────────────────────────────────────────────

    void enlist() {
        dbus::Message m = dbus::to(kWatcher, "/StatusNotifierWatcher", kWatcher, "RegisterStatusNotifierItem");
        m.signature = "s";
        dbus::Writer w;
        w.str(bus_.name());
        m.body = std::move(w.out);
        const auto got = bus_.call(std::move(m));
        listed_ = got && got->type == dbus::Message::Return;
        if (!listed_) alone_since_ = Clock::now();
    }

    static void pixmaps(dbus::Writer& w, std::string_view icon) {
        w.array(8, [&] {
            for (const int size : {22, 44}) {
                const auto n = static_cast<std::size_t>(size * size * 4);
                if (icon.size() < n) return;
                w.pad(8);
                w.i32(size);
                w.i32(size);
                w.bytes(icon.substr(0, n));
                icon.remove_prefix(n);
            }
        });
    }
    static constexpr const char* kItemProps[] = {"Category", "Id", "Title", "Status", "WindowId", "IconName", "IconPixmap", "AttentionIconName", "AttentionIconPixmap", "ToolTip", "ItemIsMenu", "Menu"};
    bool item_property(dbus::Writer& w, std::string_view name) const {
        if (name == "Category") w.v_str("Hardware");
        else if (name == "Id") w.v_str(kAppId);
        else if (name == "Title") w.v_str("Rockbottom");
        else if (name == "Status") w.v_str(status());
        else if (name == "WindowId") w.v_i32(0);
        else if (name == "IconName" || name == "AttentionIconName") w.v_str("");
        else if (name == "IconPixmap" || name == "AttentionIconPixmap") { w.sig("a(iiay)"); pixmaps(w, icon_); }
        else if (name == "ToolTip") {
            w.sig("(sa(iiay)ss)");
            w.pad(8);
            w.str("");
            pixmaps(w, {});
            w.str(seen_.verdict.headline.empty() ? "Rockbottom" : seen_.verdict.headline);
            w.str(tip_);
        }
        else if (name == "ItemIsMenu") w.v_bool(false);
        else if (name == "Menu") w.v_path(kMenuPath);
        else return false;
        return true;
    }
    static constexpr const char* kMenuProps[] = {"Version", "TextDirection", "Status", "IconThemePath"};
    static bool menu_property(dbus::Writer& w, std::string_view name) {
        if (name == "Version") w.v_u32(3);
        else if (name == "TextDirection") w.v_str("ltr");
        else if (name == "Status") w.v_str("normal");
        else if (name == "IconThemePath") { w.sig("as"); w.array(4, [] {}); }
        else return false;
        return true;
    }

    static void entry_properties(dbus::Writer& w, const Entry& e) {
        w.array(8, [&] {
            if (e.label.empty() && e.id != 0) { w.entry("type", [&] { w.v_str("separator"); }); return; }
            if (e.id != 0) {
                std::string label;   // a single _ marks the key that chooses it
                for (const char c : e.label) { label += c; if (c == '_') label += '_'; }
                w.entry("label", [&] { w.v_str(label); });
                w.entry("enabled", [&] { w.v_bool(e.enabled); });
            }
            if (e.opens || e.id == 0) w.entry("children-display", [&] { w.v_str("submenu"); });
            if (e.toggle) {
                w.entry("toggle-type", [&] { w.v_str(e.toggle); });
                w.entry("toggle-state", [&] { w.v_i32(e.on ? 1 : 0); });
            }
        });
    }
    /// (ia{sv}av): an entry, and what is under it.
    void layout(dbus::Writer& w, const Entry& e, int depth) const {
        w.pad(8);
        w.i32(e.id);
        entry_properties(w, e);
        w.array(1, [&] {
            if (depth == 0) return;
            for (const Entry& c : menu_) {
                if (c.parent != e.id) continue;
                w.sig("(ia{sv}av)");
                layout(w, c, depth - 1);
            }
        });
    }
    const Entry* find(int id) const {
        static const Entry root{};
        if (id == 0) return &root;
        for (const Entry& e : menu_) if (e.id == id) return &e;
        return nullptr;
    }

    void answer(const dbus::Message& m) {
        if (m.type == dbus::Message::Signal) {
            if (!m.is("org.freedesktop.DBus", "NameOwnerChanged") || m.sender != "org.freedesktop.DBus") return;
            dbus::Reader r(m.body);
            (void)r.str(); (void)r.str();
            if (r.str().empty()) { listed_ = false; alone_since_ = Clock::now(); }
            else enlist();
            return;
        }
        if (m.type != dbus::Message::Call) return;
        const bool menu = m.path == kMenuPath, item = m.path == kItemPath;
        dbus::Reader r(m.body);
        dbus::Writer w;
        if (m.interface == kProps && (menu || item)) return properties(m, menu);
        if (m.is("org.freedesktop.DBus.Peer", "Ping")) return bus_.reply(m);
        if (m.is("org.freedesktop.DBus.Introspectable", "Introspect")) {
            w.str(introspection(m.path));
            return bus_.reply(m, "s", std::move(w.out));
        }
        if (item && m.interface == kItem) {
            if (m.member == "ProvideXdgActivationToken") { token_ = r.str(); return bus_.reply(m); }
            bus_.reply(m);   // first: opening a window takes a moment
#if RB_HAS_GUI
            if (m.member == "Activate") {
                if (Clock::now() - std::exchange(clicked_at_, Clock::now()) > 400ms) open_panel();   // a double click is one
                full_due_ = {};   // so that icon and panel agree
            }
            else if (m.member == "SecondaryActivate") open("");
#else
            if (m.member == "Activate" || m.member == "SecondaryActivate") (void)freedesktop::open_terminal();
#endif
            return;
        }
        if (menu && m.interface == kMenu) {
            if (m.member == "GetLayout") {
                const int id = r.i32(), depth = r.i32();
                const Entry* e = find(id);
                if (!e) return bus_.refuse(m, "org.freedesktop.DBus.Error.InvalidArgs", "no such entry");
                w.u32(revision_);
                layout(w, *e, depth < 0 ? 8 : std::min(depth, 8));
                return bus_.reply(m, "u(ia{sv}av)", std::move(w.out));
            }
            if (m.member == "GetGroupProperties") {
                std::vector<int> ids;
                r.array(4, [&] { ids.push_back(r.i32()); });
                w.array(8, [&] {
                    const auto give = [&](const Entry& e) {
                        if (!ids.empty() && std::find(ids.begin(), ids.end(), e.id) == ids.end()) return;
                        w.pad(8);
                        w.i32(e.id);
                        entry_properties(w, e);
                    };
                    give(*find(0));
                    for (const Entry& e : menu_) give(e);
                });
                return bus_.reply(m, "a(ia{sv})", std::move(w.out));
            }
            if (m.member == "Event") {
                const int id = r.i32();
                const std::string what = r.str();
                bus_.reply(m);
                if (r.ok() && what == "clicked") chosen(id);
                else if (r.ok() && what == "opened" && id == 0) menu_opens();
                return;
            }
            if (m.member == "EventGroup") {
                std::vector<int> clicked;
                r.array(8, [&] {
                    r.pad(8);
                    const int id = r.i32();
                    if (r.str() == "clicked") clicked.push_back(id);
                    std::string_view v = "v";
                    r.skip(v);
                    (void)r.u32();
                });
                w.array(4, [] {});
                bus_.reply(m, "ai", std::move(w.out));
                if (r.ok()) for (const int id : clicked) chosen(id);
                return;
            }
            if (m.member == "AboutToShow") {
                menu_opens();
                w.boolean(false);
                return bus_.reply(m, "b", std::move(w.out));
            }
            if (m.member == "AboutToShowGroup") {
                menu_opens();
                w.array(4, [] {});
                w.array(4, [] {});
                return bus_.reply(m, "aiai", std::move(w.out));
            }
        }
        bus_.refuse(m, "org.freedesktop.DBus.Error.UnknownMethod", "rockbottom has no such method");
    }

    void properties(const dbus::Message& m, bool menu) {
        dbus::Reader r(m.body);
        dbus::Writer w;
        (void)r.str();
        const auto one = [&](std::string_view name) { return menu ? menu_property(w, name) : item_property(w, name); };
        if (m.member == "Get") {
            if (one(r.str())) return bus_.reply(m, "v", std::move(w.out));
            return bus_.refuse(m, "org.freedesktop.DBus.Error.UnknownProperty", "rockbottom has no such property");
        }
        if (m.member != "GetAll") return bus_.refuse(m, "org.freedesktop.DBus.Error.PropertyReadOnly", "these are for reading");
        w.array(8, [&] {
            const auto put = [&](const char* name) { w.entry(name, [&] { (void)one(name); }); };
            if (menu) for (const char* n : kMenuProps) put(n);
            else for (const char* n : kItemProps) put(n);
        });
        bus_.reply(m, "a{sv}", std::move(w.out));
    }

    static std::string introspection(std::string_view path) {
        std::string x = "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n<node>\n";
        if (path == "/") x += "<node name=\"StatusNotifierItem\"/><node name=\"MenuBar\"/>\n";
        else if (path == kItemPath) x +=
            "<interface name=\"org.kde.StatusNotifierItem\">"
            "<property name=\"Category\" type=\"s\" access=\"read\"/><property name=\"Id\" type=\"s\" access=\"read\"/><property name=\"Title\" type=\"s\" access=\"read\"/>"
            "<property name=\"Status\" type=\"s\" access=\"read\"/><property name=\"WindowId\" type=\"i\" access=\"read\"/><property name=\"IconName\" type=\"s\" access=\"read\"/>"
            "<property name=\"IconPixmap\" type=\"a(iiay)\" access=\"read\"/><property name=\"AttentionIconName\" type=\"s\" access=\"read\"/><property name=\"AttentionIconPixmap\" type=\"a(iiay)\" access=\"read\"/><property name=\"ToolTip\" type=\"(sa(iiay)ss)\" access=\"read\"/>"
            "<property name=\"ItemIsMenu\" type=\"b\" access=\"read\"/><property name=\"Menu\" type=\"o\" access=\"read\"/>"
            "<method name=\"Activate\"><arg type=\"i\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/></method>"
            "<method name=\"SecondaryActivate\"><arg type=\"i\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/></method>"
            "<method name=\"ContextMenu\"><arg type=\"i\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/></method>"
            "<method name=\"Scroll\"><arg type=\"i\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/></method>"
            "<method name=\"ProvideXdgActivationToken\"><arg type=\"s\" direction=\"in\"/></method>"
            "<signal name=\"NewIcon\"/><signal name=\"NewAttentionIcon\"/><signal name=\"NewStatus\"><arg type=\"s\"/></signal><signal name=\"NewToolTip\"/></interface>\n";
        else if (path == kMenuPath) x +=
            "<interface name=\"com.canonical.dbusmenu\"><property name=\"Version\" type=\"u\" access=\"read\"/><property name=\"Status\" type=\"s\" access=\"read\"/>"
            "<property name=\"TextDirection\" type=\"s\" access=\"read\"/><property name=\"IconThemePath\" type=\"as\" access=\"read\"/>"
            "<method name=\"GetLayout\"><arg type=\"i\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/><arg type=\"as\" direction=\"in\"/><arg type=\"u\" direction=\"out\"/><arg type=\"(ia{sv}av)\" direction=\"out\"/></method>"
            "<method name=\"GetGroupProperties\"><arg type=\"ai\" direction=\"in\"/><arg type=\"as\" direction=\"in\"/><arg type=\"a(ia{sv})\" direction=\"out\"/></method>"
            "<method name=\"Event\"><arg type=\"i\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"v\" direction=\"in\"/><arg type=\"u\" direction=\"in\"/></method>"
            "<method name=\"EventGroup\"><arg type=\"a(isvu)\" direction=\"in\"/><arg type=\"ai\" direction=\"out\"/></method>"
            "<method name=\"AboutToShow\"><arg type=\"i\" direction=\"in\"/><arg type=\"b\" direction=\"out\"/></method>"
            "<method name=\"AboutToShowGroup\"><arg type=\"ai\" direction=\"in\"/><arg type=\"ai\" direction=\"out\"/><arg type=\"ai\" direction=\"out\"/></method>"
            "<signal name=\"LayoutUpdated\"><arg type=\"u\"/><arg type=\"i\"/></signal></interface>\n";
        return x + "</node>\n";
    }

    dbus::Bus          bus_;
    Sampler            sampler_;
    Snapshot           seen_;          // the last full sample
    std::vector<model::AppUse> apps_;
    std::vector<float> history_;
    std::vector<Entry> menu_;
    std::string        icon_, tip_, token_;
    std::uint32_t      revision_ = 0;
    IconStyle          style_ = IconStyle::History;
    double             cpu_ = 0, mem_ = 0, cpu_then_ = 0, busy_ = 0, span_ = 0, rx_ = 0, tx_ = 0;
    bool               login_ = false, gpu_asked_ = true, listed_ = false, jumped_ = false, quit_ = false, urgent_ = false;
    Clock::time_point  at_{}, gpu_at_{}, full_due_{}, alone_since_ = Clock::now(), calm_at_ = Clock::now(), clicked_at_{};
};

/// Whether anything here shows tray icons.
bool has_tray(dbus::Bus& bus) {
    dbus::Message m = dbus::to("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner");
    m.signature = "s";
    dbus::Writer w;
    w.str(kWatcher);
    m.body = std::move(w.out);
    const auto got = bus.call(std::move(m));
    return got && got->type == dbus::Message::Return && dbus::Reader(got->body).boolean();
}

/// Start the companion and wait until it is up, so that an rb right after this
/// one finds it. 0, or an errno.
int bring_up() {
    int pid = 0;
    if (const int err = freedesktop::spawn_detached(freedesktop::exe_path(), {"--tray-host"}, &pid)) return err;
    for (int i = 0; i < 200; ++i) {
        if (freedesktop::lock_holder(freedesktop::kTrayLock)) return 0;
        if (int status = 0; ::waitpid(pid, &status, WNOHANG) == pid) return ECHILD;
        std::this_thread::sleep_for(10ms);
    }
    return ETIMEDOUT;
}

}  // namespace

int start() {
    if (freedesktop::lock_holder(freedesktop::kTrayLock)) { std::puts("rockbottom is in the tray already"); return 0; }
    dbus::Bus bus;
    if (!bus.open()) { std::fputs("rb: no session bus, so no tray\n", stderr); return 1; }
    if (!has_tray(bus)) {
        std::fputs("rb: nothing here shows tray icons. A bar with a tray does (waybar, KDE's panel);\n"
                   "    GNOME needs the AppIndicator extension.\n", stderr);
        return 1;
    }
    if (const int err = bring_up()) {
        std::fprintf(stderr, "rb: couldn't start the tray icon (%s)\n", std::strerror(err));
        return 1;
    }
    std::puts("rockbottom is in the tray");
    return 0;
}

bool start_first() {
    if (freedesktop::lock_holder(freedesktop::kTrayLock) || freedesktop::lock_holder(freedesktop::kWindowLock)) return false;
    dbus::Bus bus;
    if (!bus.open() || !has_tray(bus) || bring_up() != 0) return false;
    std::puts("rockbottom is in the tray. rb again opens the window, rb --tui the terminal version.");
    return true;
}

int host() {
    if (!freedesktop::hold_lock(freedesktop::kTrayLock)) return 0;
    return Item().run();
}

}  // namespace rockbottom::tray
