// widgets/detail.hpp — the DETAIL PANE dispatcher.
//
// A full-screen, per-domain drill-down that carries MORE detail than htop or
// btop: every number gets room to breathe, graphs get a real y-axis, and every
// pane ends in a plain-language verdict. The heavy lifting lives in the
// per-domain files under detail/ — this header just picks the right one, wraps
// it in the house frame with a system strip + hint bar, and runs the SCROLLER
// so a dense pane is always usable at any terminal size.
//
// Opened with 1-5 (or Enter on a process / a click on a panel title). Esc
// closes. In a scrollable pane ↑↓ / PgUp / PgDn / Home / End move the window.

#pragma once

#include <cstdio>

#include <maya/maya.hpp>

#include "../../core/metrics.hpp"
#include "../../model/fmt.hpp"
#include "../../model/state.hpp"
#include "../theme.hpp"
#include "detail_kind.hpp"
#include "hit_ids.hpp"
#include "panel.hpp"

#include "detail/common.hpp"
#include "detail/cpu.hpp"
#include "detail/mem.hpp"
#include "detail/net.hpp"
#include "detail/gpu.hpp"
#include "detail/disk.hpp"
#include "detail/proc.hpp"
#include "detail/users.hpp"

#include <string>
#include <vector>

namespace rockbottom::ui {

// Detail enum now lives in detail_kind.hpp (included above) so lightweight
// headers can name it without the full pane stack.

class DetailPane {
    const Snapshot& s_;
    Detail which_;
    const ProcInfo* proc_;   // for Detail::Proc
    int w_, h_, scroll_;
    const PendingKill* pending_ = nullptr;  // in-pane kill confirmation
    UserSort user_sort_ = UserSort::Cpu;    // for Detail::Users
    int user_sel_ = 0;                      // selected row in the users table
    std::string user_zoom_;                 // non-empty = that user's dashboard
    std::string user_filter_;               // roster narrowing query
    bool user_filtering_ = false;           // typing into it right now
    bool user_desc_ = true;                 // roster sort direction

public:
    DetailPane(const Snapshot& s, Detail which, const ProcInfo* proc = nullptr,
               int w = 100, int h = 40, int scroll = 0,
               const PendingKill* pending = nullptr,
               UserSort usort = UserSort::Cpu, int usel = 0,
               std::string uzoom = "", std::string ufilter = "",
               bool ufiltering = false, bool udesc = true)
        : s_(s), which_(which), proc_(proc), w_(w), h_(h), scroll_(scroll),
          pending_(pending), user_sort_(usort), user_sel_(usel),
          user_zoom_(std::move(uzoom)), user_filter_(std::move(ufilter)),
          user_filtering_(ufiltering), user_desc_(udesc) {}

    operator maya::Element() const { return build(); }

    // How many body rows the current pane produces — the app uses this to clamp
    // the scroll offset so you can't scroll past the end.
    [[nodiscard]] int content_rows() const {
        return static_cast<int>(body().size());
    }

    // Rows visible in the framed viewport (== terminal height minus chrome).
    [[nodiscard]] int viewport_rows() const {
        return detail::Ctx::make(w_, h_, scroll_).body_h;
    }

