// app.hpp — the rockbottom Program: Elm-style Model/Msg/update/view wiring.
// All rendering is delegated to the ui::* widgets; all data collection to
// core::Sampler. This file is just the state machine and layout composition.
//
// Interaction model (all keyboard, zero modes to memorize):
//   ↑/↓ or j/k   move the process selection
//   /            filter processes by name (Esc clears)
//   t            toggle process tree · ←/→ collapse/expand · * pin
//   x / Delete   ask to end the selected process (SIGTERM)
//   K            ask to force-kill (SIGKILL)
//   l            open the signal picker (send ANY signal)
//   r            renice — change scheduling priority
//   y / Enter    confirm pending kill · n / Esc cancels
//   s c m n P    sorting (re-press to reverse) · space pause · ? help · q quit

#pragma once

// rb talks to maya only; jaal is maya's runtime and never named here.
// runtime.hpp gives maya::Cmd/Sub/Sink and the MAYA_SENDABLE macros.
// sources.hpp brings the terminal event types our on() overloads take.
// interop.hpp marks maya's Strong<Tag,T> wrappers (Columns, Rows) as safe to
// send. Without it, a MouseEvent's x/y make the whole Msg non-Sendable, and
// the error names maya::Strong<ColumnTag> rather than anything you wrote.
// maya.hpp is still here for the element/style/widget side, which is the bulk
// of this file.
#include <maya/maya.hpp>
#include <maya/runtime.hpp>
#include <maya/platform/io.hpp>   // query_terminal_size: the Windows resize net (update(Tick))
#include <maya/host/interop.hpp>
#include <maya/host/sources.hpp>

#include "../core/sampler.hpp"
#include "../core/config.hpp"
#include "../core/os_terms.hpp"
#include "../model/state.hpp"
#include "../model/kill_plan.hpp"
#include "../model/proc_order.hpp"
#include "theme.hpp"
#include "widgets/header.hpp"
#include "widgets/verdict.hpp"
#include "widgets/cpu_panel.hpp"
#include "widgets/mem_panel.hpp"
#include "widgets/disk_panel.hpp"
#include "widgets/net_panel.hpp"
#include "widgets/proc_panel.hpp"
#include "widgets/footer.hpp"
#include "widgets/help.hpp"
#include "widgets/theme_menu.hpp"
#include "widgets/signal_menu.hpp"
#include "widgets/nice_menu.hpp"
#include "widgets/detail.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <type_traits>
#include <variant>
#include <vector>

// ── crossing the thread boundary ─────────────────────────────────────────
// A Snapshot is built on the sampler thread and moved to the UI thread, so
// jaal checks it field by field for anything that might still be shared.
//
// These declarations live HERE, in the UI layer, and not next to the types in
// core/units.hpp — on purpose. src/core/ knows nothing about a runtime: it is
// plain data plus the syscalls that fill it, it builds in rb_core_tests and
// rb_scan_tests with no maya and no jaal linked, and an #include <jaal/...> in
// units.hpp breaks both of those targets (it did, the first time). The thread
// boundary is a fact about THIS file — the only place that hands a Snapshot to
// another thread — so this is where it gets declared.
//
// Why they need declaring at all: jaal walks a struct's fields only when it
// can SEE them, i.e. when it's an aggregate. Every unit type has a
// user-declared constructor (that's the whole point — you can't make a Bytes
// by accident), which makes it a non-aggregate, so jaal can't look inside and
// refuses rather than assuming. Fair question; here's the answer.
//
// Each of these holds ONE arithmetic value, by value. No pointer, no view, no
// handle, nothing refcounted, so a moved-from instance shares precisely
// nothing with the moved-to one — which is the bar sendable_opt_in asks about.
//
// Keyed on the primitive inside rather than spelled `true` five times: a
// future BitsTag or JoulesTag is covered the moment it's declared, while a
// unit that ever wrapped something unsendable (a Strong<Tag, string_view>)
// would still be correctly refused.
template <class Tag, class T>
    requires std::is_arithmetic_v<T>
MAYA_SENDABLE_T(rockbottom::Strong<Tag, T>);
template <class Q>
MAYA_SENDABLE_T(rockbottom::Rate<Q>);
MAYA_SENDABLE(rockbottom::Ratio);

// jaal also refuses shared_ptr-to-mutable by default, because the usual case
// is two threads racing on one object. Our Sampler genuinely is shared mutable
// state handed to a worker, so that refusal is asking a fair question too, and
// this is the written-down answer it demands.
//
// Exactly ONE thread ever touches a given Sampler's mutable innards: the
// isolated task that calls sample(). The UI thread only ever (a) copies the
// shared_ptr and (b) calls the set_want_*/set_detail_pid setters, which are
// atomic stores by construction (see sampler.hpp). The handoff is one-way and
// non-overlapping — Model::sampling stops a second sample from starting until
// the first one's result has landed — and when the watchdog gives up on a
// wedged sampler it does NOT reuse it: it allocates a fresh Sampler and bumps
// sampler_epoch, so the abandoned thread keeps the old object alive by
// refcount and scribbles on memory nobody will read again.
//
// That last part is why the shared_ptr is load-bearing rather than lazy: a raw
// pointer or a reference would dangle in exactly the wedged-collector case
// this program is built to survive.
MAYA_SENDABLE(std::shared_ptr<rockbottom::Sampler>);

namespace rockbottom {

struct App {
    // Boot configuration (CLI flags overlaid on the persisted file), set by
    // main() before maya::run<App>. init() seeds the Model from it, and a clean
    // quit writes the current view state back so the tool reopens as you left
    // it. A function-local static keeps it out of a translation-unit global.
    static Config& boot_config() { static Config c; return c; }

    // How close two Left clicks on the SAME process row must land to count as a
    // double-click (open detail) rather than two single clicks (pin/unpin).
    static constexpr long kDblClickMs = 400;

    struct Model {
        Snapshot snap;
        SortKey  sort = SortKey::Cpu;
        bool     paused = false;
        int      refresh_ms = 1000;              // sample cadence; < > adjust (250–5000)
        bool     show_help = false;
        int      help_scroll = 0;                // scroll offset within help
        ui::Detail detail = ui::Detail::None;   // full-screen drill-down
        int      detail_scroll = 0;              // scroll offset within a pane
        int      detail_pid = 0;                 // PID the Proc pane is pinned to
        ui::UserSort user_sort = ui::UserSort::Cpu;  // USERS pane ordering
        bool     user_desc = true;               // ▼ biggest-first, ▲ reversed
        int      user_sel = 0;                   // selected row in the USERS table
        // The NAME under the users cursor. user_sel is a row INDEX and the
        // table re-sorts under it every sample, so the index alone is not an
        // identity: alice at row 3 becomes bob at row 3 the moment her build
        // finishes, and X would then signal every process bob owns while the
        // admin was looking at alice. This is the same bug the process table
        // fixed by anchoring to a pid (see the Sampled handler); users anchor
        // to the name because that IS the user's identity. Empty = no anchor
        // yet (cursor still on row 0, which intentionally floats to whoever
        // is busiest).
        std::string user_anchor;
        // Non-empty = the USERS pane is showing THIS user's full dashboard
        // instead of the roster. Held as a name for the same reason
        // user_anchor is: an index would drift onto a different person while
        // you were reading their page.
        std::string user_zoom;
        // Live substring filter over the ROSTER itself (the `/` key inside the
        // pane). Distinct from `filter`, which filters the PROCESS table: on a
        // box with 60 accounts, "scroll until you spot them" is not a way to
        // find a user, and the destructive keys target whatever the cursor is
        // on — so narrowing the list is a safety feature, not just a
        // convenience. Matches name, uid, gecos, home and shell.
        std::string user_filter;
        bool        user_filtering = false;   // typing into user_filter
        int      width = 100, height = 40;
        int      ticks = 0;
        // Monotonic generation bumped every time a new Snapshot is folded in
        // (a Sampled message). visual_hash() folds this instead of deep-
        // hashing the whole snapshot: a new sample = new data = new frame,
        // and nothing else mutates snap.
        std::uint64_t snap_gen = 0;

        // Process interaction state.
        int         sel = 0;             // index into the *filtered* view
        int         hover_row = -1;      // row under the mouse (bare Move), -1 = none
        int         scroll_top = 0;      // first visible row of the proc table
                                         // (sticky: moves only when the cursor
                                         //  would cross the scroll margin)
        std::string filter;              // active name filter ("" = off)
        bool        filtering = false;   // '/' typing mode
        bool     sort_desc = true;    // sort direction (▼ default, ▲ reversed)
        bool        tree = false;         // flat sorted list (DEFAULT) vs process tree
        bool        auto_folded = false;  // (unused with expand-default tree; kept for compat)
        std::set<int> collapsed;         // pids whose subtree is folded (tree mode)
        int         follow_pid = 0;      // pinned pid: hoisted to the top row and
                                         // held there, selected, as the list
                                         // re-sorts around it (* toggles)
        // Double-click detection for the process table. maya's MouseEvent has
        // no click-count, so we synthesise it: a Left press on the SAME pid
        // within kDblClickMs of the previous one counts as a double-click
        // (opens the detail pane); a single click pins + selects. Keyed by pid,
        // not row index, so a re-sort between the two clicks can't misfire.
        int         last_click_pid = 0;
        std::chrono::steady_clock::time_point last_click_at{};
        std::optional<PendingKill> pending;
        std::optional<Toast>       toast;

        // Signal picker (htop's F9 menu): when set, an overlay lists every
        // signal in the catalog and the number keys / ↑↓ pick one. Choosing
        // arms a PendingKill with that signal, so the same y/n confirm and
        // group semantics apply to ANY signal, not just TERM/KILL.
        struct SigMenu {
            int  anchor_pid = 0;      // process the menu was opened on
            std::string name;         // its name (for the confirm strip)
            std::vector<int> pids;    // targets (group-aware, like PendingKill)
            int  sel = 0;             // index into signal_catalog()
        };
        std::optional<SigMenu> sigmenu;

        // Renice picker: adjust a process's nice value (scheduling priority).
        // Unlike the signal menu this applies on Enter via setpriority(2).
        struct NiceMenu {
            int  pid = 0;
            std::string name;
            int  cur = 0;    // current nice, for reference
            int  val = 0;    // the value being dialed in
        };
        std::optional<NiceMenu> nicemenu;

        // Theme picker (T): a DOCKED side panel over maya's 616-scheme
        // registry — not a modal.
        //
        // It used to be a centered card, which was the wrong shape for what
        // it does: the picker's whole value is the live preview, and a
        // centered modal covers the thing being previewed. You would move the
        // cursor, watch a card change colour, commit, and only then find out
        // what the process table looked like. Docked to one side, the panels
        // and graphs stay visible and you are picking a theme by looking at
        // the actual UI in it.
        //
        // `sel` is the cursor INTO `hits` and also the live-previewed theme;
        // `restore` is the deck index active when the picker opened, which
        // Esc reverts to. `hits` is recomputed by refilter_themes() whenever
        // the query or mode changes rather than in view(), because the key
        // and mouse handlers need it too (to clamp the cursor and know what
        // Enter commits) and computing it twice risks disagreement about
        // which row is selected.
        struct ThemeMenu {
            int sel = 0;                      // index INTO hits, not the deck
            int restore = 0;                  // deck index to revert to
            std::string query;
            std::vector<std::size_t> hits;    // deck indices, best first
            ui::ThemeMode mode = ui::ThemeMode::All;
            int hover = -1;                   // hovered row (index into hits)
            int top = 0;                      // first visible row — owned by
                                              // the model, not recomputed in
                                              // view(), so the wheel can move
                                              // the window without moving the
                                              // cursor (and the preview).

            // The deck index the cursor is on, or the restore target when the
            // filter matched nothing.
            [[nodiscard]] std::size_t current(int fallback) const {
                if (hits.empty()) return static_cast<std::size_t>(fallback);
                const int i = std::clamp(sel, 0, static_cast<int>(hits.size()) - 1);
                return hits[static_cast<std::size_t>(i)];
            }
        };
        std::optional<ThemeMenu> thememenu;

        // Themes used recently, most recent first, as deck indices. Pinned to
        // the top of the picker when you have not typed anything, because the
        // realistic use is cycling between two or three favourites — and
        // finding those in a 616-row list is the exact thing the list is bad
        // at. Persisted, so it survives a restart.
        std::vector<std::size_t> recent_themes;

        // Verdict pulse: when health DEGRADES the banner border flares and
        // fades over the next few ticks so the state change catches the eye.
        Health last_health = Health::Calm;
        int    verdict_pulse = 0;   // ticks of flare remaining

        // True while a background sample is in flight. The Sampler holds
        // cross-tick delta state (CPU busy fractions, net/proc rates), so only
        // ONE sample may run at a time — this guard drops Ticks that arrive
        // while a slow sample (e.g. a wedged nvidia-smi) is still running,
        // instead of queuing a backlog on the worker thread.
        //
        // WATCHDOG: if the in-flight sample never returns (a collector stuck
        // in an uninterruptible syscall — statvfs on a dead NFS/FUSE mount, a
        // hung nvidia-smi/Termux:API fork), `sampling` would stay true forever
        // and the monitor would silently freeze on stale data. The Tick
        // handler detects a sample older than the watchdog limit, abandons the
        // wedged thread (task_isolated already permits leaking it), REPLACES
        // the sampler (the old object may still be mutated by the wedged
        // thread — it must never be reused), bumps `sampler_epoch`, and
        // re-kicks. A late Sampled from the abandoned run carries the old
        // epoch and is dropped on arrival.
        bool        sampling = false;
        std::chrono::steady_clock::time_point sample_started{};
        std::uint64_t sampler_epoch = 0;

        std::shared_ptr<Sampler> sampler = std::make_shared<Sampler>();

        // Memoized ordered view. order_procs() (filter query + sort + tree +
        // rollups) is the single most expensive UI computation — ~4us flat,
        // ~40us filtered, ~116us tree — and it was recomputed on EVERY call to
        // ordered()/filtered()/selected_pid()/clamp_sel() plus once per render,
        // i.e. several times per frame. We cache the last result keyed by a
        // hash of its inputs (snap_gen, sort, dir, tree, filter, collapsed set),
        // so a frame computes it AT MOST ONCE. A shared_ptr keeps the cache
        // alive across the Model's moves through update() and costs nothing to
        // copy. `mutable` because ordered() takes a const Model& everywhere.
        struct OrderedCache { std::uint64_t key = ~0ULL; ui::OrderedProcs value; };
        mutable std::shared_ptr<OrderedCache> ord_cache =
            std::make_shared<OrderedCache>();
    };

    struct Tick {};
    struct Resize { int w, h; };
    struct SizePoll {};                  // Windows: console-size check (see update(SizePoll))
    struct Key { maya::KeyEvent ev; };
    struct Mouse { maya::MouseEvent ev; };
    struct Sampled {                     // a background sample finished
        Snapshot snap;
        std::uint64_t epoch = 0;         // sampler_epoch it came from; stale = dropped
    };
    struct Quit {};

    using Msg = std::variant<Tick, Resize, SizePoll, Key, Mouse, Sampled, Quit>;

    // ── the runtime rows ────────────────────────────────────────────────────
    // jaal makes a program DECLARE what it does, and checks it. The Cmd row
    // lists the effects we issue and the Sub row the event sources we read;
    // asking for anything not listed is a compile error, and so is a host
    // that can't deliver one of them.
    //
    // Our Cmd row is EMPTY, which is the point worth noticing: every effect
    // rockbottom has is either built into jaal (quit, and the background
    // sample via task_isolated) or is not an effect at all. We never set the
    // title, never touch the clipboard, never commit scrollback — so none of
    // maya's terminal effects appear here, and the compiler now enforces that
    // a stray one can't sneak in.
    using Cmd = maya::Cmd<Msg>;

    // Sub is just the sample timer. Keys, mouse and resize come in through
    // the on() overloads below; paste and focus have none, so they're
    // dropped (a paste into a system monitor means nothing).
    using Sub = maya::Sub<Msg>;

    // ── shared layout geometry ──────────────────────────────────────────────
    // The mouse handler and view() MUST agree on where every panel lands, so
    // the vertical/height arithmetic lives here once and both call it. Any
    // divergence would make clicks land on the wrong row — this keeps misses
    // at exactly zero because there is a single source of truth.
    struct Layout {
        bool narrow;
        int  top_h;          // rows spanned by the CPU / MEM-NET-DISK band
        int  proc_rows;      // ProcView.max_rows
        int  body_rows;      // visible process rows in the table
        int  graph_h, graph_w, cpu_cols;
        int  right_w, left_w;
        // Absolute (0-based) terminal rows. Outer padding is (0,1,0,1): zero
        // vertical padding, so the vstack starts at row 0.
        int  header_y   = 0;                 // Header widget
        int  verdict_y  = 1;                 // VerdictBanner (3 rows: 1..3)
        int  top_y      = 4;                 // top band first row
        int  proc_top_y;                     // proc panel top border row
        int  proc_hdr_y;                     // column-header row (PID USER …)
        int  proc_body_y;                    // first process row
        int  footer_y;                       // footer row (== height-1)
    };

