// gui/app.hpp — rb-gui: rockbottom's main screen, drawn by mayag.
//
// The terminal UI's layout, panel for panel, at GPU fidelity. The same
// Sampler and verdict engine run on a background Sub::stream (one sample a
// second; between samples the window sleeps at 0% CPU).
//
//   header      brand pulse · rockbottom · host · kernel        up · procs
//   verdict     ● CALM  headline · detail                     load 2.3 →
//   band        CPU (graph + ram trace + core grid) | MEMORY / NETWORK / DISK
//   processes   PID USER NAME PORT [cpu] CPU MEM MEM% I/O S THR
//   footer      key hints                                     live heartbeat
//
// Responsive the way the TUI is (src/ui/app.hpp dashboard()), with its
// breakpoints mapped from terminal columns to pixels (kCol px per column):
//   narrow  < 96 cols   one stacked column; cores as a heat strip
//   classic             CPU | stat stack band, process table beneath
//   wide    >= 200 cols stats stacked in column 1, processes the full height
// Panels fill the space they're given (graphs grow, never a fixed height);
// whichever of NETWORK / DISK is moving gets the tall slot (the net_star
// rule); table columns shed lowest-rank first as the table narrows.

#pragma once

#include <mayag/mayag.hpp>
#include <mayag/widget/telemetry.hpp>

#include "../core/metrics.hpp"
#include "../core/os_terms.hpp"
#include "../core/sampler.hpp"
#include "../core/signals.hpp"
#include "../core/units.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace rockbottom::gui {

using namespace mayag;
using namespace mayag::dsl;

// ── palette: the TUI's roles (src/ui/theme.hpp pal::*) ──────────────────────────

namespace pal {
inline constexpr Color<Srgb> bg       = rgb<0x090C12>;
inline constexpr Color<Srgb> panel    = rgb<0x0F131B>;
inline constexpr Color<Srgb> raised   = rgb<0x161B26>;
inline constexpr Color<Srgb> border   = rgb<0x1F2633>;
inline constexpr Color<Srgb> rail     = rgb<0x131823>;
inline constexpr Color<Srgb> white    = rgb<0xF5F7FB>;
inline constexpr Color<Srgb> text     = rgb<0xD5DCE7>;
inline constexpr Color<Srgb> label    = rgb<0xA3ADBD>;
inline constexpr Color<Srgb> dim      = rgb<0x768194>;
inline constexpr Color<Srgb> faint    = rgb<0x4A5363>;
inline constexpr Color<Srgb> good     = rgb<0x5BE38E>;
inline constexpr Color<Srgb> warn     = rgb<0xFFD36B>;
inline constexpr Color<Srgb> hot      = rgb<0xFF9F5A>;
inline constexpr Color<Srgb> crit     = rgb<0xFF5A78>;
inline constexpr Color<Srgb> blue     = rgb<0x6EA8FF>;
inline constexpr Color<Srgb> mauve    = rgb<0xB98CFF>;
inline constexpr Color<Srgb> teal     = rgb<0x3FE0C5>;
inline constexpr Color<Srgb> sky      = rgb<0x5CD5FF>;
inline constexpr Color<Srgb> pink     = rgb<0xFF7AC6>;
// domain accents — cpu blue · mem mauve · disk teal · net green · gpu sky · proc pink
inline constexpr Color<Srgb> cpu_ac   = blue;
inline constexpr Color<Srgb> mem_ac   = mauve;
inline constexpr Color<Srgb> disk_ac  = teal;
inline constexpr Color<Srgb> net_ac   = good;
inline constexpr Color<Srgb> proc_ac  = pink;
}  // namespace pal

/// The TUI's load ramp (theme.hpp load_color): <55% good, <80% warn, <92% hot.
[[nodiscard]] inline Color<Srgb> load_color(double f) {
    return f < 0.55 ? pal::good : f < 0.80 ? pal::warn : f < 0.92 ? pal::hot : pal::crit;
}
/// The same ramp as a continuous gradient, for meters coloured by position.
[[nodiscard]] inline const std::vector<GradientStop>& load_ramp() {
    static const std::vector<GradientStop> r = {
        {0.00f, pal::good}, {0.50f, pal::good}, {0.68f, pal::warn}, {0.86f, pal::hot}, {1.00f, pal::crit}};
    return r;
}
/// Per-process CPU (proc_panel.hpp cpu_color): % of one core.
[[nodiscard]] inline Color<Srgb> cpu_color(double pct) {
    return pct < 25 ? pal::good : pct < 60 ? pal::warn : pct < 85 ? pal::hot : pal::crit;
}

[[nodiscard]] constexpr Theme make_look() {
    Theme t = make_theme(rgb<0x6EA8FF>, Mode::dark);
    t.background     = pal::bg;
    t.surface        = pal::panel;
    t.surface_raised = pal::raised;
    t.border         = pal::border;
    t.text_primary   = pal::text;
    t.text_secondary = pal::label;
    t.text_disabled  = pal::faint;
    t.success        = pal::good;
    t.warning        = pal::warn;
    t.danger         = pal::crit;
    t.font_size      = 13.0f;
    return t;
}
inline constexpr Theme kLook = make_look();

/// One terminal column, in logical pixels: the TUI's breakpoints map through it.
inline constexpr float kCol = 8.0f;

// ── formatting (fmt.hpp / units.hpp, GUI spacing) ───────────────────────────────

[[nodiscard]] inline std::string percent(double frac) {
    char b[16];
    std::snprintf(b, sizeof b, "%d%%", static_cast<int>(std::lround(std::clamp(frac, 0.0, 9.99) * 100.0)));
    return b;
}
[[nodiscard]] inline std::string bytes(double n) {
    static constexpr const char* kUnit[] = {"B", "K", "M", "G", "T", "P"};
    int u = 0;
    while (n >= 1024.0 && u < 5) { n /= 1024.0; ++u; }
    char b[24];
    if (u == 0) std::snprintf(b, sizeof b, "%.0f%s", n, kUnit[u]);
    else        std::snprintf(b, sizeof b, n < 10.0 ? "%.1f%s" : "%.0f%s", n, kUnit[u]);
    return b;
}
[[nodiscard]] inline std::string rate(double n) { return bytes(n) + "/s"; }
[[nodiscard]] inline std::string fixed1(double v) { char b[24]; std::snprintf(b, sizeof b, "%.1f", v); return b; }

// ── the program ─────────────────────────────────────────────────────────────────

inline constexpr std::size_t kHistory = 120;   // two minutes at 1 s

struct History {
    std::vector<float> v;
    void push(float x) {
        if (v.size() == kHistory) v.erase(v.begin());
        v.push_back(x);
    }
};

enum class Sort { Cpu, Mem, Io, Pid, Name, Port };

struct App {
    struct Pending { int pid = 0; std::string name; int sig = SIGTERM; std::uint64_t start = 0; };

    struct Model {
        Snapshot snap;
        bool     have = false;
        bool     paused = false;
        std::uint64_t ticks = 0;
        History cpu, ram, rd, wr;
        std::vector<History> cores;
        std::map<std::string, std::pair<History, History>> nets;   // name → rx, tx
        Sort sort = Sort::Cpu;
        bool desc = true;
        int  sel_pid = 0;            // 0: the top row
        int  sel_row = 0;            // where it sat last frame, for ↑↓ when sel_pid vanishes
        std::optional<Pending> pending;
        std::string toast;
        bool toast_error = false;
        int  toast_ttl = 0;
        Animated<float> pulse{0.0f}; // the verdict frame flares when health degrades
    };