    // The largest scroll offset (in ROWS) that shows new content — computed
    // exactly the way the scroller windows the body, so the app clamps in the
    // SAME unit the scroller now scrolls in (ROWS). The scroller lays the whole
    // body out as one tall column and clips it to the viewport height with a
    // scroll_y row offset; the ceiling is total measured rows minus the
    // viewport. (The OLD element-count ceiling was in the wrong unit and, once
    // a tall hero graph became the top element, pinned it to 0 — the content
    // below the graph was unreachable. Rows fix that.)
    // Rows the scrollable viewport actually gets.
    //
    // MEASURED, not assumed. Ctx::body_h is a width-independent `h - 6`, but
    // the frame's chrome is NOT width-independent: the system strip's census
    // row ("N procs · N threads · ...") wraps to two lines on a narrow pane
    // and one on a wide one, so an ultrawide terminal hands the scroller ~4
    // more rows than body_h claims. max_scroll subtracted the claim, so on a
    // 150-col terminal the ceiling sat 4 rows above the last useful offset and
    // End scrolled into blank space.
    //
    // Only the SYSBAR is measured. The hint bar is deliberately taken as a
    // constant 1 instead of measured, because measuring it would recurse:
    // hint() asks scrollable() whether to draw the ↑↓ affordance, scrollable()
    // asks max_scroll(), and max_scroll() would be asking hint() how tall it
    // is. (It does, in fact, stack-overflow — found the hard way.) The hint is
    // a single nowrap row at every width and density by construction, so the
    // constant is exact rather than an approximation.
    [[nodiscard]] int viewport_rows_measured() const {
        using namespace maya;
        const int inner = std::max(1, w_ - 4);   // panel border + padding
        const int sys = std::max(1, measure_element(sysbar(), inner).height.value);
        constexpr int kHintRows = 1;
        // + 2 for the panel's own top and bottom border.
        return std::max(3, h_ - 2 - sys - kHintRows);
    }

    [[nodiscard]] int max_scroll() const {
        using namespace maya;
        detail::Ctx cx = detail::Ctx::make(w_, h_, scroll_);
        std::vector<Element> rows = body();
        if (rows.empty()) return 0;

        // Mirror the scroller's width math EXACTLY. This is the whole contract
        // of this function: measure the body at the width it will be PAINTED
        // at, so the ceiling is the offset where the paint stops changing.
        //
        // `cap_width` here must be the negation of build()'s `split_body`, not
        // a paraphrase of it. It was written as
        //     which_ != Detail::Net && (!cx.ultrawide || which_ == Detail::Proc)
        // while build() passes
        //     !((cx.ultrawide && which_ != Detail::Proc) || which_ == Detail::Net)
        // which agree on Net and on narrow terminals but NOT on an ultrawide
        // PROC pane — and, more importantly, were two independent expressions
        // of one rule, so any future edit to one silently desynced the ceiling
        // from the paint. Derive it from the same boolean instead.
        const bool split_body = (cx.ultrawide && which_ != Detail::Proc)
                             || which_ == Detail::Net;
        const bool cap_width = !split_body;
        const int full_width_prefix = which_ == Detail::Proc ? 2 : 0;
        const int gutter_w = std::max(1, w_ - 2 - 2 - 2);
        constexpr int kDesign = 104;
        const int inner_w = cap_width ? std::min(gutter_w, kDesign) : gutter_w;

        long long total_rows = 0;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const int row_w = i < static_cast<std::size_t>(full_width_prefix)
                ? gutter_w : inner_w;
            total_rows += std::max(1, measure_element(rows[i], row_w).height.value);
        }

        return std::max(0, static_cast<int>(total_rows) - viewport_rows_measured());
    }

    // Does the body overflow the viewport at all? (hint bar affordance.)
    [[nodiscard]] bool scrollable() const { return max_scroll() > 0; }

