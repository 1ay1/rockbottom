// gui/subjects.cpp — one page per subject: CPU, Memory, Disks, Network,
// Graphics, Sensors, Users. Each opens with what the numbers mean
// (model/readings.hpp), then shows everything the terminal rb's detail pane
// does. A card for something this machine doesn't have isn't drawn.

#include "kit.hpp"
#include "subjects.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>

namespace rockbottom::gui {

namespace {

struct Subjects : Kit {
    // ── cpu ─────────────────────────────────────────────────────────────

    static Node cpu(const Model& m, float w, float tall) {
        return paged(m, w, tall, [&](float iw) {
            const Theme& t = th();
            const Hues hue = hues(t);
            const Snapshot& s = m.snap;
            const CpuInfo& c = s.cpu;
            const model::CoreSpread k = model::core_spread(c);
            const std::string p_name = c.perf_label.empty() ? "Performance" : c.perf_label, e_name = c.eff_label.empty() ? "Efficiency" : c.eff_label;

            std::vector<Figure> f1 = {{"Programs", ui::fmt::pct1(c.user.v)}, {"Kernel", ui::fmt::pct1(c.system.v)}};
            if (c.iowait.v > 0) f1.push_back({"Waiting on disk", ui::fmt::pct1(c.iowait.v), warn(c.iowait.v > 0.1)});
            const double n = std::max(1, c.logical);
            f1.push_back({"Load, 1 min", ui::fmt::fixed2(c.loadavg[0]), warn(c.loadavg[0] > n)});
            f1.push_back({"5 min", ui::fmt::fixed2(c.loadavg[1]), warn(c.loadavg[1] > n)});
            f1.push_back({"15 min", ui::fmt::fixed2(c.loadavg[2]), warn(c.loadavg[2] > n)});
            std::vector<Figure> f2 = {{"Processes", std::to_string(s.proc_count)}, {"Threads", std::to_string(s.thread_count)}, {"Running", std::to_string(s.running)},
                                      {"Blocked", std::to_string(s.dstate), warn(s.dstate > 0)}, {"Zombies", std::to_string(s.zombies), warn(s.zombies > 0)}};
            if (f1.size() > f2.size()) f2.push_back({"Load per core", ui::fmt::fixed2(c.loadavg[0] / n), warn(c.loadavg[0] > n)});

            std::vector<Node> page = list(hero(iw, "Processor", ui::fmt::pct(c.total.v), c.temp_c > 0 ? "busy, at " + degrees(c.temp_c) : "busy", load_tone(t, hue.cpu, static_cast<float>(c.total.v)), model::read_cpu(s),
                                               std::vector<Figure>{{"Busiest app", top_app(m, [](const auto& a) { return a.cpu; })}, {"Busiest core", ui::fmt::pct(k.busiest)}}));
            page.push_back(card("Load over time", hue.cpu, aside(ui::fmt::short_model(c.model)),
                                column(list(legend({{"all work", ui::fmt::pct(c.total.v), hue.cpu}, {"kernel", ui::fmt::pct(c.system.v), hue.write}}),
                                            level_chart("cpu", {Curve{m.cpu.v, hue.cpu, true, false, true}, Curve{m.sys.v, hue.write}}, chart_height(tall, 0.22f)), figures(std::move(f1), iw - card_sides()), figures(std::move(f2), iw - card_sides())), 10)));

            // cores, a block per kind
            const float body = iw - card_sides();
            const int seconds = body < 520 ? 24 : 48;   // fewer, rather than slivers
            std::vector<std::size_t> perf, eff, rest;
            for (std::size_t i = 0; i < c.cores.size(); ++i) (c.cores[i].kind == CoreKind::Perf ? perf : c.cores[i].kind == CoreKind::Eff ? eff : rest).push_back(i);
            const float cell_h = c.cores.size() <= 16 ? 18.0f : c.cores.size() <= 32 ? 13.0f : 7.0f;
            std::vector<Node> blocks;
            if (!perf.empty()) { blocks.push_back(subhead(p_name + " cores", ui::fmt::pct(k.perf) + " average")); blocks.push_back(core_matrix(c, perf, cell_h, body, seconds)); }
            if (!eff.empty()) { blocks.push_back(subhead(e_name + " cores", ui::fmt::pct(k.eff) + " average")); blocks.push_back(core_matrix(c, eff, cell_h, body, seconds)); }
            if (!rest.empty()) blocks.push_back(core_matrix(c, rest, cell_h, body, seconds));
            if (blocks.empty()) blocks.push_back(none("No per-core data on this machine"));
            page.push_back(card("Cores, last " + std::to_string(seconds) + " readings", hue.cpu, aside(std::to_string(k.active) + " of " + std::to_string(c.cores.size()) + " working"), column(std::move(blocks), 6)));

            std::vector<Node> f = list(fact("Busiest core", ui::fmt::pct(k.busiest), warn(k.busiest > 0.95)), fact("Typical core", ui::fmt::pct(k.median)), fact("Quietest core", ui::fmt::pct(k.quietest)));
            if (c.temp_c > 0) f.push_back(fact("Temperature", degrees(c.temp_c), warn(c.temp_c > 85)));
            if (c.skin_c > 0) f.push_back(fact("Case temperature", degrees(c.skin_c)));
            if (c.package_w > 0) f.push_back(fact("Power", watts(c.package_w) + (c.package_limit_w > 0 ? " of " + watts(c.package_limit_w) : ""), warn(c.package_limit_w > 0 && c.package_w > c.package_limit_w * 0.95)));
            if (c.cpu_w > 0) f.push_back(fact("Power, cores only", watts(c.cpu_w)));
            if (const CpuThrottle& th_ = c.throttle; th_.supported) {
                f.push_back(fact("Slowed by heat", th_.active() ? "yes, right now" : "no", bad(th_.active())));
                if (th_.since_boot) f.push_back(fact("Throttle events since boot", std::to_string(th_.since_boot)));
                if (th_.capped()) f.push_back(fact("Clock capped at", humanize_hz(th_.cap) + " of " + humanize_hz(th_.max), warn(true)));
            }
            add_pressure(f, "Tasks waiting for a core", s.psi.cpu);
            page.push_back(abreast(iw, list(card("Balance, heat and power", hue.tx, nothing(), column(std::move(f), 0)),
                                            card("Busiest processes", hue.cpu, all_chip(All::Cpu, s.procs.size()), ranking(heaviest(s.procs, By::Cpu, 8, hue), "top", pick_pid())))));
            return column(std::move(page));
        });
    }