    struct Sampled { Snapshot snap; };
    struct Tick { double dt; };
    struct SortBy { Sort by; };
    struct Select { int pid; };
    struct Move { int by; };
    struct Arm { int pid; int sig; };
    struct Confirm {};
    struct Cancel {};
    struct Pause {};
    struct Quit {};
    using Msg = std::variant<Sampled, Tick, SortBy, Select, Move, Arm, Confirm, Cancel, Pause, Quit>;
    using Cmd = mayag::Cmd<Msg, set_title>;
    using Sub = mayag::Sub<Msg>;

    static Cmd init(Model&) { return SetTitle{"rockbottom"}; }

    // ── update ───────────────────────────────────────────────────────────────

    static Cmd update(Model& m, Sampled e) {
        if (m.paused && m.have) return {};
        const Health before = m.snap.verdict.level;
        const bool first = !m.have;
        m.snap = std::move(e.snap);
        m.have = true;
        ++m.ticks;
        if (m.toast_ttl > 0 && --m.toast_ttl == 0) m.toast.clear();
        const Snapshot& s = m.snap;
        m.cpu.push(static_cast<float>(s.cpu.total.v));
        m.ram.push(static_cast<float>(s.mem.usage().v));
        m.rd.push(static_cast<float>(s.disk_io.read.per_sec));
        m.wr.push(static_cast<float>(s.disk_io.write.per_sec));
        m.cores.resize(s.cpu.cores.size());
        for (std::size_t i = 0; i < s.cpu.cores.size(); ++i) m.cores[i].push(static_cast<float>(s.cpu.cores[i].usage.v));
        for (const auto& n : s.nets) {
            auto& [rx, tx] = m.nets[n.name];
            rx.push(static_cast<float>(n.rx.per_sec));
            tx.push(static_cast<float>(n.tx.per_sec));
        }
        if (!first && static_cast<int>(s.verdict.level) > static_cast<int>(before)) {
            m.pulse.snap(1.0f);
            m.pulse.to(0.0f);
        }
        return {};
    }
    static Cmd update(Model& m, Tick e) { m.pulse.step(e.dt); return {}; }
    static Cmd update(Model& m, SortBy e) {
        if (m.sort == e.by) m.desc = !m.desc;
        else { m.sort = e.by; m.desc = e.by != Sort::Name && e.by != Sort::Pid; }
        return {};
    }
    static Cmd update(Model& m, Select e) { m.sel_pid = e.pid; return {}; }
    static Cmd update(Model& m, Move e) {
        const auto rows = ordered(m);
        if (rows.empty()) return {};
        int at = row_of(rows, m.sel_pid, m.sel_row);
        at = std::clamp(at + e.by, 0, static_cast<int>(rows.size()) - 1);
        m.sel_pid = rows[static_cast<std::size_t>(at)]->pid;
        m.sel_row = at;
        return {};
    }
    static Cmd update(Model& m, Arm e) {
        for (const auto& p : m.snap.procs)
            if (p.pid == e.pid) { m.pending = Pending{p.pid, p.name, e.sig, p.start_sec}; break; }
        return {};
    }
    static Cmd update(Model& m, Confirm) {
        if (!m.pending) return {};
        const Pending p = *m.pending;
        m.pending.reset();
        // the pid-reuse guard: still the process we armed against?
        bool same = false;
        for (const auto& q : m.snap.procs) if (q.pid == p.pid) same = q.start_sec == p.start;
        std::string err = same ? signal_process(p.pid, p.sig) : std::string("it already exited");
        m.toast_error = !err.empty();
        m.toast = err.empty() ? std::string(p.sig == SIGKILL ? os::kKilledVerb : "asked ") + p.name
                                    + (p.sig == SIGKILL ? "" : (os::kWindows ? " to close" : " to exit"))
                              : p.name + ": " + err;
        m.toast_ttl = 4;
        return {};
    }
    static Cmd update(Model& m, Cancel) { m.pending.reset(); return {}; }
    static Cmd update(Model& m, Pause) { m.paused = !m.paused; return {}; }
    static Cmd update(Model&, Quit) { return Cmd::quit(); }

    static Sub subscribe(const Model& m) {
        return Sub::batch(
            Sub::stream("sampler", [](mayag::Sink<Msg> out, std::stop_token st) {
                using namespace std::chrono_literals;
                Sampler sampler;
                out.send(Sampled{sampler.sample(SortKey::Cpu, true)});
                while (!st.stop_requested()) {
                    for (int i = 0; i < 10 && !st.stop_requested(); ++i) std::this_thread::sleep_for(100ms);
                    if (st.stop_requested()) break;
                    out.send(Sampled{sampler.sample(SortKey::Cpu)});
                }
            }),
            when(m.pulse.animating(), Sub::on_frame([](double dt) -> Msg { return Tick{dt}; })));
    }

    static std::optional<Msg> on(const Model& m, const KeyEvent& k) {
        if (m.pending) {
            if (k.key == Key::y || k.key == Key::enter) return Confirm{};
            if (k.key == Key::n || k.key == Key::escape) return Cancel{};
            return std::nullopt;
        }
        const int pid = selected_pid(m);
        switch (k.key) {
            case Key::q:         return Quit{};
            case Key::up:        return Move{-1};
            case Key::down:      return Move{1};
            case Key::k:         return k.mods.shift ? std::optional<Msg>{Arm{pid, SIGKILL}} : std::optional<Msg>{Move{-1}};
            case Key::j:         return Move{1};
            case Key::page_up:   return Move{-15};
            case Key::page_down: return Move{15};
            case Key::home:
            case Key::g:         return k.mods.shift ? Move{1 << 20} : Move{-(1 << 20)};
            case Key::end:       return Move{1 << 20};
            case Key::space:
            case Key::p:         return Pause{};
            case Key::c:         return SortBy{Sort::Cpu};
            case Key::m:         return SortBy{Sort::Mem};
            case Key::i:         return SortBy{Sort::Io};
            case Key::n:         return SortBy{Sort::Name};
            case Key::o:         return SortBy{Sort::Port};
            case Key::s:         return SortBy{next_sort(m.sort)};
            case Key::x:
            case Key::del:       return pid > 0 ? std::optional<Msg>{Arm{pid, SIGTERM}} : std::nullopt;
            default:             break;
        }
        if (k.key == Key::p && k.mods.shift) return SortBy{Sort::Pid};
        return std::nullopt;
    }
    static std::optional<Msg> on(const Model& m, const ScrollEvent& e) {
        if (e.delta.y == 0.0f || m.pending) return std::nullopt;
        return Move{e.delta.y > 0.0f ? -3 : 3};
    }
    static std::optional<Msg> on(const Model&, const CloseRequest&) { return Quit{}; }

    // ── the process order (shared by the view and ↑↓) ────────────────────────

    [[nodiscard]] static Sort next_sort(Sort s) {
        switch (s) {
            case Sort::Cpu:  return Sort::Mem;
            case Sort::Mem:  return Sort::Io;
            case Sort::Io:   return Sort::Pid;
            case Sort::Pid:  return Sort::Name;
            case Sort::Name: return Sort::Port;
            case Sort::Port: return Sort::Cpu;
        }
        return Sort::Cpu;
    }
    [[nodiscard]] static double io_of(const ProcInfo& p) { return p.io_read.per_sec + p.io_write.per_sec; }