    [[nodiscard]] maya::Element build() const {
        using namespace maya;
        using namespace maya::dsl;

        const char* glyph; std::string title; maya::LitColor ac;
        meta(glyph, title, ac);

        detail::Ctx cx = detail::Ctx::make(w_, h_, scroll_);
        std::vector<Element> rows = body();

        // Frame: system strip on top, scrollable body in the middle, hint at
        // the bottom. The scroller clips `rows` to the viewport and draws a
        // scrollbar when there's more than fits.
        std::vector<Element> framed;
        framed.push_back(sysbar());
        // The scroller is a fill component (grow baked in) — it takes the
        // rows left between the sysbar and the hint. On ultrawide the domain
        // panes reflow into two_col (which caps its OWN column widths and
        // centers the pair), so the scroller must NOT re-clamp them — hand
        // those the full slot; a single-column body (proc, or any pane below
        // ultrawide) gets the readable design-width cap (centered when the
        // surplus is large) so its graph/meters don't smear. Every pane's
        // "fixed width, centered" behaviour lives in scroller()/two_col() so
        // the scroller keeps its baked-in grow(1) height-fill.
        // CPU/MEM/GPU/DISK get their full slot when they reflow into two
        // columns. NET retains its existing full-width flow. PROC instead
        // promotes only its title + graph hero, then centres the compact body.
        const bool split_body = (cx.ultrawide && which_ != Detail::Proc)
                             || which_ == Detail::Net;
        const int full_width_prefix = which_ == Detail::Proc ? 2 : 0;
        framed.push_back(detail::scroller(std::move(rows), cx.scroll,
                                          cx.body_h, ac, /*cap_width=*/!split_body,
                                          /*design_w=*/104, full_width_prefix));
        framed.push_back(pending_ ? confirm_strip() : hint());

        Element card = Panel(glyph, title, ac).grow(1)(std::move(framed));
        // Tag the whole card as HK_DetailBody so a click INSIDE the pane is
        // distinguishable from a click outside it. Without this every stray
        // click closed the pane, which made the panes unusable as working
        // surfaces — you could not click a row or grab the scrollbar. More
        // specific tags inside (tabs, user rows, the scroll gutter) still win,
        // because maya's hit registry resolves the innermost match first.
        return (v(std::move(card) | grow(1) | hit(hit_detail_body())) | grow(1)).build();
    }

private:
    using Element = maya::Element;

    void meta(const char*& glyph, std::string& title, maya::LitColor& ac) const {
        switch (which_) {
            case Detail::Cpu:  glyph = "◈"; title = "CPU · " + fmt::short_model(s_.cpu.model); ac = pal::cpu_ac; break;
            case Detail::Mem:  glyph = "▤"; title = "MEMORY";  ac = pal::mem_ac;  break;
            case Detail::Net:  glyph = "⇅"; title = "NETWORK"; ac = pal::net_ac;  break;
            case Detail::Gpu:  glyph = "◆"; title = "GPU";     ac = pal::gpu_ac;  break;
            case Detail::Disk: glyph = "◇"; title = "DISK";    ac = pal::disk_ac; break;
            case Detail::Users: glyph = "◑"; title = "USERS";  ac = pal::proc_ac; break;
            case Detail::Proc:
                glyph = "≡";
                // Name the actual process in the pane title so it's instantly
                // clear WHOSE detail you're looking at — e.g. "PROCESS · fish
                // (31034)" — instead of a bare "PROCESS".
                title = proc_
                    ? "PROCESS · " + proc_->name + " (" + std::to_string(proc_->pid) + ")"
                    : "PROCESS";
                ac = pal::proc_ac;
                break;
            default:           glyph = " "; title = "";        ac = pal::text;    break;
        }
    }

    std::vector<Element> body() const {
        detail::Ctx cx = detail::Ctx::make(w_, h_, scroll_);
        switch (which_) {
            case Detail::Cpu:  return detail::cpu_body(s_, cx);
            case Detail::Mem:  return detail::mem_body(s_, cx);
            case Detail::Net:  return detail::net_body(s_, cx);
            case Detail::Gpu:  return detail::gpu_body(s_, cx);
            case Detail::Disk: return detail::disk_body(s_, cx);
            case Detail::Proc: return detail::proc_body(s_, cx, proc_);
            case Detail::Users: return detail::users_body(s_, cx, user_sort_, user_sel_,
                                                          user_zoom_, user_filter_,
                                                          user_filtering_, user_desc_);
            default:           return {};
        }
    }

