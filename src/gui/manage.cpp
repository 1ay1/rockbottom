// gui/manage.cpp — see manage.hpp.

#include "manage.hpp"
#include "kit.hpp"

#include <cstdio>
#include <ctime>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace rockbottom::gui {

namespace {

constexpr const char* kSoft = os::kWindows ? "Close" : "End";
constexpr const char* kHard = os::kWindows ? "End task" : "Force kill";

std::string counted(std::size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

struct Manage : Kit {
    static Node filled(std::vector<Node> kids, float air = 8) { return (h(std::move(kids)) | gap(air) | align(Align::center) | width(pct(100)) | shrink(0)).build(); }
    static Node sized(Node n, float w) { return (h(node(std::move(n))) | width(w) | shrink(0)).build(); }

    static bool leaving(const Model& m, int pid) { return m.asked && std::find(m.asked->pids.begin(), m.asked->pids.end(), pid) != m.asked->pids.end(); }

    static std::string started(std::uint64_t sec) {
        const auto began = static_cast<std::time_t>(sec);
        std::tm tm{};
#if defined(_WIN32)
        localtime_s(&tm, &began);
#else
        localtime_r(&began, &tm);
#endif
        char when[32];
        std::strftime(when, sizeof when, "%d %b, %H:%M", &tm);
        return when;
    }
    static std::string running_for(const ProcInfo& p) {
        const auto now = static_cast<std::uint64_t>(std::time(nullptr));
        return p.start_sec && now >= p.start_sec ? ui::fmt::age(now - p.start_sec) : "";
    }

    /// Everything about it as text, for a bug report or a colleague.
    static std::string report(const ProcInfo& p) {
        std::string out = p.name + " (pid " + std::to_string(p.pid) + ")\nUser: " + p.user + "\nState: " + model::state_word(p.state) + "\nCPU: " + ui::fmt::core_pct(p.cpu) + " of one core\nMemory: "
                        + humanize_bytes(p.rss) + "\nThreads: " + std::to_string(p.threads) + "\nParent: pid " + std::to_string(p.ppid);
        if (p.start_sec) out += "\nStarted: " + started(p.start_sec);
        if (!p.ports.empty()) out += "\nListening on: " + port_list(p.ports, 50);
        return out + "\nCommand: " + p.cmd + "\n";
    }

    // ── how far an action goes ──────────────────────────────────────────

    struct Way { Reach reach; std::string name; std::size_t count; };
    /// The ways that differ for this process, the process itself first.
    static std::vector<Way> ways(const Model& m, const ProcInfo& p) {
        std::vector<Way> out = {{Reach::One, "Only this one", 1}};
        const std::size_t tree = reached(m.snap.procs, p, Reach::Tree).size(), same = reached(m.snap.procs, p, Reach::Namesakes).size(), app = reached(m.snap.procs, p, Reach::App).size();
        if (tree > 1) out.push_back({Reach::Tree, "With " + counted(tree - 1, "child", "children"), tree});
        // the same processes twice is no choice, unless it is the one made: what is lit must be what is acted on
        if (same > 1 && (same != app || m.reach == Reach::Namesakes)) out.push_back({Reach::Namesakes, "All " + std::to_string(same) + " of this name", same});
        if (app > 1) out.push_back({Reach::App, "All of " + ui::fmt::clip(reach_name(m.snap.procs, p, Reach::App), 18) + ", " + std::to_string(app), app});
        return out;
    }

    // ── the window's parts ──────────────────────────────────────────────

    /// The first letter in a dial of its CPU: tells windows apart at a glance.
    static Node face(const ProcInfo& p, bool gone, float d) {
        const Theme& t = th();
        std::size_t n = 1;
        while (n < p.name.size() && (static_cast<unsigned char>(p.name[n]) & 0xC0) == 0x80) ++n;
        std::string letter = p.name.empty() ? "?" : p.name.substr(0, n);
        if (letter[0] >= 'a' && letter[0] <= 'z') letter[0] = static_cast<char>(letter[0] - 'a' + 'A');
        const auto load = gone ? 0.0f : static_cast<float>(std::clamp(p.cpu / 100.0, 0.0, 1.0));
        return dial(load, load_tone(t, hues(t).cpu, load), d, 4, txt(std::move(letter), Tier::large, gone ? t.text_disabled : t.text_primary, true));
    }

    static Node head(const Model& m, const ProcInfo& p, float w) {
        const Theme& t = th();
        std::vector<Node> title = list((h(node(txt(p.name.empty() ? "?" : p.name, Tier::title, t.text_primary, true))) | shrink(1) | min_size(0, 0)).build());
        if (m.gone) title.push_back(pill("exited", t.text_secondary));
        else if (leaving(m, p.pid)) title.push_back(pill("ending\u2026", t.danger));
        else if (p.state == 'T') title.push_back(pill("paused", t.warning));
        else if (ui::ending_risk(p).level == 2) title.push_back(pill("part of the system", t.accent));
        std::string about = (m.gone ? "" : std::string(model::state_word(p.state)) + ", ") + "pid " + std::to_string(p.pid);
        if (w > 420) about += ", " + p.user;
        if (const std::string age = running_for(p); !m.gone && !age.empty()) about += w > 420 ? ", running for " + age : ", " + age;
        std::vector<Node> in = list(face(p, m.gone, 46),
                                    (v(h(std::move(title)) | gap(8) | align(Align::center) | width(pct(100)) | min_size(0, 0),
                                       h(node(dot(m.gone ? t.text_disabled : state_tone(t, p.state), 7)), node(filling(txt(std::move(about), Tier::small, t.text_secondary)))) | gap(6) | align(Align::center) | width(pct(100)))
                                     | gap(3) | grow(1) | width(0) | min_size(0, 0)).build());
        if (w > 460) {
            in.push_back(icon_button(Icon::chevron_up, "The one above in the list", "\u2191", Move{-1}));
            in.push_back(icon_button(Icon::chevron_down, "The one below in the list", "\u2193", Move{1}));
        }
        if (!m.gone) {
            in.push_back(icon_button(Icon::pin, m.pinned == p.pid ? "Unpin" : "Pin to the top of the list", "*", change([pid = p.pid](Model& x) { pin(x, pid); }), m.pinned == p.pid));
            in.push_back(icon_button(Icon::more, "More", nullptr, change([pid = p.pid](Model& x) { open_menu(x, pid); })));
        }
        in.push_back(close_button(change([](Model& x) { close(x); })));
        return filled(std::move(in), 6);
    }

    static Node tabs(const Model& m, std::size_t family, std::size_t talking, float w) {
        const Theme& t = th();
        struct One { const char* name; std::size_t count; };
        const One all[kTabs] = {{"Overview", 0}, {"Family", family > 1 ? family : 0}, {"Network", talking}, {"Control", 0}};
        std::vector<Node> in;
        for (int i = 0; i < kTabs; ++i) {
            const One& o = all[i];
            const bool on = static_cast<int>(m.tab) == i;
            static constexpr const char* kKeys[kTabs] = {"1", "2", "3", "4"};
            std::vector<Node> says = list(txt(o.name, Tier::small, on ? t.text_primary : t.text_secondary, on));
            if (o.count && w > 380) says.push_back(txt(std::to_string(o.count), Tier::fine, on ? t.readable(t.accent) : t.text_disabled, true));
            in.push_back((h(std::move(says)) | gap(6) | center | grow(1) | width(0) | min_size(0, 0) | height(28) | radius(t.rounded(6)) | bg(on ? wash(t.accent, 0.24f) : t.surface.fade(0.0f))
                          | hovered(bg(on ? wash(t.accent, 0.28f) : wash(t.text_primary, 0.08f))) | pointer_cursor | tooltip(o.name, kKeys[i]) | id_of("tab", static_cast<std::size_t>(i))
                          | on_click(change([i](Model& x) { show_tab(x, static_cast<Tab>(i)); }))).build());
        }
        return (h(std::move(in)) | gap(3) | pad(3) | width(pct(100)) | shrink(0) | radius(t.rounded(8)) | bg(wash(t.text_primary, 0.05f))).build();
    }

    // ── overview ────────────────────────────────────────────────────────

    struct Stat { const char* name; std::string rank, value, under; Tone tone, ink; std::vector<float> past; float top; std::size_t across; std::string (*unit)(float); };
    static std::string as_bytes(float v) { return humanize_bytes(Bytes{static_cast<std::uint64_t>(std::max(v, 0.0f))}); }
    /// `high` is the room for its trend, 0 for none. A tall one is a chart to
    /// be read: it has a scale, and says what it was where it is pointed at.
    static Node stat(Stat s, float high) {
        const Theme& t = th();
        std::vector<Node> in = list(filled(list(filling(txt(s.name, Tier::small, t.text_secondary, true)), (h(node(txt(std::move(s.rank), Tier::fine, t.text_disabled))) | shrink(0)).build())),
                                    txt(std::move(s.value), Tier::title, s.ink, true), txt(std::move(s.under), Tier::fine, t.text_secondary));
        if (high > 0) {
            Node past = nothing();
            if (high < 100) past = trend(std::move(s.past), s.tone, high, s.across, s.top, true);
            else {
                ChartSpec c;
                c.curves.push_back({std::move(s.past), s.tone});
                c.capacity = s.across;
                c.max = s.top;
                c.height = high;
                c.grid = 2;
                c.name = std::string("own-") + s.name;
                c.unit = s.unit;
                past = chart(std::move(c));
            }
            in.push_back((h(node(std::move(past))) | width(pct(100)) | margin(6, 0, 0, 0) | shrink(0)).build());
        }
        return (v(std::move(in)) | gap(2) | pad(10, 12) | width(pct(100)) | grow(1) | radius(t.rounded(8)) | bg(t.surface) | border(t.stroke(1), mix(t.border, s.tone, 0.25f)) | clip).build();
    }

    /// `room` is the height there is: the charts take what the rest leaves.
    static Node overview(const Model& m, const ProcInfo& p, float w, float room) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const Snapshot& s = m.snap;
        const int cores = std::max(1, s.cpu.logical);
        const model::Standing at = model::standing(p, s.procs);
        const auto rank = [&](int n) { return m.gone ? std::string() : "#" + std::to_string(n) + (w > 620 ? " of " + std::to_string(s.procs.size()) : ""); };
        const auto peak = [](const std::vector<float>& v, float least) { float top = least; for (const float x : v) top = std::max(top, x); return top; };

        const double io = p.io_read.per_sec + p.io_write.per_sec;
        const model::Readings says = m.gone ? model::Readings{} : model::read_process(p, s.procs);
        const std::size_t said = std::min<std::size_t>(says.size(), 3);

        std::vector<Node> mem = list(subhead("Memory"));
        if (p.footprint.value) mem.push_back(fact(os::kWindows ? "Private" : "Footprint", humanize_bytes(p.footprint)));
        if (p.virt.value) mem.push_back(fact("Virtual", humanize_bytes(p.virt)));
        mem.push_back(fact("Page faults", ui::fmt::count(p.faults_ps) + "/s", warn(p.faults_ps > 10000)));
        mem.push_back(fact(os::kWindows ? "Hard faults" : "Pages from disk", ui::fmt::count(static_cast<double>(p.pageins))));

        std::vector<Node> work = list(subhead("Activity"), fact("Threads", std::to_string(p.threads), warn(p.threads > 64)));
        if (p.fds >= 0) work.push_back(fact(os::kWindows ? "Handles" : "Open files", std::to_string(p.fds), warn(p.fds > os::kHandlesHot)));
        work.push_back(fact("Task switches", ui::fmt::count(p.csw_ps) + "/s", warn(p.csw_ps > 20000)));
        if (p.cpu_ms) work.push_back(fact("CPU time", ui::fmt::cpu_time(p.cpu_ms)));

        std::vector<Node> about = list(subhead("About"), fact("User", p.user, warn(p.user == os::kSuperUser)));
        if (const ProcInfo* up = p.ppid > 0 ? find(m, p.ppid) : nullptr) about.push_back(fact("Started by", up->name));
        if (p.start_sec) about.push_back(fact("Started", started(p.start_sec)));
        about.push_back(fact("Priority", os::kWindows ? os::priority_class(p.nice) : priority_word(p.nice) + (p.nice ? " (" + std::to_string(p.nice) + ")" : "")));
        const std::string cmd = p.cmd.empty() ? p.name : p.cmd;
        const int cmd_lines = std::clamp(static_cast<int>(std::ceil(static_cast<float>(cmd.size()) * 6.6f / std::max(1.0f, w - 50))), 1, 4);

        const bool in_a_row = per_row(w, 3, 120, kGap) == 3;
        const float facts = 26 + kFact * static_cast<float>(std::max({mem.size(), work.size(), about.size()}) - 1);
        const float rest = 96 + kGap + facts + kGap + std::max(24.0f, 16.0f * static_cast<float>(cmd_lines)) + 12 + (said ? kGap + 26 * static_cast<float>(said) : 0.0f);
        const float left = std::floor(room - rest), high = !in_a_row || w < 600 ? (room > 330 ? 46.0f : 0.0f) : left < 36 ? 0.0f : std::min(left, 220.0f);

        auto load = cpu_trend(p);
        const float load_top = cpu_scale(load), io_top = rate_top(peak(m.open_io.v, 1));
        const float mem_top = std::exp2(std::ceil(std::log2(peak(m.open_mem.v, 1024) * 1.1f)));
        std::vector<Node> b = list(abreast(w, list(stat({"CPU", rank(at.cpu), ui::fmt::core_pct(p.cpu), p.cpu > 100 ? ui::fmt::fixed1(p.cpu / 100) + " of " + std::to_string(cores) + " cores" : "of one core", hue.cpu, p.cpu < 50 ? t.text_primary : cpu_tone(t, p.cpu), std::move(load), load_top, 48, &as_percent}, high),
                                                   stat({"Memory", rank(at.mem), humanize_bytes(p.rss), ui::fmt::pct1(p.mem_share.v) + " of all", hue.mem, t.text_primary, m.open_mem.v, mem_top, span_of(m.open_mem.v), &as_bytes}, high),
                                                   stat({os::kWindows ? "I/O" : "Disk", "", humanize_rate(ByteRate{io}), humanize_rate(p.io_read) + " in, " + humanize_rate(p.io_write) + " out", hue.disk, t.text_primary, m.open_io.v, io_top, span_of(m.open_io.v), &as_rate}, high)), 120));
        if (said) {
            std::vector<Node> lines;
            for (std::size_t i = 0; i < said; ++i) lines.push_back(finding(says[i], w < 520));
            b.push_back(column(std::move(lines), 2));
        }
        b.push_back(abreast(w, list(column(std::move(mem), 0), column(std::move(work), 0), column(std::move(about), 0)), 170, 32));

        // text that wraps is given its width outright: grown into it, its box would stay one line high
        b.push_back((h(v(node((text_owned(cmd) | font(t.type(Tier::fine)) | monospace | fg(t.text_secondary) | clamp_lines(4) | width(pct(100))).build())) | width(w - 50) | shrink(0),
                       node(icon_button(Icon::copy, "Copy the command", nullptr, Copy{cmd, "the command"}, false, 24)))
                     | gap(8) | align(Align::center) | pad(6, 6, 6, 12) | radius(t.rounded(6)) | bg(wash(t.text_primary, 0.05f)) | width(pct(100)) | shrink(0)).build());
        return column(std::move(b));
    }

    // ── family ──────────────────────────────────────────────────────────

    struct Relative { const ProcInfo* p; int depth; };
    /// From the first ancestor down through it to the last grandchild; the
    /// busiest of siblings first. The pids come from a moving system, so a loop
    /// is possible and must end.
    static std::vector<Relative> lineage(const Snapshot& s, const ProcInfo& p, std::size_t most) {
        std::unordered_map<int, const ProcInfo*> by_pid;
        std::unordered_map<int, std::vector<const ProcInfo*>> kids;
        by_pid.reserve(s.procs.size());
        for (const auto& q : s.procs) { by_pid[q.pid] = &q; if (q.pid != q.ppid) kids[q.ppid].push_back(&q); }
        const auto self = by_pid.find(p.pid);
        if (self == by_pid.end()) return {};
        std::unordered_set<int> met = {p.pid};
        std::vector<const ProcInfo*> above;
        for (auto it = by_pid.find(p.ppid); it != by_pid.end() && it->first > 0 && met.insert(it->first).second; it = by_pid.find(it->second->ppid)) above.push_back(it->second);
        std::vector<Relative> out;
        for (std::size_t i = above.size(); i-- > 0;) out.push_back({above[i], static_cast<int>(out.size())});
        const std::function<void(const ProcInfo*, int)> down = [&](const ProcInfo* q, int depth) {
            if (out.size() >= most) return;
            out.push_back({q, depth});
            auto it = kids.find(q->pid);
            if (it == kids.end()) return;
            std::sort(it->second.begin(), it->second.end(), [](auto* a, auto* b) { return a->cpu != b->cpu ? a->cpu > b->cpu : a->pid < b->pid; });
            for (const ProcInfo* k : it->second) if (met.insert(k->pid).second) down(k, depth + 1);
        };
        down(self->second, static_cast<int>(out.size()));
        return out;
    }

    static Node family(const Model& m, const ProcInfo& p, float w) {
        const Theme& t = th();
        const Hues hue = hues(t);
        constexpr std::size_t kMost = 150;
        const auto all = ui::plan_subtree(m.snap.procs, p.pid);
        double cpu = 0;
        std::uint64_t mem = 0;
        const std::unordered_set<int> in(all.begin(), all.end());
        for (const auto& q : m.snap.procs) if (in.contains(q.pid)) { cpu += q.cpu; mem += q.rss.value; }

        std::vector<Node> rows;
        std::vector<Node> heads = list(filling(txt("NAME", Tier::fine, t.text_disabled, true)));
        if (w > 420) heads.push_back(num_cell("PID", 56, t.text_disabled));
        heads.push_back(num_cell("CPU %", 58, t.text_disabled));
        heads.push_back(num_cell("MEMORY", 58, t.text_disabled));
        rows.push_back((h(std::move(heads)) | gap(10) | align(Align::center) | height(22) | pad(0, 8) | width(pct(100)) | shrink(0)).build());
        const auto line = lineage(m.snap, p, kMost);
        for (const Relative& r : line) {
            const ProcInfo& q = *r.p;
            const bool self = q.pid == p.pid;
            std::vector<Node> c;
            if (r.depth) c.push_back((h(box() | size(1, kRow) | bg(t.border)) | width(12.0f * static_cast<float>(std::min(r.depth, 8))) | justify(Justify::end) | shrink(0)).build());
            c.push_back(dot(state_tone(t, q.state), 6));
            c.push_back(filling(txt(q.name, Tier::small, self || in.contains(q.pid) ? t.text_primary : t.text_secondary, self)));
            if (w > 420) c.push_back(num_cell(std::to_string(q.pid), 56, t.text_disabled));
            c.push_back(heat_cell(ui::fmt::fixed1(q.cpu), 58, cpu_tone(t, q.cpu), false, hue.cpu, static_cast<float>(q.cpu / 100.0)));
            c.push_back(num_cell(humanize_bytes(q.rss), 58, t.text_primary));
            rows.push_back(press_row(std::move(c), "kin", static_cast<std::size_t>(q.pid), pick_pid()(q.pid), self));
        }
        if (line.size() >= kMost) rows.push_back((h(node(all_chip(All::Family, all.size(), true, p.pid))) | pad(6, 8) | width(pct(100))).build());
        return column(list(figures({Figure{"With its children", counted(all.size(), "process", "processes")}, Figure{"CPU together", ui::fmt::core_pct(cpu)}, Figure{"Memory together", humanize_bytes(mem)}}, w),
                           column(std::move(rows), 0)));
    }

    // ── network ─────────────────────────────────────────────────────────

    static std::vector<const Connection*> talking(const Model& m, int pid) {
        std::vector<const Connection*> out;
        for (const auto& c : m.snap.connections) if (c.pid == pid && c.state != "LISTEN" && !c.raddr.empty() && c.raddr != "*") out.push_back(&c);
        std::stable_sort(out.begin(), out.end(), [](auto* a, auto* b) { return (a->state == "ESTABLISHED") > (b->state == "ESTABLISHED"); });
        return out;
    }
    static Node network(const Model& m, const ProcInfo& p, float w) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const auto open = talking(m, p.pid);
        if (open.empty() && p.ports.empty())
            return empty(Icon::globe, "No connections", "It isn't talking to anyone, or rb may not see it.");
        std::vector<Node> b;
        if (!p.ports.empty()) {
            std::vector<Node> ports;
            for (const auto port : p.ports) ports.push_back(pill(std::to_string(port), hue.rx));
            b.push_back(column(list(subhead("Listening on"), flowing(std::move(ports))), 6));
        }
        std::vector<Node> rows = list(subhead("Connections", open.empty() ? "" : "press one to copy its address"));
        for (std::size_t i = 0; i < open.size() && i < 100; ++i) {
            const Connection& c = *open[i];
            const bool live = c.state == "ESTABLISHED";
            std::string state = c.state.empty() ? "open" : c.state;
            std::transform(state.begin(), state.end(), state.begin(), [](unsigned char x) { return x == '_' ? ' ' : static_cast<char>(std::tolower(x)); });
            std::vector<Node> cells = list(dot(live ? t.success : wash(t.text_primary, 0.2f), 6), num_cell(c.proto, 40, t.text_disabled, false, TextAlign::left));
            if (w > 620) { cells.push_back(filling(num_cell(c.laddr, 200, t.text_secondary, false, TextAlign::left))); cells.push_back(glyph(Icon::chevron_right, 11, t.text_disabled)); }
            cells.push_back(filling((text_owned(c.raddr) | font(t.type(Tier::small)) | monospace | fg(t.readable(hue.rx)) | ellipsis | min_size(0, 0)).build()));
            if (w > 360) cells.push_back(num_cell(std::move(state), 96, live ? t.text_secondary : t.text_disabled));
            rows.push_back(press_row(std::move(cells), "talk", i, Copy{c.raddr, "the address"}));
        }
        if (open.empty()) rows.push_back(none("Nobody is connected right now"));
        else if (open.size() > 100) rows.push_back((h(node(all_chip(All::Connections, open.size(), true, p.pid))) | pad(6, 8) | width(pct(100))).build());
        b.push_back(column(std::move(rows), 0));
        return column(std::move(b));
    }
    static Node empty(Icon i, const char* what, const char* why) {
        const Theme& t = th();
        return (v(node(glyph(i, 26, t.text_disabled)), node(txt(what, Tier::body, t.text_primary, true)), node(txt(why, Tier::small, t.text_secondary))) | gap(8) | center | width(pct(100)) | pad(48, 0) | shrink(0)).build();
    }

