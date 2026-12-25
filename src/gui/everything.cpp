// gui/everything.cpp — see everything.hpp.

#include "everything.hpp"
#include "kit.hpp"

#include <mayag/widget/text_field.hpp>

#include <numeric>

namespace rockbottom::gui {

namespace {

/// What a row's level is a level of, which gives it its colour.
enum class Hue { Cpu, Memory, Disk, Net, Gpu, Heat, Plain };

struct Column {
    const char* name;
    float       width;                 // the first one gets what is left
    Hue         hue = Hue::Plain;      // of its level, when sorted by
    bool        text = false;          // sorted by its words, read from the left
};
struct Cell {
    std::string says;
    double      key = 0;               // what it is sorted by, unless by its words
    float       level = 0;             // 0..1, how much of a tint it gets
    bool        alarm = false;
};
struct Row {
    std::string       name, note;
    std::vector<Cell> cells;           // the columns after the first
    int               pid = 0;         // pressing it opens this process,
    int               page = -1;       // or this page,
    std::string       user;            // or this user;
    std::string       copy;            // or copies this
    bool              app = false;     // `pid` stands for its whole app
    char              state = 0;
};
struct Table {
    std::string         title;
    const char*         one = "";
    const char*         many = "";
    const char*         empty = "Nothing right now";
    std::vector<Column> cols;
    std::vector<Row>    rows;
    int                 sort = 1;      // the column it opens sorted by
};

std::string lower_state(std::string s) {
    if (s.empty()) return "open";
    for (char& c : s) c = c == '_' ? ' ' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

struct Everything : Kit {
    // ── what there is ───────────────────────────────────────────────────

    static std::string noted(const ProcInfo& p) {
        if (!model::tells_more(p)) return {};
        const std::string file(model::subject_of(p.cmd));
        return file.empty() ? p.cmd : file + "   " + p.cmd;
    }
    static void add_process(Table& t, const Snapshot& s, const ProcInfo& p) {
        const double io = p.io_read.per_sec + p.io_write.per_sec;
        t.rows.push_back({p.name, noted(p),
                          {{ui::fmt::fixed1(p.cpu), p.cpu, static_cast<float>(p.cpu / 100.0), p.cpu >= 90},
                           {humanize_bytes(p.rss), static_cast<double>(p.rss.value), static_cast<float>(p.mem_share.v * 4.0)},
                           {io > 512 ? humanize_rate(ByteRate{io}) : "\u00b7", io, static_cast<float>(io / 50e6)},
                           {std::to_string(p.pid), static_cast<double>(p.pid)}, {p.user, 0}, {std::to_string(p.threads), static_cast<double>(p.threads)}},
                          p.pid, -1, {}, {}, false, p.state});
        (void)s;
    }
    static std::vector<Column> process_columns() {
        return {{"NAME", 0, Hue::Plain, true}, {"CPU %", 62, Hue::Cpu}, {"MEMORY", 72, Hue::Memory}, {os::kWindows ? "I/O" : "DISK", 76, Hue::Disk}, {"PID", 56}, {"USER", 84, Hue::Plain, true}, {"THREADS", 64}};
    }

    static Table processes(const Model& m) {
        const Snapshot& s = m.snap;
        Table t{"Every process", "process", "processes", "Nothing matches", process_columns(), {}, m.all == All::Memory ? 2 : m.all == All::Disk ? 3 : 1};
        std::vector<int> only;
        if (m.all == All::Family) {
            only = ui::plan_subtree(s.procs, m.all_pid);
            const ProcInfo* p = find(m, m.all_pid);
            t.title = p ? p->name + " and everything it started" : "It has exited";
        }
        if (m.all == All::User) t.title = "Everything " + m.all_user + " is running";
        for (const auto& p : s.procs) {
            if (p.pid <= 0) continue;
            if (m.all == All::Family && std::find(only.begin(), only.end(), p.pid) == only.end()) continue;
            if (m.all == All::User && (p.user.empty() ? "?" : p.user) != m.all_user) continue;
            add_process(t, s, p);
        }
        return t;
    }

    static Table apps(const Model& m) {
        Table t{"Every app", "app", "apps", "Nothing matches", {{"APP", 0, Hue::Plain, true}, {"CPU %", 62, Hue::Cpu}, {"MEMORY", 72, Hue::Memory}, {"PROCESSES", 84}}, {}, m.map_by_memory ? 2 : 1};
        const auto total = static_cast<double>(std::max<std::uint64_t>(1, m.snap.mem.total.value));
        for (const auto& a : m.apps)
            t.rows.push_back({a.name, "", {{ui::fmt::fixed1(a.cpu), a.cpu, static_cast<float>(a.cpu / 100.0), a.cpu >= 90}, {humanize_bytes(a.mem), static_cast<double>(a.mem), static_cast<float>(static_cast<double>(a.mem) / total * 4.0)},
                                           {std::to_string(a.procs), static_cast<double>(a.procs)}}, a.pid, -1, {}, {}, true});
        return t;
    }

    static Table connections(const Model& m) {
        const ProcInfo* whose = m.all_pid ? find(m, m.all_pid) : nullptr;
        Table t{whose ? "Connections of " + whose->name : "Every connection", "connection", "connections", "No connections rb may see",
                {{"PROCESS", 0, Hue::Plain, true}, {"REMOTE", 190, Hue::Plain, true}, {"STATE", 100, Hue::Plain, true}, {"LOCAL", 190, Hue::Plain, true}, {"PROTOCOL", 76, Hue::Plain, true}}, {}, 0};
        for (const auto& c : m.snap.connections) {
            if (c.state == "LISTEN" || c.raddr.empty() || (m.all_pid && c.pid != m.all_pid)) continue;
            // one process's list is for its addresses, everyone's for who it is
            t.rows.push_back({c.pname.empty() ? "Owner not known" : c.pname, "", {{c.raddr}, {lower_state(c.state)}, {c.laddr}, {c.proto}}, m.all_pid ? 0 : c.pid, -1, {}, c.raddr, false, c.state == "ESTABLISHED" ? 'R' : 'S'});
        }
        std::stable_partition(t.rows.begin(), t.rows.end(), [](const Row& r) { return r.state == 'R'; });   // sorting keeps this among equals
        return t;
    }

    static Table ports(const Model& m) {
        Table t{"Every open port", "port", "ports", "No open ports found", {{"PROCESS", 0, Hue::Plain, true}, {"PORT", 72}, {"USER", 100, Hue::Plain, true}, {"PID", 60}}, {}, 1};
        for (const auto& p : m.snap.procs)
            for (const auto port : p.ports)
                t.rows.push_back({p.name, noted(p), {{std::to_string(port), static_cast<double>(port)}, {p.user}, {std::to_string(p.pid), static_cast<double>(p.pid)}}, p.pid, -1, {}, {}, false, p.state});
        return t;
    }

    static Table interfaces(const Model& m) {
        Table t{"Every network interface", "interface", "interfaces", "None found",
                {{"NAME", 0, Hue::Plain, true}, {"DOWN", 80, Hue::Net}, {"UP", 80, Hue::Net}, {"RECEIVED", 80}, {"SENT", 80}, {"ERRORS", 64}}, {}, 3};
        for (const auto& n : m.snap.nets)
            t.rows.push_back({n.name, n.ip4.empty() ? (n.up ? "up" : "down") : n.ip4,
                              {{humanize_rate(n.rx), n.rx.per_sec, static_cast<float>(n.rx.per_sec / 10e6)}, {humanize_rate(n.tx), n.tx.per_sec, static_cast<float>(n.tx.per_sec / 10e6)},
                               {humanize_bytes(n.rx_total), static_cast<double>(n.rx_total.value)}, {humanize_bytes(n.tx_total), static_cast<double>(n.tx_total.value)},
                               {std::to_string(n.rx_errs + n.tx_errs), static_cast<double>(n.rx_errs + n.tx_errs), 0, n.err_ps > 0}},
                              0, -1, {}, n.ip4.empty() ? n.name : n.ip4, false, n.up ? 'R' : 'S'});
        return t;
    }

    static Table drives(const Model& m) {
        Table t{"Every drive", "drive", "drives", "None found", {{"DRIVE", 0, Hue::Plain, true}, {"BUSY", 62, Hue::Disk}, {"READ", 80}, {"WRITE", 80}, {"RESPONSE", 80}}, {}, 1};
        for (const auto& d : m.snap.drives)
            t.rows.push_back({d.name, "", {{ui::fmt::pct(d.busy), d.busy, static_cast<float>(d.busy)}, {humanize_rate(d.read), d.read.per_sec}, {humanize_rate(d.write), d.write.per_sec},
                                           {model::latency_text(d.worst_lat_ms()), d.worst_lat_ms(), 0, d.worst_lat_ms() > 50}}, 0, -1, {}, d.name});
        return t;
    }

    static Table sensors(const Model& m) {
        Table t{"Every sensor", "sensor", "sensors", "No temperature sensors readable", {{"SENSOR", 0, Hue::Plain, true}, {"NOW", 72, Hue::Heat}, {"LIMIT", 72}, {"OF LIMIT", 76, Hue::Heat}}, {}, 3};
        for (const auto& x : m.snap.sensors) {
            if (x.temp_c <= 0) continue;
            const float heat = model::sensor_heat(x), limit = model::sensor_ceiling(x);
            t.rows.push_back({model::sensor_name(x), model::sensor_name(x) == x.label ? "" : x.label, {{degrees(x.temp_c), static_cast<double>(x.temp_c), heat, heat > 0.92f}, {degrees(limit), static_cast<double>(limit)}, {ui::fmt::pct(static_cast<double>(heat)), static_cast<double>(heat), heat, heat > 0.92f}},
                              0, -1, {}, x.label + " " + degrees(x.temp_c)});
        }
        return t;
    }

    static Table gpu(const Model& m) {
        Table t{"Everything using the GPU", "process", "processes", "Nobody is using it", {{"PROCESS", 0, Hue::Plain, true}, {"MEMORY", 80, Hue::Memory}, {"LOAD", 72, Hue::Gpu}, {"PID", 60}}, {}, 1};
        for (const auto& g : m.snap.gpus)
            for (const auto& p : g.procs)
                t.rows.push_back({p.name, m.snap.gpus.size() > 1 ? g.name : "",
                                  {{p.mem.value ? humanize_bytes(p.mem) : "\u2013", static_cast<double>(p.mem.value), g.mem_total.value ? static_cast<float>(static_cast<double>(p.mem.value) / static_cast<double>(g.mem_total.value) * 4) : 0.0f},
                                   {p.has_util ? ui::fmt::pct(p.sm.v) : "\u2013", p.has_util ? p.sm.v : -1.0, static_cast<float>(p.sm.v)}, {std::to_string(p.pid), static_cast<double>(p.pid)}}, p.pid});
        return t;
    }

    static Table users(const Model& m) {
        const Snapshot& s = m.snap;
        Table t{"Every user", "user", "users", "Looking\u2026", {{"USER", 0, Hue::Plain, true}, {"CPU %", 62, Hue::Cpu}, {"MEMORY", 72, Hue::Memory}, {"PROCESSES", 84}, {"HOME", 80, Hue::Disk}}, {}, 1};
        for (const auto& u : ui::user_stats(s.procs, s.mem.total.value, m.user_sort, &s.accounts, &s.sessions, true, ui::home_fs_size(s.disks, s.accounts)))
            t.rows.push_back({u.user, u.gecos.empty() ? (u.system ? "system account" : "") : u.gecos,
                              {{ui::fmt::fixed1(u.cpu), u.cpu, static_cast<float>(u.cpu / 100.0)}, {humanize_bytes(u.rss), static_cast<double>(u.rss), static_cast<float>(static_cast<double>(u.rss) / static_cast<double>(std::max<std::uint64_t>(1, s.mem.total.value)))},
                               {std::to_string(u.procs), static_cast<double>(u.procs)}, {u.disk_known ? humanize_bytes(u.disk_bytes) : "\u2013", u.disk_known ? static_cast<double>(u.disk_bytes) : -1.0}},
                              0, -1, u.user});
        return t;
    }

    static Table findings(const Model& m) {
        const Snapshot& s = m.snap;
        Table t{"How this machine is doing", "finding", "findings", "Still looking\u2026", {{"FINDING", 0, Hue::Plain, true}, {"ABOUT", 90, Hue::Plain, true}, {"MATTERS", 80, Hue::Heat}}, {}, 2};
        const auto from = [&](const model::Readings& all, const char* about, Page p) {
            static constexpr const char* kSays[] = {"fine", "busy", "watch it", "act now"};
            for (const auto& r : all) {
                const int level = std::clamp(static_cast<int>(r.level), 0, 3);
                t.rows.push_back({r.text, r.detail, {{about}, {kSays[level], static_cast<double>(level), static_cast<float>(level) / 3.0f, level == 3}}, 0, static_cast<int>(p), {}, {}, false, level == 0 ? 'R' : level == 3 ? 'D' : level == 2 ? 'T' : 'S'});
            }
        };
        std::vector<float> both(m.rx.v.size());
        for (std::size_t i = 0; i < both.size(); ++i) both[i] = m.rx.v[i] + m.tx.v[i];
        from(model::read_cpu(s), "CPU", Page::Cpu);
        from(model::read_memory(s), "Memory", Page::Memory);
        from(model::read_disk(s), "Disks", Page::Disks);
        from(model::read_network(s, both), "Network", Page::Network);
        if (!s.gpus.empty()) from(model::read_gpu(s), "Graphics", Page::Graphics);
        from(model::read_sensors(s), "Sensors", Page::Sensors);
        return t;
    }

    static Table table_of(const Model& m) {
        switch (m.all) {
            case All::Apps:        return apps(m);
            case All::Connections: return connections(m);
            case All::Ports:       return ports(m);
            case All::Interfaces:  return interfaces(m);
            case All::Drives:      return drives(m);
            case All::Sensors:     return sensors(m);
            case All::Gpu:         return gpu(m);
            case All::Users:       return users(m);
            case All::Findings:    return findings(m);
            default:               return processes(m);
        }
    }

    // ── searched and sorted ─────────────────────────────────────────────

    static bool is_processes(All a) { return a == All::Cpu || a == All::Memory || a == All::Disk || a == All::User || a == All::Family; }

    /// The rows to show, as indices, by the column chosen.
    static std::vector<std::size_t> pick(const Model& m, const Table& t) {
        std::vector<std::size_t> out;
        const std::string& q = m.all_query.text;
        // processes are found with the same words as on their page: cpu:>5, user:me, !not
        std::set<int> hits;
        if (!q.empty() && is_processes(m.all))
            for (const ProcInfo* p : ui::order_procs(m.snap.procs, q, SortKey::Pid, false, false, {}).procs) hits.insert(p->pid);
        for (std::size_t i = 0; i < t.rows.size(); ++i) {
            const Row& r = t.rows[i];
            bool hit = q.empty();
            if (!hit && is_processes(m.all)) hit = hits.contains(r.pid);
            else if (!hit) {
                hit = ui::query_detail::contains_ci(r.name, q) || ui::query_detail::contains_ci(r.note, q);
                for (const Cell& c : r.cells) hit = hit || ui::query_detail::contains_ci(c.says, q);
            }
            if (hit) out.push_back(i);
        }
        const auto by = static_cast<std::size_t>(sorted_by(m, t));
        const bool words = t.cols[by].text;
        std::stable_sort(out.begin(), out.end(), [&](std::size_t a, std::size_t b) {
            const Row &x = t.rows[a], &y = t.rows[b];
            if (words) {
                const std::string &p = by ? x.cells[by - 1].says : x.name, &r = by ? y.cells[by - 1].says : y.name;
                const auto less = [](char u, char v) { return std::tolower(static_cast<unsigned char>(u)) < std::tolower(static_cast<unsigned char>(v)); };
                const bool lt = std::lexicographical_compare(p.begin(), p.end(), r.begin(), r.end(), less), gt = std::lexicographical_compare(r.begin(), r.end(), p.begin(), p.end(), less);
                return m.all_desc ? lt : gt;   // A to Z is what a first press on words means
            }
            const double p = x.cells[by - 1].key, r = y.cells[by - 1].key;
            return m.all_desc ? p > r : p < r;
        });
        return out;
    }
    static int sorted_by(const Model& m, const Table& t) { return m.all_sort >= 0 && m.all_sort < static_cast<int>(t.cols.size()) ? m.all_sort : t.sort; }

    static void press(Model& m, const Row& r) {
        if (r.pid > 0) {
            if (r.app) open_app(m, r.pid);
            else open(m, r.pid, m.all == All::Connections || m.all == All::Ports ? Tab::Network : Tab::Overview);
        } else if (r.page >= 0) go(m, static_cast<Page>(r.page));
        else if (!r.user.empty()) { const std::string who = r.user; go(m, Page::Users); m.user = who; }
    }

    // ── drawn ───────────────────────────────────────────────────────────

    static constexpr float kHead = 24;

    /// The columns there is room for: from the first on, and always the one
    /// it is sorted by.
    static std::vector<std::size_t> fitting(const Table& t, float w, std::size_t sorted) {
        std::vector<std::size_t> out = {0};
        float left = w - 20 - std::min(210.0f, w * 0.42f);
        if (sorted) left -= t.cols[sorted].width + 12;
        for (std::size_t i = 1; i < t.cols.size(); ++i) {
            if (i == sorted) { out.push_back(i); continue; }
            if (t.cols[i].width + 12 > left) { left = -1; continue; }
            left -= t.cols[i].width + 12;
            out.push_back(i);
        }
        return out;
    }

    static Node sheet_of_all(const Model& m) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const auto tone_of = [&](Hue x) {
            return x == Hue::Cpu ? hue.cpu : x == Hue::Memory ? hue.mem : x == Hue::Disk ? hue.disk : x == Hue::Net ? hue.rx : x == Hue::Gpu ? hue.gpu : x == Hue::Heat ? t.warning : t.accent;
        };
        const Table table = table_of(m);
        const auto shown = pick(m, table);
        const Vec2 room = window();
        const float edge = room.x < 600 ? 14 : 20, w = std::min(room.x - 24, 920.0f), iw = w - 2 * edge;
        // as high as the whole list needs, so searching doesn't make it jump
        const float chrome = 2 * edge + 46 + 34 + kHead + 22 + 4 * 10, tall = std::min(room.y - 24, std::max(chrome + kRow * std::max<float>(5, static_cast<float>(table.rows.size())), 300.0f));
        const auto by = static_cast<std::size_t>(sorted_by(m, table));
        const float rw = iw - bar_room();
        const auto cols = fitting(table, rw, by);

        std::vector<Node> heads;
        for (const std::size_t i : cols) {
            const Column& c = table.cols[i];
            const bool on = i == by, up = c.text == m.all_desc;
            auto label = h(text_owned(std::string(c.name) + (on ? (up ? " \u2191" : " \u2193") : "")) | font(t.type(Tier::fine)) | semibold | fg(on ? t.readable(t.accent) : t.text_secondary)
                           | text_align(c.text ? TextAlign::left : TextAlign::right) | width(pct(100)));
            auto sized = i ? (std::move(label) | width(c.width) | shrink(0)).build() : (std::move(label) | pad(0, 0, 0, 14) | grow(1) | min_size(0, 0)).build();
            heads.push_back((node(std::move(sized)) | pointer_cursor | id_of("all-sort", i) | on_click(change([i = static_cast<int>(i), on](Model& x) {
                x.all_desc = on ? !x.all_desc : true;
                x.all_sort = i;
                x.all_scroll.offset = {};
                x.all_at = -1;
            }))).build());
        }

        const auto row = [&](int n) -> Node {
            const Row& r = table.rows[shown[static_cast<std::size_t>(n)]];
            const bool at = n == m.all_at;
            std::vector<Node> c;
            std::vector<Node> name = list(dot(r.state ? state_tone(t, r.state) : wash(t.text_primary, 0.20f), 6));
            const bool noted = !r.note.empty() && rw > 460;
            Node called = txt(r.name.empty() ? "?" : r.name, Tier::small, t.text_primary, true);
            name.push_back(noted ? (v(node(std::move(called))) | shrink(m.all == All::Findings ? 0.0f : 1.0f) | max_size(m.all == All::Findings ? 420.0f : 240.0f, 30)).build() : filling(std::move(called)));
            if (noted) name.push_back(filling(txt(r.note, Tier::small, t.text_disabled)));
            c.push_back((h(std::move(name)) | gap(8) | align(Align::center) | grow(1) | width(0) | min_size(0, 0) | clip).build());
            for (const std::size_t i : cols) {
                if (!i) continue;
                const Column& k = table.cols[i];
                const Cell& x = r.cells[i - 1];
                const Tone ink = x.alarm ? t.readable(t.danger) : i == by ? t.text_primary : t.text_secondary;
                if (k.hue != Hue::Plain && x.level > 0) c.push_back(heat_cell(x.says, k.width, ink, i == by, x.alarm ? t.danger : tone_of(k.hue), x.level));
                else c.push_back(num_cell(x.says, k.width, ink, i == by && !k.text, k.text ? TextAlign::left : TextAlign::right));
            }
            auto line = h(std::move(c)) | gap(12) | align(Align::center) | height(kRow) | pad(0, 6, 0, 8) | width(pct(100)) | shrink(0) | radius(t.rounded(5))
                      | bg(at ? wash(t.accent, 0.22f) : t.surface.fade(0.0f)) | hovered(bg(at ? wash(t.accent, 0.28f) : wash(t.text_primary, 0.06f))) | pointer_cursor | id_of("all-row", static_cast<std::size_t>(n));
            if (r.pid > 0 || r.page >= 0 || !r.user.empty())
                return (std::move(line) | on_click([r, n](const Clicked& k) {
                    return change([r, n, menu = k.button == MouseButton::right](Model& x) { x.all_at = n; if (menu && r.pid > 0) open_menu(x, r.pid); else press(x, r); });
                })).build();
            return (std::move(line) | on_click(Copy{r.copy, r.copy})).build();
        };

        const std::size_t all = table.rows.size();
        const std::string count = m.all_query.text.empty() ? std::to_string(all) + " " + (all == 1 ? table.one : table.many) : std::to_string(shown.size()) + " of " + std::to_string(all);
        Node body = shown.empty() ? (v(node(glyph(Icon::search, 22, t.text_disabled)), node(txt(all ? "Nothing matches" : table.empty, Tier::body, t.text_secondary, true))) | gap(8) | center | grow(1) | width(pct(100))).build()
                                  : (h(node(scroll_view(ctx(), "all", m.all_scroll, v(virtual_list(m.all_scroll, static_cast<int>(shown.size()), to_px(kRow), row)) | width(pct(100)) | skip_tab,
                                                        [](ScrollOp op) { return change([op](Model& x) { op(x.all_scroll); }); }))) | grow(1) | height(0) | width(pct(100)) | min_size(0, 0)).build();
        std::vector<Node> hint = list(filling(txt(m.toast.empty() ? is_processes(m.all) ? "Search as on the Processes page: cpu:>5, mem:>1g, user:me, !not" : "Arrows choose, Enter opens" : m.toast, Tier::fine, m.toast.empty() ? t.text_disabled : t.text_primary)));
        if (iw > 520) hint.push_back(aside("Esc closes"));
        std::vector<Node> parts = list(
            (h(v(node(txt(table.title, Tier::title, t.text_primary, true)), node(txt(count, Tier::small, t.text_secondary))) | gap(3) | grow(1) | width(0) | min_size(0, 0),
               node(close_button(change([](Model& x) { x.all = All::None; })))) | width(pct(100)) | height(46) | shrink(0)).build(),
            (h(node(text_field(t, m.all_query, true, node_id("all-query"), "Search", to_px(t.type(Tier::small))))) | width(pct(100)) | shrink(0) | skip_tab).build(),
            (h(std::move(heads)) | gap(12) | align(Align::center) | height(kHead) | pad(0, 6 + bar_room(), 0, 8) | width(pct(100)) | shrink(0)).build(),
            std::move(body),
            (h(std::move(hint)) | gap(8) | align(Align::center) | height(16) | width(pct(100)) | shrink(0)).build());
        return sheet((v(std::move(parts)) | gap(10) | width(pct(100)) | grow(1) | min_size(0, 0)).build(), w, edge, tall);
    }
};

}  // namespace

Node everything(const App::Model& m) { return Everything::sheet_of_all(m); }

int App::step_all(Model& m, int by) {
    const Table t = Everything::table_of(m);
    const auto shown = Everything::pick(m, t);
    if (shown.empty()) return 0;
    const int n = static_cast<int>(shown.size());
    m.all_at = m.all_at < 0 ? (by > 0 && by < 1000 ? 0 : std::clamp(by, 0, n - 1)) : std::clamp(m.all_at + by, 0, n - 1);
    const float line = to_px(kRow), top = static_cast<float>(m.all_at) * line, view = std::max(m.all_scroll.viewport.y, line);
    if (top < m.all_scroll.offset.y) m.all_scroll.offset.y = top;
    else if (top + line > m.all_scroll.offset.y + view) m.all_scroll.offset.y = top + line - view;
    return t.rows[shown[static_cast<std::size_t>(m.all_at)]].pid;
}

void App::press_all(Model& m) {
    const Table t = Everything::table_of(m);
    const auto shown = Everything::pick(m, t);
    if (shown.empty()) return;
    m.all_at = std::clamp(m.all_at, 0, static_cast<int>(shown.size()) - 1);
    Everything::press(m, t.rows[shown[static_cast<std::size_t>(m.all_at)]]);
}

}  // namespace rockbottom::gui