    // System context strip shared by every pane — host / kernel / uptime and
    // the process census, so you always know which machine you're looking at.
    Element sysbar() const {
        using namespace maya; using namespace maya::dsl;
        // Census with lit figures — a faint mush of text hides the one number
        // you came for; ink the counts, keep the joinery quiet.
        // Built as a fit_row of ATOMIC clusters (dot + figure + unit): a plain
        // h-stack of nowrap cells flex-shrinks and clips the DIGITS themselves
        // on a narrow pane ("41 p ·10 th" for 418 procs / 1077 threads — a
        // lie). fit_row sheds whole clusters lowest-rank-first instead:
        // threads go first, then running; procs and the zombie/blocked
        // warnings always survive.
        auto cluster = [](const std::string& n, const char* unit, maya::LitColor c,
                          bool lead_dot) -> Element {
            std::vector<Element> cc;
            if (lead_dot) cc.push_back((text("  ·  ") | nowrap | fgc(pal::faint)).build());
            cc.push_back((text(n) | nowrap | Bold | fgc(c)).build());
            cc.push_back((text(unit) | nowrap | fgc(pal::faint)).build());
            return (h(std::move(cc))).build();
        };
        std::vector<FitItem> census;
        census.push_back({cluster(std::to_string(s_.proc_count), " procs", pal::label, false)});
        census.push_back({cluster(std::to_string(s_.thread_count), " threads", pal::label, true), 1});
        census.push_back({cluster(std::to_string(s_.running), " running", pal::good, true), 2});
        if (s_.zombies)
            census.push_back({cluster(std::to_string(s_.zombies), " zombie", pal::hot, true), 4});
        if (s_.dstate)
            census.push_back({cluster(std::to_string(s_.dstate), " blocked", pal::crit, true), 5});
        std::string batt;
        if (s_.battery.present) {
            batt = "  \xf0\x9f\x94\x8b " + std::to_string(s_.battery.percent) + "%" + (s_.battery.charging ? " \xe2\x86\x91" : "");
            if (s_.battery.temp_c > 0.0f) {
                char tb[16];
                std::snprintf(tb, sizeof tb, " %.0f\xc2\xb0", s_.battery.temp_c);
                batt += tb;
            }
            if (s_.battery.voltage_v > 0.0) {
                char vb[16];
                std::snprintf(vb, sizeof vb, " %.1fV", s_.battery.voltage_v);
                batt += vb;
            }
        }
        // The top identity row is width-aware: hostname + kernel on the left,
        // uptime + battery on the right, a flex spacer between. At narrow
        // widths a plain h-stack of nowrap cells has no slack in the spacer,
        // so the fixed cells BUTT together ("7.1.3-zeup 1d" — kernel fused into
        // "up"). Build it as a component that measures the real width and
        // sheds from the left: full kernel → clipped kernel → kernel dropped,
        // always preserving a 2-cell gap before the right group.
        const std::string host = s_.hostname;
        const std::string kern = s_.kernel;
        const std::string upt = "up " + humanize_duration(s_.uptime_sec);
        Element id_row = Element{maya::ComponentElement{
            .render = [host, kern, upt, batt](int w, int) -> Element {
                using namespace maya; using namespace maya::dsl;
                const int hostw = static_cast<int>(string_width(host));
                const int rightw = static_cast<int>(string_width(upt))
                                 + static_cast<int>(string_width(batt));
                // Cells that must always show: host (left) + up/batt (right)
                // + a 2-cell minimum gap. Whatever's left after that is the
                // kernel's budget; below ~6 cells it's not worth showing.
                const int kern_room = w - hostw - rightw - 4;
                std::string k;
                if (kern_room >= 6)
                    k = "  " + std::string(fmt::clip(kern,
                            static_cast<std::size_t>(kern_room - 2)));
                std::vector<Element> row;
                row.push_back((text(host) | nowrap | Bold | fgc(pal::white)).build());
                if (!k.empty())
                    row.push_back((text(k) | nowrap | fgc(pal::dim)).build());
                row.push_back((Element{blank()} | grow(1)).build());
                row.push_back((text(upt) | nowrap | fgc(pal::label)).build());
                if (!batt.empty())
                    row.push_back((text(batt) | nowrap | fgc(pal::good)).build());
                return (h(std::move(row))).build();
            },
        }};
        return (v(
            std::move(id_row),
            fit_row(std::move(census)),
            blank()
        )).build();
    }