    [[nodiscard]] static std::vector<const ProcInfo*> ordered(const Model& m) {
        std::vector<const ProcInfo*> rows;
        rows.reserve(m.snap.procs.size());
        for (const auto& p : m.snap.procs) if (p.pid != 0) rows.push_back(&p);
        const bool d = m.desc;
        std::stable_sort(rows.begin(), rows.end(), [&](const ProcInfo* a, const ProcInfo* b) {
            const auto cmp = [d](auto x, auto y) { return d ? x > y : x < y; };
            switch (m.sort) {
                case Sort::Cpu:  return cmp(a->cpu, b->cpu);
                case Sort::Mem:  return cmp(a->rss.value, b->rss.value);
                case Sort::Io:   return cmp(io_of(*a), io_of(*b));
                case Sort::Pid:  return cmp(a->pid, b->pid);
                case Sort::Name: return cmp(a->name, b->name);
                case Sort::Port: {
                    const int pa = a->ports.empty() ? (d ? -1 : 1 << 20) : a->ports.front();
                    const int pb = b->ports.empty() ? (d ? -1 : 1 << 20) : b->ports.front();
                    return cmp(pa, pb);
                }
            }
            return false;
        });
        return rows;
    }
    [[nodiscard]] static int row_of(const std::vector<const ProcInfo*>& rows, int pid, int fallback) {
        for (std::size_t i = 0; i < rows.size(); ++i) if (rows[i]->pid == pid) return static_cast<int>(i);
        return std::clamp(fallback, 0, std::max(0, static_cast<int>(rows.size()) - 1));
    }
    [[nodiscard]] static int selected_pid(const Model& m) {
        const auto rows = ordered(m);
        if (rows.empty()) return 0;
        return rows[static_cast<std::size_t>(row_of(rows, m.sel_pid, m.sel_row))]->pid;
    }

    // ── small pieces ──────────────────────────────────────────────────────────

    static Node txt(std::string s, Tier tier, Color<Srgb> c, bool strong = false) {
        auto e = text_owned(std::move(s)) | font(kLook.type(tier)) | fg(c);
        if (strong) return (std::move(e) | bold).build();
        return std::move(e).build();
    }
    static Node mono(std::string s, Color<Srgb> c, float w, bool strong = false, TextAlign a = TextAlign::right) {
        auto e = text_owned(std::move(s)) | font(kLook.type(Tier::small)) | fg(c) | width(w) | text_align(a);
        if (strong) return (std::move(e) | semibold).build();
        return std::move(e).build();
    }
    // "── label value": the TUI's legend, with a real line swatch
    static Node legend(Color<Srgb> c, std::string label, std::string value, Color<Srgb> value_ink) {
        return (h(box() | size(14, 2) | radius(1) | bg(c),
                  text_owned(std::move(label)) | font(kLook.type(Tier::small)) | fg(c),
                  text_owned(std::move(value)) | font(kLook.type(Tier::small)) | semibold | fg(value_ink))
                | gap(6) | align(Align::center)).build();
    }
    static Node spark(const std::vector<float>& v, Color<Srgb> c, float w, float h, float max = 0.0f) {
        auto box_ = h_list(std::vector<Node>{sparkline(kLook, v, c, {.height = h, .capacity = 48, .max = max})}) | height(h);
        if (w > 0.0f) return (std::move(box_) | width(w)).build();
        return (std::move(box_) | grow(1)).build();
    }

    // A panel: rounded frame tinted toward its accent, "glyph TITLE" at the
    // top left and a chip at the top right, as the TUI's Panel draws them.
    static Node panel(const char* glyph, std::string title, Color<Srgb> ac, std::string chip,
                      std::vector<Node> body, float grow_by = 0.0f) {
        std::vector<Node> rows;
        rows.push_back((h(text_of(glyph) | font(kLook.type(Tier::body)) | fg(ac),
                          text_owned(std::move(title)) | font(kLook.type(Tier::fine)) | bold | tracking(1.4f) | fg(ac),
                          spacer(),
                          text_owned(std::move(chip)) | font(kLook.type(Tier::fine)) | fg(pal::dim))
                        | gap(8) | align(Align::center)).build());
        for (auto& b : body) rows.push_back(std::move(b));
        auto card = v(std::move(rows)) | gap(10) | pad(12, 14) | bg(pal::panel)
                  | border(1, mix(pal::border, ac, 0.25f)) | radius(12);
        if (grow_by > 0.0f) return (std::move(card) | grow(grow_by)).build();
        return std::move(card).build();
    }

    // A chart with the TUI's y-axis: labels down its left edge.
    static Node chart_with_axis(Node chart, std::vector<std::string> labels, float axis_w) {
        std::vector<Node> ax;
        for (auto& l : labels)
            ax.push_back((text_owned(std::move(l)) | font(kLook.type(Tier::fine)) | fg(pal::faint)
                          | width(axis_w) | text_align(TextAlign::right)).build());
        return (h(v(std::move(ax)) | justify(Justify::space_between) | width(axis_w),
                  std::move(chart))
                | gap(8) | align(Align::stretch) | grow(1) | min_size(0.0f, 56.0f)).build();
    }

    // ── header ────────────────────────────────────────────────────────────────

    static Node header(const Model& m) {
        const Snapshot& s = m.snap;
        // the brand pulse: the last six CPU samples as bars, mauve to blue
        std::vector<Node> bars;
        for (int i = 0; i < 6; ++i) {
            const auto& hv = m.cpu.v;
            const int at = static_cast<int>(hv.size()) - 6 + i;
            const float f = at >= 0 ? std::max(hv[static_cast<std::size_t>(at)], 0.05f) : 0.05f;
            bars.push_back((box() | size(4, 4 + 16 * f) | radius(1.5f)
                            | bg(mix(pal::mauve, pal::blue, static_cast<float>(i) / 5.0f))).build());
        }
        std::vector<Node> right;
        if (s.battery.present) {
            const auto bc = s.battery.charging ? pal::good : s.battery.percent < 20 ? pal::crit
                          : s.battery.percent < 40 ? pal::warn : pal::label;
            right.push_back(txt(std::string(s.battery.charging ? "\xe2\x9a\xa1 " : "\xe2\x96\xa0 ") + std::to_string(s.battery.percent) + "%",
                                Tier::small, bc, true));
        }
        if (s.uptime_sec > 0) right.push_back(txt("up " + humanize_duration(s.uptime_sec), Tier::small, pal::label));
        right.push_back((h(txt(std::to_string(s.proc_count), Tier::small, pal::text, true),
                           txt("procs", Tier::small, pal::dim),
                           txt(std::to_string(s.running), Tier::small, pal::good, true),
                           txt("running", Tier::small, pal::dim)) | gap(5) | align(Align::center)).build());
        return (h(h(std::move(bars)) | gap(2) | align(Align::end) | height(20),
                  h(text_of("rockbottom") | font(kLook.type(Tier::large)) | bold | fg(pal::white),
                    text_of("rb") | font(kLook.type(Tier::small)) | fg(pal::faint)) | gap(6) | align(Align::end),
                  txt(s.hostname, Tier::body, pal::sky, true),
                  txt(s.kernel, Tier::small, pal::dim),
                  m.paused ? (h(text_of("\xe2\x8f\xb8 PAUSED") | font(kLook.type(Tier::fine)) | bold | fg(pal::bg))
                              | pad(3, 8) | radius(6) | bg(pal::warn)).build()
                           : (box() | size(0, 0)).build(),
                  spacer(),
                  h(std::move(right)) | gap(16) | align(Align::center))
                | gap(14) | align(Align::center) | pad(2, 4)).build();
    }

