#pragma once
// gui/widgets/tree.hpp — the process tree's drawing.
//
// The lines are a flow: each is as thick and as bright as the CPU used by all
// that hangs from it, so the busiest process is found by following the
// brightest line, however deep it sits and however idle its parents are. The
// way from the root to the row pointed at (or chosen) is lit up over that.
//
// A row draws its own piece of every line that crosses it, edge to edge, so
// the pieces meet and only the rows in sight cost anything. All of it lies on
// whole pixels: a line is as sharp as text, and a bend leaves it without a step.

#include "../../model/proc_order.hpp"
#include "basics.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace rockbottom::gui {

namespace tree_detail {

inline constexpr float kNode = 20, kLane = 18, kLeast = 7;   // the room of a node; from one level to the next, at most and at least

/// A piece of a line: whether it is there, the CPU% behind it, and whether it
/// is on the way to the row looked at.
struct Piece { bool on = false, lit = false; float flow = 0; };
struct Lane { Piece top, bottom; };

struct Paint {
    std::vector<Lane> lanes;    // by level; the last but one bends to the node, the last starts under it
    Piece bend;
    bool  parent = false, folded = false, chosen = false, faint = false;
    float lane = kLane, unit = 1;
    Tone  quiet{}, lit{}, ground{}, state{};
    Tone  calm{}, warm{}, hot{};
    [[nodiscard]] float weight(float flow) const { return std::sqrt(std::clamp(flow / 100.0f, 0.0f, 1.0f)); }
    [[nodiscard]] Tone tone(float flow) const {
        if (flow < 0.5f) return quiet;
        const Tone busy = flow < 75 ? calm : mix(warm, hot, std::clamp((flow - 90) / 110, 0.0f, 1.0f));
        return mix(quiet, busy, 0.30f + 0.70f * weight(flow));
    }
};

inline void paint(DrawList& dl, const Rect& f, const void* user) {
    const auto& p = *static_cast<const Paint*>(user);
    const float u = telemetry_detail::dpi_of(dl) * p.unit, top = std::round(f.origin.y), foot = std::round(f.origin.y + f.size.y), cy = std::round((top + foot) * 0.5f);
    const auto at = [&](std::size_t level) { return std::round(f.origin.x + (static_cast<float>(level) * p.lane + kNode * 0.5f) * u); };
    const auto wide = [&](const Piece& s) { return std::max(1.0f, std::round((1.0f + 1.9f * p.weight(s.flow) + (s.lit ? 0.6f : 0.0f)) * u)); };
    const auto ink = [&](const Piece& s) { return s.lit ? mix(p.lit, p.tone(s.flow), 0.25f) : p.tone(s.flow); };
    const auto edge = [](float mid, float w) { return mid - std::floor(w * 0.5f); };   // where a line around `mid` begins
    const auto down = [&](float x, float a, float b, const Piece& s) {
        if (s.on && b > a) dl.fill_rect(Rect{edge(x, wide(s)), a, wide(s), b - a}, ink(s));
    };
    const std::size_t level = p.lanes.empty() ? 0 : p.lanes.size() - 1;
    const bool busy = p.bend.flow > 8;
    const float x = at(level), r_node = (p.parent ? 6.5f : busy ? 3.5f : 2.75f) * u;
    // the node sits on the middle of its lines, which an odd width puts between pixels
    const auto middle = [&](float mid, const Piece& s) { return edge(mid, wide(s)) + wide(s) * 0.5f; };
    const Vec2 c{middle(x, p.parent && p.lanes.back().bottom.on ? p.lanes.back().bottom : p.bend), middle(cy, p.bend)};
    if (busy && !p.parent) dl.circle(c, r_node + 3 * u, mix(p.ground, p.tone(p.bend.flow), 0.26f));
    for (std::size_t k = 0; k + 1 < p.lanes.size(); ++k) {
        const float lx = at(k);
        const Lane& l = p.lanes[k];
        if (k + 2 < p.lanes.size()) {
            down(lx, top, cy, l.top);
            down(lx, cy, foot, l.bottom);
            continue;
        }
        // the last one rounds the corner to the node
        const float w = wide(p.bend), left = edge(lx, w), low = edge(cy, w) + w, end = x - r_node + (p.parent ? 1.0f * u : 0.0f);
        const float r = std::min(std::round(7 * u + w * 0.5f), std::max(w, std::floor(end - left))), turn = low - r;   // `r` to its outer side
        const auto bend = [&] {
            // in short straights: arc() would cut a thick line's outer half off
            static constexpr int kSteps = 6;
            Vec2 from{left + w * 0.5f, turn};
            for (int i = 1; i <= kSteps; ++i) {
                const float a = num::pi * 0.5f * static_cast<float>(i) / kSteps;
                const Vec2 to{left + r - (r - w * 0.5f) * std::cos(a), turn + (r - w * 0.5f) * std::sin(a)};
                dl.line(from, to, w, ink(p.bend));
                from = to;
            }
            if (end > left + r) dl.fill_rect(Rect{left + r, low - w, end - left - r, w}, ink(p.bend));
        };
        // over the line it leaves if it carries more than what goes on, else under
        const bool over = p.bend.lit || (!l.bottom.lit && p.bend.flow >= l.bottom.flow);
        if (!over) bend();
        down(lx, top, turn, l.top);
        down(lx, turn, foot, l.bottom);
        if (over) bend();
    }
    if (!p.parent) {
        dl.circle(c, r_node, busy ? p.tone(p.bend.flow) : p.faint ? p.quiet : p.state);
        if (p.chosen) dl.ring(c, r_node + 3 * u, 1.25f * u, p.lit);
        return;
    }
    down(x, std::round(cy + r_node - u), foot, p.lanes.back().bottom);
    const Tone rim = p.chosen || p.bend.lit ? mix(p.lit, p.tone(p.bend.flow), 0.25f) : mix(p.tone(p.bend.flow), p.lit, 0.15f);
    // folded it is solid, for there is something in it
    dl.circle(c, r_node, p.folded ? rim : p.ground);
    dl.ring(c, r_node - 0.6f * u, 1.25f * u, rim);
    const Tone sign = p.folded ? p.ground : rim;
    const float a = 2.6f * u, b = 1.5f * u, w = 1.4f * u;
    if (p.folded) { dl.line({c.x - b * 0.6f, c.y - a}, {c.x + b, c.y}, w, sign); dl.line({c.x + b, c.y}, {c.x - b * 0.6f, c.y + a}, w, sign); }
    else { dl.line({c.x - a, c.y - b * 0.6f}, {c.x, c.y + b}, w, sign); dl.line({c.x, c.y + b}, {c.x + a, c.y - b * 0.6f}, w, sign); }
}

/// How much of the machine a branch uses: its own part solid, its children's
/// lighter, on one scale for the whole tree. An idle one draws nothing, not
/// even the track, so that the busy ones stand out.
struct Share { float own = 0, all = 0; Tone tone{}, track{}; float unit = 1; };
inline void paint_share(DrawList& dl, const Rect& f, const void* user) {
    const auto& s = *static_cast<const Share*>(user);
    if (s.all <= 0.004f) return;
    const float u = telemetry_detail::dpi_of(dl) * s.unit, h = std::round(5 * u), y = std::round(f.origin.y + (f.size.y - h) * 0.5f), w = f.size.x;
    dl.fill_rect(Rect{f.origin.x, y, w, h}, s.track, Corners{h * 0.5f});
    const auto bar = [&](float part, Tone c) { if (part > 0.004f) dl.fill_rect(Rect{f.origin.x, y, std::max(h, w * std::min(part, 1.0f)), h}, c, Corners{h * 0.5f}); };
    bar(s.all, mix(s.track, s.tone, 0.45f));
    bar(s.own, s.tone);
}

}  // namespace tree_detail