    // ── memory ──────────────────────────────────────────────────────────

    static Node memory(const Model& m, float w, float tall) {
        return paged(m, w, tall, [&](float iw) {
            const Theme& t = th();
            const Hues hue = hues(t);
            const Snapshot& s = m.snap;
            const MemInfo& k = s.mem;
            const double used = memory_share(k);
            const bool extras = k.huge_total || k.numa_on;
            std::vector<Node> page = list(hero(iw, "Memory in use", ui::fmt::pct(used), humanize_bytes(memory_in_use(k)) + " of " + humanize_bytes(k.total), load_tone(t, hue.mem, static_cast<float>(used)), model::read_memory(s),
                                               std::vector<Figure>{{"Largest app", top_app(m, [](const auto& a) { return static_cast<double>(a.mem); })}, {"Available", humanize_bytes(k.available)}}));
            page.push_back(card("What it is made of", hue.mem, aside(humanize_bytes(k.total) + " installed"),
                                column(list(level_chart("mem", {Curve{m.mem.v, hue.mem, true, false, true}}, extras ? chart_height(tall, 0.24f) : chart_filling(tall, {kHero, card_extra() + 12 + kMakeup, card_extra() + 9 * kRow})), memory_makeup(k)), 12)));

            std::vector<Node> f = list(fact("Available to programs", humanize_bytes(k.available)));
            if (k.swap_total.value) {
                const auto u = static_cast<float>(k.swap_usage().v);
                f.push_back(fact(os::kWindows ? "Page file" : "Swap", humanize_bytes(k.swap_used) + " of " + humanize_bytes(k.swap_total), warn(u > 0.8f)));
                f.push_back((v(node(meter(t, u, {.height = to_px(6), .tone = load_tone(t, hue.mem, u), .glow = false, .ramp = {}}))) | pad(3, 0, 7, 0) | width(pct(100))).build());
            } else f.push_back(fact(os::kWindows ? "Page file" : "Swap", "none"));
            f.push_back(fact(os::kWindows ? "Read back from page file" : "Swapped in", humanize_rate(k.swap_in), warn(k.swap_in.per_sec > 4096)));
            f.push_back(fact(os::kWindows ? "Written to page file" : "Swapped out", humanize_rate(k.swap_out), warn(k.swap_out.per_sec > 4096)));
            f.push_back(fact("Paged in from disk", humanize_rate(k.page_in)));
            f.push_back(fact("Paged out to disk", humanize_rate(k.page_out)));
            f.push_back(fact("Page faults", ui::fmt::count(k.faults_ps) + "/s"));
            if (k.dram_read_mbs >= 0) f.push_back(fact("Memory bus, read", ui::fmt::fixed1(k.dram_read_mbs / 1000) + " GB/s"));
            if (k.dram_write_mbs >= 0) f.push_back(fact("Memory bus, write", ui::fmt::fixed1(k.dram_write_mbs / 1000) + " GB/s"));
            add_pressure(f, "Tasks stalled on memory", s.psi.mem);
            page.push_back(abreast(iw, list(card(os::kWindows ? "Page file and paging" : "Swap and paging", hue.write, nothing(), column(std::move(f), 0)),
                                            card("Largest processes", hue.mem, all_chip(All::Memory, s.procs.size()), ranking(heaviest(s.procs, By::Memory, 9, hue), "top", pick_pid())))));

            std::vector<Node> extra;
            if (k.huge_total) {
                const auto taken = static_cast<float>(k.huge_total - std::min(k.huge_free, k.huge_total)) / static_cast<float>(k.huge_total);
                extra.push_back(card("Hugepages", hue.disk, aside(std::to_string(k.huge_total) + " of " + humanize_bytes(k.huge_size)),
                                     column(list(level("In use", taken, ui::fmt::pct(static_cast<double>(taken)), hue.disk, 80, 48), fact("Reserved", std::to_string(k.huge_rsvd) + " pages"),
                                                 fact("Idle, held back from everything else", humanize_bytes(k.huge_idle), warn(k.huge_idle.value >= 512ull * 1024 * 1024))), 0)));
            }
            if (k.numa_on)
                extra.push_back(card("NUMA balancing", hue.disk, nothing(), fact("Hint faults", ui::fmt::count(k.numa_hint_faults_ps) + "/s", warn(k.numa_hint_faults_ps > 20000))));
            if (!extra.empty()) page.push_back(abreast(iw, std::move(extra)));
            return column(std::move(page));
        });
    }

    // ── disks ───────────────────────────────────────────────────────────

    static Node volume(const DiskInfo& d) {
        const Theme& t = th();
        const auto f = static_cast<float>(d.usage().v);
        // a Mac's own volume is sealed, which is no news and not "read only" to anyone using it
        std::string about = (d.label.empty() ? "" : "at " + d.mount + ", ") + d.device + (d.fstype.empty() ? "" : ", " + d.fstype) + (d.read_only && !(d.mount == "/" && d.fstype == "apfs") ? ", read only" : "");
        if (d.inodes_total) {
            const double used = 1.0 - static_cast<double>(std::min(d.inodes_free, d.inodes_total)) / static_cast<double>(d.inodes_total);
            if (used > 0.01) about += ", " + ui::fmt::pct(used) + " of inodes";
        }
        return (v(h(h(node(txt(ui::fmt::clip(d.label.empty() ? d.mount : d.label, 40), Tier::body, t.text_primary, true))) | shrink(0), node(filling(txt(std::move(about), Tier::small, t.text_disabled))),
                    h(node(txt(humanize_bytes(model::free_bytes(d)) + " free", Tier::small, f > 0.85f ? t.readable(load_tone(t, hues(t).disk, f)) : t.text_primary, true)),
                      node(txt("of " + humanize_bytes(d.total), Tier::small, t.text_secondary))) | gap(5) | shrink(0)) | gap(10) | align(Align::center) | width(pct(100)) | height(22),
                  node(meter(t, f, {.height = to_px(8), .tone = load_tone(t, hues(t).disk, f), .glow = false, .ramp = {}}))) | gap(4) | height(42) | width(pct(100)) | shrink(0)).build();
    }