    // ── verdict banner ────────────────────────────────────────────────────────

    struct Look { const char* glyph; const char* word; Color<Srgb> c; };
    [[nodiscard]] static Look health(Health h) {
        switch (h) {
            case Health::Calm:     return {"\xe2\x97\x8f", "CALM", pal::good};
            case Health::Busy:     return {"\xe2\x97\x86", "BUSY", pal::blue};
            case Health::Stressed: return {"\xe2\x96\xb2", "STRESSED", pal::hot};
            case Health::Critical: return {"\xe2\x9c\x96", "CRITICAL", pal::crit};
        }
        return {"\xe2\x97\x8f", "CALM", pal::good};
    }

    static Node verdict(const Model& m) {
        const Snapshot& s = m.snap;
        const Look lk = health(s.verdict.level);
        const float pulse = m.pulse.value();
        const auto frame = mix(lk.c, pal::white, 0.25f * pulse);
        std::string head = m.have ? s.verdict.headline : std::string("Taking the first readings\xe2\x80\xa6");

        // top-right: load 1-min with its trend against the 15-min, and PSI
        const double la1 = s.cpu.loadavg[0], la15 = s.cpu.loadavg[2];
        const char* arrow = la1 > 1.3 * la15 ? "\xe2\x86\x97" : la1 < 0.7 * la15 ? "\xe2\x86\x98" : "\xe2\x86\x92";
        char lb[48];
        std::snprintf(lb, sizeof lb, "load %.2f %s", la1, arrow);
        std::string load = lb;
        const auto psi = [&](const char* name, const PsiEntry& e) {
            if (e.available && e.some_avg10 >= 5.0) load += std::string("  \xc2\xb7  ") + name + " stall " + percent(e.some_avg10 / 100.0);
        };
        psi("cpu", s.psi.cpu); psi("mem", s.psi.mem); psi("io", s.psi.io);

        std::vector<Node> line;
        line.push_back((h(text_owned(std::string(lk.glyph) + " " + lk.word) | font(kLook.type(Tier::fine)) | bold
                              | tracking(1.2f) | fg(pal::bg))
                        | pad(4, 10) | radius(7) | bg(lk.c) | shadow(10, lk.c.fade(0.45f), {0, 0})).build());
        line.push_back((text_owned(std::move(head)) | font(kLook.type(Tier::large)) | bold | fg(lk.c)).build());
        if (m.have && !s.verdict.detail.empty()) {
            line.push_back(txt("\xc2\xb7", Tier::body, pal::faint));
            line.push_back((text_owned(s.verdict.detail) | font(kLook.type(Tier::body)) | fg(pal::label) | grow(1)).build());
        } else {
            line.push_back(spacer().build());
        }
        line.push_back(txt(std::move(load), Tier::small, pal::dim));
        return (h(std::move(line)) | gap(12) | align(Align::center) | pad(12, 16)
                | linear_gradient(mix(pal::panel, lk.c, 0.10f + 0.10f * pulse), pal::panel, {0, 0}, {1, 0})
                | border(1.5f, frame.fade(0.55f + 0.45f * pulse)) | radius(12)
                | shadow(6 + 18 * pulse, lk.c.fade(0.12f + 0.35f * pulse), {0, 0})).build();
    }

    // ── CPU ──────────────────────────────────────────────────────────────────

    static Node cpu_panel(const Model& m, int cols, bool heat_strip, float grow_by) {
        const CpuInfo& c = m.snap.cpu;
        const double total = c.total.v;
        std::vector<Node> body;
        body.push_back((h(txt("ALL", Tier::small, pal::cpu_ac, true),
                          txt(percent(total), Tier::large, load_color(total), true),
                          spacer(),
                          node(legend(load_color(total), "cpu", percent(total), pal::text)),
                          node(legend(pal::mem_ac, "ram", percent(m.snap.mem.usage().v), pal::text)))
                        | gap(10) | align(Align::center)).build());
        body.push_back(chart_with_axis(
            area_chart(kLook, {.series = {{m.cpu.v, load_color(total)}, {m.ram.v, pal::mem_ac, false}},
                               .capacity = kHistory, .max = 1.0f, .height = 0, .surface = pal::panel}),
            {"100", "75", "50", "25", "0"}, 22));

        const int n = static_cast<int>(c.cores.size());
        if (n > 0 && heat_strip) {
            std::vector<float> loads;
            for (const auto& k : c.cores) loads.push_back(static_cast<float>(k.usage.v));
            body.push_back((h(txt(c.hetero() ? "P\xc2\xb7" "E" : "cores", Tier::fine, pal::dim) | width(40),
                              h(node(heat_cells(kLook, std::move(loads), {.columns = n, .cell_height = 12, .gap = 3,
                                                                       .surface = pal::panel}))) | grow(1))
                            | gap(8) | align(Align::center)).build());
        } else if (n > 0) {
            // the per-core grid, column-major like the TUI's
            const int per = (n + cols - 1) / cols;
            const bool hetero = c.hetero();
            std::vector<Node> columns;
            for (int col = 0; col < cols; ++col) {
                std::vector<Node> cells;
                for (int r = 0; r < per; ++r) {
                    const int i = col * per + r;
                    if (i >= n) break;
                    const CpuCore& k = c.cores[static_cast<std::size_t>(i)];
                    const double f = k.usage.v;
                    char id[16];
                    if (hetero && k.kind != CoreKind::Unknown) std::snprintf(id, sizeof id, "%d\xc2\xb7%s", i, k.kind == CoreKind::Eff ? "E" : "P");
                    else std::snprintf(id, sizeof id, "%d", i);
                    const auto idc = k.kind == CoreKind::Eff ? mix(pal::cpu_ac, pal::dim, 0.55f) : pal::cpu_ac;
                    const std::vector<float> empty;
                    const auto& hist = static_cast<std::size_t>(i) < m.cores.size() ? m.cores[static_cast<std::size_t>(i)].v : empty;
                    const auto sc = f < 0.03 ? mix(load_color(f), pal::panel, 0.45f) : load_color(f);
                    cells.push_back((h(mono(id, idc, hetero ? 34 : 22, true, TextAlign::left),
                                       mono(percent(f), load_color(f), 34),
                                       h(node(meter(kLook, static_cast<float>(f), {.height = 6, .ramp = load_ramp()})))
                                           | grow(1) | align(Align::center),
                                       spark(hist, sc, 52, 16, 1.0f))
                                     | gap(8) | align(Align::center) | height(18)).build());
                }
                columns.push_back((v(std::move(cells)) | gap(4) | grow(1)).build());
            }
            body.push_back((h(std::move(columns)) | gap(20)).build());
        }
        std::string model = c.model;
        if (model.size() > 48) model = model.substr(0, 47) + "\xe2\x80\xa6";
        std::string chip = c.temp_c > 1 ? std::to_string(static_cast<int>(c.temp_c)) + "\xc2\xb0" "C" : std::string();
        return panel("\xe2\x97\x88", "CPU  \xc2\xb7  " + model, pal::cpu_ac, std::move(chip), std::move(body), grow_by);
    }

    // ── MEMORY ───────────────────────────────────────────────────────────────

    static Node mem_row(const char* lbl, double f, Color<Srgb> pc, MeterProps mp, std::string right) {
        return (h(mono(lbl, pal::mem_ac, 36, true, TextAlign::left),
                  mono(percent(f), pc, 40, true),
                  h(node(meter(kLook, static_cast<float>(f), mp))) | grow(1) | align(Align::center),
                  mono(std::move(right), pal::label, 120))
                | gap(10) | align(Align::center)).build();
    }

