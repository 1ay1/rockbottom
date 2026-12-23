// gui/about.cpp — see about.hpp.

#include "about.hpp"
#include "kit.hpp"
#include "widgets/logo.hpp"

#include "core/version.hpp"

#include <array>
#include <cmath>
#include <memory>

namespace rockbottom::gui {

namespace {

constexpr const char* kHome = "https://github.com/1ay1/rockbottom";

/// Everything the scene is drawn from; `t` seconds in.
struct Scene {
    float t = 0, unit = 1;
    Tone  from{}, to{}, third{}, ink{}, ground{};
    bool  dark = true;
    std::vector<float> load;   // the last minute, 0..1
};

/// A number in 0..1 that is always the same for the same `n`.
float chance(std::uint32_t n) {
    n = (n ^ 61u) ^ (n >> 16u);
    n *= 9u;
    n ^= n >> 4u;
    n *= 0x27d4eb2du;
    n ^= n >> 15u;
    return static_cast<float>(n & 0xffffu) / 65535.0f;
}
float smooth(float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3 - 2 * x); }

/// When each pixel of the art lets go, and how long it falls.
constexpr float kLetGo = 0.25f, kFall = 0.46f, kPerColumn = 0.015f;
float lets_go(std::size_t col, std::size_t line) {
    return kLetGo + static_cast<float>(col) * kPerColumn + static_cast<float>(4 - line) * 0.055f + 0.09f * chance(static_cast<std::uint32_t>(col * 7 + line));
}
/// How far above its place it is, 1 being where it started, `s` falls after
/// letting go: down like a stone, then two small bounces.
float above(float s) {
    if (s <= 0) return 1;
    if (s < 1) return 1 - s * s;
    const auto hop = [](float p, float high) { return high * 4 * p * (1 - p); };
    if (s < 1.45f) return hop((s - 1) / 0.45f, 0.075f);
    if (s < 1.70f) return hop((s - 1.45f) / 0.25f, 0.020f);
    return 0;
}

/// A light that fades out softly. A radial gradient runs straight from its
/// first stop to its last, which shows as a rim where it ends, so this is three,
/// one in another: steep in the middle, almost flat at the edge.
void soft_light(DrawList& dl, Vec2 at, float r, Tone c, float much) {
    struct Cone { float wide, part; };
    for (const Cone k : {Cone{1.40f, 0.52f}, Cone{0.90f, 0.46f}, Cone{0.45f, 0.24f}}) {
        Fill g;
        g.kind = FillKind::radial_gradient;
        g.stops[0] = {0.0f, c.fade(much * k.part)};
        g.stops[1] = {1.0f, c.fade(0.0f)};
        g.stop_count = 2;
        g.from = {0.5f, 0.5f};
        g.radius = 0.5f;
        const float wide = r * k.wide;
        dl.fill_gradient(Rect::centered(at, Vec2{wide * 2, wide * 2}), g, Corners{wide});
    }
}

void paint_scene(DrawList& dl, const Rect& f, const void* user) {
    const Scene& s = *static_cast<const Scene*>(user);
    const float dpi = telemetry_detail::dpi_of(dl) * s.unit, x0 = f.origin.x, y0 = f.origin.y, W = f.size.x, H = f.size.y;
    // time for whatever drifts: it slows to a stop with the scene
    const float left = std::max(0.0f, kAboutRuns - s.t), drift = s.t < kAboutRuns - 4 ? s.t : kAboutRuns - 4 + (4 * 4 - left * left) / 8.0f;
    const float floor = std::round(y0 + H * 0.74f);

    // the sky: two lights and a third, wandering
    const float glow = s.dark ? 1.0f : 0.65f;
    soft_light(dl, {x0 + W * (0.24f + 0.07f * std::sin(drift * 0.50f)), y0 + H * (0.10f + 0.08f * std::cos(drift * 0.41f))}, W * 0.40f, s.from, 0.25f * glow);
    soft_light(dl, {x0 + W * (0.78f + 0.08f * std::cos(drift * 0.37f)), y0 + H * (0.22f + 0.10f * std::sin(drift * 0.53f))}, W * 0.36f, s.to, 0.20f * glow);
    soft_light(dl, {x0 + W * (0.52f + 0.16f * std::sin(drift * 0.29f + 2)), y0 + H * 0.02f}, W * 0.26f, s.third, 0.10f * glow);

    if (s.dark)
        for (std::uint32_t i = 0; i < 64; ++i) {
            const float twinkle = 0.5f + 0.5f * std::sin(drift * (0.8f + 1.6f * chance(i + 900)) + 6.28f * chance(i + 300));
            dl.circle({x0 + W * chance(i), y0 + H * 0.68f * chance(i + 100)}, (0.5f + 0.7f * chance(i + 500)) * dpi, s.ink.fade((0.10f + 0.40f * twinkle) * smooth(s.t * 1.5f)));
        }

    // this machine's last minute, as the range behind
    if (s.load.size() > 1) {
        const float each = W / static_cast<float>(s.load.size());
        for (std::size_t i = 0; i < s.load.size(); ++i) {
            const float grown = smooth((s.t - 0.15f - 0.6f * static_cast<float>(i) / static_cast<float>(s.load.size())) / 0.9f);
            const float h = std::round((0.05f + 0.95f * std::clamp(s.load[i], 0.0f, 1.0f)) * H * 0.46f * grown);
            const float a = std::round(x0 + static_cast<float>(i) * each), b = std::round(x0 + static_cast<float>(i + 1) * each) - std::max(1.0f, std::round(dpi));
            if (h < 1 || b <= a) continue;
            const Tone c = mix(s.from, s.to, static_cast<float>(i) / static_cast<float>(s.load.size() - 1));
            dl.quad({a, floor - h}, {b, floor - h}, {b, floor}, {a, floor}, c.fade(s.dark ? 0.34f : 0.28f), c.fade(0.04f), {0, floor - h}, {0, floor});
        }
    }

    // the floor, which lights up as the letters land on it
    const float landed = kLetGo + 0.5f * static_cast<float>(brand::kWordmarkCells) * kPerColumn + kFall, hit = std::exp(-std::max(0.0f, s.t - landed) * 2.6f) * smooth((s.t - landed + 0.25f) / 0.25f);
    const float mid = x0 + W * 0.5f, thick = std::max(1.0f, std::round(1.25f * dpi));
    soft_light(dl, {mid, floor}, W * 0.30f, mix(s.from, s.to, 0.5f), (0.14f + 0.30f * hit) * glow);
    const Tone line = mix(mix(s.from, s.to, 0.5f), s.ink, 0.35f + 0.4f * hit);
    for (const float side : {-1.0f, 1.0f}) {
        const float end = mid + side * W * 0.46f, a = std::min(mid, end), b = std::max(mid, end);
        dl.quad({a, floor}, {b, floor}, {b, floor + thick}, {a, floor + thick}, line.fade(0.85f), line.fade(0.001f), {mid, 0}, {end, 0});
    }

    // the wordmark, on whole pixels, falling into place
    const float u = std::max(2.0f, std::floor(W * 0.80f / static_cast<float>(brand::kWordmarkCells))), seam = u >= 6 * dpi ? std::max(1.0f, std::round(0.6f * dpi)) : 0.0f;
    const float left_edge = std::round(mid - u * static_cast<float>(brand::kWordmarkCells) * 0.5f), fall = floor - y0 + 5 * u;
    const float shine = s.t < 1.7f ? -100.0f : std::fmod((drift - 1.7f) * 22.0f, 110.0f) - 12.0f;
    for (std::size_t r = 0; r < brand::kWordmark.size(); ++r) {
        const auto row = brand::cells(brand::kWordmark[r]);
        for (std::size_t c = 0; c < row.size(); ++c) {
            const auto pixel = [&](std::size_t half) {
                const std::size_t ln = r * 2 + half;
                const float since = s.t - lets_go(c, ln), up = above(since / kFall);
                if (since <= 0) return;
                const float x = left_edge + static_cast<float>(c) * u, rest = floor - static_cast<float>(5 - ln) * u, y = std::round(rest - up * fall);
                const float lit = std::exp(-std::pow((static_cast<float>(c) + static_cast<float>(ln) * 0.8f - shine) / 3.2f, 2.0f));
                const Tone base = mix(s.from, s.to, static_cast<float>(c) / static_cast<float>(brand::kWordmarkCells - 1));
                const Tone tone = mix(base, s.dark ? colors::white : s.from, std::clamp((s.dark ? 0.20f : 0.0f) * (1 - static_cast<float>(ln) / 4) + 0.75f * lit, 0.0f, 1.0f));
                if (since < kFall) {   // a streak where it has just been
                    const float tail = u * (1 + 5 * since / kFall), top = std::max(y0, y - tail);
                    dl.quad({x, top}, {x + u - seam, top}, {x + u - seam, y}, {x, y}, base.fade(0.001f), base.fade(0.42f), {0, y - tail}, {0, y});
                }
                dl.fill_rect(Rect{x, y, u - seam, u - seam}, tone, Corners{std::min(u * 0.14f, 2.5f * dpi)});
                // and its reflection, fainter the deeper
                const float under = floor + thick + (floor - y - u) * 0.92f, fade = 0.26f * (1 - (under - floor) / (5.4f * u));
                if (fade > 0.01f && up < 0.3f && under + u * 0.92f < y0 + H) dl.fill_rect(Rect{x, std::round(under), u - seam, std::round(u * 0.92f - seam)}, tone.fade(fade));
            };
            if (row[c].upper || row[c].eighths == 8) pixel(0);
            if (!row[c].upper && row[c].eighths >= 4) pixel(1);
        }
    }

    // dust, where they hit
    for (std::uint32_t i = 0; i < 70; ++i) {
        const auto col = static_cast<std::size_t>(chance(i + 40) * static_cast<float>(brand::kWordmarkCells - 1));
        const float age = s.t - lets_go(col, 4) - kFall;
        if (age <= 0 || age > 0.9f) continue;
        const float vx = (chance(i + 70) - 0.5f) * 90 * dpi, vy = (40 + 95 * chance(i + 130)) * dpi, y = floor - (vy * age - 150 * dpi * age * age);
        if (y > floor) continue;
        dl.circle({left_edge + static_cast<float>(col) * u + vx * age, y}, (0.7f + 1.0f * chance(i + 210)) * dpi, mix(s.from, s.to, static_cast<float>(col) / 40.0f).fade(0.9f * (1 - age / 0.9f)));
    }
}

struct About : Kit {
    /// For a bug report: the name people use, and the kernel's.
    static std::string system_name(const Snapshot& s) { return s.system.empty() ? s.kernel : s.system + " (" + s.kernel + ")"; }