    Element hint() const {
        using namespace maya; using namespace maya::dsl;
        // The number keys switch domain, so render them as what they are: a
        // TAB BAR. The pane you're in is lit in its own accent + underline;
        // the rest sit quiet, so "where am I / where can I go" is one glance.
        //
        // Responsive via maya pick() (ViewThatFits): the same bar is built at
        // three densities — glyph chips + labels, keys + labels tightened,
        // keys only — and the first whose MEASURED width fits the pane
        // renders. No breakpoints; a renamed tab re-decides by itself.
        struct Tab { Detail d; const char* key; const char* glyph; const char* label; maya::LitColor ac; };
        const Tab tabs[] = {
            {Detail::Cpu,  "1", "◈", "cpu",  pal::cpu_ac},
            {Detail::Mem,  "2", "▤", "mem",  pal::mem_ac},
            {Detail::Net,  "3", "⇅", "net",  pal::net_ac},
            {Detail::Gpu,  "4", "◆", "gpu",  pal::gpu_ac},
            {Detail::Disk, "5", "◇", "disk", pal::disk_ac},
            {Detail::Proc, "6", "≡", "proc", pal::proc_ac},
            {Detail::Users, "7", "◑", "users", pal::proc_ac},
        };
        const bool scrollable = this->scrollable();

        // density 2 = chips + labels · 1 = tighter, keys + labels · 0 = keys.
        auto bar = [&](int density) -> Element {
            const char* pad = density == 2 ? "   " : density == 1 ? "  " : " ";
            std::vector<Element> row;
            row.push_back((text(" esc") | nowrap | Bold | fgc(pal::sky)).build());
            if (density > 0) {
                // In a zoomed user dashboard esc goes back to the ROSTER, not
                // out of the pane — one Esc per level, like everywhere else.
                // Saying "back" there would be true but useless; naming the
                // destination is what makes the two-level pane legible.
                const bool zoomed = which_ == Detail::Users && !user_zoom_.empty();
                row.push_back((text(zoomed ? "\xc2\xb7" "roster" : "\xc2\xb7" "back")
                               | nowrap | fgc(pal::dim)).build());
            }
            row.push_back((text(pad) | nowrap).build());
            for (const Tab& t : tabs) {
                const bool on = which_ == t.d;
                if (on) {
                    // The pane you're IN is a solid chip — dark ink on the
                    // tab's accent, the footer status-chip idiom. One filled
                    // block among quiet labels is unmissable at a glance.
                    std::string chip = density == 2
                        ? " " + std::string(t.glyph) + " " + t.key + " " + t.label + " "
                        : density == 1
                        ? " " + std::string(t.key) + " " + t.label + " "
                        : " " + std::string(t.key) + " ";
                    row.push_back((text(std::move(chip))
                                   | nowrap | Bold | fgc(pal::bg) | bgc(t.ac)
                                   | hit(hit_tab(t.d))).build());
                } else if (density > 0) {
                    row.push_back((h(
                        text(t.key) | nowrap | Bold | fgc(pal::sky),
                        text(" " + std::string(t.label)) | nowrap | fgc(pal::dim)
                    ) | hit(hit_tab(t.d))).build());
                } else {
                    row.push_back((text(t.key) | nowrap | Bold | fgc(pal::sky)
                                   | hit(hit_tab(t.d))).build());
                }
                row.push_back((text(pad) | nowrap).build());
            }
            if (scrollable && density == 2) {
                row.push_back((Element{blank()} | grow(1)).build());
                // In the Proc pane ↑↓ navigate the process family; the body
                // scrolls with the wheel or PgUp/PgDn. Every other pane
                // scrolls with ↑↓ directly.
                const bool proc = which_ == Detail::Proc;
                row.push_back((text(proc ? "\xe2\x87\x9e\xe2\x87\x9f" : "\xe2\x86\x91\xe2\x86\x93") | nowrap | Bold | fgc(pal::sky)).build());
                row.push_back((text("\xc2\xb7scroll") | nowrap | fgc(pal::dim)).build());
            }
            // The USERS pane's two payoff gestures are f (filter to this
            // user) and X (end everything they own), and until now BOTH were
            // documented only in `?`. A destructive key nobody discovers is
            // dead weight; one discovered by accident is worse. Surface them
            // where the hand already is — and colour X like the danger it is.
            //
            // But the ROSTER and the ZOOM are different views with different
            // gestures, and this used to print the roster's list in both. In a
            // zoomed dashboard "↵·open" names a key that does nothing (there
            // is no row to open) and "/·find" points at a filter box that
            // isn't on screen, while the one thing you actually need — how to
            // get back to the roster — went unsaid. esc reads as "leave the
            // pane" everywhere else in this bar, so it has to say otherwise
            // here.
            if (which_ == Detail::Users && density == 2) {
                // NOTE the string breaks: "\xc2\xb7open" would parse as ONE
                // hex escape \xc2b7o (hex keeps eating valid digits), which is
                // out of range and silently mangles the glyph. Splitting the
                // literal ends the escape at the right byte.
                if (user_zoom_.empty()) {
                    row.push_back((text("  \xe2\x86\xb5") | nowrap | Bold | fgc(pal::sky)).build());
                    row.push_back((text("\xc2\xb7" "open ") | nowrap | fgc(pal::dim)).build());
                    row.push_back((text("/") | nowrap | Bold | fgc(pal::sky)).build());
                    row.push_back((text("\xc2\xb7" "find ") | nowrap | fgc(pal::dim)).build());
                    row.push_back((text("f") | nowrap | Bold | fgc(pal::sky)).build());
                    row.push_back((text("\xc2\xb7" "filter ") | nowrap | fgc(pal::dim)).build());
                    row.push_back((text("X") | nowrap | Bold | fgc(pal::crit)).build());
                    row.push_back((text("\xc2\xb7" "end all") | nowrap | fgc(pal::dim)).build());
                } else {
                    row.push_back((text("  f") | nowrap | Bold | fgc(pal::sky)).build());
                    row.push_back((text("\xc2\xb7" "filter ") | nowrap | fgc(pal::dim)).build());
                    row.push_back((text("X") | nowrap | Bold | fgc(pal::crit)).build());
                    row.push_back((text("\xc2\xb7" "end all") | nowrap | fgc(pal::dim)).build());
                }
            }
            return (h(std::move(row))).build();
        };

        return (v(pick({bar(2), bar(1), bar(0)}))).build();
    }