    static Node mem_panel(const Model& m) {
        const MemInfo& mi = m.snap.mem;
        std::vector<Node> body;
        const double used = mi.usage().v;
        body.push_back(mem_row("RAM", used, load_color(used), {.height = 7, .ramp = load_ramp()},
                               bytes(static_cast<double>(mi.used.value)) + " / " + bytes(static_cast<double>(mi.total.value))));
        if (mi.swap_total.value > 0) {
            const double traffic = mi.swap_in.per_sec + mi.swap_out.per_sec;
            const auto sc = traffic > 8.0 * 1048576 ? pal::crit : traffic > 1048576 ? pal::hot
                          : traffic > 65536 ? pal::warn : pal::mauve;
            std::string right = traffic > 1024 ? "paging " + rate(traffic)
                              : bytes(static_cast<double>(mi.swap_used.value)) + " / " + bytes(static_cast<double>(mi.swap_total.value));
            body.push_back(mem_row(os::kSwapShort, mi.swap_usage().v, traffic > 65536 ? sc : pal::dim,
                                   {.height = 7, .tone = sc, .glow = false}, std::move(right)));
        }
        std::string chip = "cache " + bytes(static_cast<double>(mi.cached.value)) + "   free "
                         + bytes(static_cast<double>(mi.available.value)) + "   \xc2\xb7   " + percent(used) + " used";
        return panel("\xe2\x96\xa4", "MEMORY", pal::mem_ac, std::move(chip), std::move(body));
    }

    // ── NETWORK ──────────────────────────────────────────────────────────────

    static Node net_panel(const Model& m, bool star, float grow_by) {
        const auto& nets = m.snap.nets;
        std::vector<Node> body;
        if (nets.empty()) {
            body.push_back(txt("no active interfaces", Tier::small, pal::dim));
            return panel("\xe2\x87\x85", "NETWORK", pal::net_ac, "", std::move(body), grow_by);
        }
        double rx = 0, tx = 0;
        for (const auto& n : nets) { rx += n.rx.per_sec; tx += n.tx.per_sec; }
        if (star) {
            // the busiest interface over the window carries the mountain
            const NetIface* main = &nets.front();
            double best = -1;
            for (const auto& n : nets) {
                double sum = 0;
                if (auto it = m.nets.find(n.name); it != m.nets.end()) {
                    for (float x : it->second.first.v) sum += x;
                    for (float x : it->second.second.v) sum += x;
                }
                if (sum > best) { best = sum; main = &n; }
            }
            const auto it = m.nets.find(main->name);
            std::vector<float> r, t;
            if (it != m.nets.end()) { r = it->second.first.v; t = it->second.second.v; }
            float peak = 1024.0f;
            for (float x : r) peak = std::max(peak, x);
            for (float x : t) peak = std::max(peak, x);
            std::string name = main->name.size() > 14 ? main->name.substr(0, 13) + "\xe2\x80\xa6" : main->name;
            body.push_back((h(txt(std::move(name), Tier::small, pal::net_ac, true), spacer(),
                              node(legend(pal::good, "down", rate(main->rx.per_sec), pal::text)),
                              node(legend(pal::hot, "up", rate(main->tx.per_sec), pal::text)))
                            | gap(12) | align(Align::center)).build());
            body.push_back(chart_with_axis(
                area_chart(kLook, {.series = {{std::move(r), pal::good}, {std::move(t), pal::hot, false}},
                                   .capacity = kHistory, .max = peak * 1.05f, .grid = 1, .height = 0,
                                   .gamma = 0.5f, .surface = pal::panel}),
                {rate(peak), "", "0"}, 52));
        }
        int shown = 0;
        for (const auto& n : nets) {
            if (shown == 4) break;
            ++shown;
            const bool live = n.rx.per_sec >= 1 || n.tx.per_sec >= 1;
            const auto it = m.nets.find(n.name);
            std::vector<float> r, t;
            if (it != m.nets.end()) { r = it->second.first.v; t = it->second.second.v; }
            std::string name = n.name.size() > 12 ? n.name.substr(0, 11) + "\xe2\x80\xa6" : n.name;
            const auto down = live ? pal::good : mix(pal::good, pal::panel, 0.5f);
            const auto up = live ? pal::hot : mix(pal::hot, pal::panel, 0.5f);
            body.push_back((h(mono(std::move(name), live ? pal::net_ac : pal::dim, 96, true, TextAlign::left),
                              txt("\xe2\x96\xbc", Tier::fine, down),
                              mono(rate(n.rx.per_sec), n.rx.per_sec >= 1 ? pal::text : pal::faint, 64),
                              h(node(spark(r, pal::good, 0, 16))) | grow(1),
                              txt("\xe2\x96\xb2", Tier::fine, up),
                              mono(rate(n.tx.per_sec), n.tx.per_sec >= 1 ? pal::text : pal::faint, 64),
                              h(node(spark(t, pal::hot, 0, 16))) | grow(1))
                            | gap(8) | align(Align::center)).build());
        }
        if (static_cast<int>(nets.size()) > shown)
            body.push_back(txt(std::to_string(nets.size() - static_cast<std::size_t>(shown)) + " more", Tier::fine, pal::dim));
        return panel("\xe2\x87\x85", "NETWORK", pal::net_ac, "\xe2\x96\xbc " + rate(rx) + "   \xe2\x96\xb2 " + rate(tx),
                     std::move(body), grow_by);
    }

    // ── DISK ─────────────────────────────────────────────────────────────────

    static Node disk_panel(const Model& m, bool star, float grow_by, float width_px) {
        const DiskIO& io = m.snap.disk_io;
        std::vector<Node> body;
        if (star) {
            float peak = 64.0f * 1024.0f;
            for (float x : m.rd.v) peak = std::max(peak, x);
            for (float x : m.wr.v) peak = std::max(peak, x);
            body.push_back((h(txt(os::kWindows ? "I/O" : "I/O", Tier::small, pal::disk_ac, true), spacer(),
                              node(legend(pal::disk_ac, "read", rate(io.read.per_sec), pal::text)),
                              node(legend(pal::pink, "write", rate(io.write.per_sec), pal::text)))
                            | gap(12) | align(Align::center)).build());
            body.push_back(chart_with_axis(
                area_chart(kLook, {.series = {{m.rd.v, pal::disk_ac}, {m.wr.v, pal::pink, false}},
                                   .capacity = kHistory, .max = peak * 1.05f, .grid = 1, .height = 0,
                                   .gamma = 0.5f, .surface = pal::panel}),
                {rate(peak), "", "0"}, 52));
        }
        body.push_back((h(mono("I/O", pal::disk_ac, 96, true, TextAlign::left),
                          txt("\xe2\x96\xbc", Tier::fine, pal::sky),
                          mono(rate(io.read.per_sec), io.read.per_sec >= 1 ? pal::text : pal::faint, 64),
                          h(node(spark(m.rd.v, pal::sky, 0, 16))) | grow(1),
                          txt("\xe2\x96\xb2", Tier::fine, pal::pink),
                          mono(rate(io.write.per_sec), io.write.per_sec >= 1 ? pal::text : pal::faint, 64),
                          h(node(spark(m.wr.v, pal::pink, 0, 16))) | grow(1))
                        | gap(8) | align(Align::center)).build());
        // mounts, fullest first; columns shed as the panel narrows
        std::vector<const DiskInfo*> mounts;
        for (const auto& d : m.snap.disks) if (d.total.value > 0) mounts.push_back(&d);
        std::stable_sort(mounts.begin(), mounts.end(), [](const DiskInfo* a, const DiskInfo* b) { return a->usage().v > b->usage().v; });
        const bool badge = width_px >= 46 * kCol, cap = width_px >= 34 * kCol, pctc = width_px >= 20 * kCol;
        for (const DiskInfo* d : mounts) {
            const double f = d->usage().v;
            std::string mnt = d->mount.size() > 10 ? "\xe2\x80\xa6" + d->mount.substr(d->mount.size() - 9) : d->mount;
            std::vector<Node> row;
            row.push_back(mono(std::move(mnt), pal::text, 96, true, TextAlign::left));
            if (pctc) row.push_back(mono(percent(f), load_color(f), 40, true));
            row.push_back((h(node(meter(kLook, static_cast<float>(f), {.height = 6, .tone = load_color(f), .glow = false})))
                           | grow(1) | align(Align::center)).build());
            if (cap) row.push_back(mono(bytes(static_cast<double>(d->used.value)) + " / " + bytes(static_cast<double>(d->total.value)), pal::label, 110));
            if (badge) row.push_back((h(text_owned(d->fstype) | font(kLook.type(Tier::fine)) | fg(pal::dim))
                                      | pad(1, 6) | radius(5) | border(1, pal::border) | width(64) | justify(Justify::center)).build());
            body.push_back((h(std::move(row)) | gap(10) | align(Align::center)).build());
        }
        if (mounts.empty()) body.push_back(txt("no mounted disks", Tier::small, pal::dim));
        return panel("\xe2\x97\x87", "DISK", pal::disk_ac, "", std::move(body), grow_by);
    }