    static Layout compute_layout(const Model& m) {
        const Snapshot& s = m.snap;
        Layout L;
        L.narrow = m.width < 96;
        const int ncores = static_cast<int>(s.cpu.cores.size());
        // Wide-2col stacks the CPU card in a narrow left column: 2-3 core
        // columns (mirror view()). Non-wide keeps the classic packing.
        const bool wide_screen = m.width >= 200;
        L.cpu_cols = wide_screen ? (ncores > 16 ? 3 : 2)
                                 : (ncores > 24 ? 4 : ncores > 12 ? 3 : 2);
        // Narrow mode packs the cores into a single heat-strip row.
        const int cores_rows = L.narrow ? 1 : (ncores + L.cpu_cols - 1) / L.cpu_cols;
        const int mem_h  = 2 + (s.mem.swap_total.value > 0 ? 2 : 1);
        const int net_h  = 2 + ui::NetPanel::rows(s.nets);
        const int disk_mounts = static_cast<int>(s.disks.size());
        const int disk_h = 2 + 1 + disk_mounts;
        const int right_stack_h = mem_h + net_h + disk_h;
        if (L.narrow) {
            const int fixed = 2 + 3 + 1 + 2 + 1 + cores_rows + right_stack_h + (2 + 5) + 2;
            L.graph_h = std::clamp(m.height - fixed, 0, 12);
        } else {
            // Mirror view(): band ≈ 45% of content, table keeps the majority.
            const int chrome = 2 + 3 + 1;
            const int content = std::max(10, m.height - chrome);
            const int band_target = std::clamp(content * 45 / 100, 12, content - 10);
            const int want = std::max(band_target, right_stack_h);
            L.graph_h = std::clamp(want - 3 - cores_rows, 2, 22);
        }
        const int cpu_h = 2 + 1 + (L.graph_h >= 2 ? L.graph_h : 1) + cores_rows;
        L.top_h = L.narrow ? cpu_h + mem_h + net_h + disk_h
                           : std::max(cpu_h, right_stack_h);
        // Mirror view()'s real band height (proportional to terminal height,
        // floored at the compact right stack) so proc_rows / scroll clamping
        // stays in lockstep with the self-filling band.
        const int band_content = std::max(10, m.height - (2 + 3 + 1));
        const int narrow_min = 2 + mem_h + net_h + disk_h + 8;
        const int min_proc_below = 8;
        const int band_ceiling = std::max(6, band_content - min_proc_below);
        const int band_px = L.narrow
            ? std::min(band_ceiling,
                       std::clamp(band_content * 38 / 100, narrow_min,
                                  std::max(narrow_min, band_content - 8)))
            : std::clamp(band_content * 45 / 100,
                         right_stack_h, std::max(right_stack_h, band_content - 8));
        // Wide 2-col: the process table runs the full band height beside the
        // stacked stat column, so its row count is the band, not a strip under
        // the top band. Must mirror view()'s wide2 math or sync_scroll drifts.
        const bool wide2 = m.width >= 200;
        const int band_h = std::max(6, m.height - 5);
        L.proc_rows = wide2 ? std::max(5, band_h - 2)
                            : std::max(5, m.height - 5 - band_px - 2);
        L.body_rows = std::max(3, L.proc_rows - 1);

        const int inner = std::max(20, m.width - 2);
        const int gap_w = 1;
        // Non-wide: classic CPU|stats split. (Wide-2col overrides proc_rows
        // above and lays the body out in view(); these widths are unused there.)
        L.right_w = std::clamp((inner - gap_w) * 42 / 100, 34, 56);
        L.left_w  = inner - gap_w - L.right_w;
        const int cpu_inner = (L.narrow ? inner : L.left_w) - 4;
        L.graph_w = std::max(8, cpu_inner - 4);

        // Anchor the proc-table rows from the BOTTOM, not the top. The 1-row
        // Header widget gets squeezed out of the v-stack when height is tight,
        // which would shift a top-anchored table by one row and mis-route every
        // click. The v-stack is top-aligned with NO trailing blank: the footer
        // paints on the LAST terminal row and the proc panel's bottom border
        // sits directly above it. Counting up from there is exact at any
        // height. (Verified against a live frame dump — footer row 44 of 45.)
        L.footer_y    = m.height - 1;
        const int proc_bot_border = L.footer_y - 1;     // panel bottom border
        const int proc_body_last  = proc_bot_border - 1;// last visible row
        L.proc_body_y = proc_body_last - (L.body_rows - 1);
        L.proc_hdr_y  = L.proc_body_y - 1;              // column-header row
        L.proc_top_y  = L.proc_hdr_y - 1;               // panel top border
        L.top_y       = 4;   // nominal; not used for hit-testing
        return L;
    }

    // ── footer action dispatch ─────────────────────────────────────────
    // Clicks resolve to a ui::FooterAct via the paint-time hit registry
    // (see hit_ids.hpp + Footer's hit() tags); this maps the action to a
    // model transition. No coordinate math — the id came from the same
    // layout pass that painted the hint.
    static Cmd dispatch_footer(Model& m, ui::FooterAct a) {
        using ui::FooterAct;
        switch (a) {
            case FooterAct::Quit:  return Cmd::quit(0);
            case FooterAct::Filter: m.filtering = true; m.filter.clear(); m.sel = 0; m.scroll_top = 0; return {};
            case FooterAct::End:   return arm_kill(m, SIGTERM);
            case FooterAct::Kill:  return arm_kill(m, SIGKILL);
            case FooterAct::Sort:  m.sort = static_cast<SortKey>((static_cast<int>(m.sort) + 1) % 6); return resample(m);
            case FooterAct::Pause: m.paused = !m.paused; return {};
            case FooterAct::Help:  m.show_help = true; return {};
            // These four used to be inert labels that looked identical to the
            // clickable ones beside them. Each reuses the SAME helper the
            // keyboard path calls, so a click and a keypress can't diverge.
            case FooterAct::Top:
                m.sel = 0; m.scroll_top = 0; m.follow_pid = 0; return {};
            case FooterAct::Signal: return open_sigmenu(m);
            case FooterAct::Nice:   return open_nicemenu(m);
            case FooterAct::Tree:   return toggle_tree(m);
            case FooterAct::Detail:
                // The label says "1-7", so a click opens the first of the
                // seven; the pane's own tab bar reaches the rest in one more
                // click. Opening nothing would make the only discoverable
                // pointer to the detail panes a dead control.
                m.detail = ui::Detail::Cpu; m.detail_scroll = 0; return {};
        }
        return {};
    }

    // Arm the confirm strip for the signal the picker is sitting on, and close
    // it. ONE place, because the keyboard (enter/y) and the mouse (click the
    // selected row) both do this and the PendingKill carries start-times used
    // to prove the pid hasn't been recycled — two copies of that would be two
    // chances to forget the proof.
    static void arm_signal_from_menu(Model& m, int sig) {
        if (!m.sigmenu) return;
        auto starts = starts_of(m, m.sigmenu->pids);
        m.pending = PendingKill{m.sigmenu->anchor_pid, m.sigmenu->name,
                                sig, m.sigmenu->pids, std::move(starts)};
        m.sigmenu.reset();
    }

    // ── mouse handling ───────────────────────────────────────────────────────
    static Cmd on_mouse(Model& m, const maya::MouseEvent& me) {
        using maya::MouseButton;
        using maya::MouseEventKind;

        // maya delivers 1-based cell coords; convert to 0-based frame cells,
        // then resolve the click to a hit-tagged widget by the SAME rect the
        // renderer painted last frame — no hand-mirrored layout math.
        const auto hit = maya::hit_test(me.x.value - 1, me.y.value - 1);
        const int n = static_cast<int>(filtered(m).size());

        // ── Scroll wheel ──
        // In a scrollable detail pane the wheel moves the pane window; over the
        // process table it moves the selection; anywhere else it still scrolls
        // the list so the wheel is never a dead input.
        if (me.button == MouseButton::ScrollDown) {
            // MODALS SWALLOW THE WHEEL.
            //
            // The signal and nice pickers used to fall through to `m.sel += 3`
            // below, so spinning the wheel with a picker open silently moved
            // the process cursor BEHIND the modal. The pid is captured when
            // the picker opens, so it couldn't mis-target the signal — but you
            // dismissed the picker to find the cursor somewhere else, and in a
            // tool whose next keystroke might be SIGKILL, "the selection moved
            // while a kill dialog was up" is not a thing to leave working.
            //
            // In the signal picker the wheel now moves its own cursor, which
            // is what a list under a pointer should do. The nice dial has one
            // value, so the wheel nudges it. Neither reaches the table.
            if (m.sigmenu) {
                m.sigmenu->sel = std::min(m.sigmenu->sel + 1,
                                          static_cast<int>(signal_catalog().size()) - 1);
                return {};
            }
            if (m.nicemenu) {
                // Wheel DOWN lowers the nice value, matching the Down arrow at
                // line ~1322 — a dial where the wheel and the arrow keys
                // disagree about direction is worse than no wheel at all.
                m.nicemenu->val = os::priority_step(m.nicemenu->val, -1);
                return {};
            }
            // The picker owns the wheel while it's open: it is the thing you
            // are looking at, and scrolling the process table behind it would
            // be both useless and confusing. Scrolling moves the WINDOW, not
            // the cursor — so the live preview stays on the theme you chose
            // while you look further down the list. That separation is the
            // whole reason `top` lives in the model rather than being derived
            // from `sel` at paint time.
            if (m.thememenu) { scroll_theme_list(m, +3); return {}; }
            if (m.show_help) {
                m.help_scroll += 3; clamp_help_scroll(m); return {};
            }
            if (m.detail != ui::Detail::None) {
                m.detail_scroll += 3; clamp_detail_scroll(m); return {};
            }
            m.sel += 3; clamp_sel(m);
            return {};
        }
        if (me.button == MouseButton::ScrollUp) {
            if (m.sigmenu) {
                m.sigmenu->sel = std::max(0, m.sigmenu->sel - 1);
                return {};
            }
            if (m.nicemenu) {
                m.nicemenu->val = os::priority_step(m.nicemenu->val, +1);
                return {};
            }
            if (m.thememenu) { scroll_theme_list(m, -3); return {}; }
            if (m.show_help) {
                m.help_scroll -= 3; clamp_help_scroll(m); return {};
            }
            if (m.detail != ui::Detail::None) {
                m.detail_scroll -= 3; clamp_detail_scroll(m); return {};
            }
            m.sel -= 3; clamp_sel(m);
            return {};
        }

        // ── Drag-to-scroll ──
        // A Left press OR a Left drag (maya reports Move with button==Left held)
        // on a scrollbar gutter maps the pointer's Y within the bar's painted
        // rect to a scroll offset. Using hit_rect() means the geometry comes
        // from the SAME paint pass that drew the bar, so a click lands exactly
        // on the thumb it points at — no hand-mirrored math, works at any size.
        // This runs BEFORE the Press-only filter so drags aren't dropped.
        if (me.button == MouseButton::Left
            && (me.kind == MouseEventKind::Press || me.kind == MouseEventKind::Move)) {
            auto scroll_from_bar = [&](maya::HitId id, int& off, int max_off) {
                auto rr = maya::hit_rect(id);
                if (!rr || rr->h <= 0 || max_off <= 0) return false;
                // Fraction of the bar the pointer sits at (0 at top row).
                const int rel = std::clamp(me.y.value - 1 - rr->y, 0, rr->h - 1);
                const double frac = rr->h > 1
                    ? static_cast<double>(rel) / static_cast<double>(rr->h - 1) : 0.0;
                off = std::clamp(static_cast<int>(std::lround(frac * max_off)), 0, max_off);
                return true;
            };
            if (hit && maya::hit_kind(*hit) == ui::HK_DetailScroll) {
                if (m.show_help) { scroll_from_bar(ui::hit_detail_scroll(), m.help_scroll,   help_scroll_max(m));   clamp_help_scroll(m); }
                else             { scroll_from_bar(ui::hit_detail_scroll(), m.detail_scroll, detail_scroll_max(m)); clamp_detail_scroll(m); }
                return {};
            }
            // The process table's scrollbar is baked into maya::Table's row
            // cells (last 2 columns), so a gutter click resolves to HK_ProcRow,
            // not a bar region. Detect it by X: a click on the rightmost 2
            // cells of a windowed proc row is a scroll gesture, mapped from the
            // Y span of the whole table body (row rects give us both bounds).
            if (hit && maya::hit_kind(*hit) == ui::HK_ProcRow) {
                const int body = std::max(1, compute_layout(m).body_rows);
                const int max_top = std::max(0, n - body);
                const int row_idx = static_cast<int>(maya::hit_index(*hit));
                auto rr = maya::hit_rect(*hit);
                if (max_top > 0 && rr && rr->w > 0
                    && me.x.value - 1 >= rr->x + rr->w - 2) {
                    // Row rects are one cell tall; the clicked row's screen
                    // position (row_idx - scroll_top) plus the pointer gives the
                    // absolute body Y, which we map to a scroll fraction.
                    const int body_top_y = rr->y - (row_idx - m.scroll_top);
                    const int rel = std::clamp(me.y.value - 1 - body_top_y, 0, body - 1);
                    const double frac = body > 1
                        ? static_cast<double>(rel) / static_cast<double>(body - 1) : 0.0;
                    m.follow_pid = 0;
                    m.scroll_top = std::clamp(
                        static_cast<int>(std::lround(frac * max_top)), 0, max_top);
                    m.sel = std::clamp(m.sel, m.scroll_top, m.scroll_top + body - 1);
                    return {};
                }
            }
        }

        // Hover: on a bare Move (no button held), highlight the process row
        // under the pointer so the table tracks the cursor before you click.
        // Only a proc row lights up; moving off the list clears it. Buttoned
        // moves are drags (handled above) and must not repaint a hover.
        if (me.kind == MouseEventKind::Move && me.button == MouseButton::None) {
            // The picker owns hover while it's open, and tracks it on its own
            // row index. Hover only HIGHLIGHTS here — it deliberately does not
            // preview. Repainting the entire UI in a new palette every time
            // the pointer crosses a row turns a mouse twitch into a strobe;
            // you ask for a preview by clicking.
            if (m.thememenu) {
                int hv = -1;
                if (hit && maya::hit_kind(*hit) == ui::HK_ThemeRow) {
                    const int idx = static_cast<int>(maya::hit_index(*hit));
                    if (idx >= 0 && idx < static_cast<int>(m.thememenu->hits.size())) hv = idx;
                }
                if (hv != m.thememenu->hover) m.thememenu->hover = hv;
                return {};
            }
            int hv = -1;
            if (hit && maya::hit_kind(*hit) == ui::HK_ProcRow) {
                const int idx = static_cast<int>(maya::hit_index(*hit));
                if (idx >= 0 && idx < n) hv = idx;
            }
            if (hv != m.hover_row) { m.hover_row = hv; return {}; }
            return {};
        }

        // Only act on button presses for the rest (ignore Move/Release so we
        // don't double-fire; drags fall through harmlessly).
        if (me.kind != MouseEventKind::Press) return {};

        // RIGHT-CLICK IS "BACK", EVERYWHERE.
        //
        // Left-click inside an overlay deliberately WORKS the overlay (picks a
        // user, sorts a column, previews a theme) rather than dismissing it —
        // these are dashboards you operate, not tooltips you flick away. That
        // left no mouse-only way OUT of them: you could open the users pane
        // with the mouse, drill into a user with the mouse, and then need the
        // keyboard to leave. Right-click fills that gap with one rule that
        // holds in every layer, which is the only kind of gesture worth
        // teaching.
        //
        // Ordered innermost-first, so it unwinds one level at a time the same
        // way Esc does rather than teleporting to the dashboard: a zoomed user
        // goes back to the roster, not out of the pane entirely.
        //
        // The process table is the ONE exception, handled below: right-click
        // on a row is already "end this process" (arm a SIGTERM confirm), and
        // that is both long-standing and the single most useful binding in the
        // app. There is nothing to go back from on the dashboard anyway.
        if (me.button == MouseButton::Right) {
            if (m.pending)   { m.pending.reset();   return {}; }
            if (m.sigmenu)   { m.sigmenu.reset();   return {}; }
            if (m.nicemenu)  { m.nicemenu.reset();  return {}; }
            if (m.thememenu) {
                // Same as Esc: revert the preview. A right-click is "undo this
                // excursion", so committing a half-browsed theme would be the
                // opposite of what the gesture means.
                ui::set_theme(static_cast<std::size_t>(m.thememenu->restore));
                m.thememenu.reset();
                return {};
            }
            if (m.show_help) { m.show_help = false; m.help_scroll = 0; return {}; }
            if (m.detail != ui::Detail::None) {
                if (m.detail == ui::Detail::Users && !m.user_zoom.empty()) {
                    m.user_zoom.clear();
                    m.detail_scroll = 0;
                    return {};
                }
                if (m.detail == ui::Detail::Users && m.user_filtering) {
                    m.user_filtering = false;
                    return {};
                }
                m.detail = ui::Detail::None;
                m.detail_scroll = 0;
                return {};
            }
            if (m.filtering) { m.filtering = false; return {}; }
        }

        // Modal layers first — a click outside the modal dismisses it.
        if (m.show_help) { m.show_help = false; m.help_scroll = 0; return {}; }
        if (m.detail != ui::Detail::None) {
            // A click on a detail tab switches domain.
            if (me.button == MouseButton::Left && hit
                && maya::hit_kind(*hit) == ui::HK_DetailTab) {
                m.detail = static_cast<ui::Detail>(maya::hit_index(*hit));
                m.detail_scroll = 0;
                m.user_anchor.clear();
                if (m.detail == ui::Detail::Proc) pin_detail_pid(m);
                return {};
            }
            // A click on a USERS column header sorts by it — same gesture as
            // the process table's headers. Which column maps to which key
            // comes from user_column_sorts(), built beside the column list so
            // the two can't drift.
            if (me.button == MouseButton::Left && hit
                && maya::hit_kind(*hit) == ui::HK_UserSortCol
                && m.detail == ui::Detail::Users && m.user_zoom.empty()) {
                const ui::detail::Ctx cx =
                    ui::detail::Ctx::make(m.width, m.height, m.detail_scroll);
                const auto keys = ui::detail::user_column_sorts(cx.wide);
                const std::size_t ci = maya::hit_index(*hit);
                if (ci < keys.size() && keys[ci]) {
                    // Clicking the ACTIVE column flips direction, exactly like
                    // the process table's headers.
                    return set_user_sort(m, *keys[ci]);
                }
                return {};
            }
            // A click on the USERS table SELECTS that row rather than
            // closing the pane — the pane is a dashboard you work inside, and
            // clicking a user to inspect them is the obvious gesture.
            if (me.button == MouseButton::Left && hit
                && maya::hit_kind(*hit) == ui::HK_UserRow
                && m.detail == ui::Detail::Users) {
                const std::vector<ui::UserStat> us = users_rows(m);
                const int idx = static_cast<int>(maya::hit_index(*hit));
                if (idx >= 0 && idx < static_cast<int>(us.size())) {
                    // Same synthesised double-click the process table uses
                    // (maya has no native click-count): stash the row +
                    // timestamp, and a second click on the SAME row within
                    // kDblClickMs opens that user's dashboard. Reuses
                    // last_click_pid as the row slot — the two can't be live
                    // at once, since one only fires with the pane closed and
                    // the other only with it open. +1 so row 0 is not the
                    // "nothing stashed" sentinel.
                    const auto now = std::chrono::steady_clock::now();
                    const bool dbl = (idx + 1) == m.last_click_pid
                        && now - m.last_click_at
                               <= std::chrono::milliseconds(kDblClickMs);
                    m.user_sel = idx;
                    // Clicking IS deliberate selection, so it anchors — same
                    // contract as ↑↓, which is what keeps X on target.
                    m.user_anchor = us[static_cast<std::size_t>(idx)].user;
                    if (dbl && m.user_zoom.empty()) {
                        m.last_click_pid = 0;   // consume; a 3rd click is fresh
                        return zoom_selected_user(m);
                    }
                    m.last_click_pid = idx + 1;
                    m.last_click_at = now;
                }
                return {};
            }
            // A click on the pane's own chrome/body does NOTHING. Closing on
            // any stray click made the panes hostile to actually USE: you
            // could not click a row, drag a scrollbar, or even click to focus
            // the terminal without the pane vanishing. Esc / Enter / q and
            // the tab you came from still close it.
            if (hit && (maya::hit_kind(*hit) == ui::HK_DetailBody
                     || maya::hit_kind(*hit) == ui::HK_DetailScroll
                     || maya::hit_kind(*hit) == ui::HK_UserRow
                     || maya::hit_kind(*hit) == ui::HK_UserSortCol))
                return {};
            // A click genuinely OUTSIDE the pane card still dismisses it,
            // which is the normal modal contract.
            m.detail = ui::Detail::None;
            m.detail_pid = 0;
            m.user_anchor.clear();
            return {};
        }
        if (m.pending) {
            // Footer shows y·confirm / n·cancel; a click anywhere just cancels
            // for safety — killing is keyboard-confirmed only, never a click.
            m.pending.reset();
            return {};
        }
        if (m.sigmenu) {
            // Same safety rule for the signal picker: a click dismisses it;
            // the destructive choice stays keyboard-only.
            m.sigmenu.reset();
            return {};
        }
        // The signal picker is a LIST, so a click should work in it the way a
        // click works in every other list here: first click selects, a second
        // click on the already-selected row confirms. It had no hit regions at
        // all before, which meant the mouse was dead in a dialog you usually
        // arrive at from a mouse-driven table — and the only escape was a key.
        if (m.sigmenu && hit && maya::hit_kind(*hit) == ui::HK_SignalRow) {
            const auto& cat = signal_catalog();
            const int row = static_cast<int>(maya::hit_index(*hit));
            if (row >= 0 && row < static_cast<int>(cat.size())) {
                if (row == m.sigmenu->sel && me.button == MouseButton::Left) {
                    arm_signal_from_menu(m, cat[static_cast<std::size_t>(row)].num);
                    return {};
                }
                m.sigmenu->sel = row;
            }
            return {};
        }
        if (m.nicemenu && hit && maya::hit_kind(*hit) == ui::HK_NiceStep) {
            m.nicemenu->val = maya::hit_index(*hit) == 1
                ? os::priority_step(m.nicemenu->val, +1)
                : os::priority_step(m.nicemenu->val, -1);
            return {};
        }
        if (m.sigmenu) {
            // A click anywhere else dismisses, matching the other overlays.
            m.sigmenu.reset();
            return {};
        }
        if (m.nicemenu) { m.nicemenu.reset(); return {}; }
        // The theme picker is DOCKED, not modal, so a click is not
        // automatically "dismiss". Route it through the hit registry below:
        // a click on a row picks that theme, a click on a mode chip toggles
        // the filter, and only a click OUTSIDE the panel commits and closes
        // (you clicked away from what you were looking at, having seen it).
        if (m.thememenu && hit) {
            const std::uint32_t k = maya::hit_kind(*hit);
            if (k == ui::HK_ThemeRow) {
                auto& tm = *m.thememenu;
                const int row = static_cast<int>(maya::hit_index(*hit));
                if (row >= 0 && row < static_cast<int>(tm.hits.size())) {
                    // First click previews, a click on the ALREADY-selected
                    // row commits. Mirrors the process table's click-then-
                    // double-click feel without needing a double-click: you
                    // can never commit a theme you have not seen applied.
                    if (row == tm.sel && me.button == MouseButton::Left) {
                        commit_theme(m);
                        return {};
                    }
                    tm.sel = row;
                    ui::set_theme(tm.current(tm.restore));
                }
                return {};
            }
            if (k == ui::HK_ThemeMode) {
                m.thememenu->mode = static_cast<ui::ThemeMode>(maya::hit_index(*hit));
                refilter_themes(m);
                return {};
            }
        }
        if (m.thememenu) { commit_theme(m); return {}; }

        // ── Everything else routes through the paint-time hit registry ──
        if (hit) {
            switch (maya::hit_kind(*hit)) {
                case ui::HK_FooterAct:
                    if (me.button == MouseButton::Left)
                        return dispatch_footer(m,
                            static_cast<ui::FooterAct>(maya::hit_index(*hit)));
                    return {};

                case ui::HK_SortCol:
                    if (me.button == MouseButton::Left && !m.filtering) {
                        // Same semantics as clicking a column header in any
                        // table: pick that column (default ▼ high-to-low), and
                        // clicking the ALREADY-active column flips direction.
                        // Routing through set_sort keeps mouse + keyboard in
                        // lockstep — a stale sort_desc can't leave headers
                        // stuck ascending forever. Sorting is a pure reorder of
                        // the current snapshot (the ordered view recomputes),
                        // so no re-sample is needed — matching the c/m/n keys.
                        return set_sort(m,
                                        static_cast<SortKey>(maya::hit_index(*hit)));
                    }
                    return {};

                case ui::HK_BandPanel:
                    if (me.button == MouseButton::Left) {
                        m.detail = static_cast<ui::Detail>(maya::hit_index(*hit));
                        m.detail_scroll = 0;
                        if (m.detail == ui::Detail::Proc) pin_detail_pid(m);
                        return {};
                    }
                    return {};

                case ui::HK_ProcRow: {
                    const int idx = static_cast<int>(maya::hit_index(*hit));
                    if (idx >= 0 && idx < n) {
                        m.sel = idx;
                        if (me.button == MouseButton::Right)
                            return arm_kill(m, SIGTERM);
                        if (me.button == MouseButton::Left) {
                            const int pid = selected_pid(m);
                            // Double-click (same pid, within the window) opens
                            // the process detail pane; a single click pins the
                            // row in place and selects it. maya has no native
                            // click-count, so we synthesise it off the pid +
                            // timestamp we stashed last click.
                            const auto now = std::chrono::steady_clock::now();
                            const bool dbl = pid > 0 && pid == m.last_click_pid
                                && now - m.last_click_at
                                       <= std::chrono::milliseconds(kDblClickMs);
                            if (dbl) {
                                m.last_click_pid = 0;   // consume; a 3rd click is fresh
                                m.detail = ui::Detail::Proc;
                                m.detail_scroll = 0;
                                pin_detail_pid(m);
                            } else {
                                m.last_click_pid = pid;
                                m.last_click_at = now;
                                // Pin in place + select: toggle the pin onto
                                // THIS row (clicking an already-pinned row
                                // unpins it), keeping the cursor glued to it.
                                m.follow_pid = (m.follow_pid == pid) ? 0 : pid;
                            }
                        }
                    }
                    return {};
                }

                default:
                    break;
            }
        }

        return {};
    }

