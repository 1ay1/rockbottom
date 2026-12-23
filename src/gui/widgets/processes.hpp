#pragma once
// gui/widgets/processes.hpp — the process table and the inspector beside it.

#include "../../core/metrics.hpp"
#include "../../core/os_terms.hpp"
#include "../../model/fmt.hpp"
#include "../../model/proc_order.hpp"
#include "basics.hpp"

#include <mayag/widget/scroll_view.hpp>
#include <mayag/widget/virtual_list.hpp>

#include <ctime>

namespace rockbottom::gui {

inline constexpr float kProcRow = 28.0f;

/// "% of one core" as a colour: quiet until it matters.
[[nodiscard]] inline Tone cpu_tone(const Theme& t, double cpu) {
    if (cpu < 0.05) return t.text_disabled;
    if (cpu < 25) return t.text_primary;
    return t.readable(cpu < 80 ? t.warning : t.danger);
}

struct ProcCols {
    bool user, trend, io, threads, command;
    [[nodiscard]] static ProcCols fit(float w) { return {w > 700, w > 620, w > 780, w > 860, w > 560}; }
};

/// `sort_by(key)`, `pick(pid)` and `scrolled(op)` are messages.
template <class SortBy, class Pick, class Scrolled_>
[[nodiscard]] inline Node process_table(const ui::OrderedProcs& rows, SortKey sort, bool desc, int selected, const ScrollState& scroll, float w,
                                        SortBy sort_by, Pick pick, Scrolled_ scrolled) {
    const Theme& t = th();
    const Hues hue = hues(t);
    const ProcCols show = ProcCols::fit(w);

    const auto head = [&](const char* s, float width_, std::optional<SortKey> by, bool left = false) -> Node {
        const bool on = by && *by == sort;
        auto label = h(text_owned(std::string(s) + (on ? (desc ? " \u2193" : " \u2191") : "")) | font(t.type(Tier::fine)) | semibold
                       | fg(on ? t.accent : t.text_secondary) | text_align(left ? TextAlign::left : TextAlign::right) | width(pct(100)));
        auto sized = width_ > 0 ? (std::move(label) | width(width_) | shrink(0)).build() : (std::move(label) | grow(1) | min_size(0, 0)).build();
        if (!by) return sized;
        return (node(std::move(sized)) | pointer_cursor | id_of("sort", static_cast<std::size_t>(*by)) | on_click(sort_by(*by))).build();
    };
    std::vector<Node> hd;
    hd.push_back(head("PID", 56, SortKey::Pid));
    hd.push_back(head("NAME", 0, SortKey::Name, true));
    if (show.user) hd.push_back(head("USER", 84, std::nullopt, true));
    if (show.trend) hd.push_back(head("LAST MINUTE", 84, std::nullopt, true));
    hd.push_back(head("CPU", 58, SortKey::Cpu));
    hd.push_back(head("MEMORY", 74, SortKey::Mem));
    if (show.io) hd.push_back(head(os::kWindows ? "I/O" : "DISK", 76, SortKey::Io));
    if (show.threads) hd.push_back(head("THREADS", 64, std::nullopt));

    const auto row = [&](int i) -> Node {
        const std::size_t at = static_cast<std::size_t>(i);
        const ProcInfo& p = *rows.procs[at];
        const bool on = p.pid == selected;
        std::vector<Node> name;
        if (rows.tree && at < rows.prefix.size() && !rows.prefix[at].empty())
            name.push_back((text_owned(rows.prefix[at]) | font(t.type(Tier::small)) | monospace | fg(t.text_disabled) | shrink(0)).build());
        if (p.state == 'R') name.push_back(dot(t.success, 6));
        name.push_back((h(node(txt(p.name.empty() ? "?" : p.name, Tier::body, t.text_primary, true))) | shrink(0) | max_size(260, 30)).build());
        if (show.command && p.cmd != p.name) name.push_back((h(node(txt(p.cmd, Tier::small, t.text_disabled))) | grow(1) | min_size(0, 0) | clip).build());

        std::vector<Node> cells;
        cells.push_back(num_cell(std::to_string(p.pid), 56, t.text_disabled));
        cells.push_back((h(std::move(name)) | gap(7) | align(Align::center) | grow(1) | width(0) | min_size(0, 0) | clip).build());
        if (show.user) cells.push_back(num_cell(p.user, 84, t.text_secondary, false, TextAlign::left));
        if (show.trend)
            cells.push_back((h(node(sparkline(t, ring_values(p.cpu_history, p.hist_len), hue.cpu,
                                              {.height = 18, .capacity = 48, .max = static_cast<float>(std::max(100.0, p.cpu)), .surface = t.surface})))
                             | width(84) | shrink(0)).build());
        cells.push_back(num_cell(ui::fmt::fixed1(p.cpu), 58, cpu_tone(t, p.cpu), p.cpu >= 25));
        cells.push_back(num_cell(humanize_bytes(p.rss), 74, p.mem_share.v > 0.1 ? t.readable(t.warning) : t.text_primary, p.mem_share.v > 0.1));
        if (show.io) {
            const double io = p.io_read.per_sec + p.io_write.per_sec;
            cells.push_back(num_cell(io > 512 ? humanize_rate(ByteRate{io}) : "\u00b7", 76, io > 512 ? t.readable(hue.disk) : t.text_disabled));
        }
        if (show.threads) cells.push_back(num_cell(p.threads > 0 ? std::to_string(p.threads) : "", 64, t.text_secondary));
        return (h(std::move(cells)) | gap(12) | align(Align::center) | pad(0, 10) | height(kProcRow) | width(pct(100)) | radius(5)
                | bg(on ? t.accent.fade(0.18f) : t.surface.fade(0.0f)) | hovered(bg(on ? t.accent.fade(0.24f) : t.text_primary.fade(0.05f)))
                | id_of("proc", static_cast<std::size_t>(p.pid)) | on_click(pick(p.pid))).build();
    };
    const int n = static_cast<int>(rows.procs.size());
    auto body = v(virtual_list(scroll, n, kProcRow, row)) | width(pct(100));
    return (v(h(std::move(hd)) | gap(12) | align(Align::center) | pad(0, 24, 0, 10) | height(24) | width(pct(100)) | shrink(0),
              n == 0 ? (h(node(txt("nothing matches the filter", Tier::small, t.text_disabled))) | pad(12, 10)).build()
                     : (h(node(scroll_view(ctx(), "procs", scroll, std::move(body), scrolled))) | grow(1) | width(pct(100)) | min_size(0, 0)).build())
            | gap(4) | grow(1) | width(pct(100)) | min_size(0, 0)).build();
}

/// Everything about one process, and what you can do to it.
/// `act(sig)` arms a signal (it still asks); `close` hides the panel.
template <class Act, class Close>
[[nodiscard]] inline Node inspector(const ProcInfo& p, float w, Act act, Close close) {
    const Theme& t = th();
    const Hues hue = hues(t);
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    const char* state = p.state == 'R' ? "running" : p.state == 'S' || p.state == 'I' ? "sleeping" : p.state == 'D' ? "waiting on I/O"
                      : p.state == 'T' ? os::kStopped : p.state == 'Z' ? "zombie" : "unknown";
    std::vector<Node> f;
    f.push_back(fact("State", state, p.state == 'Z' || p.state == 'D' ? std::optional<Tone>{t.readable(t.danger)} : std::nullopt));
    f.push_back(fact("User", p.user));
    f.push_back(fact("Memory", humanize_bytes(p.rss)));
    if (p.footprint.value) f.push_back(fact(os::kWindows ? "Private" : "Footprint", humanize_bytes(p.footprint)));
    f.push_back(fact("Disk read", humanize_rate(p.io_read)));
    f.push_back(fact("Disk write", humanize_rate(p.io_write)));
    f.push_back(fact("Threads", std::to_string(p.threads)));
    if (p.fds >= 0) f.push_back(fact(os::kWindows ? "Handles" : "Open files", std::to_string(p.fds)));
    if (p.cpu_ms) f.push_back(fact("CPU time", ui::fmt::cpu_time(p.cpu_ms)));
    if (p.start_sec && now >= p.start_sec) f.push_back(fact("Running for", ui::fmt::age(now - p.start_sec)));
    f.push_back(fact("Parent", std::to_string(p.ppid)));
    if (!p.ports.empty()) {
        std::string ports;
        for (std::size_t i = 0; i < p.ports.size() && i < 4; ++i) ports += (i ? ", " : "") + std::to_string(p.ports[i]);
        if (p.ports.size() > 4) ports += " +" + std::to_string(p.ports.size() - 4);
        f.push_back(fact("Listening on", ports));
    }
    const bool stopped = p.state == 'T';
    return (v(h(v(node(txt(p.name, Tier::title, t.text_primary, true)), node(txt("pid " + std::to_string(p.pid), Tier::small, t.text_disabled)))
                    | gap(2) | grow(1) | min_size(0, 0),
                h(node(icon_node(Icon::close, 14, t.text_secondary))) | size(26, 26) | center | radius(6)
                    | hovered(bg(t.text_primary.fade(0.08f))) | pointer_cursor | on_click(close)) | align(Align::center) | width(pct(100)),
              h(node(txt(ui::fmt::fixed1(p.cpu) + "%", Tier::title, cpu_tone(t, p.cpu), true)), node(txt("of one core", Tier::small, t.text_secondary)))
                  | gap(8) | align(Align::center),
              node(area_chart(t, {.series = {{ring_values(p.cpu_history, p.hist_len), hue.cpu}}, .capacity = 48,
                                  .max = static_cast<float>(std::max(100.0, p.cpu)), .grid = 1, .height = 84, .surface = t.surface})),
              v(std::move(f)) | gap(2) | width(pct(100)),
              v(node((text_owned(p.cmd) | font(t.type(Tier::fine)) | monospace | fg(t.text_secondary) | clamp_lines(5) | width(pct(100))).build()))
                  | pad(8, 10) | radius(6) | bg(t.background) | width(pct(100)) | clip,
              spacer(),
              h(node(push_button(os::kWindows ? "Close" : "End", t.warning, false, act(SIGTERM))),
                node(push_button(os::kWindows ? "End task" : "Force kill", t.danger, false, act(SIGKILL))),
                node(push_button(stopped ? "Resume" : "Pause", t.accent, false, act(stopped ? SIGCONT : SIGSTOP)))) | gap(8))
            | gap(12) | pad(16) | width(w) | shrink(0) | height(pct(100)) | bg(t.surface) | border(1, t.border) | radius(t.radius_medium) | clip).build();
}

}  // namespace rockbottom::gui