    static Node disks(const Model& m, float w, float tall) {
        return paged(m, w, tall, [&](float iw) {
            const Theme& t = th();
            const Hues hue = hues(t);
            const Snapshot& s = m.snap;
            const DiskInfo* full = nullptr;
            for (const auto& d : s.disks) if (model::can_fill(d) && (!full || d.usage().v > full->usage().v)) full = &d;
            const float level_ = full ? static_cast<float>(full->usage().v) : 0.0f;
            const auto using_disk = heaviest(s.procs, By::Disk, 5, hue);
            std::vector<Node> page = list(hero(iw, "Fullest disk", full ? ui::fmt::pct(full->usage().v) : "\u2013", full ? humanize_bytes(model::free_bytes(*full)) + " free of " + humanize_bytes(full->total) : "", load_tone(t, hue.disk, level_), model::read_disk(s),
                                               std::vector<Figure>{{"Using it most", using_disk.empty() ? "nobody" : using_disk.front().name}, {"Right now", humanize_rate(ByteRate{s.disk_io.read.per_sec + s.disk_io.write.per_sec})}}));
            const double ops = s.disk_io.read_iops + s.disk_io.write_iops;
            // who uses the disk changes by the second; the page shouldn't jump with it
            const auto n_vols = static_cast<float>(std::max<std::ptrdiff_t>(1, std::count_if(s.disks.begin(), s.disks.end(), [](const DiskInfo& d) { return d.total.value > 0; })));
            const float lower = card_extra() + kRow * std::max(5.0f, static_cast<float>(std::min<std::size_t>(s.drives.size(), 8) + 1));
            const float vols_h = card_extra() + 42 * n_vols + 8 * (n_vols - 1), chart_card = card_extra() + kFlowHead + 8;
            const float chart = s.ssd_health.empty() ? chart_filling(tall, {kHero, chart_card, vols_h, lower})
                                                     : chart_filling(tall, {kHero, chart_card, vols_h, lower, card_extra() + 4 * kFact});
            page.push_back(card("Disk activity", hue.disk, aside(ui::fmt::count(s.disk_io.read_iops) + " reads/s, " + ui::fmt::count(s.disk_io.write_iops) + " writes/s"
                                                                 + (ops > 1 ? ", " + humanize_bytes(static_cast<std::uint64_t>((s.disk_io.read.per_sec + s.disk_io.write.per_sec) / ops)) + " each" : "")),
                                flow("io", "read", m.rd.v, hue.disk, "write", m.wr.v, hue.write, span_of(m.rd.v), chart)));

            std::vector<Node> vols;
            for (const auto& d : s.disks) if (d.total.value) vols.push_back(volume(d));
            if (vols.empty()) vols.push_back(none("No volumes found"));
            page.push_back(card("Volumes", hue.disk, nothing(), column(std::move(vols), 8)));

            std::vector<Node> pair;
            if (!s.drives.empty()) {
                // in a narrow card the trend goes first, then how busy
                const float room = inside_of(iw, 2);
                const auto line = [&](Node name, std::vector<std::string> f, Node trend, Warn slow, Tone ink) {
                    std::vector<Node> c;
                    c.push_back(filling(std::move(name)));
                    if (room > 420) c.push_back((v(node(std::move(trend))) | width(60) | shrink(0)).build());
                    if (room < 340) f.pop_back();
                    for (std::size_t i = 0; i < f.size(); ++i) c.push_back(num_cell(std::move(f[i]), i == 2 ? 62.0f : i == 3 ? 40.0f : 66.0f, i == 2 && slow ? *slow : ink));
                    return (h(std::move(c)) | gap(8) | align(Align::center) | height(kRow) | width(pct(100))).build();
                };
                std::vector<Node> rows = list(line(txt("Drive", Tier::fine, t.text_disabled), {"Read", "Write", "Response", "Busy"}, nothing(), std::nullopt, t.text_disabled));
                for (std::size_t i = 0; i < s.drives.size() && i < 8; ++i) {
                    const DriveIO& d = s.drives[i];
                    rows.push_back(line(txt(d.name, Tier::small, t.text_primary, true), {humanize_rate(d.read), humanize_rate(d.write), model::latency_text(d.worst_lat_ms()), ui::fmt::pct(d.busy)},
                                        trend(ring_values(d.lat_history, d.hist_len), hue.write, 18, 48), warn(d.worst_lat_ms() > 50), t.text_primary));
                }
                pair.push_back(card("Drives", hue.write, s.drives.size() > 8 ? all_chip(All::Drives, s.drives.size()) : aside("time per request"), column(std::move(rows), 0), lower));
            }
            pair.push_back(card("Using the disk now", hue.disk, all_chip(All::Disk, s.procs.size()), ranking(using_disk, "top", pick_pid(), "Nobody is reading or writing"), lower));
            page.push_back(abreast(iw, std::move(pair)));

            if (!s.ssd_health.empty()) {
                std::vector<Node> drives;
                for (const auto& h_ : s.ssd_health) {
                    const auto worn = static_cast<float>(h_.pct_used) / 100.0f;
                    drives.push_back(card(h_.name, h_.crit_warning ? t.danger : t.success, aside(h_.crit_warning ? "reports a fault" : "healthy"),
                                          column(list(level("Wear", worn, std::to_string(h_.pct_used) + "%", load_tone(t, hue.gpu, worn), 60, 48),
                                                      fact("Spare blocks left", std::to_string(h_.spare_pct) + "%", bad(h_.spare_pct <= h_.spare_thresh)),
                                                      fact("Unrecoverable errors", std::to_string(h_.media_errors), bad(h_.media_errors > 0)),
                                                      fact("Temperature", h_.temp_c > 0 ? degrees(h_.temp_c) : "\u2013", warn(h_.temp_c > 70))), 0)));
                }
                page.push_back(abreast(iw, std::move(drives)));
            }
            return column(std::move(page));
        });
    }