    // ── init / update ───────────────────────────────────────────────────────

    // jaal calls this once with the default-constructed Model, so there is no
    // `static Model init()` returning one any more — we fill in the boot
    // config and hand back the priming Cmd.
    static Cmd init(Model& m) {
        // Seed the view from the boot config (CLI flags over the saved file):
        // the sort column + direction, tree/flat, refresh cadence, and an
        // optional startup filter all come back the way you left them.
        const Config& cfg = boot_config();
        m.sort       = cfg.sort;
        m.sort_desc  = cfg.sort_desc;
        m.tree       = cfg.tree;
        m.refresh_ms = cfg.refresh_ms;
        m.filter     = cfg.filter;
        // Apply the saved/CLI theme (falls back to native if the name is stale).
        // Always set, native too: its surfaces are measured from the
        // terminal's colours, which arrived after g_active's static init.
        {
            const int ti = ui::theme_resolve(cfg.theme);
            ui::set_theme(static_cast<std::size_t>(ti >= 0 ? ti : 0));
        }
        // Rehydrate the recently-used list. Names that no longer resolve (a
        // maya bump dropped or renamed a scheme) are skipped rather than
        // faulted — a stale favourite should cost you that one entry, not the
        // whole list.
        for (const std::string& name : cfg.recent_themes)
            if (const int ri = ui::theme_resolve(name); ri >= 0)
                m.recent_themes.push_back(static_cast<std::size_t>(ri));
        // The very first sample runs synchronously: there is no event loop yet
        // to block, and the first frame should paint with real data instead of
        // an empty snapshot. Every sample AFTER this is a background effect.
        //
        // SNAPPY: CPU% and per-process CPU% are DELTAS across two readings, so a
        // single first sample would paint a full second of zeros. We prime the
        // deltas with a throwaway read + a short (~80ms) settle + the real read,
        // so the very first painted frame already shows true CPU load.
        //
        // Both priming reads use FAST mode: they skip the collectors that fork a
        // subprocess (battery/wireless via Termux:API, GPU via nvidia-smi) and
        // the expensive per-fd port scan. On Termux those forks cold-start the
        // Termux:API app and cost 1-2s — catastrophic at launch. They fill in
        // automatically on the first background tick, a heartbeat later, so the
        // window appears INSTANTLY with live CPU/mem/proc data and the battery /
        // wifi / ports chips arrive a moment after.
        m.sampler->sample(m.sort, /*fast=*/true);   // prime delta baselines
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        m.snap = m.sampler->sample(m.sort, /*fast=*/true);  // real, populated frame
        // rockbottom opens on the flat sorted list — the fastest thing to read
        // at a glance; press t for the tree (which opens fully expanded).
        //
        // Kick a FULL (non-fast) sample in the background immediately, so the
        // collectors we skipped for a snappy first paint — battery, wifi, GPU,
        // ports — land a heartbeat later instead of waiting a whole refresh
        // interval for the first Tick. sample_cmd runs it off-thread and folds
        // the result in via Sampled, exactly like a normal tick.
        return sample_cmd(m);
    }

    // Write the current view state back to the config file on a clean exit, so
    // the tool reopens the way you left it. Best-effort (never blocks quit).
    static void save_config(const Model& m) {
        Config c;
        c.sort       = m.sort;
        c.sort_desc  = m.sort_desc;
        c.tree       = m.tree;
        c.refresh_ms = m.refresh_ms;
        c.filter     = m.filter;
        // If the theme picker is open, the ACTIVE theme is a live preview the
        // user never committed — persist the one that was active when the
        // picker opened, matching what Esc would restore.
        c.theme      = m.thememenu
            ? ui::theme_name(static_cast<std::size_t>(m.thememenu->restore))
            : ui::active_theme_name();
        for (std::size_t i : m.recent_themes) c.recent_themes.push_back(ui::theme_name(i));
        c.save();
    }

    // Describe (do NOT perform) a background sample. Returns a Cmd the runtime
    // runs on a dedicated detached thread; when it finishes it sends a
    // Sampled{} message back through update(). task_isolated (not task) is
    // deliberate: sample_gpu() spawns nvidia-smi and reads /proc, /sys, and a
    // wedged syscall (dead FUSE mount, hung subprocess) must leak one thread
    // rather than starve the shared worker pool. Marks the model in-flight so
    // overlapping Ticks are dropped until the result lands.
    //
    // The body CAPTURES NOTHING — jaal refuses a capturing task body, because a
    // capture can outlive the update() call that made it. Everything the worker
    // needs is passed as a by-value argument instead, which is both the rule
    // and, here, the correct thing: the sampler handle, the sort key and the
    // epoch are exactly the three facts the sample depends on.
    static Cmd sample_cmd(Model& m) {
        m.sampling = true;
        m.sample_started = std::chrono::steady_clock::now();
        auto sampler = m.sampler;   // shared_ptr copy: outlives this update()
        const std::uint64_t epoch = m.sampler_epoch;
        const SortKey sort = m.sort;
        // The process detail pane is the sole consumer of the expensive
        // per-proc status/fd reads; tell the sampler which pid (if any) is
        // open so it reads those files for that ONE process instead of all.
        sampler->set_detail_pid(m.detail == ui::Detail::Proc ? m.detail_pid : 0);
        // The users pane's per-user trace sums every process's ring, so it
        // needs them shipped; nothing else does. Scoped to the pane being
        // open so the steady-state tick keeps its current cost.
        sampler->set_want_histories(m.detail == ui::Detail::Users);
        // Same gate for the home-directory walk, which only feeds the users
        // pane's DISK column. Left off, the most expensive work in the program
        // never happens at all.
        sampler->set_want_disk_usage(m.detail == ui::Detail::Users);
        // Per-process GPU table only renders in the GPU pane.
        sampler->set_want_gpu_procs(m.detail == ui::Detail::Gpu);
        sampler->set_want_gpu_detail(m.detail == ui::Detail::Gpu);   // its fan and power limit
        // The table of open connections is the network pane's. Who listens on
        // which port, which the process list shows, is followed all the time.
        sampler->set_want_connections(m.detail == ui::Detail::Net);
        return Cmd::task_isolated(
            [](maya::Sink<Msg> out, std::stop_token,
               std::shared_ptr<Sampler> s, SortKey k, std::uint64_t gen) {
                // out.send returns false if the loop is already gone (quit
                // raced this sample). Nothing to do about it and nothing to
                // clean up — the Sink is weak, so this cannot write into
                // freed memory. Dropping the result IS the correct handling.
                out.send(Msg{Sampled{s->sample(k), gen}});
            },
            std::move(sampler), sort, epoch);
    }

    // ── update: one overload per Msg alternative ────────────────────────────
    // There is no std::visit here any more, and no `Msg msg` parameter. jaal
    // dispatches each variant alternative straight to the overload that takes
    // it, so adding a Msg that nothing handles is a compile error instead of
    // a silently-ignored event at runtime.
    //
    // The model arrives by REFERENCE and is mutated in place. That is the
    // other half of the change and it matters here more than in a toy app:
    // Model holds a Snapshot with ~500 ProcInfo (each with strings), and the
    // old `Model m` by-value signature copied that on every event — every
    // keypress, and every mouse MOVE, of which hover_motion delivers a flood.

    static Cmd update(Model& m, Tick) {
        if (m.toast && --m.toast->ttl <= 0) m.toast.reset();
        if (m.verdict_pulse > 0) --m.verdict_pulse;
        // Watchdog: an in-flight sample that outlived its limit is
        // wedged (see Model::sampling). Abandon it — fresh Sampler,
        // new epoch so the stale result is ignored — and re-kick.
        if (!m.paused && m.sampling) {
            const auto limit = std::chrono::milliseconds(
                std::max(3 * m.refresh_ms, 10000));
            if (std::chrono::steady_clock::now() - m.sample_started > limit) {
                m.sampler = std::make_shared<Sampler>();
                ++m.sampler_epoch;
                m.sampling = false;
                m.toast = Toast{"sampler stalled — collector restarted", true};
            }
        }
        // Kick a background sample unless paused or one's already running.
        // (Nothing on screen moves here: the footer's heartbeat steps when
        // the sample arrives, so a tick is one drawing, not two.)
        if (!m.paused && !m.sampling) return sample_cmd(m);
        return {};
    }

    static Cmd update(Model& m, Sampled sm) {
        // A result from an ABANDONED sampler (watchdog fired while it
        // was wedged): its delta state is from a dead world — drop it,
        // and don't touch `sampling` (a new run may be in flight).
        if (sm.epoch != m.sampler_epoch) return {};
        // Anchor the cursor to the PROCESS it sits on, not the row
        // index, BEFORE the new snapshot re-sorts the list under it.
        // Without this the list resorts every sample (cpu% shuffles
        // rows) while m.sel stays put, so the highlight silently slides
        // onto whatever process happens to land on that row — the
        // "it jumped while I was looking at it" bug.
        //
        // Only anchor once the user has MOVED the cursor (sel>0): at
        // the top row the table intentionally floats so the #1 slot
        // always shows the current hottest process (htop's default).
        // Pinning there would instead glue the cursor to last tick's
        // leader. follow_pid (explicit pin) always wins below.
        const int anchor_pid = m.sel > 0 ? selected_pid(m) : 0;
        // Pure fold: the effect already did the I/O off-thread.
        const Health prev = m.last_health;
        m.snap = std::move(sm.snap);
        ++m.snap_gen;   // new data → visual_hash advances → frame renders
        ++m.ticks;      // and the heartbeat with it, in the same frame
        m.last_health = m.snap.verdict.level;
        if (static_cast<int>(m.last_health) > static_cast<int>(prev))
            m.verdict_pulse = 3;   // degrade → flare for 3 ticks
        m.sampling = false;
        // Follow mode pins to its locked pid; otherwise re-resolve the
        // cursor to the same process in the freshly-sorted view so the
        // highlight tracks the process, not the row. select_pid falls
        // back to clamp when the process exited (cursor holds its row).
        if (m.follow_pid)       select_pid(m, m.follow_pid);
        else if (anchor_pid > 0) select_pid(m, anchor_pid);
        else                     clamp_sel(m);
        // Re-clamp the detail pane's scroll against the FRESH snapshot:
        // the pinned process may have exited, or the pane's body may
        // have shrunk (fewer connections, a collapsed section), leaving
        // detail_scroll pointing past the new content. The scroller
        // clamps at paint time too, so this only fixes a one-frame
        // scrollbar snap — but it keeps the model self-consistent so
        // detail_scroll_max()-driven drag math stays correct.
        // Same treatment for the USERS pane: its cursor is a row
        // index into a table that just re-sorted, and X/K signal
        // whatever it lands on. Re-point it at the anchored NAME
        // before anything can act on the new order.
        if (m.detail == ui::Detail::Users) sync_user_sel(m);
        if (m.detail != ui::Detail::None) clamp_detail_scroll(m);
        return {};
    }

    static Cmd update(Model& m, Resize r) {
        m.width = r.w;
        m.height = r.h;
        return {};
    }

    // Windows has no SIGWINCH: a console resize is a WINDOW_BUFFER_SIZE input
    // record, and maya's Windows input path drains those without reporting
    // them, so after startup no ResizeEvent ever arrives. The renderer
    // re-queries its own size each frame, but the MODEL kept the launch-time
    // height — the process table then materialized rows for a window a
    // fraction of the panel's real height and left the rest blank, and every
    // layout-derived number (page size, scroll clamp, click rows) was wrong.
    // So poll: one GetConsoleScreenBufferInfo every 150 ms (subscribe()),
    // cheap enough to be free and fast enough that a drag feels live. An
    // unchanged size changes nothing, so visual_hash skips the frame.
    static Cmd update(Model& m, SizePoll) {
        const auto sz = maya::platform::query_terminal_size(maya::platform::stdout_handle());
        const int w = sz.width.value, h = sz.height.value;
        if (w > 0 && h > 0 && (w != m.width || h != m.height)) return update(m, Resize{w, h});
        return {};
    }

    static Cmd update(Model& m, Key k)   { return on_key(m, k.ev); }
    static Cmd update(Model& m, Mouse o) { return on_mouse(m, o.ev); }

    static Cmd update(Model& m, Quit) {
        save_config(m);
        return Cmd::quit(0);
    }