/// The lines of a whole tree, worked out once a drawing for the rows in sight.
class Rails {
public:
    /// `looked`: the row pointed at or chosen, -1 for none. `room`: what the
    /// deepest row may take of its name's width.
    Rails(const ui::OrderedProcs& rows, int first, int last, int looked, float room) : rows_(rows), first_(first) {
        const int n = static_cast<int>(rows.procs.size());
        int deepest = 0;
        for (const int d : rows.depth) deepest = std::max(deepest, d);
        lane_ = std::clamp((room - tree_detail::kNode) / static_cast<float>(std::max(1, deepest)), tree_detail::kLeast, tree_detail::kLane);

        // the way there: for each level, the row of the ancestor on it
        std::vector<int> way;
        if (looked >= 0 && looked < n) {
            way.assign(static_cast<std::size_t>(depth(looked)) + 1, looked);
            for (int i = looked, want = depth(looked) - 1; i >= 0 && want >= 0; --i)
                if (depth(i) == want) way[static_cast<std::size_t>(want--)] = i;
        }
        const auto on_way = [&](std::size_t level, int row) { return level < way.size() && way[level] == row; };
        const auto passes = [&](std::size_t level, int row) { return level + 1 < way.size() && way[level] < row && row < way[level + 1]; };

        // From the last row up: `open[k]` is the line that runs down level k
        // here, and the most any branch still to come on it uses.
        std::vector<tree_detail::Piece> open(static_cast<std::size_t>(deepest) + 2);
        out_.resize(static_cast<std::size_t>(std::max(0, last - first)));
        for (int i = n - 1; i >= first; --i) {
            const auto d = static_cast<std::size_t>(depth(i));
            const auto flow = static_cast<float>(rows.sub_cpu[static_cast<std::size_t>(i)]);
            if (i < last) {
                auto& to = out_[static_cast<std::size_t>(i - first)];
                to.lanes.resize(d + 1);
                for (std::size_t k = 0; k + 1 < d; ++k) {
                    to.lanes[k].top = to.lanes[k].bottom = open[k];
                    to.lanes[k].top.lit = to.lanes[k].bottom.lit = passes(k, i);
                }
                to.bend = {d > 0, on_way(d, i), flow};
                if (d > 0) {
                    to.lanes[d - 1].bottom = open[d - 1];
                    to.lanes[d - 1].bottom.lit = passes(d - 1, i);
                    to.lanes[d - 1].top = {true, passes(d - 1, i) || on_way(d, i), std::max(flow, open[d - 1].on ? open[d - 1].flow : 0.0f)};
                }
                to.lanes[d].bottom = open[d];
                to.lanes[d].bottom.lit = on_way(d, i) && d + 1 < way.size();
            }
            for (std::size_t k = d; k < open.size(); ++k) open[k] = {};
            if (d > 0) open[d - 1] = {true, false, std::max(flow, open[d - 1].on ? open[d - 1].flow : 0.0f)};
        }
    }
    [[nodiscard]] float wide(int row) const { return static_cast<float>(depth(row)) * lane_ + tree_detail::kNode; }