    // ── PROCESSES ────────────────────────────────────────────────────────────

    struct Col { const char* head; float w; int keep; TextAlign al; std::optional<Sort> by; };

    static Node proc_panel(const Model& m, float table_w, float rows_h, float grow_by) {
        const Snapshot& s = m.snap;
        const Ctx& c = ctx();
        const auto rows = ordered(m);
        constexpr float kRow = 30.0f;
        const int fit = std::max(3, static_cast<int>((rows_h - 80.0f) / (kRow + 2.0f)));
        const int sel = row_of(rows, m.sel_pid, m.sel_row);
        int top = std::clamp(sel - fit / 2, 0, std::max(0, static_cast<int>(rows.size()) - fit));
        if (sel < fit) top = 0;
        const double total_ram = static_cast<double>(s.mem.total.value);

        // columns, shed lowest keep first: PORT(1) I/O(2) meter(3) THR(4) MEM%(5)
        std::vector<Col> cols = {
            {"PID", 64, 9, TextAlign::right, Sort::Pid},
            {"USER", 92, 9, TextAlign::left, std::nullopt},
            {"NAME", 0, 9, TextAlign::left, Sort::Name},
            {"PORT", 76, 1, TextAlign::right, Sort::Port},
            {"", 96, 3, TextAlign::left, std::nullopt},
            {"CPU", 56, 9, TextAlign::right, Sort::Cpu},
            {"MEM", 70, 9, TextAlign::right, Sort::Mem},
            {"MEM%", 54, 5, TextAlign::right, Sort::Mem},
            {os::kWindows ? "I/O" : "DISK", 80, 2, TextAlign::right, Sort::Io},
            {"S", 22, 9, TextAlign::center, std::nullopt},
            {"THR", 48, 4, TextAlign::right, std::nullopt},
        };
        const auto fixed = [&] {
            float sum = 0;
            for (const auto& k : cols) sum += k.w + 12.0f;
            return sum;
        };
        for (int rank = 1; rank <= 5 && table_w - 28.0f - fixed() < 220.0f; ++rank)
            std::erase_if(cols, [rank](const Col& k) { return k.keep == rank; });

        // header
        std::vector<Node> hdr;
        for (const auto& k : cols) {
            const bool on = k.by && *k.by == m.sort && std::string_view(k.head) != "MEM%";
            std::string label = k.head;
            if (on) label += m.desc ? " \xe2\x96\xbc" : " \xe2\x96\xb2";
            const auto hid = node_id("col", reinterpret_cast<std::uintptr_t>(k.head));
            auto t = text_owned(std::move(label)) | font(kLook.type(Tier::fine)) | bold | tracking(1.0f)
                   | fg(on ? pal::proc_ac : k.by ? (c.hovered(hid) ? pal::white : pal::label) : pal::dim)
                   | text_align(k.al);
            auto cell = h(std::move(t) | width(pct(100)));
            Node built = k.w > 0 ? (std::move(cell) | width(k.w)).build() : (std::move(cell) | grow(1)).build();
            if (k.by) built = (h(node(std::move(built))) | (k.w > 0 ? width(k.w) : width(pct(100)))
                               | on_click(SortBy{*k.by}) | id_of("col", reinterpret_cast<std::uintptr_t>(k.head))).build();
            if (k.w <= 0) built = (h(node(std::move(built))) | grow(1)).build();
            hdr.push_back(std::move(built));
        }

        // the culprit: what the verdict blames, marked » as the TUI does
        int culprit = 0;
        if (!rows.empty()) {
            const double ncpu = std::max(1, s.cpu.logical);
            if (m.sort == Sort::Cpu && m.desc && rows.front()->cpu / ncpu > 25.0 / ncpu && rows.front()->cpu > 25.0) culprit = rows.front()->pid;
            if (m.sort == Sort::Mem && m.desc && total_ram > 0 && static_cast<double>(rows.front()->rss.value) / total_ram > 0.08) culprit = rows.front()->pid;
        }
        double top_cpu = 1.0;
        for (const auto* p : rows) top_cpu = std::max(top_cpu, p->cpu);

        std::vector<Node> lines;
        if (m.pending) {
            const auto& p = *m.pending;
            const bool hard = p.sig == SIGKILL;
            const auto pc = hard ? pal::crit : pal::warn;
            const char* verb = p.sig == SIGKILL ? (os::kWindows ? "End task" : "Force-kill")
                             : p.sig == SIGTERM ? (os::kWindows ? "Close" : "End") : "Signal";
            lines.push_back((h(text_owned(std::string(verb) + " " + p.name + " (" + std::to_string(p.pid) + ")?")
                                   | font(kLook.type(Tier::body)) | bold | fg(pal::bg),
                               spacer(),
                               h(text_of("y  confirm") | font(kLook.type(Tier::small)) | bold | fg(pal::bg)) | pad(3, 10)
                                   | radius(6) | bg(mix(pc, pal::white, 0.25f)) | on_click(Confirm{}),
                               h(text_of("n  cancel") | font(kLook.type(Tier::small)) | bold | fg(pal::text)) | pad(3, 10)
                                   | radius(6) | bg(pal::panel) | on_click(Cancel{}))
                             | gap(10) | align(Align::center) | pad(6, 12) | radius(8) | bg(pc)).build());
        } else {
            lines.push_back((h(std::move(hdr)) | gap(12) | align(Align::center) | pad(7, 14) | radius(8) | bg(pal::rail)).build());
        }
        const int last = std::min(static_cast<int>(rows.size()), top + fit);
        for (int i = top; i < last; ++i) {
            const ProcInfo& p = *rows[static_cast<std::size_t>(i)];
            const bool is_sel = i == sel;
            const auto rid = node_id("proc", static_cast<std::size_t>(p.pid));
            const bool hov = !is_sel && c.hovered(rid);
            const bool culp = p.pid == culprit;
            const auto lift = [&](Color<Srgb> k) { return is_sel || hov ? mix(k, pal::white, 0.18f) : k; };
            const double memp = total_ram > 0 ? static_cast<double>(p.rss.value) / total_ram * 100.0 : 0.0;
            const auto mem_c = memp >= 20 ? pal::crit : memp >= 10 ? pal::hot : memp >= 5 ? pal::warn : pal::text;
            std::vector<Node> cells;
            for (const auto& k : cols) {
                const std::string_view hd = k.head;
                Node cell;
                if (hd == "PID") cell = mono(std::to_string(p.pid), culp ? pal::crit : lift(pal::dim), k.w, is_sel);
                else if (hd == "USER") {
                    std::string u = p.user.size() > 10 ? p.user.substr(0, 9) + "\xe2\x80\xa6" : p.user;
                    cell = mono(std::move(u), lift(p.user == os::kSuperUser || p.user == "root" ? pal::warn : pal::teal), k.w, false, TextAlign::left);
                } else if (hd == "NAME") {
                    std::string nm = p.name.empty() ? std::string("?") : p.name;
                    std::vector<Node> parts;
                    if (culp) parts.push_back(txt("\xc2\xbb", Tier::body, pal::crit, true));
                    parts.push_back((text_owned(std::move(nm)) | font(kLook.type(Tier::body))
                                     | fg(culp ? pal::crit : is_sel ? pal::white : pal::text) | semibold).build());
                    if (!p.cmd.empty() && p.cmd != p.name)
                        parts.push_back((text_owned(p.cmd) | font(kLook.type(Tier::small)) | fg(lift(pal::faint)) | grow(1)).build());
                    cell = (h(std::move(parts)) | gap(8) | align(Align::center) | grow(1)).build();
                } else if (hd == "PORT") {
                    std::string pt;
                    if (!p.ports.empty()) {
                        pt = ":" + std::to_string(p.ports.front());
                        if (p.ports.size() > 1) pt += " +" + std::to_string(p.ports.size() - 1);
                    }
                    cell = mono(std::move(pt), pal::sky, k.w, m.sort == Sort::Port);
                } else if (hd.empty()) {
                    cell = (h(node(meter(kLook, static_cast<float>(p.cpu / std::max(top_cpu, 100.0)),
                                         {.height = 4, .ramp = load_ramp(), .groove = false})))
                            | width(k.w) | align(Align::center)).build();
                } else if (hd == "CPU") {
                    cell = mono(fixed1(p.cpu), p.cpu < 0.05 ? pal::faint : lift(cpu_color(p.cpu)), k.w, p.cpu > 50 || m.sort == Sort::Cpu);
                } else if (hd == "MEM") {
                    cell = mono(bytes(static_cast<double>(p.rss.value)), lift(mem_c), k.w, m.sort == Sort::Mem);
                } else if (hd == "MEM%") {
                    cell = mono(fixed1(memp), memp < 0.05 ? pal::faint : lift(memp >= 5 ? mem_c : pal::label), k.w);
                } else if (hd == "I/O" || hd == "DISK") {
                    const double iob = io_of(p);
                    cell = mono(iob > 512 ? rate(iob) : std::string("\xc2\xb7"), iob > 512 ? pal::sky : pal::faint, k.w, m.sort == Sort::Io);
                } else if (hd == "S") {
                    const char* g = p.state == 'R' ? "\xe2\x97\x8f" : p.state == 'D' ? "\xe2\x97\x86" : p.state == 'T' ? "\xe2\x80\x96" : "\xc2\xb7";
                    const auto gc = p.state == 'R' ? pal::good : p.state == 'D' ? pal::crit : p.state == 'T' ? pal::hot : pal::faint;
                    cell = mono(g, gc, k.w, true, TextAlign::center);
                } else {
                    cell = mono(p.threads > 0 ? std::to_string(p.threads) : std::string(), lift(pal::dim), k.w);
                }
                cells.push_back(std::move(cell));
            }
            const auto row_bg = is_sel ? mix(pal::raised, pal::proc_ac, 0.10f) : hov ? mix(pal::panel, pal::proc_ac, 0.07f)
                                       : pal::panel.fade(0.0f);
            const int pid = p.pid;
            lines.push_back((z(h(std::move(cells)) | gap(12) | align(Align::center) | pad(0, 14) | height(kRow)
                                   | width(pct(100)),
                               box() | size(3, kRow - 10) | absolute(0, 5) | radius(2)
                                   | bg(is_sel ? pal::proc_ac : pal::proc_ac.fade(0.0f)))
                             | width(pct(100)) | height(kRow) | radius(7) | bg(row_bg)
                             | id_of("proc", static_cast<std::size_t>(pid))
                             | on_click([pid](const Clicked& ck) -> Msg {
                                   if (ck.button == MouseButton::right) return Arm{pid, SIGTERM};
                                   return Select{pid};
                               })).build());
        }
        if (rows.empty()) lines.push_back(txt("no processes", Tier::small, pal::dim));

        // scroll position, as the TUI's thumb
        const float frac_top = rows.empty() ? 0.0f : static_cast<float>(top) / static_cast<float>(rows.size());
        const float frac_len = rows.empty() ? 1.0f : std::min(1.0f, static_cast<float>(fit) / static_cast<float>(rows.size()));
        const char* sort_name = m.sort == Sort::Cpu ? "cpu" : m.sort == Sort::Mem ? "mem" : m.sort == Sort::Io ? "i/o"
                              : m.sort == Sort::Pid ? "pid" : m.sort == Sort::Name ? "name" : "port";
        std::string chip = std::string("sort ") + sort_name + (m.desc ? " \xe2\x96\xbc" : " \xe2\x96\xb2") + "  \xc2\xb7  "
                         + std::to_string(rows.size());
        auto table = v(std::move(lines)) | gap(2) | grow(1);
        auto thumb = v(box() | height(pct(frac_top * 100.0f)),
                       box() | width(4) | height(pct(frac_len * 100.0f)) | radius(2) | bg(pal::proc_ac.fade(0.8f)))
                   | width(4) | bg(pal::border.fade(0.5f)) | radius(2);
        std::vector<Node> body;
        body.push_back((h(std::move(table), std::move(thumb)) | gap(8) | align(Align::stretch) | grow(1)).build());
        return panel("\xe2\x96\xa6", "PROCESSES", pal::proc_ac, std::move(chip), std::move(body), grow_by);
    }