    // ── network ─────────────────────────────────────────────────────────

    static Node plain_row(std::string k, std::string val) {
        return (h(node(fact(std::move(k), std::move(val), th().text_secondary))) | align(Align::center) | height(kRow) | pad(0, 8) | width(pct(100))).build();
    }

    /// `alone`: the chart of all traffic is already this one's.
    static Node interface_card(const NetIface& n, float w, bool alone) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const std::uint64_t lost = n.rx_errs + n.tx_errs;
        std::vector<Node> b;
        if (!alone) b.push_back(flow("net-" + n.name, "down", ring_values(n.rx_history, n.hist_len), hue.rx, "up", ring_values(n.tx_history, n.hist_len), hue.tx, 48, 56));
        b.push_back(figures({Figure{"Received", humanize_bytes(n.rx_total)}, Figure{"Sent", humanize_bytes(n.tx_total)}, Figure{"Packets", ui::fmt::count(n.rx_pps + n.tx_pps) + "/s"},
                             Figure{"Errors", std::to_string(lost), warn(n.err_ps > 0)}, Figure{"Dropped", std::to_string(n.drops), warn(n.drop_ps > 0)}, Figure{"MTU", n.mtu ? std::to_string(n.mtu) : "\u2013"}}, w));
        // macOS answers every program with this placeholder
        b.push_back(fact("Hardware address", n.mac.empty() ? "\u2013" : n.mac == "02:00:00:00:00:00" ? "hidden by the system" : n.mac));
        return card(n.name, t.success, aside(n.ip4), column(std::move(b), 8));
    }

    static Node connections(const Model& m, float w) {
        // who and where to matter most; the rest as there is room
        const bool ours = w > 760, state_too = w > 460, proto = w > 560;
        const Theme& t = th();
        const Hues hue = hues(t);
        std::vector<const Connection*> open;
        for (const auto& c : m.snap.connections) if (c.state != "LISTEN" && !c.raddr.empty()) open.push_back(&c);
        std::stable_sort(open.begin(), open.end(), [](auto* a, auto* b) {   // the nameless last
            return a->pname.empty() != b->pname.empty() ? b->pname.empty() : a->pname < b->pname;
        });
        const std::size_t shown = std::min<std::size_t>(open.size(), 8);
        std::vector<Node> rows;
        for (std::size_t i = 0; i < shown; ++i) {
            const Connection& c = *open[i];
            std::string state = c.state.empty() ? "open" : c.state;
            std::transform(state.begin(), state.end(), state.begin(), [](unsigned char x) { return x == '_' ? ' ' : static_cast<char>(std::tolower(x)); });
            const bool live = c.state == "ESTABLISHED";
            std::vector<Node> cells = list(dot(live ? t.success : wash(t.text_primary, 0.2f), 6), filling(c.pname.empty() ? txt("Owner not known", Tier::small, t.text_disabled) : txt(c.pname, Tier::small, t.text_primary, true)));
            if (proto) cells.push_back(num_cell(c.proto, 40, t.text_disabled, false, TextAlign::left));
            if (ours) cells.push_back(num_cell(c.laddr, 180, t.text_secondary, false, TextAlign::left));
            cells.push_back(glyph(Icon::chevron_right, 11, t.text_disabled));
            cells.push_back(num_cell(c.raddr, state_too ? 180 : 160, t.readable(hue.rx), false, TextAlign::left));
            if (state_too) cells.push_back(num_cell(std::move(state), 100, live ? t.text_secondary : t.text_disabled));
            rows.push_back(press_row(std::move(cells), "conn", i, pick_pid()(c.pid)));
        }
        if (rows.empty()) rows.push_back(none("No open connections we may see"));
        return card("Connections", hue.rx, all_chip(All::Connections, open.size(), open.size() > shown), column(std::move(rows), 0));
    }