    // ── control ─────────────────────────────────────────────────────────

    static Node control(const ProcInfo& p, float w) {
        const Theme& t = th();
        const int pid = p.pid;
        const auto priority = [&](int nice) { return change([pid, nice](Model& x) { set_priority(x, pid, x.reach, nice); }); };

        std::vector<Node> steps;
        const int kSteps[] = {19, 10, 0, -10, os::kWindows ? -15 : -20};
        for (std::size_t i = 0; i < std::size(kSteps); ++i) {
            const int nice = kSteps[i];
            std::string name = priority_word(nice);
            if (name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
            const bool on = priority_word(p.nice) == priority_word(nice);
            const Tone tone = nice > 0 ? t.success : nice < 0 ? t.warning : t.accent;
            steps.push_back((v(node(txt(std::move(name), Tier::small, on ? t.text_primary : t.text_secondary, on))) | center | grow(1) | width(0) | min_size(0, 0) | height(30) | radius(t.rounded(6))
                             | bg(on ? wash(tone, 0.28f) : t.surface.fade(0.0f)) | hovered(bg(on ? wash(tone, 0.32f) : wash(t.text_primary, 0.08f))) | pointer_cursor | id_of("nice", i) | on_click(priority(nice))).build());
        }
        Node scale = (h(std::move(steps)) | gap(3) | pad(3) | width(pct(100)) | shrink(0) | radius(t.rounded(8)) | bg(wash(t.text_primary, 0.05f))).build();
        std::vector<Node> fine = list(filling(txt(os::kWindows ? "Takes effect at once." : w > 520 ? "Takes effect at once. Raising it needs administrator rights." : "Raising it needs admin rights.", Tier::small, t.text_secondary)));
        if (!os::kWindows) {
            fine.push_back(icon_button(Icon::minus, "Nicer to others by one", nullptr, priority(std::min(19, p.nice + 1)), false, 24));
            fine.push_back((h(node(txt("nice " + std::to_string(p.nice), Tier::small, t.text_primary, true))) | center | width(56) | shrink(0)).build());
            fine.push_back(icon_button(Icon::plus, "Greedier by one", nullptr, priority(std::max(-20, p.nice - 1)), false, 24));
        }
        std::vector<Node> b = list(column(list(subhead("Priority"), std::move(scale), filled(std::move(fine), 4)), 6));

        // tiles, as many across as can still say what each does
        const auto& all = signal_catalog();
        const auto per = static_cast<std::size_t>(std::clamp(static_cast<int>((w + 6) / 196), 1, 4));
        std::vector<Node> lines;
        for (std::size_t i = 0; i < all.size(); i += per) {
            std::vector<Node> line;
            for (std::size_t k = i; k < i + per; ++k) {
                if (k >= all.size()) { line.push_back((box() | grow(1) | width(0)).build()); continue; }
                const SignalDef& d = all[k];
                const bool grave = d.num == SIGKILL;
                line.push_back((v(node(txt(d.name, Tier::small, grave ? t.readable(t.danger) : t.text_primary, true)), node(txt(d.gloss, Tier::fine, t.text_secondary)))
                                | gap(1) | justify(Justify::center) | grow(1) | width(0) | min_size(0, 0) | height(42) | pad(0, 11) | radius(t.rounded(6)) | bg(t.surface)
                                | border(t.stroke(1), grave ? wash(t.danger, 0.40f) : t.border) | hovered(bg(wash(grave ? t.danger : t.text_primary, 0.10f))) | pointer_cursor | clip
                                | id_of("signal", k) | on_click(change([pid, sig = d.num](Model& x) { act(x, pid, x.reach, sig); }))).build());
            }
            lines.push_back((h(std::move(line)) | gap(6) | width(pct(100)) | shrink(0)).build());
        }
        b.push_back(column(list(subhead(os::kWindows ? "Actions" : "Send a signal", "asks first"), column(std::move(lines), 6)), 6));

        std::vector<Node> finds = list(chip("Show in tree", false, change([pid](Model& x) { show_in_tree(x, pid); })),
                                       chip("All of " + ui::fmt::clip(p.user, 14) + "'s", false, change([who = p.user](Model& x) { go(x, Page::Processes); set_filter(x, "user:" + who); })),
                                       chip("Copy pid", false, Copy{std::to_string(pid), "the pid"}), chip("Copy a report", false, Copy{report(p), "a report"}));
        b.push_back(column(list(subhead("Find and copy"), flowing(std::move(finds))), 6));
        return column(std::move(b));
    }

    // ── the row of actions ──────────────────────────────────────────────

    static Node actions(const ProcInfo& p, std::size_t count, float w) {
        const int pid = p.pid;
        const bool keys = w > 470, paused = p.state == 'T';
        const std::string many = count > 1 ? " " + std::to_string(count) : "";
        const auto key = [&](const char* k) { return keys ? k : nullptr; };
        const auto send = [&](int sig) { return change([pid, sig](Model& x) { act(x, pid, x.reach, sig); }); };
        return filled(list(deed((paused ? "Resume" : "Pause") + many, key("z"), ButtonVariant::secondary, change([pid](Model& x) { freeze(x, pid, x.reach); })), spacer().build(),
                           // one of the two stands out, and it is the gentle one
                           deed(kHard + many, key("K"), ButtonVariant::secondary, send(SIGKILL), th().readable(th().danger)), deed(kSoft + many, key("x"), ButtonVariant::primary, send(SIGTERM))));
    }

    static Node window_of(const Model& m) {
        const Theme& t = th();
        const ProcInfo& p = m.seen;
        const Vec2 room = window();
        const bool small = room.x < 600, low = room.y < 520;
        const float edge = small ? 14 : 20, air = low ? 8 : 12;
        const float w = std::min(room.x - 20, 880.0f), tall = std::min(room.y - 20, 660.0f), iw = w - 2 * edge;

        const auto all = ways(m, p);
        std::size_t count = 1;
        Reach reach = Reach::One;
        for (const Way& x : all) if (x.reach == m.reach) { count = x.count; reach = x.reach; }

        // the scrollbar stands in the sheet's margin, so the text keeps the width
        const float out = std::min(bar_room(), edge - 2), bw = iw + out - bar_room();
        // what the head, the tabs and the actions leave for the part between
        const float mid = tall - 2 * edge - 46 - 34 - 30 - 3 * air - (m.toast.empty() ? 0.0f : kNews + air) - (all.size() > 1 && !m.gone ? 26 + air : 0.0f);
        const auto body = [&]() -> Node {
            if (m.gone && m.tab != Tab::Overview) return empty(Icon::circle_x, "It has exited", "Overview keeps what was last seen of it.");
            switch (m.tab) {
                case Tab::Overview: return overview(m, p, bw, mid);
                case Tab::Family:   return family(m, p, bw);
                case Tab::Network:  return network(m, p, bw);
                case Tab::Control:  return control(p, bw);
            }
            return nothing();
        };
        std::vector<Node> b = list(head(m, p, iw), tabs(m, m.gone ? 0 : ui::plan_subtree(m.snap.procs, p.pid).size(), m.gone ? 0 : talking(m, p.pid).size(), iw),
                                   (h(node(scroll_view(ctx(), "window", m.open_scroll, node(body()), [](ScrollOp op) { return change([op](Model& x) { op(x.open_scroll); }); })))
                                    | grow(1) | height(0) | width(iw + out) | min_size(0, 0)).build());
        if (!m.toast.empty()) b.push_back(news(m, iw));
        if (m.gone) {
            b.push_back(filled(list(filling(txt("This process is no longer running.", Tier::small, t.text_secondary)), deed("Done", iw > 470 ? "Esc" : nullptr, ButtonVariant::primary, change([](Model& x) { close(x); })))));
        } else {
            if (all.size() > 1) {
                std::vector<Node> chips;
                if (iw > 620) chips.push_back(aside("Act on"));
                for (const Way& x : all) chips.push_back(chip(x.name, x.reach == reach, change([r = x.reach](Model& y) { y.reach = r; })));
                b.push_back(flowing(std::move(chips)));
            }
            b.push_back(actions(p, count, iw));
        }
        // all of it is as wide as the scrollbar needs, or a press there would miss
        for (std::size_t i = 0; i < b.size(); ++i) if (i != 2) b[i] = cell(std::move(b[i]), iw);
        return sheet((v(std::move(b)) | gap(air) | width(iw + out) | margin(0, -out, 0, 0) | grow(1) | min_size(0, 0)).build(), w, edge, tall);
    }

    // ── the menu ────────────────────────────────────────────────────────

    static Node item(std::size_t i, Node picture, std::string name, const char* key, Change c, bool grave = false) {
        const Theme& t = th();
        std::vector<Node> in = list((h(node(std::move(picture))) | center | size(16, 16) | shrink(0)).build(), filling(txt(std::move(name), Tier::small, grave ? t.readable(t.danger) : t.text_primary)));
        if (key) in.push_back((h(node(txt(key, Tier::fine, t.text_disabled))) | shrink(0)).build());
        return press_row(std::move(in), "menu", i, std::move(c));
    }
    static Node rule() { return (box() | height(1) | width(pct(100)) | bg(th().border) | margin(4, 0) | shrink(0)).build(); }

    static Node menu_of(const Model& m) {
        const Theme& t = th();
        const Tone soft = t.text_secondary, grave = t.readable(t.danger);
        std::vector<Node> b;
        std::size_t n = 0;
        const auto add = [&](Node picture, std::string name, const char* key, auto f, bool bad = false) {
            b.push_back(item(n++, std::move(picture), std::move(name), key, change([f](Model& x) { x.menu = 0; f(x); }), bad));
        };
        const auto title = [&](std::string name, std::string sub) {
            b.push_back((h(node(filling(txt(std::move(name), Tier::small, t.text_primary, true))), h(node(txt(std::move(sub), Tier::fine, t.text_disabled))) | shrink(0)) | gap(8) | align(Align::center) | height(26) | pad(0, 8) | width(pct(100)) | shrink(0)).build());
        };
        if (m.ticked.size() > 1 && m.ticked.contains(m.menu)) {
            title(std::to_string(m.ticked.size()) + " selected", "");
            add(glyph(Icon::power, 13, soft), std::string(kSoft) + " them", "x", [](Model& x) { act_on_ticked(x, SIGTERM); });
            add(glyph(Icon::circle_x, 13, grave), std::string(kHard) + " them", "K", [](Model& x) { act_on_ticked(x, SIGKILL); }, true);
            add(pause_mark(false, 12, soft), "Pause them", "z", [](Model& x) { act_on_ticked(x, SIGSTOP); });
            add(pause_mark(true, 12, soft), "Resume them", nullptr, [](Model& x) { act_on_ticked(x, SIGCONT); });
            b.push_back(rule());
            add(glyph(Icon::close, 12, soft), "Clear the selection", "Esc", [](Model& x) { x.ticked.clear(); });
        } else if (const ProcInfo* p = find(m, m.menu)) {
            const int pid = p->pid;
            const bool brief = window().y < 460;   // what the window has too can wait for it
            title(p->name, "pid " + std::to_string(pid));
            if (m.opened != pid) add(glyph(Icon::maximize, 12, soft), "Open", "Enter", [pid](Model& x) { open(x, pid); });
            add(glyph(Icon::power, 13, soft), kSoft, "x", [pid](Model& x) { act(x, pid, Reach::One, SIGTERM); });
            add(pause_mark(p->state == 'T', 12, soft), p->state == 'T' ? "Resume" : "Pause", "z", [pid](Model& x) { freeze(x, pid, Reach::One); });
            add(glyph(Icon::circle_x, 13, grave), kHard, "K", [pid](Model& x) { act(x, pid, Reach::One, SIGKILL); }, true);
            const auto all = ways(m, *p);
            if (all.size() > 1) b.push_back(rule());
            for (const Way& x : all) {
                if (x.reach == Reach::One) continue;
                const std::string whom = x.reach == Reach::Tree ? " with " + counted(x.count - 1, "child", "children") : x.reach == Reach::App ? " all of " + ui::fmt::clip(reach_name(m.snap.procs, *p, Reach::App), 16) : " all " + std::to_string(x.count) + " of this name";
                add(glyph(x.reach == Reach::Tree ? Icon::list_tree : x.reach == Reach::App ? Icon::layout : Icon::files, 13, soft), kSoft + whom, x.reach == Reach::Namesakes ? "X" : nullptr, [pid, r = x.reach](Model& y) { act(y, pid, r, SIGTERM); });
            }
            b.push_back(rule());
            add(glyph(Icon::settings, 13, soft), os::kWindows ? "Priority" : "Priority and signals", "r", [pid](Model& x) { if (x.opened != pid) step_window(x, pid); show_tab(x, Tab::Control); });
            if (!g_panel) add(glyph(Icon::pin, 13, soft), m.pinned == pid ? "Unpin" : "Pin to the top", "*", [pid](Model& x) { pin(x, pid); });
            if (!brief && !g_panel) {   // the panel has no table, and what it copied would go with it
                add(glyph(Icon::list_tree, 13, soft), "Show in tree", nullptr, [pid](Model& x) { show_in_tree(x, pid); });
                b.push_back(item(n++, glyph(Icon::copy, 13, soft), "Copy a report", nullptr, Copy{report(*p), "a report"}));
            }
        } else {
            title("It has exited", "");
        }
        return sheet((v(std::move(b)) | width(pct(100))).build(), 248, 6);
    }
    /// An item whose message isn't a change to the model.
    template <class M>
    static Node item(std::size_t i, Node picture, std::string name, const char*, M msg) {
        return press_row(list((h(node(std::move(picture))) | center | size(16, 16) | shrink(0)).build(), filling(txt(std::move(name), Tier::small, th().text_primary))), "menu", i, std::move(msg));
    }

    // ── the question ────────────────────────────────────────────────────

    static Node ask(const Model& m, const PendingKill& k) {
        const Theme& t = th();
        const bool hard = k.sig == SIGKILL, ends = hard || k.sig == SIGTERM, plain = ends || k.sig == SIGSTOP || k.sig == SIGCONT;
        const std::string verb = hard ? kHard : k.sig == SIGTERM ? kSoft : k.sig == SIGSTOP ? "Pause" : k.sig == SIGCONT ? "Resume" : "Send " + sig_name(k.sig) + " to";
        const bool one = k.pids.size() == 1;
        const char* note = hard ? (one ? "It stops at once. Unsaved work is lost." : "They stop at once. Unsaved work is lost.")
                         : k.sig == SIGTERM ? (one ? "It is asked to exit and may save first." : "They are asked to exit and may save first.")
                         : k.sig == SIGSTOP ? (one ? "It freezes until you resume it." : "They freeze until you resume them.")
                         : k.sig == SIGCONT ? (one ? "It carries on where it stopped." : "They carry on where they stopped.") : "What happens is up to the program.";
        std::vector<const ProcInfo*> whom;
        std::uint64_t mem = 0;
        const std::unordered_set<int> pids(k.pids.begin(), k.pids.end());
        for (const auto& p : m.snap.procs) if (pids.contains(p.pid)) { whom.push_back(&p); mem += p.rss.value; }
        std::sort(whom.begin(), whom.end(), [](auto* a, auto* b) { return a->rss.value != b->rss.value ? a->rss.value > b->rss.value : a->pid < b->pid; });

        std::vector<Node> b;
        const float w = std::min(440.0f, window().x - 24), iw = w - 40;
        const Tone tone = ends ? (hard ? t.danger : t.accent) : t.warning;
        b.push_back((h((h(node(k.sig == SIGSTOP || k.sig == SIGCONT ? pause_mark(k.sig == SIGCONT, 18, t.readable(tone, 3.0f)) : glyph(ends ? Icon::power : Icon::bell, 18, t.readable(tone, 3.0f)))) | size(40, 40) | center | radius(20) | bg(wash(tone, 0.20f)) | shrink(0)).build(),
                       (v(node(para(verb + " " + ui::fmt::clip(k.name, 40) + "?", Tier::title, t.text_primary, true, 2)), node(para(note, Tier::small, t.text_secondary))) | gap(4) | width(iw - 54) | shrink(0)).build())
                     | gap(14) | align(Align::center) | width(pct(100)) | shrink(0)).build());

        if (const ui::Risk risk = risk_of(m, k); risk.level > 0 && ends) {
            const Tone c = risk.level == 2 ? t.danger : t.warning, ground = wash(c, 0.14f);
            b.push_back((h(node(glyph(risk.level == 2 ? Icon::triangle_alert : Icon::info, 15, legible(c, ground, 3.5f))), node((v(node(para(risk.why, Tier::small, t.text_primary, true))) | width(iw - 52) | shrink(0)).build()))
                         | gap(10) | align(Align::center) | pad(9, 12) | radius(t.rounded(7)) | bg(ground) | border(t.stroke(1), wash(c, 0.45f)) | width(pct(100)) | shrink(0)).build());
        }

        // whom it goes to: the largest by name, the rest by number
        const std::size_t few = window().y < 520 ? 3 : 6, shown = m.ask_all ? whom.size() : std::min(whom.size(), few);
        std::vector<Node> rows;
        for (std::size_t i = 0; i < shown; ++i) {
            const ProcInfo& p = *whom[i];
            rows.push_back((h(node(dot(state_tone(t, p.state), 6)), node(filling(txt(p.name, Tier::small, t.text_primary))), node(num_cell(std::to_string(p.pid), 52, t.text_disabled)),
                              node(num_cell(ui::fmt::core_pct(p.cpu), 58, cpu_tone(t, p.cpu))), node(num_cell(humanize_bytes(p.rss), 52, t.text_primary)))
                            | gap(8) | align(Align::center) | height(24) | width(pct(100)) | shrink(0)).build());
        }
        Node sum = nothing();
        if (whom.size() > 1)
            sum = (h(whom.size() > few ? node(filling((h(node(txt(m.ask_all ? "Show fewer" : "Show all " + std::to_string(whom.size()), Tier::small, t.readable(t.accent), true))) | pointer_cursor | id_of("ask-all") | on_click(change([](Model& x) { x.ask_all = !x.ask_all; }))).build()))
                                       : node(filling(txt(counted(whom.size(), "process", "processes"), Tier::small, t.text_secondary))),
                     node(txt((ends ? "holding " : "") + humanize_bytes(mem) + " in all", Tier::small, t.text_secondary))) | gap(8) | align(Align::center) | height(24) | width(pct(100)) | shrink(0)).build();
        if (!rows.empty()) {
            // all of them scroll, in as much room as the window can spare
            Node who = m.ask_all && whom.size() > few ? (h(node(scroll_view(ctx(), "ask", m.ask_scroll, v(std::move(rows)) | width(pct(100)) | shrink(0), [](ScrollOp op) { return change([op](Model& x) { op(x.ask_scroll); }); })))
                                                           | height(std::min(24.0f * static_cast<float>(whom.size()), std::max(96.0f, window().y - 330))) | width(pct(100)) | shrink(0)).build()
                                                      : (v(std::move(rows)) | width(pct(100)) | shrink(0)).build();
            b.push_back((v(node(std::move(who)), node(std::move(sum))) | pad(5, 12) | radius(t.rounded(7)) | bg(t.surface) | border(t.stroke(1), t.border) | width(pct(100)) | shrink(0)).build());
        }

        b.push_back(filled(list(spacer().build(), deed("Cancel", "Esc", ButtonVariant::secondary, change([](Model& x) { x.pending.reset(); })),
                                deed((plain ? verb : "Send") + (whom.size() > 1 ? " " + std::to_string(whom.size()) : ""), risk_of(m, k).level < 2 ? "Enter" : "y", hard ? ButtonVariant::danger : ButtonVariant::primary, Confirm{}))));
        return sheet(column(std::move(b), 14), w);
    }

    // ── several at once, and how it went ────────────────────────────────

    static Node bar(const Model& m, const ui::OrderedProcs& rows, float w) {
        const Theme& t = th();
        double cpu = 0;
        std::uint64_t mem = 0;
        for (const auto& p : m.snap.procs) if (m.ticked.contains(p.pid)) { cpu += p.cpu; mem += p.rss.value; }
        const bool keys = w > 760;
        const auto key = [&](const char* k) { return keys ? k : nullptr; };
        const auto send = [](int sig) { return change([sig](Model& x) { act_on_ticked(x, sig); }); };
        std::vector<Node> in = list(icon_button(Icon::close, "Clear the selection", "Esc", change([](Model& x) { x.ticked.clear(); }), false, 24),
                                    (h(node(txt(std::to_string(m.ticked.size()) + (w > 480 ? " selected" : ""), Tier::small, t.text_primary, true))) | shrink(0)).build(),
                                    filling(w > 620 ? txt(ui::fmt::core_pct(cpu) + " CPU, " + humanize_bytes(mem), Tier::small, t.text_secondary) : nothing()));
        if (w > 680 && m.ticked.size() < rows.procs.size() && !m.filter.text.empty())
            in.push_back(chip("Select all " + std::to_string(rows.procs.size()), false, change([](Model& x) { const auto now = order(x); for (const ProcInfo* p : now.procs) tick(x, p->pid, true); })));
        if (w > 420) in.push_back(deed("Pause", key("z"), ButtonVariant::secondary, send(SIGSTOP)));
        in.push_back(deed(kHard, key("K"), ButtonVariant::secondary, send(SIGKILL), t.readable(t.danger)));
        in.push_back(deed(kSoft, key("x"), ButtonVariant::primary, send(SIGTERM)));
        return (h(std::move(in)) | gap(8) | align(Align::center) | height(kSeveralBar) | pad(0, 6) | width(pct(100)) | shrink(0) | radius(t.rounded(8)) | bg(wash(t.accent, 0.12f)) | border(t.stroke(1), wash(t.accent, 0.40f))).build();
    }

    static Node told(const Model& m, float w) {
        const Theme& t = th();
        const Tone c = m.toast_error ? t.danger : t.success, ground = wash(c, 0.16f);
        std::vector<Node> in = list(glyph(m.toast_error ? Icon::triangle_alert : Icon::check, 15, legible(c, ground, 3.5f)), filling(txt(m.toast, Tier::small, t.text_primary, true)));
        if (m.stubborn) in.push_back(deed(kHard, nullptr, ButtonVariant::danger, change([](Model& x) { if (x.stubborn) { x.pending = std::move(x.stubborn); hush(x); } })));
        in.push_back(icon_button(Icon::close, "Dismiss", nullptr, change([](Model& x) { hush(x); }), false, 24));
        return (h(std::move(in)) | gap(10) | align(Align::center) | height(kNews) | pad(0, 6, 0, 12) | width(w) | shrink(0) | radius(t.rounded(8)) | bg(ground) | border(t.stroke(1), wash(c, 0.45f))
                | id_of("news") | starting(opacity(0.0f), translate(0, 8)) | transition(var::motion_ui, transition_props::opacity | transition_props::transform)).build();
    }
};

}  // namespace

Node process_window(const App::Model& m) { return Manage::window_of(m); }
Node process_menu(const App::Model& m) { return Manage::menu_of(m); }
Node question(const App::Model& m, const PendingKill& k) { return Manage::ask(m, k); }
Node several_bar(const App::Model& m, const ui::OrderedProcs& rows, float w) { return Manage::bar(m, rows, w); }
Node news(const App::Model& m, float w) { return Manage::told(m, w); }

}  // namespace rockbottom::gui
