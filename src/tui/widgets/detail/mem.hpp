// widgets/detail/mem.hpp — the MEMORY drill-down body.
//
// More than btop's segmented bar: a usage trend graph, a physical breakdown
// that separates what apps actually hold from reclaimable cache/buffers, the
// available-memory verdict that tells you whether you're actually low, full
// swap accounting with a thrash detector, PSI memory pressure, and the top
// memory-hungry processes right here so you don't have to go hunting.

#pragma once

#include "common.hpp"

namespace rockbottom::ui::detail {

inline std::vector<Element> mem_body(const Snapshot& s, const Ctx& cx) {
    using namespace maya; using namespace maya::dsl;
    const MemInfo& m = s.mem;

    // In ultrawide mode the pane splits into two side-by-side columns. `L`
    // collects the left (usage trend + physical composition + VM activity),
    // `R` the right (swap + PSI pressure + top consumers). In normal mode both
    // point at the same vector and everything stacks as before.
    std::vector<Element> single;
    std::vector<Element> hero, left, right;
    const bool split = cx.ultrawide;
    std::vector<Element>& L = split ? left : single;
    std::vector<Element>& R = split ? right : single;

    // ── hero: BIG number + trend graph ────────────────────
    // In split mode the trend rides the FULL pane width (hero_split).
    std::vector<Element>& H = split ? hero : single;
    H.push_back(section("USAGE TREND", pal::mem_ac));
    {
        // Keep the memory trend one row below the shared hero budget so the
        // physical-memory summary remains visible with it.
        const int gh = std::max(4, cx.graph_h - 1);
        H.push_back(hero_graph(m.usage().v, pal::mem_ac, "ram used",
                               m.usage_history.data(), m.hist_len, gh,
                               pal::mem_ac));
    }
    if (!split) L.push_back(gap_row());

    // ── physical composition ─────────────────────────────────────────────
    // ONE stacked bar shows how RAM is divided (the Activity-Monitor idiom)
    // — apps / wired / compressed / cache, free as the quiet tail — then a
    // legend with the exact figures. Far more legible than five separate
    // meters that all start at the same left edge.
    L.push_back(section("PHYSICAL", pal::mem_ac));
    {
        const double t = static_cast<double>(m.total.value ? m.total.value : 1);
        std::vector<Seg> segs;
        std::vector<LegendItem> leg;
        std::uint64_t seg_sum = 0;
        auto add = [&](Bytes v, const char* name, maya::LitColor c) {
            if (!v.value) return;
            segs.push_back({static_cast<double>(v.value) / t, c});
            leg.push_back({name, humanize_bytes(v), c});
            seg_sum += v.value;
        };
        if (m.app.value || m.wired.value || m.compressed.value) {
            add(m.app, "apps", pal::mem_ac);
            add(m.wired, "wired", pal::hot);
            add(m.compressed, "compressed", pal::pink);
            add(m.cached, "cache", pal::teal);
            add(m.buffers, "purgeable", pal::sky);
        } else {
            // Linux shape: used / cache / buffers.
            add(m.used, "used", pal::mem_ac);
            add(m.cached, "cache", pal::teal);
            add(m.buffers, "buffers", pal::sky);
        }
        // The trailing figure and the "free" swatch must agree with what the
        // bar PAINTS (sum of segments), not with the abstract used counter —
        // a bar at 75% captioned "3.8G / 16G" reads as a bug.
        const std::uint64_t painted = std::min(seg_sum, m.total.value);
        const std::uint64_t tail = m.total.value > painted ? m.total.value - painted : 0;
        L.push_back((h(
            text("ram") | nowrap | fgc(pal::label) | width(14),
            Element{comp_bar(std::move(segs))} | grow(1),
            text(humanize_bytes(Bytes{painted}) + " / " + humanize_bytes(m.total))
                | nowrap | Bold | fgc(pal::label) | width(16) | justify(Justify::End)
        ) | gap(2)).build());
        leg.push_back({"free", humanize_bytes(Bytes{tail}),
                       mix(pal::dim, pal::bg_panel, 0.5)});
        L.push_back((h(
            Element{blank()} | width(16),
            Element{comp_legend(leg)} | grow(1)
        )).build());
    }

    // Available is the number that actually matters — how much a new process
    // could take without swapping. Read it out plainly.
    const double avail_f = Ratio::of(m.available, m.total).v;
    const char* av = avail_f > 0.4 ? "● healthy — plenty free for new work"
                   : avail_f > 0.2 ? "● getting tight — cache would shrink before you swap"
                   : avail_f > 0.1 ? "▲ low — new allocations may start pushing to swap"
                   :                 "▲ critical — the machine is nearly out of RAM";
    const maya::LitColor avc = avail_f > 0.4 ? pal::good : avail_f > 0.2 ? pal::teal
                          : avail_f > 0.1 ? pal::hot : pal::crit;
    L.push_back(kv3(
        "available", humanize_bytes(m.available), avc,
        "free of ram", fmt::pct(avail_f), avc,
        "total ram", humanize_bytes(m.total), pal::text));
    // Whole-machine DRAM traffic as the SMU measures it (CPU, GPU and NPU alike).
    if (m.dram_read_mbs >= 0 && m.dram_write_mbs >= 0) {
        const auto bw = [](double mbs) {
            return mbs < 1000 ? fmt::count(mbs) + " MB/s" : fmt::fixed1(mbs / 1000) + " GB/s";
        };
        L.push_back(kv3(
            "dram read", bw(m.dram_read_mbs), pal::sky,
            "dram write", bw(m.dram_write_mbs), pal::good,
            "dram total", bw(m.dram_read_mbs + m.dram_write_mbs), pal::text));
    }
    L.push_back(verdict(av, avc));
    L.push_back(gap_row());

    // ── VM activity ───────────────────────────────────────────────────
    // How hard the paging machinery is working right now — fault rate plus
    // file-backed page traffic. High pagein = cold starts / cache misses.
    if (m.faults_ps > 0 || m.page_in.per_sec > 0 || m.page_out.per_sec > 0 ||
        m.swap_in.per_sec > 0 || m.swap_out.per_sec > 0) {
        L.push_back(section("VM ACTIVITY", pal::mem_ac));
        L.push_back(kv3(
            "page faults", fmt::count(m.faults_ps) + "/s",
            m.faults_ps > 50000 ? pal::hot : pal::text,
            "page in", humanize_rate(m.page_in),
            m.page_in.per_sec > 1 << 20 ? pal::hot : pal::label,
            "page out", humanize_rate(m.page_out),
            m.page_out.per_sec > 1 << 20 ? pal::hot : pal::label));
        // Anonymous-page paging traffic — the swap side of the machinery,
        // surfaced here too so the whole VM picture reads in one block. This
        // is where thrash shows up before it's visible in swap-used.
        const ByteRate total_paging{m.page_in.per_sec + m.page_out.per_sec +
                                    m.swap_in.per_sec + m.swap_out.per_sec};
        if (os::kWindows)
            // NT can't separate page-file reads from file-backed ones (both
            // are hard faults, already in "page in"); writes it can.
            L.push_back(kv3(
                "to page file", humanize_rate(m.swap_out),
                m.swap_out.per_sec > 1024 ? pal::crit : pal::label,
                "total paging", humanize_rate(total_paging), pal::dim,
                "", "", pal::dim));
        else
            L.push_back(kv3(
                "swap in", humanize_rate(m.swap_in),
                m.swap_in.per_sec > 1024 ? pal::crit : pal::label,
                "swap out", humanize_rate(m.swap_out),
                m.swap_out.per_sec > 1024 ? pal::crit : pal::label,
                "total paging", humanize_rate(total_paging), pal::dim));
        L.push_back(gap_row());
    }

    // ── hugepages + NUMA balancing ────────────────────────────────
    // Keep the section visible even on an ordinary desktop: a clear "none /
    // off" state proves the probe is present, while production hosts still
    // receive the detailed pool and fault-rate evidence below.
    // Linux kernel facilities: Windows has neither a hugepage pool nor NUMA
    // auto-balancing, so the section would only ever read "none / off".
    if (!os::kWindows) {
        L.push_back(section("HUGEPAGES & NUMA", pal::mem_ac));
        if (m.huge_total > 0) {
            const std::uint64_t used_pages = m.huge_total > m.huge_free
                                           ? m.huge_total - m.huge_free : 0;
            const std::uint64_t idle_pages = m.huge_free > m.huge_rsvd
                                           ? m.huge_free - m.huge_rsvd : 0;
            const double used_f = m.huge_total
                ? static_cast<double>(used_pages) / static_cast<double>(m.huge_total) : 0;
            const Bytes pool{m.huge_total * m.huge_size.value};
            L.push_back(bar("pool in use", used_f,
                std::to_string(used_pages) + " / " + std::to_string(m.huge_total) +
                " \xc3\x97 " + std::string(humanize_bytes(m.huge_size)),
                pal::mem_ac, cx.wide ? 34 : 0));
            L.push_back(kv3(
                "pool size", humanize_bytes(pool), pal::text,
                "reserved", std::to_string(m.huge_rsvd) + " pg", pal::teal,
                "idle", humanize_bytes(m.huge_idle),
                m.huge_idle.value >= 512ull*1024*1024 ? pal::hot : pal::dim));
            // The leak the issue is about: free-but-unreserved pages sit in the
            // pool doing nothing, and the kernel can't reclaim them for normal
            // allocations. Call it out plainly when it's a real chunk.
            if (m.huge_idle.value >= 512ull*1024*1024)
                L.push_back(verdict("\xe2\x96\xb2 " + std::string(humanize_bytes(m.huge_idle)) +
                    " (" + std::to_string(idle_pages) + " pages) reserved but idle \xe2\x80\x94 "
                    "memory the kernel can't reclaim", pal::hot));
            else if (idle_pages > 0)
                L.push_back(verdict("\xe2\x97\x8f " + std::to_string(idle_pages) +
                    " pages free in the pool, ready for a hugepage-aware app", pal::good));
        } else {
            L.push_back(kv("hugepage pool", "none configured", pal::dim));
        }
        if (m.numa_on) {
            const double khz = m.numa_hint_faults_ps / 1000.0;
            const maya::LitColor nc = m.numa_hint_faults_ps > 20000 ? pal::hot
                                 : m.numa_hint_faults_ps > 2000 ? pal::teal : pal::good;
            L.push_back(kv3(
                "numa balancing", "on", pal::teal,
                "hint faults", fmt::count(m.numa_hint_faults_ps) + "/s", nc,
                "", "", pal::dim));
            if (m.numa_hint_faults_ps > 20000)
                L.push_back(verdict("\xe2\x96\xb2 " + fmt::count(khz*1000) +
                    "/s NUMA hint-faults \xe2\x80\x94 the kernel is churning faults chasing "
                    "locality; pin memory-heavy processes or disable numa_balancing", pal::hot));
        } else {
            L.push_back(kv3(
                "numa balancing", "off", pal::dim,
                "hint faults", "not sampling", pal::dim,
                "", "", pal::dim));
        }
        L.push_back(gap_row());
    }

    // ── commit / composition detail ────────────────────────────
    // The exact byte figures behind the PHYSICAL bar, spelled out so the
    // pane fills a tall screen with real numbers instead of empty sky. Every
    // field here is a live counter (app/wired/compressed vs used, plus the
    // reclaimable cache+buffers pool), so it reads as an honest accounting.
    {
        const std::uint64_t reclaimable = m.cached.value + m.buffers.value;
        L.push_back(section("COMMIT", pal::mem_ac));
        if (os::kWindows) {
            // Task Manager's vocabulary: in use, the system file cache, and
            // the kernel's non-paged pool (memory that can never be paged).
            L.push_back(kv3(
                "in use", humanize_bytes(m.used), pal::mem_ac,
                "file cache", humanize_bytes(m.cached), pal::teal,
                "non-paged pool", humanize_bytes(m.wired), pal::sky));
        } else if (m.app.value || m.wired.value || m.compressed.value) {
            // mac / zram shape: apps vs kernel-pinned vs compressed pool.
            L.push_back(kv3(
                "app memory", humanize_bytes(m.app), pal::mem_ac,
                "wired", humanize_bytes(m.wired), m.wired.value ? pal::hot : pal::dim,
                "compressed", humanize_bytes(m.compressed),
                m.compressed.value ? pal::pink : pal::dim));
        } else {
            L.push_back(kv3(
                "in use", humanize_bytes(m.used), pal::mem_ac,
                "cache", humanize_bytes(m.cached), pal::teal,
                "buffers", humanize_bytes(m.buffers), pal::sky));
        }
        L.push_back(kv3(
            "reclaimable", humanize_bytes(Bytes{reclaimable}), pal::teal,
            "% of ram", fmt::pct(Ratio::of(Bytes{reclaimable}, m.total).v), pal::dim,
            "available", humanize_bytes(m.available), avc));
        L.push_back(gap_row());
    }

    // ── swap ─────────────────────────────────────────────────────────────────
    R.push_back(section(os::kSwapUpper, pal::mem_ac));
    if (m.swap_total.value > 0) {
        R.push_back(bar("used", m.swap_usage().v,
                        humanize_bytes(m.swap_used) + " / " + humanize_bytes(m.swap_total), pal::hot, cx.wide ? 34 : 0));
        if (os::kWindows)
            R.push_back(kv3(
                "writing to it", humanize_rate(m.swap_out), m.swap_out.per_sec > 1024 ? pal::crit : pal::dim,
                "", "", pal::dim, "", "", pal::dim));
        else
            R.push_back(kv3(
                "swapping in", humanize_rate(m.swap_in), m.swap_in.per_sec > 1024 ? pal::crit : pal::dim,
                "swapping out", humanize_rate(m.swap_out), m.swap_out.per_sec > 1024 ? pal::crit : pal::dim,
                "", "", pal::dim));
        const double churn = m.swap_in.per_sec + m.swap_out.per_sec;
        R.push_back(verdict(
            churn > 4096 ? "▲ actively thrashing — the machine wants more RAM than it has"
          : churn > 256  ? "● light paging — occasional, nothing alarming"
          : os::kWindows ? "● the page file is quiet; nothing is being paged out"
          :                "● swap is parked; nothing moving in or out",
            churn > 4096 ? pal::crit : churn > 256 ? pal::hot : pal::good));
    } else {
        R.push_back(verdict(os::kNoSwap, pal::dim));
    }
    R.push_back(gap_row());

    // ── PSI memory pressure ──────────────────────────────────────────────────
    if (s.psi.mem.available) {
        R.push_back(section("PRESSURE · PSI last 10s", pal::mem_ac));
        R.push_back(bar("some stalled", s.psi.mem.some_avg10 / 100.0, "≥1 task waited on memory", pal::hot, cx.wide ? 34 : 0));
        R.push_back(bar("full stalled", s.psi.mem.full_avg10 / 100.0, "everything waited at once", pal::crit, cx.wide ? 34 : 0));
        R.push_back(gap_row());
    }

    // ── top memory consumers ─────────────────────────────────────────────────
    // Bring the answer to "what's eating my RAM?" right into the pane.
    {
        std::vector<const ProcInfo*> top;
        for (const auto& p : s.procs) top.push_back(&p);
        std::sort(top.begin(), top.end(),
                  [](const ProcInfo* a, const ProcInfo* b2) { return a->mem_share.v > b2->mem_share.v; });
        const int show = std::min<int>(cx.tall ? 8 : 4, static_cast<int>(top.size()));
        R.push_back(section("TOP MEMORY CONSUMERS", pal::mem_ac,
                            "top " + std::to_string(show) + " · mem% · rss"));
        for (int i = 0; i < show; ++i) {
            const ProcInfo& p = *top[static_cast<std::size_t>(i)];
            R.push_back(rank_row(i + 1, std::to_string(p.pid), std::string(maya::truncate_end(p.name, 22)),
                                 p.mem_share.v, pal::mem_ac,
                                 fmt::pct_pad(p.mem_share.v), pal::mem_ac, 6,
                                 humanize_bytes(p.rss), pal::label, 10));
        }
    }

    if (split) return hero_split(std::move(hero), std::move(left), std::move(right));
    return single;
}

}  // namespace rockbottom::ui::detail