    static Node network(const Model& m, float w, float tall) {
        return paged(m, w, tall, [&](float iw) {
            const Theme& t = th();
            const Hues hue = hues(t);
            const Snapshot& s = m.snap;
            std::vector<const NetIface*> live, quiet;
            for (const auto& n : s.nets) {
                if (n.rx_total.value + n.tx_total.value == 0) continue;
                const auto moved = [&](const auto& ring) {
                    return std::any_of(ring.begin(), ring.begin() + std::clamp<int>(n.hist_len, 0, static_cast<int>(ring.size())), [](float x) { return x > 0; });
                };
                const bool loop = n.name == "lo" || n.name == "lo0";
                (n.up && !loop && (!n.ip4.empty() || moved(n.rx_history) || moved(n.tx_history)) ? live : quiet).push_back(&n);
            }
            const auto heavier = [](auto* a, auto* b) { return a->rx_total.value + a->tx_total.value > b->rx_total.value + b->tx_total.value; };
            std::stable_sort(live.begin(), live.end(), heavier);
            std::stable_sort(quiet.begin(), quiet.end(), heavier);
            std::vector<const ProcInfo*> open;
            for (const auto& p : s.procs) if (!p.ports.empty()) open.push_back(&p);
            std::sort(open.begin(), open.end(), [](auto* a, auto* b) { return a->ports[0] != b->ports[0] ? a->ports[0] < b->ports[0] : a->pid < b->pid; });

            std::vector<float> both(m.rx.v.size());
            for (std::size_t i = 0; i < both.size(); ++i) both[i] = m.rx.v[i] + m.tx.v[i];
            std::vector<Node> page = list(hero(iw, "Network", humanize_rate(ByteRate{both.empty() ? 0.0 : static_cast<double>(both.back())}), "in and out", hue.rx, model::read_network(s, both),
                                               std::vector<Figure>{{"Address", live.empty() || live.front()->ip4.empty() ? "\u2013" : live.front()->ip4}, {"Connections", std::to_string(s.conns_established)}}));
            page.push_back(card("All traffic", hue.rx, aside(std::to_string(s.conns_established) + " connected, " + std::to_string(s.conns_listening) + " listening"),
                                flow("net", "down", m.rx.v, hue.rx, "up", m.tx.v, hue.tx, span_of(m.rx.v), chart_height(tall))));

            std::vector<Node> cards;
            const std::size_t n_live = std::min<std::size_t>(live.size(), 6), n_cards = n_live + (s.wireless.wifi_present ? 1 : 0) + (s.wireless.cell_present ? 1 : 0);
            const float card_w = inside_of(iw, std::max<std::size_t>(1, n_cards));
            for (std::size_t i = 0; i < n_live; ++i) cards.push_back(interface_card(*live[i], card_w, n_live == 1));
            if (const Wireless& x = s.wireless; x.wifi_present) {
                std::vector<Node> f = list(fact("Network", x.ssid.empty() ? "\u2013" : x.ssid));
                if (x.wifi_rssi) f.push_back(level("Signal", std::clamp((static_cast<float>(x.wifi_rssi) + 90.0f) / 50.0f, 0.0f, 1.0f), std::to_string(x.wifi_rssi) + " dBm", x.wifi_rssi < -75 ? t.warning : hue.gpu, 60, 72));
                if (x.link_mbps) f.push_back(fact("Link speed", std::to_string(x.link_mbps) + " Mbit/s"));
                if (x.wifi_freq) f.push_back(fact("Band", ui::fmt::fixed1(x.wifi_freq / 1000.0) + " GHz"));
                cards.push_back(card("Wifi", hue.gpu, aside(x.iface), column(std::move(f), 0)));
            }
            if (const Wireless& x = s.wireless; x.cell_present)
                cards.push_back(card("Cellular", hue.gpu, aside(x.net_type), column(list(fact("Operator", x.operator_name.empty() ? "\u2013" : x.operator_name), fact("Data", x.data_state.empty() ? "\u2013" : x.data_state)), 0)));
            if (!cards.empty()) page.push_back(abreast(iw, std::move(cards)));

            page.push_back(connections(m, iw - card_sides()));

            constexpr std::size_t kList = 8;
            std::vector<Node> ports, rest;
            std::size_t n_ports = 0;
            for (const ProcInfo* p : open) n_ports += p->ports.size();
            for (std::size_t i = 0; i < open.size() && i < kList; ++i) {
                const ProcInfo& p = *open[i];
                ports.push_back(press_row(list(filling(txt(p.name, Tier::small, t.text_primary)), txt(port_list(p.ports, 4), Tier::small, t.readable(hue.rx), true)), "port", static_cast<std::size_t>(p.pid), pick_pid()(p.pid)));
            }
            if (ports.empty()) ports.push_back(none("No open ports found"));
            for (std::size_t i = 0; i < quiet.size() && i < kList; ++i)
                rest.push_back(plain_row(quiet[i]->name, humanize_bytes(quiet[i]->rx_total) + " in, " + humanize_bytes(quiet[i]->tx_total) + " out"));
            if (rest.empty()) rest.push_back(none("Every interface is active"));
            page.push_back(abreast(iw, list(card("Listening for connections", hue.tx, all_chip(All::Ports, n_ports), column(std::move(ports), 0)), card("Quiet interfaces", t.text_disabled, all_chip(All::Interfaces, s.nets.size()), column(std::move(rest), 0)))));
            return column(std::move(page));
        });
    }

    // ── graphics ────────────────────────────────────────────────────────