    // How many theme rows the picker shows at this terminal size. Must agree
    // with the widget's own arithmetic, so it calls straight into it — and it
    // has to pass the SAME docked flag view() will, because the card
    // fallback's padding costs two rows the docked path doesn't spend.
    // Disagree here and PageDown scrolls by a different amount than the
    // panel actually shows.
    static int theme_rows(const Model& m) {
        return ui::ThemeMenu::visible_rows(m.height,
                                           ui::ThemeMenu::panel_width(m.width) > 0);
    }

    // Keep the scroll window around the cursor. Called after anything that
    // moves `sel`, so the selected row is always on screen without the
    // window jumping when it didn't need to — a wheel scroll that leaves the
    // cursor visible must not snap back.
    static void theme_scroll_to_sel(Model& m) {
        if (!m.thememenu) return;
        auto& tm = *m.thememenu;
        const int vis = theme_rows(m);
        const int n = static_cast<int>(tm.hits.size());
        if (n <= vis) { tm.top = 0; return; }
        if (tm.sel < tm.top)            tm.top = tm.sel;
        else if (tm.sel >= tm.top + vis) tm.top = tm.sel - vis + 1;
        tm.top = std::clamp(tm.top, 0, n - vis);
    }

    // Move the picker's scroll WINDOW without moving the cursor. The wheel
    // uses this: you can survey the list while the live preview stays put on
    // the theme you actually chose, which is the behaviour every good list
    // has and the reason `top` is model state rather than derived from `sel`.
    static void scroll_theme_list(Model& m, int by) {
        if (!m.thememenu) return;
        auto& tm = *m.thememenu;
        const int vis = theme_rows(m);
        const int n = static_cast<int>(tm.hits.size());
        tm.top = n <= vis ? 0 : std::clamp(tm.top + by, 0, n - vis);
    }

    // Push a theme onto the recently-used list (most recent first, deduped).
    // native is included: "back to my terminal's own colours" is a choice
    // people make deliberately and want to get back to quickly.
    static void remember_theme(Model& m, std::size_t deck_idx) {
        auto& r = m.recent_themes;
        r.erase(std::remove(r.begin(), r.end(), deck_idx), r.end());
        r.insert(r.begin(), deck_idx);
        if (r.size() > 8) r.resize(8);
    }

    // Recompute the theme picker's match list after the query or mode
    // changed, and keep the cursor pointing at a real row.
    //
    // The cursor tries to STAY on the theme it was on: narrowing a search
    // shouldn't yank the preview to an unrelated palette just because the
    // matched set shifted under it. If the current theme survives the new
    // filter we follow it; otherwise we land on the best match (index 0) and
    // preview that, which is what makes typing feel like it's searching
    // rather than like it's scrolling.
    static void refilter_themes(Model& m) {
        if (!m.thememenu) return;
        auto& tm = *m.thememenu;
        const std::size_t was = tm.current(tm.restore);
        tm.hits = ui::theme_search(tm.query, tm.mode);
        // With no query, pin the recently-used themes to the top. This is the
        // one ordering that matches how the picker is actually used: people
        // cycle between a couple of favourites far more often than they go
        // browsing, and hunting those down in 616 alphabetical rows is the
        // exact thing a long list is worst at. Once you type, relevance takes
        // over and recency stops mattering.
        if (tm.query.empty() && !m.recent_themes.empty()) {
            std::vector<std::size_t> front;
            for (std::size_t r : m.recent_themes)
                if (std::find(tm.hits.begin(), tm.hits.end(), r) != tm.hits.end())
                    front.push_back(r);
            if (!front.empty()) {
                std::vector<std::size_t> rest;
                rest.reserve(tm.hits.size());
                for (std::size_t i : tm.hits)
                    if (std::find(front.begin(), front.end(), i) == front.end())
                        rest.push_back(i);
                tm.hits = std::move(front);
                tm.hits.insert(tm.hits.end(), rest.begin(), rest.end());
            }
        }
        tm.hover = -1;
        if (tm.hits.empty()) return;   // keep the live theme; view() says so
        tm.sel = 0;
        for (std::size_t i = 0; i < tm.hits.size(); ++i)
            if (tm.hits[i] == was) { tm.sel = static_cast<int>(i); break; }
        ui::set_theme(tm.current(tm.restore));
        theme_scroll_to_sel(m);
    }

    // How many of the leading rows are recents (so the widget can draw the
    // divider). Only meaningful with an empty query — see refilter_themes.
    static int theme_recent_count(const Model& m) {
        if (!m.thememenu || !m.thememenu->query.empty()) return 0;
        int n = 0;
        for (std::size_t i : m.thememenu->hits) {
            if (std::find(m.recent_themes.begin(), m.recent_themes.end(), i)
                == m.recent_themes.end()) break;
            ++n;
        }
        return n;
    }

    // Open the picker, seeded on the active theme.
    static void open_theme_menu(Model& m) {
        const int cur = static_cast<int>(ui::active_theme_index());
        Model::ThemeMenu tm;
        tm.restore = cur;
        m.thememenu = std::move(tm);
        refilter_themes(m);
        // refilter lands on the first match; move to the ACTIVE theme so the
        // picker opens where you already are rather than repainting the whole
        // UI in an unrelated palette the instant it opens.
        auto& t = *m.thememenu;
        for (std::size_t i = 0; i < t.hits.size(); ++i)
            if (t.hits[i] == static_cast<std::size_t>(cur)) { t.sel = static_cast<int>(i); break; }
        ui::set_theme(t.current(cur));
        theme_scroll_to_sel(m);
    }

    // Commit the previewed theme and close.
    static void commit_theme(Model& m) {
        if (!m.thememenu) return;
        remember_theme(m, ui::active_theme_index());
        m.toast = Toast{"theme \xc2\xb7 " + std::string(ui::active_theme_name()), false};
        m.thememenu.reset();
    }

    // ── key handling: one place, mode-aware ──────────────────────────────