    /// Row `i`'s piece: its lines and its node. Pressing a parent's node sends `fold`.
    template <class M>
    [[nodiscard]] Node row(int i, Tone ground, Tone state, bool chosen, bool faint, M fold) const {
        const Theme& t = th();
        const Hues hue = hues(t);
        const auto at = static_cast<std::size_t>(i);
        auto p = std::make_shared<tree_detail::Paint>(out_[static_cast<std::size_t>(i - first_)]);
        p->parent = rows_.has_kids[at];
        p->folded = rows_.collapsed[at];
        p->chosen = chosen;
        p->faint = faint;
        p->lane = lane_;
        p->unit = g_unit;
        p->quiet = wash(t.text_primary, 0.24f);
        p->lit = t.text_primary;
        p->ground = ground;
        p->state = state;
        p->calm = hue.cpu;
        p->warm = t.warning;
        p->hot = t.danger;
        const float w = wide(i);
        const auto pid = static_cast<std::size_t>(rows_.procs[at]->pid);
        Node lines = (z(telemetry_detail::fill_canvas<tree_detail::Paint>(&tree_detail::paint, p)) | size(w, kRow)).build();
        if (!p->parent) return (v(node(std::move(lines))) | size(w, kRow) | shrink(0)).build();
        return (z(node(std::move(lines)),
                  box() | size(tree_detail::kNode, kRow) | absolute(w - tree_detail::kNode, 0) | radius(t.rounded(5)) | hovered(bg(t.text_primary.fade(0.14f)))
                        | pointer_cursor | label(p->folded ? "Unfold" : "Fold") | id_of("fold", pid) | on_click(std::move(fold)))
                | size(w, kRow) | shrink(0)).build();
    }

private:
    [[nodiscard]] int depth(int i) const { return rows_.depth[static_cast<std::size_t>(i)]; }
    const ui::OrderedProcs& rows_;
    int   first_ = 0;
    float lane_ = tree_detail::kLane;
    std::vector<tree_detail::Paint> out_;
};

/// The BRANCH column: a bar, and the figure where there is more to it than the
/// process itself.
[[nodiscard]] inline Node branch_cell(float own, float all, std::string figure, bool strong, Tone tone, float w) {
    const Theme& t = th();
    auto s = std::make_shared<tree_detail::Share>(tree_detail::Share{own, all, tone, wash(t.text_primary, 0.07f), g_unit});
    return (h(h(node(telemetry_detail::fill_canvas<tree_detail::Share>(&tree_detail::paint_share, s))) | grow(1) | width(0) | height(12), node(num_cell(std::move(figure), 50, strong ? t.text_primary : t.text_disabled, strong)))
            | gap(8) | align(Align::center) | width(w) | shrink(0)).build();
}

}  // namespace rockbottom::gui