    // In-pane kill confirmation — the same y/n contract the process table uses,
    // surfaced at the foot of the detail pane so a kill armed from here (x / K
    // / X / T) shows its prompt instead of silently waiting.
    Element confirm_strip() const {
        using namespace maya; using namespace maya::dsl;
        const auto& p = *pending_;
        const bool hard = p.sig == SIGKILL;
        const bool group = p.pids.size() > 1;
        const bool lethal = p.sig == SIGKILL || p.sig == SIGTERM ||
                            p.sig == SIGQUIT || p.sig == SIGABRT || p.sig == SIGINT;
        maya::LitColor c = hard ? pal::crit : lethal ? pal::warn : pal::sky;
        std::string what = group
            ? std::to_string(p.pids.size()) + " procs · " + p.name
            : p.name + " (" + std::to_string(p.pid) + ")";
        std::string verb =
              p.sig == SIGKILL ? (os::kWindows ? std::string("end task ") : std::string("force-kill "))
            : p.sig == SIGTERM ? (os::kWindows ? std::string("close ") : std::string("end "))
            : (p.sig == SIGSTOP) ? "suspend "
            : p.sig == SIGCONT ? "resume "
            : "send " + sig_name(p.sig) + " to ";
        return (h(
            text(" " + verb + what + "? ") | nowrap | Bold | fgc(pal::bg) | bgc(c),
            text("  y") | nowrap | Bold | fgc(pal::good),
            text("·confirm  ") | nowrap | fgc(pal::dim),
            text("n") | nowrap | Bold | fgc(pal::crit),
            text("·cancel") | nowrap | fgc(pal::dim)
        )).build();
    }
};

}  // namespace rockbottom::ui