    static Cmd on_key(Model& m, const maya::KeyEvent& ke) {
        maya::Event ev{ke};
        using maya::key;

        // 0−. Theme picker intercepts everything while open. It is a SEARCH
        //     box over maya's 616 schemes docked beside the live UI: printable
        //     keys narrow the filter, ↑↓ move the cursor within the matches
        //     and LIVE-APPLY that theme, Enter keeps it, Esc reverts.
        //
        //     j/k are intentionally NOT bound here, unlike every other pane:
        //     they are letters, and a picker whose whole point is typing a
        //     name cannot swallow two of them ("jellybeans", "kanagawa").
        //     Arrows and Ctrl+N/P do the moving.
        if (m.thememenu) {
            auto& tm = *m.thememenu;
            auto preview = [&](int sel) {
                if (tm.hits.empty()) return;
                tm.sel = std::clamp(sel, 0, static_cast<int>(tm.hits.size()) - 1);
                ui::set_theme(tm.current(tm.restore));
                theme_scroll_to_sel(m);
            };
            if (key(ev, maya::SpecialKey::Escape)) {
                // Two-stage, because Esc means two different things here and
                // guessing wrong is destructive. With a filter typed, the
                // thing you most likely want to undo is the FILTER — losing
                // the whole picker (and the theme you were closing in on)
                // because you wanted to retype a search is a real papercut.
                // An empty query has nothing left to clear, so Esc then means
                // "leave, put back what I had".
                if (!tm.query.empty() || tm.mode != ui::ThemeMode::All) {
                    tm.query.clear();
                    tm.mode = ui::ThemeMode::All;
                    refilter_themes(m);
                    return {};
                }
                ui::set_theme(static_cast<std::size_t>(tm.restore));
                m.thememenu.reset();
                return {};
            }
            if (key(ev, maya::SpecialKey::Enter)) { commit_theme(m); return {}; }
            if (key(ev, maya::SpecialKey::Backspace)) {
                if (!tm.query.empty()) {
                    tm.query.pop_back();
                    refilter_themes(m);
                }
                return {};
            }
            if (key(ev, maya::SpecialKey::Down)) { preview(tm.sel + 1); return {}; }
            if (key(ev, maya::SpecialKey::Up))   { preview(tm.sel - 1); return {}; }
            if (key(ev, maya::SpecialKey::PageDown)) { preview(tm.sel + theme_rows(m)); return {}; }
            if (key(ev, maya::SpecialKey::PageUp))   { preview(tm.sel - theme_rows(m)); return {}; }
            if (key(ev, maya::SpecialKey::Home)) { preview(0); return {}; }
            if (key(ev, maya::SpecialKey::End))  {
                preview(static_cast<int>(tm.hits.size()) - 1);
                return {};
            }
            const auto* ch = std::get_if<maya::CharKey>(&ke.key);
            const char32_t cp = ch ? ch->codepoint : 0;
            // Ctrl+N / Ctrl+P: move without leaving the home row, since the
            // letter keys are all busy being letters.
            if (ke.mods.ctrl && cp == U'n') { preview(tm.sel + 1); return {}; }
            if (ke.mods.ctrl && cp == U'p') { preview(tm.sel - 1); return {}; }
            // Ctrl+U clears the query (readline habit).
            if (ke.mods.ctrl && cp == U'u') {
                tm.query.clear();
                refilter_themes(m);
                return {};
            }
            // Ctrl+W deletes the last word, so all three search boxes in the
            // app (this, the process filter, the users roster filter) take the
            // same readline edits. A text input that accepts Ctrl+U but not
            // Ctrl+W is the kind of half-measure that trains you to distrust
            // the whole set.
            if (ke.mods.ctrl && cp == U'w') {
                while (!tm.query.empty() && tm.query.back() == ' ') tm.query.pop_back();
                while (!tm.query.empty() && tm.query.back() != ' ') tm.query.pop_back();
                refilter_themes(m);
                return {};
            }
            // Ctrl+D / Ctrl+L cycle the dark/light filter. On Ctrl rather than
            // bare d/l for the same reason j/k are unbound: they are letters,
            // and "dracula" starts with one of them.
            if (ke.mods.ctrl && cp == U'd') {
                tm.mode = tm.mode == ui::ThemeMode::Dark ? ui::ThemeMode::All
                                                         : ui::ThemeMode::Dark;
                refilter_themes(m);
                return {};
            }
            if (ke.mods.ctrl && cp == U'l') {
                tm.mode = tm.mode == ui::ThemeMode::Light ? ui::ThemeMode::All
                                                          : ui::ThemeMode::Light;
                refilter_themes(m);
                return {};
            }
            // Ctrl+G: back to the theme you opened with, without leaving.
            // The escape hatch for "I have previewed thirty of these and want
            // my own one back" — otherwise the only route is Esc (which also
            // closes) or finding it again by name.
            if (ke.mods.ctrl && cp == U'g') {
                for (std::size_t i = 0; i < tm.hits.size(); ++i)
                    if (tm.hits[i] == static_cast<std::size_t>(tm.restore)) {
                        preview(static_cast<int>(i));
                        return {};
                    }
                ui::set_theme(static_cast<std::size_t>(tm.restore));
                return {};
            }
            // Any other printable character extends the search. ASCII only:
            // every theme name in the registry is ASCII, so a multi-byte
            // codepoint can't match anything and would just corrupt the box.
            if (ch && !ke.mods.ctrl && !ke.mods.alt && cp >= 0x20 && cp < 0x7F) {
                tm.query += static_cast<char>(cp);
                refilter_themes(m);
                return {};
            }
            return {};
        }

        // 0. Signal picker intercepts everything. Number keys 1-9 jump to a
        //    signal, 0 reaches the 10th and a/b the 11th and 12th; ↑↓ move;
        //    enter/y arms the confirm; esc/n backs out.
        if (m.sigmenu) {
            const auto& cat = signal_catalog();
            const int n = static_cast<int>(cat.size());
            if (key(ev, maya::SpecialKey::Escape) || key(ev, 'n') || key(ev, 'q')) {
                m.sigmenu.reset();
                return {};
            }
            if (key(ev, maya::SpecialKey::Down) || key(ev, 'j')) {
                m.sigmenu->sel = std::min(n - 1, m.sigmenu->sel + 1); return {};
            }
            if (key(ev, maya::SpecialKey::Up) || key(ev, 'k')) {
                m.sigmenu->sel = std::max(0, m.sigmenu->sel - 1); return {};
            }
            // Home/End/PageUp/PageDown, because every other list in this app
            // has them and a picker that ignores Home is a small surprise in
            // the one dialog where surprises are expensive.
            if (key(ev, maya::SpecialKey::Home) || key(ev, 'g')) { m.sigmenu->sel = 0; return {}; }
            if (key(ev, maya::SpecialKey::End)  || key(ev, 'G')) { m.sigmenu->sel = n - 1; return {}; }
            if (key(ev, maya::SpecialKey::PageDown)) {
                m.sigmenu->sel = std::min(n - 1, m.sigmenu->sel + 5); return {};
            }
            if (key(ev, maya::SpecialKey::PageUp)) {
                m.sigmenu->sel = std::max(0, m.sigmenu->sel - 5); return {};
            }
            // Direct selection. The catalog has 12 entries but only 1-9 were
            // bound, so SIGABRT, SIGWINCH and SIGTSTP had no shortcut at all —
            // the menu listed them with a blank where every other row showed a
            // key, which reads as "these are not selectable". 0 continues the
            // run to the 10th, then a/b for 11 and 12 (the same overflow
            // convention the widget now prints beside those rows).
            if (auto* ck = std::get_if<maya::CharKey>(&ke.key); ck) {
                int idx = -1;
                const char32_t cp = ck->codepoint;
                if (cp >= '1' && cp <= '9')      idx = static_cast<int>(cp - '1');
                else if (cp == '0')              idx = 9;
                else if (cp == 'a' || cp == 'A') idx = 10;
                else if (cp == 'b' || cp == 'B') idx = 11;
                if (idx >= 0) {
                    if (idx < n) m.sigmenu->sel = idx;
                    return {};
                }
            }
            if (key(ev, maya::SpecialKey::Enter) || key(ev, 'y')) {
                arm_signal_from_menu(m, cat[static_cast<std::size_t>(
                    std::clamp(m.sigmenu->sel, 0, n - 1))].num);
                return {};
            }
            return {};
        }

        // 0b. Renice dial. ←→/↑↓ adjust; enter applies via setpriority(2).
        if (m.nicemenu) {
            if (key(ev, maya::SpecialKey::Escape) || key(ev, 'q')) {
                m.nicemenu.reset();
                return {};
            }
            if (key(ev, maya::SpecialKey::Left) || key(ev, maya::SpecialKey::Down)
                || key(ev, 'h') || key(ev, 'j')) {
                m.nicemenu->val = os::priority_step(m.nicemenu->val, -1); return {};
            }
            if (key(ev, maya::SpecialKey::Right) || key(ev, maya::SpecialKey::Up)
                || key(ev, 'l') || key(ev, 'k')) {
                m.nicemenu->val = os::priority_step(m.nicemenu->val, +1); return {};
            }
            if (key(ev, maya::SpecialKey::PageDown)) { m.nicemenu->val = os::priority_step(m.nicemenu->val, -1, 5); return {}; }
            if (key(ev, maya::SpecialKey::PageUp))   { m.nicemenu->val = os::priority_step(m.nicemenu->val, +1, 5); return {}; }
            if (key(ev, maya::SpecialKey::Enter) || key(ev, 'y')) {
                std::string err = renice_process(m.nicemenu->pid, m.nicemenu->val);
                if (err.empty())
                    m.toast = Toast{os::kWindows
                        ? m.nicemenu->name + " priority set to " + os::priority_class(m.nicemenu->val)
                        : "reniced " + m.nicemenu->name + " to " +
                              (m.nicemenu->val > 0 ? "+" : "") + std::to_string(m.nicemenu->val), false};
                else
                    m.toast = Toast{err, true};
                m.nicemenu.reset();
                if (!m.sampling) { auto c = sample_cmd(m); return c; }
                return {};
            }
            return {};
        }

        // 1. Kill confirmation intercepts everything.
        if (m.pending) {
            if (key(ev, 'y') || key(ev, maya::SpecialKey::Enter)) {
                const int sig = m.pending->sig;

                // Revalidate every target against the FRESHEST snapshot before
                // signalling anything. A pid recycled between ARM and CONFIRM
                // must not receive the signal — the user can sit on the y/n
                // prompt indefinitely while the target exits and the kernel
                // hands its pid to an unrelated process. The decision is pure
                // and lives in ui/kill_plan.hpp so it can be tested against
                // that race directly; only the kill(2) loop is here.
                const ui::ResolvedTargets rt =
                    ui::resolve_targets(m.pending->pids, m.pending->starts, m.snap.procs);

                int ok = 0, failed = 0;
                std::string first_err;
                for (int pid : rt.signalable) {
                    const std::string err = signal_process(pid, sig);
                    if (err.empty()) ++ok;
                    else { ++failed; if (first_err.empty()) first_err = err; }
                }

                const ui::KillOutcome out =
                    ui::describe_outcome(sig, m.pending->name, m.pending->pid,
                                         m.pending->pids.size(), ok, failed,
                                         rt.recycled, first_err);
                m.toast = Toast{out.text, out.error};
                m.pending.reset();
                // Refresh the list off-thread so killed processes drop out
                // promptly without blocking on a full re-sample here.
                if (!m.sampling) { auto c = sample_cmd(m); return c; }
            } else if (key(ev, 'n') || key(ev, maya::SpecialKey::Escape) || key(ev, 'q')) {
                m.pending.reset();
            }
            return {};
        }

        // 2. Filter typing mode.
        if (m.filtering) {
            const auto* ck = std::get_if<maya::CharKey>(&ke.key);
            const char32_t cp = ck ? ck->codepoint : 0;
            if (key(ev, maya::SpecialKey::Escape)) { m.filtering = false; m.filter.clear(); }
            else if (key(ev, maya::SpecialKey::Enter)) { m.filtering = false; }
            else if (key(ev, maya::SpecialKey::Backspace)) {
                if (!m.filter.empty()) m.filter.pop_back();
            }
            // CTRL CHORDS, handled before the printable branch.
            //
            // maya decodes Ctrl+letter as CharKey{letter} with mods.ctrl set
            // (see input.cpp: "Ctrl-A = 0x01"), NOT as a control codepoint. So
            // the printable test below — which only looked at the codepoint —
            // accepted every chord and typed its letter: Ctrl+W, which deletes
            // a word in every shell and text field on the machine, silently
            // appended a "w" to the query. The theme picker already guarded
            // this; these two filters did not.
            //
            // Having to guard anyway, the obvious thing is to make the chords
            // do what they do everywhere else rather than just swallow them.
            else if (ck && ke.mods.ctrl && cp == U'u') { m.filter.clear(); }
            else if (ck && ke.mods.ctrl && cp == U'w') {
                // Delete the last word: trailing spaces, then back to the
                // previous space. Filter queries are space-separated terms
                // ("user:ayush cpu:>5"), so this drops exactly one term.
                while (!m.filter.empty() && m.filter.back() == ' ') m.filter.pop_back();
                while (!m.filter.empty() && m.filter.back() != ' ') m.filter.pop_back();
            }
            else if (ck && ke.mods.ctrl && (cp == U'c' || cp == U'g')) {
                // Ctrl+C / Ctrl+G cancel, matching Esc. Reflex for anyone who
                // has ever used a shell prompt or emacs.
                m.filtering = false; m.filter.clear();
            }
            // Printable ASCII, but only UNMODIFIED. Alt chords are left alone
            // too: nothing binds them here, and typing their letter would be
            // the same bug one modifier over.
            else if (ck && !ke.mods.ctrl && !ke.mods.alt
                     && cp >= 0x20 && cp < 0x7f) {
                m.filter += static_cast<char>(cp);
            }
            m.sel = 0;
            m.scroll_top = 0;
            return {};
        }

        // 3. Help overlay: scrollable; the usual dismiss keys close it.
        if (m.show_help) {
            if (key(ev, '?') || key(ev, 'h') || key(ev, maya::SpecialKey::Escape) || key(ev, 'q')) {
                m.show_help = false; m.help_scroll = 0;
            }
            else if (key(ev, maya::SpecialKey::Down) || key(ev, 'j')) { m.help_scroll += 1; clamp_help_scroll(m); }
            else if (key(ev, maya::SpecialKey::Up)   || key(ev, 'k')) { m.help_scroll -= 1; clamp_help_scroll(m); }
            else if (key(ev, maya::SpecialKey::PageDown) || key(ev, ' ')) { m.help_scroll += 10; clamp_help_scroll(m); }
            else if (key(ev, maya::SpecialKey::PageUp))  { m.help_scroll -= 10; clamp_help_scroll(m); }
            else if (key(ev, maya::SpecialKey::Home) || key(ev, 'g')) { m.help_scroll = 0; }
            else if (key(ev, maya::SpecialKey::End)  || key(ev, 'G')) { m.help_scroll = 1 << 20; clamp_help_scroll(m); }
            return {};
        }

        // 3b. Detail pane (full-screen drill-down): Esc/q close it, the
        // number keys switch domain, and in the process view x/K still work.
        if (m.detail != ui::Detail::None) {
            if (key(ev, maya::SpecialKey::Escape) || key(ev, 'q')) {
                // Esc is a one-level BACK, not a hard close. It unwinds the
                // pane's state one layer at a time — dashboard, then roster
                // filter, then the pane — so you never lose more context than
                // you asked to. A hard close would make drilling in feel like
                // a trapdoor.
                if (m.detail == ui::Detail::Users && !m.user_zoom.empty()) {
                    m.user_zoom.clear();
                    m.detail_scroll = 0;
                    sync_user_sel(m);
                    return {};
                }
                if (m.detail == ui::Detail::Users && !m.user_filter.empty()) {
                    m.user_filter.clear();
                    m.user_filtering = false;
                    m.detail_scroll = 0;
                    sync_user_sel(m);
                    return {};
                }
                m.detail = ui::Detail::None; m.detail_scroll = 0; m.detail_pid = 0;
                m.user_zoom.clear(); m.user_anchor.clear();
                m.user_filter.clear(); m.user_filtering = false;
                return {};
            }
            if (key(ev, '1')) { m.detail = ui::Detail::Cpu;  m.detail_scroll = 0; return {}; }
            if (key(ev, '2')) { m.detail = ui::Detail::Mem;  m.detail_scroll = 0; return {}; }
            if (key(ev, '3')) { m.detail = ui::Detail::Net;  m.detail_scroll = 0; return {}; }
            if (key(ev, '4')) { m.detail = ui::Detail::Gpu;  m.detail_scroll = 0; return {}; }
            if (key(ev, '5')) { m.detail = ui::Detail::Disk; m.detail_scroll = 0; return {}; }
            if (key(ev, '6')) { m.detail = ui::Detail::Proc; m.detail_scroll = 0; pin_detail_pid(m); return {}; }
            if (key(ev, '7')) { m.detail = ui::Detail::Users; m.detail_scroll = 0; m.user_sel = 0; m.user_anchor.clear(); m.user_zoom.clear(); m.user_filter.clear(); m.user_filtering = false; m.user_desc = true; return {}; }
            if (m.detail == ui::Detail::Users) {
                // TYPING MODE comes first: while the roster filter is open
                // every printable key is TEXT, not a command. Otherwise
                // typing a name containing 'd' or 'n' would silently re-sort
                // the table under the cursor — and 'X' would be a mass kill.
                if (m.user_filtering) {
                    if (key(ev, maya::SpecialKey::Escape)) {
                        m.user_filtering = false; m.user_filter.clear();
                        m.user_sel = 0; m.detail_scroll = 0; m.user_anchor.clear();
                        return {};
                    }
                    if (key(ev, maya::SpecialKey::Enter)) {
                        // Commit: the filter stays applied, keys go back to
                        // being commands so you can act on what you found.
                        m.user_filtering = false;
                        sync_user_sel(m);
                        return {};
                    }
                    if (key(ev, maya::SpecialKey::Backspace)) {
                        if (!m.user_filter.empty()) m.user_filter.pop_back();
                        m.user_sel = 0; m.detail_scroll = 0; m.user_anchor.clear();
                        return {};
                    }
                    // Same ctrl handling as the process filter above, for the
                    // same reason: maya reports Ctrl+W as CharKey{'w'}+ctrl,
                    // so an unguarded printable test types the letter.
                    const auto* uck = std::get_if<maya::CharKey>(&ke.key);
                    const char32_t ucp = uck ? uck->codepoint : 0;
                    auto narrowed = [&] {
                        // Every edit re-narrows the roster, so the cursor goes
                        // home rather than pointing at a stale row.
                        m.user_sel = 0; m.detail_scroll = 0; m.user_anchor.clear();
                    };
                    if (uck && ke.mods.ctrl && ucp == U'u') {
                        m.user_filter.clear(); narrowed(); return {};
                    }
                    if (uck && ke.mods.ctrl && ucp == U'w') {
                        while (!m.user_filter.empty() && m.user_filter.back() == ' ')
                            m.user_filter.pop_back();
                        while (!m.user_filter.empty() && m.user_filter.back() != ' ')
                            m.user_filter.pop_back();
                        narrowed(); return {};
                    }
                    if (uck && ke.mods.ctrl && (ucp == U'c' || ucp == U'g')) {
                        m.user_filtering = false; m.user_filter.clear();
                        narrowed(); return {};
                    }
                    if (uck && !ke.mods.ctrl && !ke.mods.alt
                        && ucp >= 0x20 && ucp < 0x7f) {
                        m.user_filter += static_cast<char>(ucp);
                        narrowed();
                        return {};
                    }
                    return {};
                }
                // '/' opens it — the same key that filters the process list,
                // because "narrow this list" is the same idea in both places.
                if (key(ev, '/') && m.user_zoom.empty()) {
                    m.user_filtering = true;
                    m.user_sel = 0; m.detail_scroll = 0; m.user_anchor.clear();
                    return {};
                }
                // ↑↓ move the row cursor (and drag the scroll window with it),
                // because the selection is what the destructive keys target —
                // scrolling a selection off-screen and then pressing X would
                // signal a user you can no longer see.
                // The roster is rebuilt from the snapshot on demand. Compute
                // it AT MOST ONCE per keystroke, and only for the keys that
                // actually need it: it was previously built eagerly for every
                // key in the pane (including ones that just scroll) and then
                // built a SECOND time inside clamp_usel — two full rollups of
                // every process, per keypress, to answer "how many rows".
                std::optional<std::vector<ui::UserStat>> rows_cache;
                auto rows = [&]() -> const std::vector<ui::UserStat>& {
                    if (!rows_cache) rows_cache = users_rows(m);
                    return *rows_cache;
                };
                auto clamp_usel = [&](Model& mm) {
                    const std::vector<ui::UserStat>& us = rows();
                    mm.user_sel = std::clamp(mm.user_sel, 0,
                                             std::max(0, static_cast<int>(us.size()) - 1));
                    // Deliberate cursor movement sets the anchor, so the row
                    // survives the next re-sort. Moving to row 0 CLEARS it:
                    // the top slot floats to whoever is busiest, matching the
                    // process table's rule.
                    if (mm.user_sel > 0 && mm.user_sel < static_cast<int>(us.size()))
                        mm.user_anchor = us[static_cast<std::size_t>(mm.user_sel)].user;
                    else
                        mm.user_anchor.clear();
                    if (mm.user_sel < mm.detail_scroll) mm.detail_scroll = mm.user_sel;
                    const int view = std::max(1, users_view_rows(mm));
                    if (mm.user_sel >= mm.detail_scroll + view)
                        mm.detail_scroll = mm.user_sel - view + 1;
                    clamp_detail_scroll(mm);
                };
                // Re-sort, then pull the cursor back onto the SAME user it was
                // on. Resetting to row 0 (what this used to do) hands the
                // cursor to a stranger mid-investigation — you press 'D' to
                // check someone's disk and the selection silently moves to
                // someone else, with X still armed. Pressing the SAME key
                // again reverses the order, matching the headers and the
                // process table.
                // By-reference update means this is just the call now — it
                // used to copy the model out and back in.
                auto resort = [](Model& mm, ui::UserSort k) { set_user_sort(mm, k); };
                // ZOOMED USER DASHBOARD: scroll, don't navigate.
                //
                // The roster is a table with a row cursor; the zoomed view is a
                // DOCUMENT, the same shape as the cpu/mem/net/disk panes. Both
                // used to run the identical key block, so in the zoom ↑↓ moved
                // an invisible row cursor and clamp_usel() then pinned
                // detail_scroll to it — which is why the inner pane couldn't
                // scroll at all. Its content is taller than a terminal on any
                // real machine (sessions, per-process table, disk, verdict), so
                // the bottom was simply unreachable.
                //
                // Handle it FIRST and fall through to the ordinary pane scroll
                // below, so the zoom behaves like every other detail pane and
                // the roster keeps its cursor.
                if (!m.user_zoom.empty()) {
                    if (key(ev, maya::SpecialKey::Down) || key(ev, 'j')) {
                        m.detail_scroll += 1; clamp_detail_scroll(m); return {};
                    }
                    if (key(ev, maya::SpecialKey::Up) || key(ev, 'k')) {
                        m.detail_scroll -= 1; clamp_detail_scroll(m); return {};
                    }
                    if (key(ev, maya::SpecialKey::PageDown)) {
                        m.detail_scroll += std::max(1, users_view_rows(m));
                        clamp_detail_scroll(m); return {};
                    }
                    if (key(ev, maya::SpecialKey::PageUp)) {
                        m.detail_scroll -= std::max(1, users_view_rows(m));
                        clamp_detail_scroll(m); return {};
                    }
                    if (key(ev, maya::SpecialKey::Home) || key(ev, 'g')) {
                        m.detail_scroll = 0; return {};
                    }
                    if (key(ev, maya::SpecialKey::End) || key(ev, 'G')) {
                        m.detail_scroll = detail_scroll_max(m); return {};
                    }
                }
                if (key(ev, maya::SpecialKey::Down) || key(ev, 'j')) { ++m.user_sel; clamp_usel(m); return {}; }
                if (key(ev, maya::SpecialKey::Up)   || key(ev, 'k')) { --m.user_sel; clamp_usel(m); return {}; }
                if (key(ev, maya::SpecialKey::Home) || key(ev, 'g')) { m.user_sel = 0; clamp_usel(m); return {}; }
                if (key(ev, maya::SpecialKey::End)  || key(ev, 'G')) { m.user_sel = static_cast<int>(rows().size()) - 1; clamp_usel(m); return {}; }
                // Re-sort. 'c'/'m'/'i'/'n' match the process table so the
                // muscle memory carries. Two deliberate departures:
                //   'u' (not 'p') for procs — 'p' is PAUSE everywhere else in
                //       the app, and a pane that silently redefines the global
                //       pause key is a trap.
                //   'D' (not 'd') for disk — lowercase 'd' means "disk PANE"
                //       in every other context; reusing it here for a sort
                //       taught two meanings for one key. Lowercase 'd' now
                //       does the expected thing and opens the disk pane.
                if (key(ev, 'c')) { resort(m, ui::UserSort::Cpu);   return {}; }
                if (key(ev, 'm')) { resort(m, ui::UserSort::Mem);   return {}; }
                if (key(ev, 'u')) { resort(m, ui::UserSort::Procs); return {}; }
                if (key(ev, 'i')) { resort(m, ui::UserSort::Io);    return {}; }
                if (key(ev, 'D')) { resort(m, ui::UserSort::Disk);  return {}; }
                if (key(ev, 'n')) { resort(m, ui::UserSort::Name);  return {}; }
                if (key(ev, 'd')) { m.detail = ui::Detail::Disk; m.detail_scroll = 0; return {}; }
                // Enter: open THIS user's full dashboard — every resource
                // they're using, in detail. Esc backs out to the roster.
                // 'f' keeps the other half of the gesture: leave the pane with
                // the process list FILTERED to this user, turning "who is
                // eating the box" straight into "show me what they're running".
                if (key(ev, maya::SpecialKey::Enter)) return zoom_selected_user(m);
                if (key(ev, 'f'))  return filter_to_selected_user(m);
                // The destructive one. Deliberately capital-X only (no lone
                // 'x'): every other pane's lowercase x kills ONE process, and
                // reusing it for "signal everything this person owns" would be
                // a punishing overload of a one-key gesture.
                if (key(ev, 'X')) return arm_kill_user(m, SIGTERM);
                if (key(ev, 'K')) return arm_kill_user(m, SIGKILL);
                if (key(ev, maya::SpecialKey::PageDown) || key(ev, ' ')) { m.detail_scroll += 10; m.user_sel += 10; clamp_usel(m); return {}; }
                if (key(ev, maya::SpecialKey::PageUp))   { m.detail_scroll -= 10; m.user_sel -= 10; clamp_usel(m); return {}; }
                return {};
            }
            if (m.detail == ui::Detail::Proc) {
                // ↑↓ walk the table selection AND re-pin the pane to the new
                // row, so the pane follows deliberate navigation but never
                // drifts on its own when the table resorts under it.
                if (key(ev, maya::SpecialKey::Down) || key(ev, 'j')) { ++m.sel; clamp_sel(m); pin_detail_pid(m); return {}; }
                if (key(ev, maya::SpecialKey::Up)   || key(ev, 'k')) { --m.sel; clamp_sel(m); pin_detail_pid(m); return {}; }
                // ←/→ walk the FAMILY: up to the parent, down into the busiest
                // child — turning the detail pane into a tree explorer you never
                // have to leave. Re-pins pane + table selection together.
                if (key(ev, maya::SpecialKey::Left)  || key(ev, 'h')) return nav_family(m, /*to_parent=*/true);
                if (key(ev, maya::SpecialKey::Right) || key(ev, 'l')) return nav_family(m, /*to_parent=*/false);
                if (key(ev, maya::SpecialKey::Enter)) {
                    m.detail = ui::Detail::None; m.detail_scroll = 0; m.detail_pid = 0;
                    return {};
                }
                if (key(ev, 'x') || key(ev, maya::SpecialKey::Delete)) return arm_kill(m, SIGTERM);
                if (key(ev, 'K')) return arm_kill(m, SIGKILL);
                if (key(ev, 'X')) return arm_kill_all(m, SIGTERM);
                if (key(ev, 'T')) return arm_kill_subtree(m, SIGTERM);
                // 'l' is the family-nav key in this pane (→ busiest child), so
                // the signal picker moves to 's' here — 'l' could never reach
                // open_sigmenu below it. 'r' opens the renice dial.
                if (key(ev, 's')) return open_sigmenu(m);
                if (key(ev, 'r')) return open_nicemenu(m);
                if (key(ev, maya::SpecialKey::PageDown)) { m.detail_scroll += 10; clamp_detail_scroll(m); return {}; }
                if (key(ev, maya::SpecialKey::PageUp))   { m.detail_scroll -= 10; clamp_detail_scroll(m); return {}; }
            } else {
                if (key(ev, maya::SpecialKey::Enter)) {
                    m.detail = ui::Detail::None; m.detail_scroll = 0;
                    return {};
                }
                // Every other pane is scrollable with the usual keys.
                if (key(ev, maya::SpecialKey::Down) || key(ev, 'j')) { m.detail_scroll += 1; clamp_detail_scroll(m); return {}; }
                if (key(ev, maya::SpecialKey::Up)   || key(ev, 'k')) { m.detail_scroll -= 1; clamp_detail_scroll(m); return {}; }
                if (key(ev, maya::SpecialKey::PageDown) || key(ev, ' ')) { m.detail_scroll += 10; clamp_detail_scroll(m); return {}; }
                if (key(ev, maya::SpecialKey::PageUp))  { m.detail_scroll -= 10; clamp_detail_scroll(m); return {}; }
                if (key(ev, maya::SpecialKey::Home) || key(ev, 'g')) { m.detail_scroll = 0; return {}; }
                if (key(ev, maya::SpecialKey::End)  || key(ev, 'G')) { m.detail_scroll = 1 << 20; clamp_detail_scroll(m); return {}; }
            }
            return {};
        }

        // 4. Normal mode.
        // A keystroke means the user switched to keyboard nav — drop any mouse
        // hover highlight so it doesn't linger on a stale row under a cursor
        // that's no longer the focus.
        m.hover_row = -1;
        if (key(ev, 'q') || key(ev, maya::SpecialKey::Escape)) {
            if (!m.filter.empty()) { m.filter.clear(); m.sel = 0; m.scroll_top = 0; return {}; }
            save_config(m);
            return Cmd::quit(0);
        }
        if (key(ev, 'p') || key(ev, ' '))  { m.paused = !m.paused; return {}; }
        // Refresh cadence: < slower, > faster, clamped 250ms–5s. A toast
        // confirms the new rate; the subscription re-times on next update.
        if (key(ev, '>') || key(ev, '.')) {
            m.refresh_ms = std::max(250, m.refresh_ms - 250);
            m.toast = Toast{"refresh " + refresh_label(m.refresh_ms), false};
            return {};
        }
        if (key(ev, '<') || key(ev, ',')) {
            m.refresh_ms = std::min(5000, m.refresh_ms + 250);
            m.toast = Toast{"refresh " + refresh_label(m.refresh_ms), false};
            return {};
        }
        if (key(ev, '?') || (key(ev, 'h') && !m.tree)) { m.show_help = true; return {}; }
        if (key(ev, '/'))                  { m.filtering = true; m.filter.clear(); m.sel = 0; m.scroll_top = 0; return {}; }
        // Theme deck: T opens the picker — a search box over maya's 616
        // schemes, docked beside the live UI so you can see what you are
        // choosing. Enter keeps the choice (persisted on clean exit), Esc
        // reverts.
        if (key(ev, 'T')) { open_theme_menu(m); return {}; }

        // Detail drill-down: 1-5 open a full-screen domain view; Enter opens
        // the selected process's detail.
        if (key(ev, '1')) { m.detail = ui::Detail::Cpu;  m.detail_scroll = 0; return {}; }
        if (key(ev, '2')) { m.detail = ui::Detail::Mem;  m.detail_scroll = 0; return {}; }
        if (key(ev, '3')) { m.detail = ui::Detail::Net;  m.detail_scroll = 0; return {}; }
        if (key(ev, '4')) { m.detail = ui::Detail::Gpu;  m.detail_scroll = 0; return {}; }
        if (key(ev, '5')) { m.detail = ui::Detail::Disk; m.detail_scroll = 0; return {}; }
        if (key(ev, '6') || key(ev, maya::SpecialKey::Enter)) {
            m.detail = ui::Detail::Proc; m.detail_scroll = 0; pin_detail_pid(m);
            return {};
        }
        if (key(ev, '7')) {
            m.detail = ui::Detail::Users; m.detail_scroll = 0; m.user_sel = 0;
            m.user_anchor.clear();
            m.user_zoom.clear();
            m.user_filter.clear();
            m.user_filtering = false;
            m.user_desc = true;   // open biggest-first, not however you left it
            return {};
        }

        if (key(ev, 's')) { m.sort = static_cast<SortKey>((static_cast<int>(m.sort) + 1) % 6); m.sort_desc = true; return resample(m); }
        if (key(ev, 'c')) return set_sort(m, SortKey::Cpu);
        if (key(ev, 'm')) return set_sort(m, SortKey::Mem);
        if (key(ev, 'i')) return set_sort(m, SortKey::Io);
        if (key(ev, 'P')) return set_sort(m, SortKey::Pid);
        if (key(ev, 'n')) return set_sort(m, SortKey::Name);
        if (key(ev, 'o')) return set_sort(m, SortKey::Port);
        if (key(ev, 'R')) { m.sort_desc = !m.sort_desc; const int keep = selected_pid(m); select_pid(m, keep); return {}; }

        // Tree view + navigation.
        if (key(ev, 't')) return toggle_tree(m);
        if (key(ev, '*')) return toggle_follow(m);
        if (m.tree && (key(ev, maya::SpecialKey::Left)  || key(ev, 'h'))) return set_collapse(m, true);
        if (m.tree && (key(ev, maya::SpecialKey::Right) || key(ev, 'l'))) return set_collapse(m, false);
        if (m.tree && key(ev, '=')) return collapse_all(m);
        if (m.tree && key(ev, '+')) return expand_all(m);

        // Selection.
        if (key(ev, maya::SpecialKey::Down) || key(ev, 'j')) { ++m.sel; clamp_sel(m); m.follow_pid = 0; return {}; }
        if (key(ev, maya::SpecialKey::Up)   || key(ev, 'k')) { --m.sel; clamp_sel(m); m.follow_pid = 0; return {}; }
        // Top / bottom. `g`/`G` mirror the vim idiom used by every other
        // scrollable view in the app (menus, help, detail pane); the main
        // table only had Home/End, an inconsistency for the primary view.
        if (key(ev, maya::SpecialKey::Home) || key(ev, 'g')) { m.sel = 0; m.scroll_top = 0; m.follow_pid = 0; return {}; }
        if (key(ev, maya::SpecialKey::End)  || key(ev, 'G')) { m.sel = 1 << 20; clamp_sel(m); m.follow_pid = 0; return {}; }
        // Page by the ACTUAL visible body height, not a hardcoded 10, so one
        // press moves exactly one screenful and the cursor keeps its place on
        // the new page. Fall back to a sane step on a degenerate viewport.
        {
            const int page = std::max(1, compute_layout(m).body_rows - 1);
            if (key(ev, maya::SpecialKey::PageDown)) { m.sel += page; clamp_sel(m); m.follow_pid = 0; return {}; }
            if (key(ev, maya::SpecialKey::PageUp))   { m.sel -= page; clamp_sel(m); m.follow_pid = 0; return {}; }
            // H / M / L — cursor to the top / middle / bottom of the VISIBLE
            // window without scrolling (vim's screen-relative motions). The
            // window is [scroll_top, scroll_top+body); clamp_sel keeps it in
            // range when the list is shorter than a screenful.
            const int body = std::max(1, compute_layout(m).body_rows);
            if (key(ev, 'H')) { m.sel = m.scroll_top;                    clamp_sel(m); m.follow_pid = 0; return {}; }
            if (key(ev, 'M')) { m.sel = m.scroll_top + body / 2;         clamp_sel(m); m.follow_pid = 0; return {}; }
            if (key(ev, 'L')) { m.sel = m.scroll_top + body - 1;         clamp_sel(m); m.follow_pid = 0; return {}; }
        }

        // Kill.
        if (key(ev, 'x') || key(ev, maya::SpecialKey::Delete)) return arm_kill(m, SIGTERM);
        if (key(ev, 'K'))                                      return arm_kill(m, SIGKILL);
        if (key(ev, 'X'))                                      return arm_kill_all(m, SIGTERM);
        if (key(ev, 'l') && !m.tree)                           return open_sigmenu(m);
        if (key(ev, 'r'))                                      return open_nicemenu(m);

        return {};
    }