    // ── footer ───────────────────────────────────────────────────────────────

    static Node hint(const char* key, const char* label, std::optional<Msg> act = std::nullopt) {
        auto e = h(text_of(key) | font(kLook.type(Tier::small)) | bold | fg(pal::sky),
                   text_of(label) | font(kLook.type(Tier::small)) | fg(pal::dim)) | gap(5) | align(Align::center);
        if (act) return (std::move(e) | on_click(*act)).build();
        return std::move(e).build();
    }
    static Node rail() { return (box() | size(1, 14) | bg(pal::border)).build(); }

    static Node footer(const Model& m, float w) {
        std::vector<Node> l;
        l.push_back(hint("q", "quit", Quit{}));
        l.push_back(rail());
        l.push_back(hint("\xe2\x86\x91\xe2\x86\x93", "select"));
        if (w > 900) l.push_back(hint("x", os::kEndVerb));
        if (w > 900) l.push_back(hint("K", os::kKillVerb));
        l.push_back(rail());
        l.push_back(hint("s", "sort"));
        if (w > 1100) { l.push_back(hint("c", "cpu", SortBy{Sort::Cpu})); l.push_back(hint("m", "mem", SortBy{Sort::Mem}));
                        l.push_back(hint("i", "i/o", SortBy{Sort::Io})); }
        l.push_back(rail());
        l.push_back(hint("space", m.paused ? "resume" : "pause", Pause{}));
        // the status chip: toast > paused > heartbeat
        Node status;
        if (!m.toast.empty()) {
            status = (h(text_owned(m.toast) | font(kLook.type(Tier::small)) | bold | fg(pal::bg)) | pad(3, 10) | radius(6)
                      | bg(m.toast_error ? pal::crit : pal::good)).build();
        } else if (m.paused) {
            status = (h(text_of("\xe2\x8f\xb8 paused") | font(kLook.type(Tier::small)) | bold | fg(pal::bg)) | pad(3, 10)
                      | radius(6) | bg(pal::warn)).build();
        } else {
            static constexpr const char* kSpin[] = {"\xe2\xa0\x8b", "\xe2\xa0\x99", "\xe2\xa0\xb9", "\xe2\xa0\xb8", "\xe2\xa0\xbc",
                                                    "\xe2\xa0\xb4", "\xe2\xa0\xa6", "\xe2\xa0\xa7", "\xe2\xa0\x87", "\xe2\xa0\x8f"};
            status = (h(box() | size(7, 7) | radius(3.5f) | bg(pal::good) | shadow(8, pal::good.fade(0.6f), {0, 0}),
                        text_of(kSpin[m.ticks % 10]) | font(kLook.type(Tier::small)) | fg(pal::good),
                        text_owned("live " + std::to_string(m.ticks)) | font(kLook.type(Tier::small)) | fg(pal::dim))
                      | gap(7) | align(Align::center)).build();
        }
        return (h(h(std::move(l)) | gap(14) | align(Align::center), spacer(), node(std::move(status)))
                | align(Align::center) | pad(6, 14) | radius(10) | bg(pal::panel)).build();
    }