    static Node graphics(const Model& m, float w, float tall) {
        return paged(m, w, tall, [&](float iw) {
            const Theme& t = th();
            const Hues hue = hues(t);
            const Snapshot& s = m.snap;
            const bool known = !s.gpus.empty() && s.gpus.front().usage_known;
            std::vector<Figure> side;
            if (!s.gpus.empty()) {
                const auto& g = s.gpus.front();
                side.push_back({"Memory", humanize_bytes(g.mem_used)});
                if (g.temp_c > 0) side.push_back({"Temperature", degrees(g.temp_c)});
                else if (g.cores > 0) side.push_back({"Cores", std::to_string(g.cores)});
            }
            std::vector<Node> page = list(hero(iw, "Graphics", known ? ui::fmt::pct(s.gpus.front().usage.v) : "\u2013", s.gpus.empty() ? "" : s.gpus.front().name, hue.gpu, model::read_gpu(s), std::move(side)));
            for (const auto& g : s.gpus) {
                std::string about = g.vendor + (g.driver.empty() ? "" : (g.vendor.empty() ? "" : ", ") + g.driver);
                std::vector<Curve> lines = {Curve{ring_values(g.util_history, g.hist_len), hue.gpu}};
                std::vector<Key> keys = {{"busy", g.usage_known ? ui::fmt::pct(g.usage.v) : "\u2013", hue.gpu}};
                if (g.mem_hist_len > 0) {
                    lines.push_back(Curve{ring_values(g.mem_history, g.mem_hist_len), hue.mem, false});
                    keys.push_back({"memory", humanize_bytes(g.mem_used) + (g.mem_total.value ? " of " + humanize_bytes(g.mem_total) : ""), hue.mem});
                }
                std::vector<Node> work, state;
                const auto engine = [&](const char* name, Ratio r) { work.push_back(level(name, static_cast<float>(r.v), ui::fmt::pct(r.v), hue.gpu, 92, 44)); };
                if (g.usage_known) engine("All of it", g.usage);
                if (g.renderer_usage.v > 0 || g.unified) engine("Shading", g.renderer_usage);
                if (g.tiler_usage.v > 0 || g.unified) engine("Geometry", g.tiler_usage);
                if (g.vcn_known) engine("Video", g.vcn_usage);
                else if (!g.unified) { engine("Video encode", g.enc_usage); engine("Video decode", g.dec_usage); }
                if (g.mem_total.value) work.push_back(level(g.unified ? "Shared memory" : "Video memory", static_cast<float>(g.mem_usage.v), ui::fmt::pct(g.mem_usage.v), load_tone(t, hue.mem, static_cast<float>(g.mem_usage.v)), 92, 44));

                if (g.cores > 0) state.push_back(fact("Cores", std::to_string(g.cores)));
                if (g.mem_used.value) state.push_back(fact(g.unified ? "Memory, shared with the CPU" : "Video memory", humanize_bytes(g.mem_used) + (g.mem_total.value ? " of " + humanize_bytes(g.mem_total) : "")));
                if (g.temp_c > 0) state.push_back(fact("Temperature", degrees(g.temp_c), warn(g.temp_c > 84)));
                if (g.power_w > 0) state.push_back(fact("Power", watts(g.power_w) + (g.power_limit_w > 0 ? " of " + watts(g.power_limit_w) : "")));
                if (g.core_clock.value) state.push_back(fact("Core clock", humanize_hz(g.core_clock)));
                if (g.mem_clock.value) state.push_back(fact("Memory clock", humanize_hz(g.mem_clock)));
                if (g.fan_pct >= 0) state.push_back(fact("Fan", std::to_string(g.fan_pct) + "%"));
                if (!g.pstate.empty()) state.push_back(fact(g.unified ? "Recoveries" : "Power state", g.pstate));
                if (state.empty()) state.push_back(none("The driver reports nothing more"));
                const float below = card_extra() + kFact * static_cast<float>(std::max(work.size(), state.size()));
                const float chart = s.gpus.size() > 1 || !g.procs.empty() ? chart_height(tall, 0.24f) : chart_filling(tall, {kHero, card_extra() + kFlowHead + 10, below});
                page.push_back(card(g.name, hue.gpu, aside(about), column(list(legend(std::move(keys)), level_chart("gpu-" + g.name, std::move(lines), chart)), 10)));
                page.push_back(abreast(iw, list(card("Engines", hue.gpu, nothing(), column(std::move(work), 0)), card("Condition", hue.tx, nothing(), column(std::move(state), 0)))));

                if (!g.procs.empty()) {
                    double most = 1;
                    for (const auto& p : g.procs) most = std::max(most, static_cast<double>(p.mem.value));
                    std::vector<Ranked> top;
                    for (const auto& p : g.procs) {
                        top.push_back({p.pid, p.name, static_cast<float>(static_cast<double>(p.mem.value) / most), hue.mem, p.mem.value ? humanize_bytes(p.mem) : "\u2013", p.has_util ? ui::fmt::pct(p.sm.v) : "\u2013"});
                        if (top.size() == 12) break;
                    }
                    page.push_back(card("Using this GPU", hue.gpu, g.procs.size() > 12 ? all_chip(All::Gpu, g.procs.size()) : aside("memory and load"), ranking(top, "gpuproc", pick_pid())));
                }
            }
            return column(std::move(page));
        });
    }

    // ── sensors ─────────────────────────────────────────────────────────