    // ── helpers ─────────────────────────────────────────────────────────────

    // Hash the inputs order_procs() depends on. Collision would return a stale
    // view for one frame at worst; the space is astronomically large.
    static std::uint64_t ordered_key(const Model& m) {
        std::uint64_t h = 1469598103934665603ULL;
        auto fold = [&](std::uint64_t v) { h ^= v; h *= 1099511628211ULL; };
        fold(m.snap_gen);
        // Belt-and-braces: the cache lives in a SHARED ptr while the snapshot
        // is deep-copied with the Model. If the runtime ever copies the model,
        // two snapshots share one cache under the same snap_gen — folding the
        // procs buffer identity forces a recompute instead of handing copy B
        // pointers into copy A's (possibly destroyed) vector.
        fold(static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(m.snap.procs.data())));
        fold(static_cast<std::uint64_t>(m.sort));
        fold(m.sort_desc ? 1 : 0);
        fold(m.tree ? 3 : 2);
        for (unsigned char c : m.filter) fold(c);
        fold(m.filter.size());
        if (m.tree) for (int pid : m.collapsed) fold(static_cast<std::uint64_t>(pid) * 2654435761u);
        // Pinned/followed pid hoists a row to the top, so the ordered vector
        // itself changes when it changes — must recompute the cache.
        fold(static_cast<std::uint64_t>(m.follow_pid) * 40503u);
        return h;
    }

    // The fully-ordered process view (filter → sort/tree). MEMOIZED: recomputes
    // only when the input hash changes, so a whole frame's worth of
    // ordered()/filtered()/selected_pid() calls costs one order_procs() at most.
    // Returns a const reference into the cache — callers must not outlive it,
    // which they never do (all uses are within one update()/view()).
    static const ui::OrderedProcs& ordered(const Model& m) {
        const std::uint64_t key = ordered_key(m);
        auto& c = *m.ord_cache;
        if (c.key != key) {
            c.value = ui::order_procs(m.snap.procs, m.filter, m.sort, m.sort_desc,
                                      m.tree, m.collapsed, m.follow_pid);
            c.key = key;
        }
        return c.value;
    }

    static const std::vector<const ProcInfo*>& filtered(const Model& m) {
        return ordered(m).procs;
    }

    static void clamp_sel(Model& m) {
        int n = static_cast<int>(filtered(m).size());
        m.sel = std::clamp(m.sel, 0, std::max(0, n - 1));
        sync_scroll(m);
    }

    // Sticky scroll window (vim/htop "scrolloff"). The window top is a
    // PERSISTED value (m.scroll_top): it only moves when the cursor would come
    // within `margin` rows of the top or bottom edge, so walking through the
    // middle of the list leaves the viewport rock-still and the surrounding
    // rows stay as context — instead of the cursor being glued to the last row
    // while everything scrolls under it. When the whole list fits, top pins to
    // 0; a short tail can't scroll past the last full screen.
    static void sync_scroll(Model& m) {
        const int n = static_cast<int>(filtered(m).size());
        const int body_rows = compute_layout(m).body_rows;
        if (n <= body_rows) { m.scroll_top = 0; return; }
        // Keep this many rows of context between the cursor and the edge (but
        // never more than fits either side of centre).
        const int margin = std::clamp(body_rows / 4, 1, 4);
        int top = std::clamp(m.scroll_top, 0, std::max(0, n - body_rows));
        if (m.sel < top + margin)                 top = m.sel - margin;          // scroll up
        else if (m.sel > top + body_rows - 1 - margin) top = m.sel - body_rows + 1 + margin; // scroll down
        m.scroll_top = std::clamp(top, 0, std::max(0, n - body_rows));
    }

    // The pid under the cursor in the current ordered view, or 0 if none.
    static int selected_pid(const Model& m) {
        const auto& view = filtered(m);
        if (!view.empty() && m.sel >= 0 && m.sel < static_cast<int>(view.size()))
            return view[static_cast<std::size_t>(m.sel)]->pid;
        return 0;
    }

    // Re-point the selection at a given pid after the list re-orders (toggling
    // tree, sort, collapse). Keeps the cursor on the SAME process instead of
    // the same index, which is the difference between "solid" and "jumpy".
    static void select_pid(Model& m, int pid) {
        if (pid <= 0) return;
        const auto& view = filtered(m);
        for (std::size_t i = 0; i < view.size(); ++i)
            if (view[i]->pid == pid) { m.sel = static_cast<int>(i); sync_scroll(m); return; }
        clamp_sel(m);
    }

    // Toggle the process-tree view, keeping the cursor on the same process.
    static Cmd toggle_tree(Model& m) {
        const int keep = selected_pid(m);
        m.tree = !m.tree;
        // Tree opens FULLY EXPANDED (collapsed set stays empty); leaving tree
        // clears any folds so re-entry is a clean, fully-open slate.
        if (!m.tree) m.collapsed.clear();
        select_pid(m, keep);
        return {};
    }

    // Collapse (fold=true) or expand (fold=false) the selected subtree. In
    // flat mode this is a no-op. Collapsing a leaf jumps to its parent so
    // ←/→ feels like real tree navigation (htop idiom).
    static Cmd set_collapse(Model& m, bool fold) {
        if (!m.tree) return {};
        // Snapshot the row's facts out of the (cached) view BEFORE any mutation,
        // because select_pid() below recomputes the cache and would invalidate
        // a held reference.
        int pid = 0, ppid = 0; bool kids = false;
        {
            const ui::OrderedProcs& ord = ordered(m);
            if (m.sel < 0 || m.sel >= static_cast<int>(ord.procs.size()))
                return {};
            const auto* p = ord.procs[static_cast<std::size_t>(m.sel)];
            pid = p->pid; ppid = p->ppid;
            kids = m.sel < static_cast<int>(ord.has_kids.size())
                   && ord.has_kids[static_cast<std::size_t>(m.sel)];
        }
        if (fold) {
            if (kids && !m.collapsed.count(pid)) { m.collapsed.insert(pid); }
            else {
                // Already a leaf or already folded → hop to the parent so a
                // repeated ← walks up the tree.
                select_pid(m, ppid);
            }
        } else {
            if (kids && m.collapsed.count(pid)) m.collapsed.erase(pid);
        }
        select_pid(m, pid);
        return {};
    }

    // Toggle collapse on the selected row (Space / Enter-on-parent).
    static Cmd toggle_collapse(Model& m) {
        if (!m.tree) return {};
        const int pid = selected_pid(m);
        if (pid <= 0) return {};
        if (m.collapsed.count(pid)) m.collapsed.erase(pid);
        else                        m.collapsed.insert(pid);
        return {};
    }

    // Fold EVERY subtree to its roots (btop/broot "fit to screen"): collapse
    // every process that has children in the current view. The cursor stays on
    // its process — if that row got folded away under an ancestor, select_pid
    // resolves to the nearest visible row.
    static Cmd collapse_all(Model& m) {
        if (!m.tree) return {};
        const int keep = selected_pid(m);
        // Build the parent set from the UNFILTERED, UNCOLLAPSED tree so we fold
        // every real parent, not just the ones currently expanded/visible.
        std::set<int> empty;
        ui::OrderedProcs full = ui::order_procs(m.snap.procs, m.filter, m.sort,
                                                m.sort_desc, true, empty);
        m.collapsed.clear();
        for (std::size_t i = 0; i < full.procs.size(); ++i)
            if (i < full.has_kids.size() && full.has_kids[i])
                m.collapsed.insert(full.procs[i]->pid);
        select_pid(m, keep);
        return {};
    }

    // Expand everything: clear the fold set so the whole tree is open.
    static Cmd expand_all(Model& m) {
        if (!m.tree) return {};
        const int keep = selected_pid(m);
        m.collapsed.clear();
        select_pid(m, keep);
        return {};
    }

    // Lock/unlock "pin": mark the selected process and keep the cursor glued
    // to it (select_pid re-finds it every tick) so it stays highlighted right
    // where it sits in the list — no hoisting, no jump. You can watch one
    // process without losing it as the list re-sorts. Re-pressing on the same
    // process (or moving the cursor off it) unpins.
    static Cmd toggle_follow(Model& m) {
        const int pid = selected_pid(m);
        m.follow_pid = (m.follow_pid == pid) ? 0 : pid;   // pin in place / unpin
        return {};
    }

    // Pick a sort column. Re-pressing the ACTIVE column flips direction
    // (btop/htop idiom); switching columns resets to the natural "biggest
    // first" order.
    static Cmd set_sort(Model& m, SortKey k) {
        const int keep = selected_pid(m);
        if (m.sort == k) m.sort_desc = !m.sort_desc;
        else            { m.sort = k; m.sort_desc = true; }
        select_pid(m, keep);
        return {};
    }

    // Remember WHICH process the Proc detail pane is showing. The table
    // resorts on every tick (cpu% moves), so an index would silently swap the
    // pane to a different process — the PID pins it to the one you chose.
    static void pin_detail_pid(Model& m) {
        const auto& view = filtered(m);
        m.detail_pid = (!view.empty() && m.sel < static_cast<int>(view.size()))
                           ? view[static_cast<std::size_t>(m.sel)]->pid : 0;
    }

    // Resolve the pinned PID to a live row; nullptr when it exited.
    static const ProcInfo* pinned_proc(const Model& m) {
        for (const auto& p : m.snap.procs)
            if (p.pid == m.detail_pid) return &p;
        return nullptr;
    }

    // Clamp the detail-pane scroll offset to [0, content - viewport]. Builds a
    // throwaway DetailPane to ask it how tall its body is at the current size.
    static void clamp_detail_scroll(Model& m) {
        m.detail_scroll = std::clamp(m.detail_scroll, 0, detail_scroll_max(m));
    }

    // The detail pane's scroll ceiling (content rows − viewport). Built the
    // same way clamp_detail_scroll measures it, exposed so the drag-scroll
    // handler can map a pointer fraction onto [0, max].
    static int detail_scroll_max(const Model& m) {
        // The NET pane in wide/split mode scrolls its CONNECTIONS column
        // independently, so its scroll ceiling is the socket count minus the
        // table viewport, not the generic body/viewport delta.
        if (m.detail == ui::Detail::Net) {
            ui::detail::Ctx cx = ui::detail::Ctx::make(m.width, m.height, 0);
            int cmax = ui::detail::net_conn_scroll_max(m.snap, cx);
            if (cmax >= 0) return cmax;
        }
        const ProcInfo* p = m.detail == ui::Detail::Proc ? pinned_proc(m) : nullptr;
        // The zoom MUST be passed here too: the dashboard is far longer than
        // the roster, so a scroll ceiling computed from the wrong body would
        // either strand content below the fold or allow scrolling past the end.
        ui::DetailPane pane{m.snap, m.detail, p, m.width, m.height, m.detail_scroll,
                            nullptr, m.user_sort, m.user_sel, m.user_zoom,
                            m.user_filter, m.user_filtering, m.user_desc};
        return pane.max_scroll();
    }

    static void clamp_help_scroll(Model& m) {
        m.help_scroll = std::clamp(m.help_scroll, 0, help_scroll_max(m));
    }

    static int help_scroll_max(const Model& m) {
        return std::max(0, ui::HelpOverlay::content_rows(m.width)
                           - ui::HelpOverlay::viewport_rows(m.height));
    }

    // Open the signal picker on the selected process (single target). The
    // menu itself arms the PendingKill once a signal is chosen.
    static Cmd open_sigmenu(Model& m) {
        const auto& view = filtered(m);
        if (!view.empty() && m.sel < static_cast<int>(view.size())) {
            const ProcInfo* p = view[static_cast<std::size_t>(m.sel)];
            m.sigmenu = Model::SigMenu{p->pid, p->name, {p->pid}, 0};
        }
        return {};
    }

    // Open the renice dial on the selected process, seeded with its current
    // nice value so ←→ nudge from where it already is.
    static Cmd open_nicemenu(Model& m) {
        const auto& view = filtered(m);
        if (!view.empty() && m.sel < static_cast<int>(view.size())) {
            const ProcInfo* p = view[static_cast<std::size_t>(m.sel)];
            m.nicemenu = Model::NiceMenu{p->pid, p->name, p->nice, p->nice};
        }
        return {};
    }

    // Thin adapter over ui::starts_of — the pure version takes the process
    // list, this takes the model. See ui/kill_plan.hpp for the pid-reuse
    // rationale and tests/core_logic_test.cpp for the pinned behaviour.
    static std::vector<std::uint64_t> starts_of(const Model& m,
                                                const std::vector<int>& pids) {
        return ui::starts_of(m.snap.procs, pids);
    }

    static Cmd arm_kill(Model& m, int sig) {
        const auto& view = filtered(m);
        if (!view.empty() && m.sel < static_cast<int>(view.size())) {
            const ProcInfo* p = view[static_cast<std::size_t>(m.sel)];
            m.pending = PendingKill{p->pid, p->name, sig, {p->pid}, {p->start_sec}};
        }
        return {};
    }

    // Arm a kill for EVERY process sharing the selected row's name (the
    // "kill all Chrome Helpers" move). Same keyboard-confirm flow — the
    // confirm strip shows the count so there are no surprises.
    static Cmd arm_kill_all(Model& m, int sig) {
        const auto& view = filtered(m);
        if (!view.empty() && m.sel < static_cast<int>(view.size())) {
            const ProcInfo* p = view[static_cast<std::size_t>(m.sel)];
            std::vector<int> pids = ui::plan_by_name(m.snap.procs, p->name);
            if (pids.empty()) pids.push_back(p->pid);
            auto starts = starts_of(m, pids);
            m.pending = PendingKill{p->pid, p->name, sig, std::move(pids), std::move(starts)};
        }
        return {};
    }