    static std::string details(const Model& m) {
        const Snapshot& s = m.snap;
        return std::string(kVersionLine) + "\n" + system_name(s) + "\n" + s.cpu.model + ", " + std::to_string(s.cpu.logical) + " cores\n" + humanize_bytes(s.mem.total) + " memory\n"
             + (s.gpus.empty() ? "" : s.gpus.front().name + " graphics\n");
    }

    static Node link(const char* name, const char* copy, const char* url) {
        // without a browser to hand it to, the address itself
        if (!g_desk.browse) return deed(copy, nullptr, ButtonVariant::secondary, Copy{url, "the link"});
        return deed(name, nullptr, ButtonVariant::secondary, change([url](Model&) { g_desk.browse(url); }));
    }

    static Node draw(const Model& m) {
        const Snapshot& s = m.snap;
        const float width_ = std::min(640.0f, window().x - 24);
        const bool two = width_ > 480;
        const float high = std::floor(width_ * 0.40f);
        const Shrunk fit(high + (two ? 262.0f : 320.0f));
        const Theme& t = th();
        const Hues hue = hues(t);
        const float w = std::min(640.0f, window().x - 24), iw = w - 28;

        auto scene = std::make_shared<Scene>();
        scene->t = m.about_t;
        scene->unit = g_unit;
        scene->dark = worn().dark();
        const Tone ground = mix(t.background, scene->dark ? colors::black : colors::white, scene->dark ? 0.35f : 0.5f);
        scene->ground = ground;
        scene->from = legible(hue.mem, ground, 3.0f);
        scene->to = legible(hue.cpu, ground, 3.0f);
        scene->third = hue.tx;
        scene->ink = t.text_primary;
        const auto past = ring_values(s.cpu.total_history, s.cpu.total_hist_len);
        // a minute wide however short the history is; what isn't known lies flat
        const std::size_t known = std::min<std::size_t>(past.size(), 60);
        scene->load.assign(60 - known, 0.0f);
        scene->load.insert(scene->load.end(), past.end() - static_cast<std::ptrdiff_t>(known), past.end());
        Node stage = (z(telemetry_detail::fill_canvas<Scene>(&paint_scene, scene)) | size(iw, high) | shrink(0) | clip | radius(t.rounded(3)) | bg(ground) | border(t.stroke(1), mix(t.border, hue.mem, 0.35f))
                      | pointer_cursor | tooltip("Again", "Space") | label("rockbottom") | id_of("about-scene") | on_click(change([](Model& x) { x.about_t = 0; }))).build();

        const ProcInfo* self = find(m, self_pid());
        std::vector<Node> machine = list(subhead("This machine"), fact("Processor", s.cpu.model.empty() ? "\u2013" : ui::fmt::short_model(s.cpu.model)), fact("Cores", std::to_string(s.cpu.logical)), fact("Memory", humanize_bytes(s.mem.total)),
                                         fact("System", s.system.empty() ? s.kernel : s.system), fact("Awake for", ui::fmt::age(s.uptime_sec)));
        std::vector<Node> program = list(subhead("This program"), fact("Version", kVersion), fact("Uses right now", self ? ui::fmt::fixed1(self->cpu) + "% of one core" : "\u2013"), fact("And memory", self ? humanize_bytes(self->footprint.value ? self->footprint : self->rss) : "\u2013"),
                                         fact("Themes", std::to_string(all_looks().size())), fact("Made by", "Ayush Bhat, MIT License"));
        std::vector<Node> b = list(std::move(stage),
                                   (h(node(txt(std::string(brand::pitch(m.have ? static_cast<int>(model::read_all(s).level) : 0)), Tier::large, t.text_primary, true))) | justify(Justify::center) | width(pct(100)) | pad(2, 0, 0, 0)).build(),
                                   (v(node(abreast(iw - 12, list(column(std::move(machine), 0), column(std::move(program), 0)), 200, 32))) | pad(0, 6) | width(pct(100)) | shrink(0)).build());
        std::vector<Node> acts = list(link("GitHub", two ? "Copy GitHub link" : "GitHub link", kHome), link(two ? "Report a problem" : "Report", two ? "Copy issues link" : "Issues link", "https://github.com/1ay1/rockbottom/issues/new"));
        if (two) acts.push_back(deed("Copy details", nullptr, ButtonVariant::secondary, Copy{details(m), "the details"}));
        acts.push_back(filling(m.toast.empty() ? nothing() : txt(m.toast, Tier::small, t.text_secondary)));
        acts.push_back(deed("Close", two ? "Esc" : nullptr, ButtonVariant::primary, change([](Model& x) { x.about = false; })));
        b.push_back((h(std::move(acts)) | gap(8) | align(Align::center) | pad(2, 6, 4, 6) | width(pct(100)) | shrink(0)).build());
        return sheet(column(std::move(b), 12), 640, 14);
    }
};

}  // namespace

Node about(const App::Model& m) { return About::draw(m); }

}  // namespace rockbottom::gui