    static Node sensors(const Model& m, float w, float tall) {
        return paged(m, w, tall, [&](float iw) {
            const Theme& t = th();
            const Hues hue = hues(t);
            const Snapshot& s = m.snap;
            const Sensor* top = nullptr;
            for (const auto& x : s.sensors) if (x.temp_c > 0 && (!top || model::sensor_heat(x) > model::sensor_heat(*top))) top = &x;
            const Tone warmth = load_tone(t, hue.rx, top ? model::sensor_heat(*top) : 0.0f);
            std::vector<Node> page;

            std::vector<const Sensor*> hot;
            for (const auto& x : s.sensors) if (x.temp_c > 0) hot.push_back(&x);
            std::stable_sort(hot.begin(), hot.end(), [](auto* a, auto* b) { return model::sensor_heat(*a) > model::sensor_heat(*b); });
            const float name_w = std::min(200.0f, inside_of(iw, s.battery.present ? 2 : 1) * 0.42f);
            std::vector<Node> temps;
            for (std::size_t i = 0; i < hot.size() && i < 24; ++i) {
                const float share = model::sensor_heat(*hot[i]);
                temps.push_back(level(model::sensor_name(*hot[i]), share, degrees(hot[i]->temp_c), load_tone(t, hue.rx, share), name_w, 56));
            }
            if (temps.empty()) temps.push_back(none("No temperature sensors readable"));
            float below = card_extra() + (kFact + 2) * static_cast<float>(temps.size()) - 2;
            Node heat = card("Temperatures", hue.tx, hot.size() > 24 ? all_chip(All::Sensors, hot.size()) : aside("bars end at each sensor's limit"), column(std::move(temps), 2));

            if (const Battery& b = s.battery; b.present) {
                const auto f = static_cast<float>(b.percent) / 100.0f;
                const Tone tone = b.percent <= 10 && !b.on_mains() ? t.danger : hue.gpu;
                std::vector<Node> x = list(meter(t, f, {.height = to_px(12), .tone = tone, .glow = false, .ramp = {}}), fact("State", power_state(b)));
                if (b.minutes_left > 0) x.push_back(fact(b.charging ? "Full in" : "Empty in", ui::fmt::minutes_text(b.minutes_left)));
                else if (b.on_mains() && !b.charging && b.percent < 100) x.push_back(fact("Charging", "held at " + std::to_string(b.percent) + "%"));
                if (!b.plug.empty() && b.plug != "AC") x.push_back(fact("Power source", b.plug));
                if (b.capacity_pct > 0) x.push_back(fact("Maximum capacity", std::to_string(b.capacity_pct) + "%", warn(b.capacity_pct < 80)));
                if (!b.health.empty()) x.push_back(fact("Condition", b.health));
                if (b.cycles > 0) x.push_back(fact("Charge cycles", std::to_string(b.cycles)));
                if (b.voltage_v > 0) x.push_back(fact("Voltage", ui::fmt::fixed2(b.voltage_v) + " V"));
                // a held battery still trickles a few mA either way: not worth a line
                if (const double flow = b.voltage_v * b.current_ma / 1000.0; std::abs(flow) >= 0.5) x.push_back(fact(flow < 0 ? "Draining at" : "Charging at", watts(std::abs(flow))));
                if (b.temp_c > 0) x.push_back(fact("Temperature", degrees(b.temp_c), warn(b.temp_c > 45)));
                if (!b.tech.empty()) x.push_back(fact("Type", b.tech));
                below = std::max(below, card_extra() + 12 + kFact * static_cast<float>(x.size() - 1));
                page.push_back(abreast(iw, list(std::move(heat), card("Battery", hue.gpu, aside(std::to_string(b.percent) + "%"), column(std::move(x), 0)))));
            } else page.push_back(std::move(heat));

            std::vector<Node> draw;
            if (s.cpu.package_w > 0) draw.push_back(fact("Processor", watts(s.cpu.package_w) + (s.cpu.package_limit_w > 0 ? " of " + watts(s.cpu.package_limit_w) : "")));
            for (const auto& g : s.gpus) if (g.power_w > 0) draw.push_back(fact(g.name, watts(g.power_w) + (g.power_limit_w > 0 ? " of " + watts(g.power_limit_w) : "")));
            for (const auto& g : s.gpus) if (g.fan_pct >= 0) draw.push_back(fact(g.name + " fan", std::to_string(g.fan_pct) + "%"));
            const float power = draw.empty() ? 0.0f : card_extra() + kFact * static_cast<float>(draw.size());
            if (!draw.empty()) page.push_back(card("Power and fans", hue.tx, nothing(), column(std::move(draw), 0)));

            // the chart goes above all that, in the room it leaves
            if (top) {
                const float tall_ = power > 0 ? chart_filling(tall, {kHero, card_extra(), below, power}) : chart_filling(tall, {kHero, card_extra(), below});
                page.insert(page.begin(), card("Heat over time", hue.tx, aside("the hottest sensor"), level_chart("heat", {Curve{m.heat.v, warmth}}, tall_, 120, &as_degrees)));
            }
            std::vector<Figure> side;
            if (s.cpu.package_w > 0) side.push_back({"Processor power", watts(s.cpu.package_w)});
            if (s.battery.present) side.push_back({"Battery", std::to_string(s.battery.percent) + "%"});
            page.insert(page.begin(), hero(iw, "Hottest part", top ? degrees(top->temp_c) : "\u2013", top ? model::sensor_name(*top) : "", warmth, model::read_sensors(s), std::move(side)));
            return column(std::move(page));
        });
    }

    // ── users ───────────────────────────────────────────────────────────

    /// Given the width, what someone runs stands beside who they are.
    static bool two_abreast(float w) { return w > 700; }
    /// `busiest` is how many of their processes to list, `w` the room inside the card.
    static Node user_detail(const Model& m, const ui::UserStat& u, int busiest, float w) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const bool beside = two_abreast(w);
        const float half = beside ? share(w, 2, 32) : w;
        std::vector<Node> b, right;
        b.push_back(figures({Figure{"CPU", ui::fmt::core_pct(u.cpu)}, Figure{"Memory", humanize_bytes(u.rss)}, Figure{"Processes", std::to_string(u.procs)}}, half));
        b.push_back(figures({Figure{"Threads", std::to_string(u.threads)}, Figure{"Running", std::to_string(u.running)}, Figure{"Stuck", std::to_string(u.dstate + u.zombies), warn(u.dstate + u.zombies > 0)}}, half));
        std::vector<Node> f = list(fact(os::kWindows ? "Read and written" : "Disk read, written", humanize_rate(ByteRate{u.io_read}) + ", " + humanize_rate(ByteRate{u.io_write})));
        f.push_back(fact("Home folder uses", u.disk_known ? (u.disk_partial ? "at least " : "") + humanize_bytes(u.disk_bytes) + (u.disk_quota ? " of " + humanize_bytes(u.disk_quota) : "") : "still measuring",
                         warn(u.disk_quota && u.disk_bytes > u.disk_quota / 10 * 9)));
        if (u.has_account) {
            if (!u.gecos.empty()) f.push_back(fact("Name", u.gecos));
            if (!os::kWindows) f.push_back(fact("User id", std::to_string(u.uid)));
            if (!u.home.empty()) f.push_back(fact("Home", u.home));
            if (!u.shell.empty()) f.push_back(fact("Shell", u.shell));
        }
        b.push_back(column(std::move(f), 0));

        std::vector<Node> in;
        for (const auto& l : m.snap.sessions) {
            if (l.user != u.user) continue;
            in.push_back(fact(l.tty.empty() ? (l.type.empty() ? "session" : l.type) : l.tty, l.remote.empty() ? "at this machine" : "from " + l.remote));
        }
        if (!in.empty()) { b.push_back(subhead("Logged in")); b.push_back(column(std::move(in), 0)); }

        std::vector<ProcInfo> own;
        for (const auto& p : m.snap.procs) if ((p.user.empty() ? "?" : p.user) == u.user) own.push_back(p);
        std::vector<Node>& to = beside ? right : b;
        to.push_back(subhead("Busiest"));
        to.push_back(ranking(heaviest(own, By::Cpu, busiest, hue), "top", pick_pid()));
        if (beside) {
            Node both = (h(node(cell(column(std::move(b), 8), half)), node(cell(column(std::move(right), 8), half))) | gap(32) | width(pct(100)) | shrink(0)).build();
            b = list(std::move(both));
        }