    // Arm a kill for EVERY process owned by the USERS pane's selected row —
    // the "log this person out of my build box" move.
    //
    // This is the widest-reaching gesture in the program, so it is the most
    // conservative. plan_by_user (ui/user_stats.hpp, unit-tested) enforces the
    // target rules: exact user match (never substring — "adm" must not select
    // "admin"), never pid 0 or 1, and never our own pid. On top of that:
    //
    //  * root is refused outright. "Kill every root process" is not a
    //    recovery action, it is an unbootable machine; an admin who genuinely
    //    wants that has better tools. Refusing costs nothing and removes the
    //    single worst keystroke in the program.
    //  * The confirm strip still runs, and on confirm every pid is
    //    revalidated against start_sec, so the pid-reuse race is covered by
    //    exactly the same guard as every other kill path.
    static Cmd arm_kill_user(Model& m, int sig) {
        // MUST use the same list the pane renders, or `user_sel` would index
        // a different table than the one on screen — and this one ends in
        // kill(2). users_rows() is that single source of truth.
        const std::vector<ui::UserStat> us = users_rows(m);
        if (us.empty()) return {};
        const int idx = std::clamp(m.user_sel, 0, static_cast<int>(us.size()) - 1);
        const std::string& user = us[static_cast<std::size_t>(idx)].user;

        // Last line of defence on the stale-index bug: if the cursor was
        // anchored to a name and the row under it is now someone ELSE, refuse
        // and resync rather than mass-signalling whoever slid into the slot.
        // sync_user_sel() on every Sampled should make this unreachable; it
        // stays because "should be unreachable" is not a property you want
        // guarding a mass kill.
        if (!m.user_anchor.empty() && m.user_anchor != user) {
            sync_user_sel(m);
            m.toast = Toast{"the list moved under the cursor \xe2\x80\x94 nothing was signalled, try again", true};
            return {};
        }

        if (user == "root" || user == os::kSuperUser) {
            m.toast = Toast{std::string("refusing to mass-signal ") + os::kSuperUser + " \xe2\x80\x94 that's not a recovery action",
                            true};
            return {};
        }
        std::vector<int> pids =
            ui::plan_by_user(m.snap.procs, user, self_pid());
        if (pids.empty()) {
            m.toast = Toast{"no signalable processes for " + user, false};
            return {};
        }
        auto starts = starts_of(m, pids);
        // The anchor pid is only used for messaging; the name carries the
        // user so the confirm strip reads "12 × alice", not a pid nobody
        // recognises.
        const int anchor = pids.front();
        m.pending = PendingKill{anchor, user, sig, std::move(pids), std::move(starts)};
        return {};
    }

    // Pick a roster column, or flip direction if it's already active — the
    // same contract set_sort() gives the process table, so clicking a header
    // twice reverses it in both places. Routing BOTH the mouse and the
    // keyboard through here is what keeps them in lockstep; setting
    // m.user_sort directly anywhere else would leave the arrow lying about
    // the order, or strand the table ascending forever.
    static Cmd set_user_sort(Model& m, ui::UserSort k) {
        if (m.user_sort == k) m.user_desc = !m.user_desc;
        else { m.user_sort = k; m.user_desc = true; }
        // Re-point the cursor at the same PERSON after the reorder, rather
        // than leaving it on a row index that now names someone else — X is
        // armed against whatever this lands on.
        sync_user_sel(m);
        return {};
    }

    // Open the selected user's full dashboard. Stores the NAME, so the view
    // can't drift onto a different person when the roster re-sorts underneath.
    static Cmd zoom_selected_user(Model& m) {
        const std::vector<ui::UserStat> us = users_rows(m);
        if (us.empty()) return {};
        const int idx = std::clamp(m.user_sel, 0, static_cast<int>(us.size()) - 1);
        m.user_zoom = us[static_cast<std::size_t>(idx)].user;
        m.user_anchor = m.user_zoom;   // backing out lands on the same row
        m.detail_scroll = 0;
        return {};
    }

    // Leave the USERS pane with the process table filtered to that user. The
    // pane answers "who", this turns it straight into "show me what" without
    // making the admin retype a filter they just read off the screen.
    static Cmd filter_to_selected_user(Model& m) {
        const std::vector<ui::UserStat> us = users_rows(m);
        if (us.empty()) return {};
        const int idx = std::clamp(m.user_sel, 0, static_cast<int>(us.size()) - 1);
        const std::string& user = us[static_cast<std::size_t>(idx)].user;
        if (user == "?") {
            m.toast = Toast{"those processes have no resolvable owner", false};
            return {};
        }
        m.filter = "user:" + user;
        m.detail = ui::Detail::None;
        m.detail_scroll = 0;
        m.sel = 0;
        clamp_sel(m);
        sync_scroll(m);
        m.toast = Toast{"filtered to " + user + " \xc2\xb7 esc clears", false};
        return {};
    }

    // How many USERS rows the table can show. Delegates to the PANE's own
    // budget so cursor-follow math and what's actually painted can't drift —
    // they used to be two hardcoded numbers that disagreed by 2 rows.
    static int users_view_rows(const Model& m) {
        const ui::detail::Ctx cx =
            ui::detail::Ctx::make(m.width, m.height, m.detail_scroll);
        return ui::detail::users_view_rows(cx);
    }

    // The users table exactly as the pane renders it. Every caller that maps
    // user_sel → a user MUST go through this: same procs, same sort, same
    // include_idle flag, AND the same roster filter. A caller that passes
    // different arguments is indexing a different list than the one on
    // screen, and one of those callers ends in kill(2).
    static std::vector<ui::UserStat> users_rows(const Model& m) {
        return ui::filter_users(
            ui::user_stats(m.snap.procs, m.snap.mem.total.value, m.user_sort,
                           &m.snap.accounts, &m.snap.sessions, true,
                           ui::home_fs_size(m.snap.disks, m.snap.accounts),
                           m.user_desc),
            m.user_filter);
    }

    // Re-point user_sel at the anchored NAME after the list re-sorts. If that
    // user is gone (logged out, last process exited) we hold the row index and
    // re-anchor to whoever is there now, which keeps the cursor on-screen —
    // but the anchor is refreshed, so the next X targets what's under it.
    static void sync_user_sel(Model& m) {
        // THE ZOOMED DASHBOARD HAS NO ROW CURSOR.
        //
        // Everything below keeps the roster's cursor pinned to its anchored
        // user across a re-sort, and then drags detail_scroll along so the
        // cursor stays on screen. That is right for a TABLE and actively
        // wrong for the zoomed view, which is a document: there is no visible
        // cursor to follow, so the scroll was being yanked back to wherever
        // the invisible row index happened to sit — every sample, about once
        // a second. Scrolling down and being thrown back up a beat later is
        // exactly the reported behaviour.
        //
        // The anchor still needs maintaining (esc returns to the roster, and
        // X/K act on the anchored name), so do that and leave the scroll
        // alone.
        const bool zoomed = !m.user_zoom.empty();
        const std::vector<ui::UserStat> us = users_rows(m);
        if (us.empty()) { m.user_sel = 0; m.user_anchor.clear(); return; }
        if (!m.user_anchor.empty()) {
            for (std::size_t i = 0; i < us.size(); ++i) {
                if (us[i].user == m.user_anchor) { m.user_sel = static_cast<int>(i); break; }
            }
        }
        m.user_sel = std::clamp(m.user_sel, 0, static_cast<int>(us.size()) - 1);
        // Re-anchor: either confirms the found row, or adopts the row we fell
        // back to. Row 0 with no prior anchor stays unanchored on purpose so
        // the top slot keeps floating to the busiest user (htop's default).
        if (!m.user_anchor.empty() || m.user_sel > 0)
            m.user_anchor = us[static_cast<std::size_t>(m.user_sel)].user;
        if (zoomed) return;                    // document, not table
        const int view = std::max(1, users_view_rows(m));
        if (m.user_sel < m.detail_scroll) m.detail_scroll = m.user_sel;
        if (m.user_sel >= m.detail_scroll + view)
            m.detail_scroll = m.user_sel - view + 1;
        m.detail_scroll = std::max(0, m.detail_scroll);
    }

    // Arm a kill of the WHOLE subtree under the pinned process (this + every
    // descendant), pid-collected by walking the parent map. The "reap this
    // process group" move — one confirm, the strip shows the count. Targets
    // m.detail_pid so it works from the pane regardless of table selection.
    static Cmd arm_kill_subtree(Model& m, int sig) {
        const int root = m.detail == ui::Detail::Proc ? m.detail_pid : selected_pid(m);
        if (root <= 0) return {};
        const ProcInfo* rp = nullptr;
        for (const auto& q : m.snap.procs) if (q.pid == root) { rp = &q; break; }

        // Cycle-safe descendant walk (see ui/kill_plan.hpp): /proc is not a
        // consistent snapshot, so the ppid map can contain a loop, and this
        // list is about to be handed to kill(2).
        std::vector<int> pids = ui::plan_subtree(m.snap.procs, root);
        if (pids.empty()) pids.push_back(root);

        std::string name = rp ? rp->name : ("pid " + std::to_string(root));
        // The confirm strip's group-wording keys off pids.size()>1, so a
        // subtree of one (a leaf) still reads as a single-target kill.
        auto starts = starts_of(m, pids);
        m.pending = PendingKill{root, name + " +subtree", sig, std::move(pids), std::move(starts)};
        return {};
    }

    // Walk the FAMILY from the detail pane: to_parent hops up to the ppid, else
    // down into the busiest child. Re-pins m.detail_pid and best-effort syncs
    // m.sel so leaving the pane lands the cursor on the same process.
    static Cmd nav_family(Model& m, bool to_parent) {
        const int cur = m.detail_pid;
        if (cur <= 0) return {};
        const ProcInfo* self = nullptr;
        for (const auto& q : m.snap.procs) if (q.pid == cur) { self = &q; break; }
        if (!self) return {};

        int target = 0;
        if (to_parent) {
            if (self->ppid > 0 && self->ppid != self->pid)
                for (const auto& q : m.snap.procs)
                    if (q.pid == self->ppid) { target = q.pid; break; }
        } else {
            // Busiest direct child by cpu.
            double best = -1;
            for (const auto& q : m.snap.procs)
                if (q.ppid == cur && q.pid != cur && q.cpu > best) { best = q.cpu; target = q.pid; }
        }
        if (target <= 0) return {};
        m.detail_pid = target;
        m.detail_scroll = 0;
        // If the target is visible in the current ordered list, move the cursor
        // there too; if it's folded away, at least the pane follows.
        const auto& view = filtered(m);
        for (std::size_t i = 0; i < view.size(); ++i)
            if (view[i]->pid == target) { m.sel = static_cast<int>(i); break; }
        return {};
    }

    // Human refresh label: "1.0s" / "250ms" for the toast + chip.
    static std::string refresh_label(int ms) {
        if (ms % 1000 == 0) return std::to_string(ms / 1000) + "s";
        if (ms >= 1000) {
            char b[16]; std::snprintf(b, sizeof b, "%.2gs", ms / 1000.0); return b;
        }
        return std::to_string(ms) + "ms";
    }

    static Cmd resample(Model& m) {
        // Sort changed: re-sample in the background rather than blocking the
        // keystroke. The list keeps showing the old order for one frame, then
        // Sampled{} folds in the re-sorted snapshot. If a sample is already in
        // flight we let it finish (its result will already carry the new sort).
        clamp_sel(m);
        if (m.sampling) return {};
        auto c = sample_cmd(m);
        return c;
    }

    // ── subscriptions ───────────────────────────────────────────────────────

    // ── visual_hash: skip view()+render() when nothing visible changed ──────
    // maya's run loop hashes the model before each render and skips the whole
    // view()+layout+paint+diff pipeline when the hash is unchanged. We fold
    // EVERY field the frame's appearance depends on; anything omitted would
    // freeze a real visual change, anything spurious would defeat the skip.
    //
    // Payoff: a PAUSED monitor renders zero frames between keystrokes (the
    // spinner is a static badge, the snapshot is frozen), and even a running
    // monitor skips the Tick frames that merely KICK a sample — only the
    // Sampled fold (snap_gen++) actually repaints. Idle CPU drops to ~0.
    static std::uint64_t visual_hash(const Model& m) {
        std::uint64_t h = 1469598103934665603ULL;
        auto fold = [&](std::uint64_t v) { h ^= v; h *= 1099511628211ULL; };
        auto fold_str = [&](const std::string& s) {
            for (unsigned char c : s) fold(c);
            fold(s.size());
        };

        // Data + geometry: a new sample (snap_gen) or resize repaints all.
        fold(m.snap_gen);
        fold(static_cast<std::uint64_t>(m.width));
        fold(static_cast<std::uint64_t>(m.height));

        // Interaction / mode state that view() branches on.
        fold(static_cast<std::uint64_t>(m.sort));
        fold(m.sort_desc ? 1 : 0);
        fold(m.tree ? 1 : 0);
        fold(static_cast<std::uint64_t>(m.follow_pid));
        for (int pid : m.collapsed) fold(static_cast<std::uint64_t>(pid));
        fold(static_cast<std::uint64_t>(m.sel));
        fold(static_cast<std::uint64_t>(m.hover_row));
        fold(static_cast<std::uint64_t>(m.scroll_top));
        fold(m.paused ? 1 : 0);
        fold(static_cast<std::uint64_t>(m.refresh_ms));
        fold(static_cast<std::uint64_t>(ui::active_theme_index()));  // T repaints all
        fold(m.filtering ? 1 : 0);
        fold_str(m.filter);
        fold(static_cast<std::uint64_t>(m.detail));
        fold(static_cast<std::uint64_t>(m.detail_scroll));
        fold(static_cast<std::uint64_t>(m.detail_pid));
        // USERS pane state. Without these a re-sort or a cursor move inside the
        // pane produced an IDENTICAL hash, so the frame was skipped and the
        // change only appeared on the next sample tick — keys felt dead for up
        // to a second. user_zoom picks an entirely different body, so it
        // matters most of all.
        fold(static_cast<std::uint64_t>(m.user_sort));
        fold(m.user_desc ? 1 : 0);
        fold(static_cast<std::uint64_t>(m.user_sel));
        fold_str(m.user_zoom);
        fold_str(m.user_filter);
        fold(m.user_filtering ? 1 : 0);
        fold(m.show_help ? 1 : 0);
        fold(static_cast<std::uint64_t>(m.help_scroll));
        fold(static_cast<std::uint64_t>(m.verdict_pulse));

        // Pending kill strip (footer + proc panel both change).
        if (m.pending) { fold(7); fold(static_cast<std::uint64_t>(m.pending->pids.size()));
                         fold(static_cast<std::uint64_t>(m.pending->sig)); fold_str(m.pending->name); }
        // Signal picker overlay: target + which signal is highlighted.
        if (m.sigmenu) { fold(23); fold(static_cast<std::uint64_t>(m.sigmenu->sel));
                         fold(static_cast<std::uint64_t>(m.sigmenu->pids.size()));
                         fold(static_cast<std::uint64_t>(m.sigmenu->anchor_pid)); }
        // Renice dial: which process + the dialed value.
        if (m.nicemenu) { fold(29); fold(static_cast<std::uint64_t>(m.nicemenu->pid));
                          fold(static_cast<std::uint64_t>(m.nicemenu->val + 64)); }
        // Theme picker: presence + cursor + the query (which reorders the
        // list, so it has to be in the hash or a keystroke that changes only
        // the match set would not repaint) + the scroll window, mode filter
        // and hover, each of which moves pixels on its own.
        if (m.thememenu) { fold(31); fold(static_cast<std::uint64_t>(m.thememenu->sel));
                           fold_str(m.thememenu->query);
                           fold(static_cast<std::uint64_t>(m.thememenu->hits.size()));
                           fold(static_cast<std::uint64_t>(m.thememenu->top));
                           fold(static_cast<std::uint64_t>(m.thememenu->mode));
                           fold(static_cast<std::uint64_t>(m.thememenu->hover + 1)); }
        // Toast: text + error tint (its ttl countdown is what expires it).
        if (m.toast) { fold(m.toast->error ? 11 : 13); fold_str(m.toast->text); }

        // Footer heartbeat spinner advances one frame PER TICK — but only when
        // it's actually shown (not paused, no toast, no pending). Fold ticks
        // only in that case so a paused/notified UI can settle to zero renders.
        if (!m.paused && !m.toast && !m.pending)
            fold(static_cast<std::uint64_t>(m.ticks));

        return h;
    }

    static Sub subscribe(const Model& m) {
        // Sample cadence is model-driven (< > adjust it); maya re-subscribes
        // after each update so a changed interval takes effect immediately.
        const auto tick = Sub::every(std::chrono::milliseconds(std::clamp(m.refresh_ms, 250, 5000)),
                                     Tick{});
#if MAYA_PLATFORM_WIN32
        return Sub::batch(tick, Sub::every(std::chrono::milliseconds(150), SizePoll{}));
#else
        return tick;
#endif
    }

    // Terminal input. Each event becomes one Msg; update() does the work.
    static std::optional<Msg> on(const Model&, const maya::ResizeEvent& rz) {
        return Resize{rz.width.value, rz.height.value};
    }
    static std::optional<Msg> on(const Model&, const maya::KeyEvent& ke) {
        return Key{ke};
    }
    static std::optional<Msg> on(const Model&, const maya::MouseEvent& me) {
        return Mouse{me};
    }

    // ── view: pure composition of widgets ───────────────────────────────────