    // ── the page ─────────────────────────────────────────────────────────────

    static Node view(const Model& m) {
        const Ctx& c = ctx();
        const Snapshot& s = m.snap;
        const float W = c.size.x > 0 ? c.size.x : 1440.0f;
        const float H = c.size.y > 0 ? c.size.y : 960.0f;
        constexpr float kPad = 16.0f, kGap = 12.0f;
        const float inner = W - 2 * kPad;
        const float cols_w = W / kCol;
        const bool narrow = cols_w < 96;
        const bool wide2 = cols_w >= 200;
        const int ncores = static_cast<int>(s.cpu.cores.size());
        const int cpu_cols = wide2 ? (ncores > 16 ? 3 : 2) : (ncores > 24 ? 4 : ncores > 12 ? 3 : 2);

        double net_rate = 0;
        for (const auto& ni : s.nets) net_rate += ni.rx.per_sec + ni.tx.per_sec;
        const double disk_rate = s.disk_io.read.per_sec + s.disk_io.write.per_sec;
        const bool net_star = !(net_rate < 512.0 && disk_rate > net_rate);

        // header 30 + verdict 48 + footer 32 + three gaps
        const float content = std::max(300.0f, H - 2 * kPad - 30 - 48 - 32 - 3 * kGap);
        // natural heights of the panels that don't fill (estimates of what
        // they lay out to; the filling panels absorb any error)
        const float mem_h = 76.0f + (s.mem.swap_total.value > 0 ? 26.0f : 0.0f);
        const float net_rows_h = 70.0f + 28.0f * static_cast<float>(std::min<std::size_t>(s.nets.size(), 4));
        const float disk_h = 76.0f + 28.0f * static_cast<float>(1 + s.disks.size());
        const auto sized = [](Node n, float hpx) { return (v(node(std::move(n))) | height(hpx) | shrink(0)).build(); };

        Node body;
        if (wide2) {
            const float col1_floor = std::clamp(inner * 0.40f, 72 * kCol, 110 * kCol);
            const float col1_excess = std::max(0.0f, inner - kGap - 150 * kCol - col1_floor);
            const float col1 = std::min(col1_floor + col1_excess, inner - kGap - 60 * kCol);
            // CPU and NETWORK share what MEMORY and DISK leave, 32:50 as the TUI
            // weighs them -- but CPU never below what its core grid needs
            const float rest = std::max(300.0f, content - mem_h - disk_h - 3 * kGap);
            const int per_col = (ncores + std::max(1, cpu_cols) - 1) / std::max(1, cpu_cols);
            const float cpu_h = std::max(rest * 32.0f / 82.0f, 200.0f + 22.0f * static_cast<float>(per_col));
            body = (h(v(sized(cpu_panel(m, cpu_cols, false, 1), cpu_h), node(mem_panel(m)),
                        v(node(net_panel(m, true, 1))) | grow(1), node(disk_panel(m, false, 0, col1)))
                          | gap(kGap) | width(col1),
                      v(node(proc_panel(m, inner - col1 - kGap, content, 1))) | grow(1))
                    | gap(kGap) | align(Align::stretch) | grow(1)).build();
        } else if (narrow) {
            // the stacked band; on a short window NETWORK and DISK shed
            // (DISK first), as the TUI's fit_col does
            const bool with_net = content > 680.0f, with_disk = content > 860.0f;
            const float cpu_min = 230.0f;
            const float natural = cpu_min + mem_h + (with_net ? net_rows_h + kGap : 0.0f)
                                + (with_disk ? disk_h + kGap : 0.0f) + kGap;
            const float band = std::clamp(content * 0.38f, natural, std::max(natural, content - 220.0f));
            std::vector<Node> stack;
            stack.push_back(cpu_panel(m, 0, true, 1));
            stack.push_back(mem_panel(m));
            if (with_net) stack.push_back(net_panel(m, false, 0));
            if (with_disk) stack.push_back(disk_panel(m, false, 0, inner));
            body = (v(v(std::move(stack)) | gap(kGap) | height(band),
                      v(node(proc_panel(m, inner, content - band - kGap, 1))) | grow(1))
                    | gap(kGap) | grow(1)).build();
        } else {
            const float right_w = std::clamp((inner - kGap) * 0.42f, 34 * kCol, 60 * kCol);
            const float left_w = inner - kGap - right_w;
            const float right_min = mem_h + net_rows_h + disk_h + 110.0f + 2 * kGap;   // + the star's graph
            const float band = std::clamp(content * 0.50f, std::min(right_min, content - 160.0f), std::max(right_min, content - 200.0f));
            body = (v(h(v(node(cpu_panel(m, cpu_cols, false, 1))) | width(left_w),
                        v(node(mem_panel(m)),
                          node(net_panel(m, net_star, net_star ? 1.0f : 0.0f)),
                          node(disk_panel(m, !net_star, net_star ? 0.0f : 1.0f, right_w)))
                            | gap(kGap) | width(right_w))
                          | gap(kGap) | align(Align::stretch) | height(band),
                      v(node(proc_panel(m, inner, content - band - kGap, 1))) | grow(1))
                    | gap(kGap) | grow(1)).build();
        }
        return (v(node(header(m)), node(verdict(m)), node(std::move(body)), node(footer(m, W)))
                | gap(kGap) | pad(kPad) | width(pct(100)) | height(pct(100)) | bg(pal::bg) | fg(pal::text)).build();
    }
};

static_assert(mayag::Program<App>);

}  // namespace rockbottom::gui