        std::vector<Node> acts = list(all_chip(All::User, own.size(), true, 0, u.user), action(w > 420 ? "Filter the table" : "Filter", ButtonVariant::secondary, change([who = u.user](Model& x) { set_filter(x, "user:" + who); go(x, Page::Processes); })), spacer().build());
        // ending everything the system runs is never a recovery
        if (!u.system && u.user != "?" && u.user != "root" && u.user != os::kSuperUser)
            acts.push_back(action(os::kWindows ? "Close all" : "End all", ButtonVariant::danger, change([who = u.user](Model& x) {
                arm(x, 0, "everything " + who + " is running", SIGTERM, ui::plan_by_user(x.snap.procs, who, self_pid()));
            })));
        b.push_back((h(std::move(acts)) | gap(8) | width(pct(100)) | margin(6, 0, 0, 0)).build());
        return card(u.user, hue.cpu, aside(u.system ? "system account" : u.sessions ? model::readings_detail::plural(static_cast<std::uint64_t>(u.sessions), "session", "sessions") : ""), column(std::move(b), 8));
    }

    static Node users(const Model& m, float w, float tall) {
        return paged(m, w, tall, [&](float iw) {
            const Theme& t = th();
            const Hues hue = hues(t);
            const Snapshot& s = m.snap;
            const auto all = ui::user_stats(s.procs, s.mem.total.value, m.user_sort, &s.accounts, &s.sessions, true, ui::home_fs_size(s.disks, s.accounts));
            if (all.empty()) return column(list(card("Users", hue.cpu, nothing(), none("Looking\u2026"))));
            const ui::UserStat* sel = &all.front();
            for (const auto& u : all) if (u.user == m.user) { sel = &u; break; }

            struct By_ { const char* name; ui::UserSort by; };
            std::vector<Node> chips;
            for (const By_ c : {By_{"CPU", ui::UserSort::Cpu}, By_{"Memory", ui::UserSort::Mem}, By_{"Processes", ui::UserSort::Procs}, By_{"Disk", ui::UserSort::Disk}})
                chips.push_back(chip(c.name, m.user_sort == c.by, change([by = c.by](Model& x) { x.user_sort = by; })));

            if (all.size() > 24) chips.push_back(all_chip(All::Users, all.size()));
            // a handful of people need no column of their own
            const bool few = all.size() <= 5, stacked = iw < 760 || few;
            const float lw = stacked ? iw : std::floor(iw * 0.55f), rw = stacked ? iw : iw - lw - kGap, inside = lw - card_sides();
            const bool bars = inside > 430, homes = inside > 340;
            const double cores = 100.0 * std::max(1, s.cpu.logical);
            const auto line = [&](Node name, Node bar, std::string cpu_, std::string mem, std::string procs, std::string disk, Tone ink) {
                std::vector<Node> c = list(filling(std::move(name)));
                if (bars) c.push_back((v(node(std::move(bar))) | width(70) | shrink(0)).build());
                c.push_back(num_cell(std::move(cpu_), 56, ink));
                c.push_back(num_cell(std::move(mem), 60, ink));
                c.push_back(num_cell(std::move(procs), 52, ink));
                if (homes) c.push_back(num_cell(std::move(disk), 64, ink));
                return c;
            };
            std::vector<Node> rows = list((h(line(txt("User", Tier::fine, t.text_disabled), nothing(), "CPU", "Memory", "Procs", "Home", t.text_disabled)) | gap(10) | align(Align::center) | height(24) | pad(0, 8) | width(pct(100))).build());
            for (std::size_t i = 0; i < all.size() && i < 24; ++i) {
                const ui::UserStat& u = all[i];
                const auto share = static_cast<float>(u.cpu / cores);
                rows.push_back(press_row(line(txt(u.user, Tier::small, u.system ? t.text_secondary : t.text_primary, !u.system), meter(t, share, {.height = to_px(5), .tone = load_tone(t, hue.cpu, share), .glow = false, .ramp = {}}),
                                              ui::fmt::core_pct(u.cpu), humanize_bytes(u.rss), std::to_string(u.procs), u.disk_known ? humanize_bytes(u.disk_bytes) : "\u2013", t.text_primary),
                                         "user", i, change([who = u.user](Model& x) { x.user = who; }), &u == sel));
            }
            const float above = few ? card_extra() + 24 + kRow * static_cast<float>(all.size()) + kGap : 0.0f;
            const int busiest = std::clamp(static_cast<int>((tall - above - (two_abreast(rw - card_sides()) ? 150.0f : 490.0f)) / kRow), 5, 28);
            Node who = card(inside > 520 ? "Who is using this machine" : "Users", hue.cpu, (h(std::move(chips)) | gap(6) | shrink(0)).build(), column(std::move(rows), 0));
            Node one = user_detail(m, *sel, busiest, rw - card_sides());
            if (stacked) return column(list(std::move(who), std::move(one)));
            return (h(node(cell(std::move(who), lw)), node(cell(std::move(one), rw)))
                    | gap(kGap) | width(pct(100)) | min_size(0, tall - 2) | shrink(0)).build();
        });
    }
};

}  // namespace

Node subject_page(const App::Model& m, float w, float tall) {
    switch (m.page) {
        case Page::Cpu:      return Subjects::cpu(m, w, tall);
        case Page::Memory:   return Subjects::memory(m, w, tall);
        case Page::Disks:    return Subjects::disks(m, w, tall);
        case Page::Network:  return Subjects::network(m, w, tall);
        case Page::Graphics: return Subjects::graphics(m, w, tall);
        case Page::Sensors:  return Subjects::sensors(m, w, tall);
        case Page::Users:    return Subjects::users(m, w, tall);
        default:             return nothing();
    }
}

}  // namespace rockbottom::gui
