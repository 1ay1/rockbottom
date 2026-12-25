#pragma once
// gui/widgets/processes.hpp — the process table, and who uses most.

#include "../../core/metrics.hpp"
#include "../../core/os_terms.hpp"
#include "../../model/apps.hpp"
#include "../../model/fmt.hpp"
#include "../../model/kill_plan.hpp"
#include "../../model/proc_order.hpp"
#include "../../model/state.hpp"
#include "basics.hpp"
#include "tree.hpp"

#include <mayag/widget/scroll_view.hpp>
#include <mayag/widget/virtual_list.hpp>

#include <map>
#include <unordered_map>

namespace rockbottom::gui {

/// A process's recent CPU as a trend. The ring holds shares of one core, so
/// the scale is one core, or as many as it is using.
[[nodiscard]] inline std::vector<float> cpu_trend(const ProcInfo& p) { return ring_values(p.cpu_history, p.hist_len); }
[[nodiscard]] inline float cpu_scale(const std::vector<float>& trend) {
    float top = 1.0f;
    for (const float x : trend) top = std::max(top, x);
    return top;
}

/// "% of one core" as a colour: quiet until it matters.
[[nodiscard]] inline Tone cpu_tone(const Theme& t, double cpu) {
    if (cpu < 0.05) return t.text_disabled;
    if (cpu < 50) return t.text_primary;
    return t.readable(cpu < 90 ? t.warning : t.danger);
}

[[nodiscard]] inline Tone state_tone(const Theme& t, char s) {
    return s == 'R' ? t.success : s == 'D' || s == 'Z' ? t.danger : s == 'T' ? t.warning : wash(t.text_primary, 0.14f);
}

[[nodiscard]] inline std::string port_list(const std::vector<std::uint16_t>& ports, std::size_t most) {
    std::string out;
    for (std::size_t i = 0; i < ports.size() && i < most; ++i) out += (i ? ", " : "") + std::to_string(ports[i]);
    if (ports.size() > most) out += " +" + std::to_string(ports.size() - most);
    return out;
}

struct ProcCols {
    bool pid, user, trend, io, threads, ports, command, branch;
    [[nodiscard]] static ProcCols fit(float w, bool tree) {
        // a tree's names start further in, so it gives them the room of what matters least
        if (tree) return {w > 480, w > 1000, w > 1160, w > 760, false, false, w > 760, w > 560};
        return {w > 400, w > 700, w > 620, w > 760, w > 860, w > 940, w > 560, false};
    }
    static constexpr float kBranch = 128;
    /// What the other columns leave for the name.
    [[nodiscard]] float name(float w) const {
        const auto col = [](bool on, float c) { return on ? c + 12 : 0.0f; };
        return w - 34 - col(pid, 52) - col(user, 78) - col(trend, 80) - 70 - 82 - col(io, 72) - col(threads, 60) - col(ports, 72) - col(branch, kBranch);
    }
};

/// What the table marks: the row the keys act on, the one held at the top, the
/// ticked ones, and those told to exit that haven't yet.
struct TableMarks {
    SortKey sort;
    bool    desc;
    int     selected, pinned;
    const std::map<int, std::uint64_t>& ticked;
    const std::optional<PendingKill>&   asked;
};

/// A figure on a tint that deepens with `level`, so the heavy ones are found
/// without reading.
[[nodiscard]] inline Node heat_cell(std::string s, float w, Tone ink, bool strong, Tone tint, float level) {
    const float much = std::clamp(level, 0.0f, 1.0f);
    return (h(node(num_cell(std::move(s), w - 6, ink, strong))) | pad(0, 6, 0, 0) | width(w) | height(22) | align(Align::center) | shrink(0) | radius(th().rounded(4))
            | bg(much < 0.02f ? th().surface.fade(0.0f) : wash(tint, 0.05f + 0.27f * std::sqrt(much)))).build();
}

/// `acts` makes the messages: sort_by(key), press(pid), tick(pid), fold(pid),
/// go_to(pid), end(pid), freeze(pid), menu(pid) and scrolled(op).
template <class Acts>
[[nodiscard]] inline Node process_table(const ui::OrderedProcs& rows, const TableMarks& marks, const ScrollState& scroll, float w, Acts acts) {
    const Theme& t = th();
    const Hues hue = hues(t);
    const ProcCols show = ProcCols::fit(w, rows.tree);
    const auto head = [&](const char* s, float width_, std::optional<SortKey> by, bool left = false, float inset = 0) -> Node {
        const bool on = by && *by == marks.sort;
        auto label = h(text_owned(std::string(s) + (on ? (marks.desc ? " \u2193" : " \u2191") : "")) | font(t.type(Tier::fine)) | semibold
                       | fg(on ? t.readable(t.accent) : t.text_secondary) | text_align(left ? TextAlign::left : TextAlign::right) | width(pct(100))) | pad(0, inset, 0, 0);
        auto sized = width_ > 0 ? (std::move(label) | width(width_) | shrink(0)).build() : (std::move(label) | grow(1) | min_size(0, 0)).build();
        if (!by) return sized;
        return (node(std::move(sized)) | pointer_cursor | id_of("sort", static_cast<std::size_t>(*by)) | on_click(acts.sort_by(*by))).build();
    };
    std::vector<Node> hd;
    if (show.pid) hd.push_back(head("PID", 52, SortKey::Pid));
    if (rows.tree) {
        // over the names, which start behind the tick and the node; then the
        // way to the first row in sight, once its parents are scrolled away
        std::vector<Node> name;
        name.push_back(head("NAME", 62, SortKey::Name, true));
        const int first = static_cast<int>(std::round(scroll.offset.y / to_px(kRow)));
        std::vector<int> way;
        if (first > 0 && first < static_cast<int>(rows.procs.size()))
            for (int i = first, want = rows.depth[static_cast<std::size_t>(first)] - 1; i >= 0 && want >= 0; --i)
                if (rows.depth[static_cast<std::size_t>(i)] == want) { way.push_back(i); --want; }
        const std::size_t fits = static_cast<std::size_t>(std::clamp((show.name(w) - 110) / 96, 0.0f, 5.0f));
        if (fits > 0 && !way.empty()) {
            if (way.size() > fits) name.push_back((h(node(txt("\u2026", Tier::fine, t.text_disabled))) | shrink(0)).build());
            for (std::size_t k = std::min(fits, way.size()); k-- > 0;) {
                const ProcInfo& p = *rows.procs[static_cast<std::size_t>(way[k])];
                name.push_back((h(node(txt(p.name, Tier::fine, t.text_secondary))) | max_size(110, 20) | min_size(0, 0) | pad(1, 4) | radius(t.rounded(4)) | hovered(bg(wash(t.text_primary, 0.12f)))
                                | pointer_cursor | label("Go to " + p.name) | id_of("way", static_cast<std::size_t>(p.pid)) | on_click(acts.go_to(p.pid))).build());
                name.push_back((h(node(txt("\u203a", Tier::fine, t.text_disabled))) | shrink(0)).build());
            }
        }
        hd.push_back((h(std::move(name)) | gap(3) | align(Align::center) | pad(0, 0, 0, 18 + 5 + tree_detail::kNode + 5) | grow(1) | width(0) | min_size(0, 0) | clip).build());
    }
    else hd.push_back(head("NAME", 0, SortKey::Name, true));
    if (show.user) hd.push_back(head("USER", 78, std::nullopt, true));
    if (show.trend) hd.push_back(head("TREND", 80, std::nullopt, true));
    if (show.branch) hd.push_back(head(marks.sort == SortKey::Mem ? "BRANCH MEMORY" : "BRANCH CPU", ProcCols::kBranch, std::nullopt));
    hd.push_back(head("CPU %", 58, SortKey::Cpu, false, 6));
    hd.push_back(head("MEMORY", 70, SortKey::Mem, false, 6));
    if (show.io) hd.push_back(head(os::kWindows ? "I/O" : "DISK", 72, SortKey::Io));
    if (show.threads) hd.push_back(head("THREADS", 60, std::nullopt));
    if (show.ports) hd.push_back(head("PORT", 72, SortKey::Port));

    const bool choosing = !marks.ticked.empty();
    const auto leaving = [&](int pid) { return marks.asked && std::find(marks.asked->pids.begin(), marks.asked->pids.end(), pid) != marks.asked->pids.end(); };
    const int n = static_cast<int>(rows.procs.size());
    std::optional<Rails> rails;
    const bool by_memory = marks.sort == SortKey::Mem;
    double largest = 1;                   // the BRANCH column's scale
    int under = -1, under_end = -1;       // the rows below the one pointed at
    if (rows.tree) {
        const VisibleRange in_sight = visible_rows(scroll, n, to_px(kRow));
        int looked = -1;
        for (int i = in_sight.first; i < in_sight.last && looked < 0; ++i) if (ctx().hovered(node_id("proc", static_cast<std::size_t>(rows.procs[static_cast<std::size_t>(i)]->pid)))) looked = i;
        if (looked >= 0 && rows.has_kids[static_cast<std::size_t>(looked)])
            for (under = looked, under_end = looked + 1; under_end < n && rows.depth[static_cast<std::size_t>(under_end)] > rows.depth[static_cast<std::size_t>(looked)];) ++under_end;
        for (int i = 0; i < n && looked < 0; ++i) if (rows.procs[static_cast<std::size_t>(i)]->pid == marks.selected) looked = i;
        rails.emplace(rows, in_sight.first, in_sight.last, looked, show.name(w) * 0.42f);
        // the roots hold everything, and by their measure all else would be nothing
        for (int i = 0; i < n; ++i) if (rows.depth[static_cast<std::size_t>(i)] > 0) largest = std::max(largest, (by_memory ? rows.sub_mem : rows.sub_cpu)[static_cast<std::size_t>(i)]);
    }
    const auto row = [&](int i) -> Node {
        const std::size_t at = static_cast<std::size_t>(i);
        const ProcInfo& p = *rows.procs[at];
        const auto id = static_cast<std::size_t>(p.pid);
        // while rows are ticked only those are filled in: what is lit is what goes
        const bool held = marks.ticked.contains(p.pid), cursor = p.pid == marks.selected, on = held || (cursor && !choosing), over = ctx().hovered(node_id("proc", id));
        const bool folded = rows.tree && at < rows.collapsed.size() && rows.collapsed[at];
        const bool faint = rows.tree && at < rows.context.size() && rows.context[at];   // here only for a child that matched
        const bool under_it = i > under && i < under_end;
        const Tone rest = on ? wash(t.accent, held ? 0.16f : 0.22f) : under_it ? wash(t.text_primary, 0.028f) : t.surface;
        const Tone pointed = on ? wash(t.accent, 0.28f) : wash(t.text_primary, 0.06f);
        std::vector<Node> name;
        // its state, until there is a reason to tick it; in the tree that is the node's to show
        if (choosing || over) name.push_back((h(node(tick_mark(held))) | size(18, 26) | center | shrink(0) | id_of("tick", id) | on_click(acts.tick(p.pid))).build());
        else if (rows.tree) name.push_back((box() | size(18, 26) | shrink(0)).build());
        else name.push_back((h(node(dot(state_tone(t, p.state), 6))) | size(18, 26) | center | shrink(0)).build());
        if (rails) name.push_back(rails->row(i, over ? pointed : rest, p.state == 'S' || p.state == 'I' ? wash(t.text_primary, 0.34f) : state_tone(t, p.state), cursor, faint, acts.fold(p.pid)));
        if (p.pid == marks.pinned) name.push_back(glyph(Icon::pin, 12, t.readable(t.accent, 3.0f)));
        const bool command = show.command && model::tells_more(p);
        const bool heads = rows.tree && rows.has_kids[at];
        // the command line gets the rest
        const float name_most = std::min(260.0f, (show.name(w) - (rails ? rails->wide(i) + 23 : 0.0f)) * 0.62f);
        Node called = txt(p.name.empty() ? "?" : p.name, Tier::body, faint ? t.text_disabled : t.text_primary, heads ? rows.sub_cpu[at] >= 1.0 : p.cpu >= 1.0);
        const bool counts = heads && !command;   // its number goes right behind the name, so the name takes no more than it needs
        name.push_back(command ? (v(node(std::move(called))) | shrink(0) | max_size(name_most, 30)).build() : counts ? (v(node(std::move(called))) | shrink(1) | min_size(0, 0)).build() : filling(std::move(called)));
        if (folded) name.push_back((h(node(txt("+" + std::to_string(rows.hidden[at]), Tier::fine, t.text_primary, true))) | center | height(17) | pad(0, 7) | radius(9) | bg(wash(t.text_primary, 0.13f)) | shrink(0)).build());
        else if (heads) name.push_back((h(node(txt(std::to_string(rows.below[at]), Tier::fine, t.text_disabled))) | shrink(0)).build());
        if (leaving(p.pid)) name.push_back(pill("ending\u2026", t.danger));
        else if (p.state == 'T') name.push_back(pill("paused", t.warning));
        else if (p.state == 'Z') name.push_back(pill("zombie", t.danger));
        if (command) {   // compilers' commands all start alike, and the end that differs is cut off
            if (const auto file = model::subject_of(p.cmd); !file.empty()) name.push_back((v(node(txt(std::string(file), Tier::small, t.text_secondary))) | shrink(1) | min_size(0, 0)).build());
            name.push_back(filling(txt(p.cmd, Tier::small, t.text_disabled)));
        }
        else if (counts) name.push_back(filling(nothing()));
        // what is done most is one press away, on the row pointed at
        if (over && !choosing && show.name(w) > 190) {
            name.push_back((h(node(picture_button(pause_mark(p.state == 'T', 12, t.text_secondary), p.state == 'T' ? "Resume" : "Pause", "z", acts.freeze(p.pid), false, 24)),
                              node(icon_button(Icon::close, os::kWindows ? "Close it" : "End it", "x", acts.end(p.pid), false, 24)),
                              node(icon_button(Icon::more, "More", "right click", acts.menu(p.pid), false, 24))) | gap(2) | shrink(0)).build());
        }

        // a folded parent answers for everything under it
        const double cpu = folded && at < rows.sub_cpu.size() ? rows.sub_cpu[at] : p.cpu;
        const Bytes mem = folded && at < rows.sub_mem.size() ? Bytes{static_cast<std::uint64_t>(rows.sub_mem[at])} : p.rss;
        const double share = p.rss.value ? p.mem_share.v * static_cast<double>(mem.value) / static_cast<double>(p.rss.value) : 0.0;
        std::vector<Node> cells;
        if (show.pid) cells.push_back(num_cell(std::to_string(p.pid), 52, t.text_disabled));
        cells.push_back((h(std::move(name)) | gap(rows.tree ? 5 : 6) | align(Align::center) | grow(1) | width(0) | min_size(0, 0) | clip).build());
        if (show.user) cells.push_back(num_cell(p.user, 78, t.text_secondary, false, TextAlign::left));
        if (show.trend) {
            auto trend = cpu_trend(p);
            const float top = cpu_scale(trend);
            const bool quiet = std::none_of(trend.begin(), trend.end(), [](float x) { return x > 0.002f; });
            cells.push_back((h(node(quiet ? nothing() : gui::trend(std::move(trend), hue.cpu, 18, 48, top)))
                             | width(80) | shrink(0)).build());
        }
        if (show.branch) {
            const double all = by_memory ? rows.sub_mem[at] : rows.sub_cpu[at], own = by_memory ? static_cast<double>(p.rss.value) : p.cpu;
            const bool idle = !by_memory && all < 0.05;
            cells.push_back(branch_cell(static_cast<float>(own / largest), static_cast<float>(all / largest), !heads ? "" : idle ? "\u00b7" : by_memory ? humanize_bytes(Bytes{static_cast<std::uint64_t>(all)}) : ui::fmt::fixed1(all), !idle,
                                        by_memory ? hue.mem : all < 75 ? hue.cpu : mix(t.warning, t.danger, std::clamp(static_cast<float>(all - 90) / 110.0f, 0.0f, 1.0f)), ProcCols::kBranch));
        }
        cells.push_back(heat_cell(ui::fmt::fixed1(cpu), 58, cpu_tone(t, cpu), cpu >= 50, cpu < 50 ? hue.cpu : cpu < 90 ? t.warning : t.danger, static_cast<float>(cpu / 100.0)));
        cells.push_back(heat_cell(humanize_bytes(mem), 70, share > 0.1 ? t.readable(t.warning) : t.text_primary, share > 0.1, hue.mem, static_cast<float>(share * 4.0)));
        if (show.io) {
            const double io = p.io_read.per_sec + p.io_write.per_sec;
            cells.push_back(num_cell(io > 512 ? humanize_rate(ByteRate{io}) : "\u00b7", 72, io > 512 ? t.readable(hue.disk) : t.text_disabled));
        }
        if (show.threads) cells.push_back(num_cell(p.threads > 0 ? std::to_string(p.threads) : "", 60, t.text_secondary));
        if (show.ports) cells.push_back(num_cell(port_list(p.ports, 1), 72, t.readable(hue.rx)));
        return (h(std::move(cells)) | gap(12) | align(Align::center) | pad(0, 10) | height(kRow) | width(pct(100)) | radius(t.rounded(5))
                | bg(on || under_it ? rest : t.surface.fade(0.0f)) | border(t.stroke(1), cursor && choosing ? wash(t.accent, 0.55f) : t.surface.fade(0.0f))
                | hovered(bg(pointed))
                | pointer_cursor | id_of("proc", id) | on_click(acts.press(p.pid))).build();
    };
    // The arrows walk the rows and letters act on the chosen one, so Tab
    // passes them all by: a stop at each, and at each one's buttons, would put
    // everything after the table a hundred presses away.
    auto body = v(virtual_list(scroll, n, to_px(kRow), row)) | width(pct(100)) | skip_tab;
    return (v(h(std::move(hd)) | gap(12) | align(Align::center) | pad(0, 24, 0, 10) | height(24) | width(pct(100)) | shrink(0),
              n == 0 ? (v(node(glyph(Icon::search, 22, t.text_disabled)), node(txt("Nothing matches this filter", Tier::body, t.text_secondary, true)),
                          node(txt("Press Esc to clear it", Tier::small, t.text_disabled))) | gap(8) | center | grow(1) | width(pct(100))).build()
                     : (h(node(scroll_view(ctx(), "procs", scroll, std::move(body), [acts](ScrollOp op) { return acts.scrolled(std::move(op)); }))) | grow(1) | width(pct(100)) | min_size(0, 0)).build())
            | gap(4) | grow(1) | width(pct(100)) | min_size(0, 0)).build();
}

// ── who uses most ───────────────────────────────────────────────────────

enum class By { Cpu, Memory, Disk };

[[nodiscard]] inline std::vector<Ranked> heaviest(const std::vector<ProcInfo>& procs, By by, int count, const Hues& hue) {
    const Theme& t = th();
    const auto weight_of = [&](const ProcInfo& p) {
        return by == By::Memory ? static_cast<double>(p.rss.value) : by == By::Disk ? p.io_read.per_sec + p.io_write.per_sec : p.cpu;
    };
    std::vector<const ProcInfo*> top;
    top.reserve(procs.size());
    for (const auto& p : procs) if (p.pid > 0 && (by != By::Disk || weight_of(p) > 1)) top.push_back(&p);
    const std::size_t n = std::min(top.size(), static_cast<std::size_t>(std::max(count, 1)));
    std::partial_sort(top.begin(), top.begin() + static_cast<std::ptrdiff_t>(n), top.end(),
                      [&](auto* a, auto* b) { return weight_of(*a) != weight_of(*b) ? weight_of(*a) > weight_of(*b) : a->pid < b->pid; });
    const double most = n ? std::max(weight_of(*top[0]), by == By::Cpu ? 100.0 : 1.0) : 1.0;
    std::vector<Ranked> out;
    for (std::size_t i = 0; i < n; ++i) {
        const ProcInfo& p = *top[i];
        const auto share = static_cast<float>(weight_of(p) / most);
        if (by == By::Memory) out.push_back({p.pid, p.name, share, hue.mem, humanize_bytes(p.rss)});
        else if (by == By::Disk) out.push_back({p.pid, p.name, share, hue.disk, humanize_rate(p.io_read), humanize_rate(p.io_write)});
        else out.push_back({p.pid, p.name, share, load_tone(t, hue.cpu, 0.45f + 0.55f * static_cast<float>(std::clamp(p.cpu / 200.0, 0.0, 1.0)))   /* as in the treemap */, ui::fmt::core_pct(p.cpu)});
        out.back().about = model::subject_of(p.cmd);
    }
    for (Ranked& r : out)   // namesakes with nothing else to tell them apart
        if (r.about.empty() && std::count_if(out.begin(), out.end(), [&](const Ranked& o) { return o.name == r.name; }) > 1) r.about = std::to_string(r.pid);
    return out;
}

}  // namespace rockbottom::gui