    static maya::Element view(const Model& m) {
        using namespace maya;
        using namespace maya::dsl;
        using namespace rockbottom::ui;

        // RGB themes own a dark canvas: paint the whole frame so ink contrast
        // holds and punch-out badges read correctly. Native defers to the
        // terminal (no fill). Applied to every root return below.
        auto canvas = [](Element e) -> Element {
            return ui::theme_paints_canvas()
                ? (Element{std::move(e)} | bgc(ui::theme_canvas())).build()
                : e;
        };

        if (m.show_help) return canvas(HelpOverlay{m.width, m.height, m.help_scroll});

        if (m.sigmenu) {
            const bool group = m.sigmenu->pids.size() > 1;
            std::string target = group
                ? std::to_string(m.sigmenu->pids.size()) + " × " + m.sigmenu->name
                : m.sigmenu->name + " (" + std::to_string(m.sigmenu->anchor_pid) + ")";
            return canvas(SignalMenu{m.width, m.height, std::move(target), m.sigmenu->sel});
        }

        if (m.nicemenu) {
            std::string target = m.nicemenu->name + " (" + std::to_string(m.nicemenu->pid) + ")";
            return canvas(NiceMenu{m.width, m.height, std::move(target), m.nicemenu->cur, m.nicemenu->val});
        }

        if (m.thememenu) {
            // DOCKED, not modal. The picker's entire value is the live
            // preview, so covering the UI with a centered card defeated it:
            // you moved the cursor, watched a card change colour, committed,
            // and only then saw what the process table looked like. Here the
            // dashboard renders at a reduced width beside the panel and
            // repaints in each theme as you move, so you choose by looking at
            // the real thing.
            //
            // Below kMinDockWidth there isn't room for both, so it falls back
            // to the full-width card — a squeezed two-column layout on an
            // 80-col terminal would wreck the preview it exists to show.
            const int panel_w = ThemeMenu::panel_width(m.width);
            if (panel_w > 0) {
                // NO COPY OF THE MODEL HERE.
                //
                // This used to build a `Model shrunk = m;` with a narrowed
                // width and hand THAT to dashboard(). It looked harmless and
                // was not: the panels capture RAW POINTERS into the Snapshot
                // (cpu_.total_history.data(), mem_->usage_history.data()) and
                // render them lazily, long after this function returns — the
                // lifetime trap net.hpp and users.hpp both document. `shrunk`
                // died at the closing brace, so every graph was reading freed
                // memory and painted a flat floor: with the picker open the
                // CPU trace vanished while the header still said 100%.
                //
                // dashboard() only reads m.width to pick its layout, so pass
                // the real model and tell it the width separately. Nothing
                // outlives `m`, which the caller owns for the whole frame.
                return canvas((h(
                    (Element{dashboard(m, m.width - panel_w)}
                     | width(m.width - panel_w)).build(),
                    (Element{ThemeMenu{panel_w, m.height, m.thememenu->sel,
                                       m.thememenu->query, m.thememenu->hits,
                                       m.thememenu->mode, m.thememenu->hover,
                                       m.thememenu->top, theme_recent_count(m),
                                       static_cast<std::size_t>(m.thememenu->restore), true}}
                     | width(panel_w)).build()
                ) | gap(0) | grow(1)).build());
            }
            return canvas(ThemeMenu{m.width, m.height, m.thememenu->sel,
                                    m.thememenu->query, m.thememenu->hits,
                                    m.thememenu->mode, m.thememenu->hover,
                                    m.thememenu->top, theme_recent_count(m),
                                    static_cast<std::size_t>(m.thememenu->restore), false});
        }

        if (m.detail != ui::Detail::None) {
            const ProcInfo* p = m.detail == ui::Detail::Proc ? pinned_proc(m) : nullptr;
            return canvas(DetailPane{m.snap, m.detail, p, m.width, m.height, m.detail_scroll,
                              m.pending ? &*m.pending : nullptr,
                              m.user_sort, m.user_sel, m.user_zoom,
                              m.user_filter, m.user_filtering, m.user_desc});
        }

        return canvas(dashboard(m));
    }

    // The main dashboard: header, verdict, the stat band, the process table,
    // footer. Split out of view() so the theme picker can render it BESIDE
    // itself at a reduced width — a docked picker has to draw the very thing
    // it is previewing, and that is only possible if the dashboard is a
    // function of a Model rather than the tail of view().
    //
    // It takes the Model by value-ish reference and reads m.width, so the
    // caller shrinks the width and everything below reflows on its own.
    // The main dashboard: header, verdict, the stat band, the process table,
    // footer. Split out of view() so the theme picker can render it BESIDE
    // itself at a reduced width — a docked picker has to draw the very thing
    // it is previewing, and that is only possible if the dashboard is a
    // function of a Model rather than the tail of view().
    //
    // `render_w` overrides m.width for layout, and exists instead of the
    // obvious `Model shrunk = m; shrunk.width = ...`. The panels capture raw
    // pointers into the Snapshot and render them lazily (see the lifetime
    // notes in cpu_panel.hpp / net.hpp), so a local Model copy dangles the
    // moment the caller's scope ends — which is exactly how the graphs went
    // blank with the picker open. Pass the caller's model, change only the
    // number.
    static maya::Element dashboard(const Model& m, int render_w = 0) {
        using namespace maya;
        using namespace maya::dsl;
        using namespace rockbottom::ui;

        const Snapshot& s = m.snap;
        // Layout width. Defaults to the model's, but the docked theme picker
        // passes a narrower one so the dashboard reflows into the space left
        // beside the panel. Everything below reads THIS, never m.width — see
        // the lifetime note on the signature for why this isn't a Model copy.
        const int view_w = render_w > 0 ? render_w : m.width;
        const bool narrow = view_w < 96;

        // ── Height budget ──
        // Fixed rows: header(1) + verdict(3) + footer(1) + outer padding.
        // Top band: CPU panel (graph 4 + blank + cores) vs MEM+NET+DISK stack.
        const int ncores = static_cast<int>(s.cpu.cores.size());
        const bool wide_screen = view_w >= 200;
        // In the wide-2col layout the CPU card lives in a ~narrow left column,
        // so keep the core grid to 2-3 columns (meters need room); only the
        // legacy full-width wide layout packs them 6-8 wide.
        const bool wide2_cores = view_w >= 200;
        const int cpu_cols = wide2_cores ? (ncores > 16 ? 3 : 2)
                           : wide_screen ? (ncores > 32 ? 8 : ncores > 8 ? 6 : 2)
                                         : (ncores > 24 ? 4 : ncores > 12 ? 3 : 2);
        // Narrow mode packs the cores into a single heat-strip row.
        const int mem_h  = 2 + (s.mem.swap_total.value > 0 ? 2 : 1);
        const int net_h  = 2 + ui::NetPanel::rows(s.nets);
        const int disk_mounts = static_cast<int>(s.disks.size());
        const int disk_h = 2 + 1 + disk_mounts;                       // one mount per row on the right

        // The right stat stack's natural height, used below as the floor the
        // top band may never shrink under.
        //
        // NOTE: there is deliberately no graph_h estimate here any more. Every
        // panel is constructed with graph_h = 0 and .expand(), so each one
        // self-fills the flex slot it is actually given and its mountain is as
        // tall as the band really is. The old hand-solved estimate could (and
        // did) drift from what the renderer chose; the only real number is
        // band_px, computed just below.
        const int right_stack_h = mem_h + net_h + disk_h;

        // Classic-path top band height, in REAL rows. The band self-fills to
        // this exact height and its panels (CPU/MEM/NET all in fill mode) grow
        // their mountains to match — so the graphs are truly height-responsive
        // instead of frozen at the graph_h estimate. Take ~45% of the content
        // height, but never below what the compact right stack needs to render
        // its meters/mounts. The process table takes the remaining ~55%.
        const int band_content = std::max(10, m.height - (2 + 3 + 1));
        // Narrow stacks CPU/MEM/NET/DISK then the proc list; the band gets a
        // bounded ~38% share (never below its natural minimum) so the CPU
        // mountain breathes while the list keeps the majority. Classic split
        // uses ~45%. Both floor at the compact right stack.
        const int narrow_min = 2 + mem_h + net_h + disk_h + 8;
        // The band must never grow so tall it squeezes the process list (and,
        // via flex-shrink, the fixed banner) off a SHORT terminal. Reserve a
        // floor for the list below the band: panel border(2) + a few rows.
        // On a short screen this cap wins over narrow_min, so the band gives
        // back rows instead of collapsing everything under it.
        const int min_proc_below = 8;
        const int band_ceiling = std::max(6, band_content - min_proc_below);
        const int band_px = narrow
            ? std::min(band_ceiling,
                       std::clamp(band_content * 38 / 100, narrow_min,
                                  std::max(narrow_min, band_content - 8)))
            : std::clamp(band_content * 45 / 100,
                         right_stack_h, std::max(right_stack_h, band_content - 8));

        // ── Classic right column: 40 / 60 split, self-filling panels ──
        // The CPU column establishes the band height. The right
        // column fills exactly that height; its panels use maya's fill()
        // primitive so each panel's mountain graph expands to consume the
        // real height its flex slot receives. NO hand-computed graph_h is
        // threaded down — there is no estimate left to drift from what the
        // layout engine actually allocates (the whole "still space" class).
        //   TOP  (grow 40) = MEMORY
        //   BOT  (grow 60) = NETWORK (fills) + DISK (natural mount rows)

        // ── Wide 2-column body ──
        // On a big screen the whole thing flips: col 1 stacks EVERY stat panel
        // vertically (CPU · MEM · NET · DISK · TRENDS), col 2 is the process
        // table running the FULL band height beside them. The band spans from
        // just under the verdict banner down to the footer.
        const bool wide2 = view_w >= 200;
        const int band_h = std::max(6, m.height - 5);   // minus header(1)+verdict(3)+footer(1)
        // In wide-2col the proc table owns the band height; otherwise it's the
        // classic strip beneath the top band.
        const int proc_rows = wide2 ? std::max(5, band_h - 2)     // minus panel border
                                    : std::max(5, m.height - 5 - band_px - 2);

        // Process-table inner width. In wide-2col the table lives in the right
        // column, so it's narrower than the full frame; compute it from the
        // same col1 slice the body uses. (col1_w is derived again below; keep
        // the two in sync — both read view_w.)
        const bool wide2_pv = view_w >= 200;
        const int inner_pv = std::max(20, view_w - 2);
        // Mirror the col1_w formula below: on ultra-wide screens col 1 widens
        // to absorb the excess so the table doesn't leave a gap on the right.
        const int proc_useful_pv = 150;
        const int col1_floor_pv  = std::clamp(inner_pv * 40 / 100, 72, 110);
        const int col1_excess_pv = std::max(0, inner_pv - 1 - proc_useful_pv - col1_floor_pv);
        const int col1_pv  = wide2_pv
            ? std::min(col1_floor_pv + col1_excess_pv, inner_pv - 1 - 60) : 0;
        const int proc_inner_w = wide2_pv
            ? std::max(40, inner_pv - col1_pv - 1 - 4)   // minus gap + panel border/pad
            : std::max(20, view_w - 6);

        const ui::OrderedProcs& ord = ordered(m);
        ProcView pv{
            .procs        = ord.procs,
            .sort         = m.sort,
            .sort_desc    = m.sort_desc,
            .selected     = m.sel,
            .hover        = m.hover_row,
            .scroll       = m.scroll_top,
            .max_rows     = proc_rows,
            .width        = proc_inner_w,
            .filter       = m.filter,
            .filtering    = m.filtering,
            .pending      = m.pending ? &*m.pending : nullptr,
            .tree         = ord.tree,
            .tree_prefix  = ord.prefix,
            .has_kids     = ord.has_kids,
            .collapsed_row = ord.collapsed,
            .hidden_count = ord.hidden,
            .context_row  = ord.context,
            .sub_cpu      = ord.sub_cpu,
            .sub_mem      = ord.sub_mem,
            .sib_share    = ord.sib_share,
            .follow_pid   = m.follow_pid,
        };

        // ── Column split ──
        // Wide 2-col: col 1 (stats, stacked) gets a fixed readable slice, col 2
        // (proc table) takes the rest. Otherwise the classic CPU|stats split.
        const int inner = std::max(20, view_w - 2);      // minus outer padding
        const int gap_w = 1;
        // Stats column width: wide enough for the CPU cores + graphs to
        // breathe. On a normal wide screen it's ~40% of the frame; on an
        // ULTRA-wide screen the process table only needs so much width before
        // its columns leave a gap on the right (the circled dead space), so
        // any excess beyond the table's useful width goes to col 1 — it
        // widens instead of leaving a void. proc_useful caps the table.
        const int proc_useful = 150;                    // table width past which it just pads
        const int col1_floor  = std::clamp(inner * 40 / 100, 72, 110);
        const int col1_excess = std::max(0, inner - gap_w - proc_useful - col1_floor);
        const int col1_w = wide2 ? std::min(col1_floor + col1_excess, inner - gap_w - 60)
                                 : 0;
        const int band_inner = wide2 ? col1_w : inner;
        const int right_w = std::clamp((band_inner - gap_w) * 42 / 100, 34, 56);
        const int left_w  = band_inner - gap_w - right_w;
        // Inner content width of a panel = box width - 2 border - 2 padding.
        const int cpu_inner = (narrow ? inner : wide2 ? col1_w - 4 : left_w) - 4;
        const int graph_w = std::max(8, cpu_inner - 4);   // minus y-axis (3) + gap (1)

        // ── Wide 2-col: build col 1 (stacked, graph-forward stats) ──
        if (wide2) {
            // Every panel in col 1 shows a mountain graph and SELF-FILLS via
            // maya's fill() primitive: each panel carries an intrinsic grow
            // weight (.expand) so the band's REAL height is divided by weight,
            // and inside each panel the mountain consumes whatever is left
            // after the fixed rows (header/meters/mounts). NO hand-computed
            // graph_pool / *_graph_h estimates — nothing can drift from what
            // the layout engine actually allocates, so the column fills
            // top-to-bottom at ANY terminal height. NETWORK is the star
            // (largest weight); CPU next; DISK gets the rest.
            //   MEMORY sits at NATURAL height (RAM + SWP meters only): its
            //   usage-over-time mountain is REDUNDANT because the CPU panel
            //   already overlays the same RAM series (the "── ram" trace).
            //   Its freed weight goes to CPU + NET.
            Element col1 = v(
                Element{CpuPanel{s.cpu, cpu_cols, graph_w, 0, &s.mem}.expand(32)}
                    | hit(ui::hit_band(ui::Detail::Cpu)),
                Element{MemPanel{s.mem}}
                    | hit(ui::hit_band(ui::Detail::Mem)),
                Element{NetPanel{s.nets}.expand(50)}
                    | hit(ui::hit_band(ui::Detail::Net)),
                Element{DiskPanel{s.disks, s.disk_io, false}.expand(18)}
                    | hit(ui::hit_band(ui::Detail::Disk))
            ).build();

            Element body = (h(
                std::move(col1) | width(col1_w),
                Element{ProcPanel{s, pv}} | grow(1)
            ) | gap(gap_w) | height(band_h)).build();

            return (v(
                Header{s, m.paused},
                VerdictBanner{s, m.verdict_pulse},
                std::move(body),
                Footer{m.paused, m.ticks, m.toast ? &*m.toast : nullptr,
                       m.pending ? &*m.pending : nullptr, m.filtering, m.filter}
            ) | padding(0, 1, 0, 1)).build();
        }

        // Narrow: the stacked stat band gets a bounded share of the height so
        // the CPU mountain can breathe on a tall phone-shaped terminal, while
        // the process list (the primary view on a narrow screen) still keeps
        // the majority. MEM/NET/DISK sit at natural height inside; the CPU
        // panel's .expand(1) soaks the slack, growing its graph.
        //
        // The fit_col result is MATERIALIZED into a named Element before the
        // height() pipe rather than chained inline. Behaviourally identical
        // (fit_col's render lambda owns its items through a shared_ptr, so
        // nothing here ever dangled), but chaining left GCC unable to prove it
        // across the inlined std::function and it reported a -Wdangling-pointer
        // at -O1+. Naming the step keeps the build warning-clean under -Werror
        // and reads better than a pragma suppressing a real diagnostic class.
        Element top;
        if (narrow) {
            Element stacked = fit_col({
                // CPU is essential (kKeepAlways) and grows to fill slack via
                // its .expand(1) mountain. MEM/NET/DISK carry keep ranks so
                // that on a SHORT terminal fit_col sheds whole panels
                // (DISK first, then NET, then MEM) rather than flex-shrinking
                // every panel into an empty ╭title╮/╰╯ border shell. On a
                // tall phone the natural size keeps all four; nothing sheds.
                {Element{CpuPanel{s.cpu, cpu_cols, graph_w, 0, &s.mem, /*heat=*/true}.expand(1)}
                     | grow(1) | hit(ui::hit_band(ui::Detail::Cpu))},
                {Element{MemPanel{s.mem}}  | hit(ui::hit_band(ui::Detail::Mem)), 3},
                {Element{NetPanel{s.nets}} | hit(ui::hit_band(ui::Detail::Net)), 2},
                {Element{DiskPanel{s.disks, s.disk_io, false}}
                     | hit(ui::hit_band(ui::Detail::Disk)), 1},
            }).build();
            top = (Element{std::move(stacked)} | height(band_px)).build();
        } else {
            top = (h(
                  // CPU column self-fills its slot (fill() mountain) exactly
                  // like MEM/NET on the right — NO fixed graph_h estimate, so
                  // the graph is as tall as the band actually is at any
                  // terminal height instead of being clamped at ~22 rows.
                  Element{CpuPanel{s.cpu, cpu_cols, graph_w, 0, &s.mem}.expand(1)}
                      | width(left_w) | hit(ui::hit_band(ui::Detail::Cpu)),
                  // Self-filling right column. Whichever of NETWORK / DISK is
                  // actually MOVING carries the fill mountain; the other sits at
                  // natural height. On an idle-network machine (a laptop at
                  // rest) this hands the tall slot to DISK instead of drawing a
                  // giant empty NET box — the band always fills with something
                  // that has a real signal. MEMORY stays natural (its trend is
                  // already overlaid on the CPU graph as the "── ram" trace).
                  [&] {
                      double net_rate = 0, disk_rate = s.disk_io.read.per_sec + s.disk_io.write.per_sec;
                      for (const auto& ni : s.nets) net_rate += ni.rx.per_sec + ni.tx.per_sec;
                      // Prefer NET as the star unless it's idle AND disk is busy.
                      const bool net_star = !(net_rate < 512.0 && disk_rate > net_rate);
                      return v(Element{MemPanel{s.mem}}
                                   | hit(ui::hit_band(ui::Detail::Mem)),
                        v(Element{NetPanel{s.nets}.expand(net_star ? 1.0f : 0.0f)}
                              | (net_star ? grow(1) : grow(0))
                              | hit(ui::hit_band(ui::Detail::Net)),
                          Element{DiskPanel{s.disks, s.disk_io, false}
                                      .expand(net_star ? 0.0f : 1.0f)}
                              | (net_star ? grow(0) : grow(1))
                              | hit(ui::hit_band(ui::Detail::Disk)))
                            | grow(1))
                        | width(right_w);
                  }()
              ) | gap(gap_w) | height(band_px)).build();
        }

        return (v(
            Header{s, m.paused},
            VerdictBanner{s, m.verdict_pulse},
            std::move(top),
            Element{ProcPanel{s, pv}} | grow(1),
            Footer{m.paused, m.ticks, m.toast ? &*m.toast : nullptr,
                   m.pending ? &*m.pending : nullptr, m.filtering, m.filter}
        ) | padding(0, 1, 0, 1)).build();
    }
};

}  // namespace rockbottom
