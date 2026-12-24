// gui/about.cpp — see about.hpp.
//
// The scene is this machine: the hills are its cores' load, the newest at the
// horizon and coming closer with every sample, and the sun burns with the total.
// Over them stands the wordmark, in blocks that can be blown apart.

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

/// The land's heights, by row and column: worked out once a sample, for they
/// only move closer until the next.
struct Hills {
    static constexpr int kRows = 30, kCols = 64;
    int rows = kRows, cols = kCols;
    std::vector<float> high;
    [[nodiscard]] float at(int row, int col) const { return high[static_cast<std::size_t>(row * (cols + 1) + col)]; }
};

/// Everything the scene is drawn from; `t` seconds in.
struct Scene {
    float t = 0, drift = 0, unit = 1;
    float step = 0;                         // how far the newest sample has come, 0..1 of the way to the next
    float load = 0;
    Vec2  tilt{};                           // -1..1, toward the pointer
    Tone  from{}, to{}, third{}, ink{}, ground{};
    bool  dark = true, plain = false;       // `plain`: drawn by the CPU, so with less light
    std::shared_ptr<const Hills> hills;
    std::vector<Blast> blasts;              // `at` in shares of the scene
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
/// The nearest colour of whole bytes. Those the renderer looks up; any other
/// costs it three pow()s, and the scene has thousands of shapes.
Tone whole(Tone c) {
    const auto byte = [](float x) { return std::round(std::clamp(x, 0.0f, 1.0f) * 255) / 255.0f; };
    return {byte(c.c0), byte(c.c1), byte(c.c2), c.a};
}

/// `cores`: each oldest first, 0..1. `samples` numbers the newest, so that
/// what is only roughness of the ground moves along with the rest.
std::shared_ptr<const Hills> raise(const std::vector<std::vector<float>>& cores, unsigned samples, bool plain) {
    auto out = std::make_shared<Hills>();
    if (plain) out->rows = 20, out->cols = 40;
    out->high.reserve(static_cast<std::size_t>((out->rows + 1) * (out->cols + 1)));
    for (int i = 0; i <= out->rows; ++i)
        for (int c = 0; c <= out->cols; ++c) {
            const float part = static_cast<float>(c) / static_cast<float>(out->cols), side = std::abs(part * 2 - 1);
            float h = 0.05f * chance(static_cast<std::uint32_t>(c) * 131u + (samples - static_cast<unsigned>(i)) * 977u);
            if (!cores.empty()) {
                const float at = part * static_cast<float>(cores.size() - 1);
                const auto k = static_cast<std::size_t>(at);
                const auto of_core = [&](std::size_t n) {
                    const auto& v = cores[std::min(n, cores.size() - 1)];
                    return static_cast<std::size_t>(i) < v.size() ? std::sqrt(std::clamp(v[v.size() - 1 - static_cast<std::size_t>(i)], 0.0f, 1.0f)) : 0.0f;
                };
                h += of_core(k) + (of_core(k + 1) - of_core(k)) * smooth(at - static_cast<float>(k));
            }
            out->high.push_back(h * (0.40f + 0.60f * smooth(side * 3.2f)));   // lower in the middle, where the way leads
        }
    return out;
}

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
void soft_light(DrawList& dl, Vec2 at, float r, Tone c, float much, bool plain) {
    struct Cone { float wide, part; };
    for (const Cone k : {Cone{1.25f, 0.16f}, Cone{0.80f, 0.26f}, Cone{0.42f, 0.36f}}) {
        if (plain && k.wide != 0.80f) continue;
        Fill g;
        g.kind = FillKind::radial_gradient;
        g.interpolate_srgb = true;   // one colour, fading: nothing to mix with care, at every pixel
        g.stops[0] = {0.0f, c.fade(much * (plain ? 0.50f : k.part))};
        g.stops[1] = {1.0f, c.fade(0.0f)};
        g.stop_count = 2;
        g.from = {0.5f, 0.5f};
        g.radius = 0.5f;
        const float wide = r * k.wide;
        dl.fill_gradient(Rect::centered(at, Vec2{wide * 2, wide * 2}), g, Corners{wide});
    }
}

/// The scene in device pixels, and what its parts share.
struct Painter {
    DrawList& dl;
    const Scene& s;
    float dpi, x0, y0, W, H, mid, horizon;

    Painter(DrawList& d, const Rect& f, const Scene& scene)
        : dl(d), s(scene), dpi(telemetry_detail::dpi_of(d) * scene.unit), x0(f.origin.x), y0(f.origin.y), W(f.size.x), H(f.size.y),
          mid(x0 + W * 0.5f), horizon(std::round(y0 + H * (0.62f - 0.02f * scene.tilt.y))) {}
    [[nodiscard]] Vec2 of(const Blast& b) const { return {x0 + W * b.at.x, y0 + H * b.at.y}; }
    void soft_light(DrawList& d, Vec2 at, float r, Tone c, float much) const { gui::soft_light(d, at, r, c, much, s.plain); }

    void sky() const {
        const float glow = s.dark ? 1.0f : 0.65f;
        soft_light(dl, {x0 + W * (0.20f + 0.07f * std::sin(s.drift * 0.50f)), y0 + H * (0.10f + 0.08f * std::cos(s.drift * 0.41f))}, W * 0.38f, s.from, 0.22f * glow);
        soft_light(dl, {x0 + W * (0.82f + 0.08f * std::cos(s.drift * 0.37f)), y0 + H * (0.20f + 0.10f * std::sin(s.drift * 0.53f))}, W * 0.34f, s.to, 0.20f * glow);
        if (!s.dark) return;
        for (std::uint32_t i = 0; i < 110; ++i) {
            const float near = chance(i + 500), twinkle = 0.5f + 0.5f * std::sin(s.drift * (0.8f + 1.6f * chance(i + 900)) + 6.28f * chance(i + 300));
            const Vec2 at{x0 + W * (chance(i) * 1.06f - 0.03f) - s.tilt.x * (4 + 16 * near) * dpi, y0 + H * 0.60f * chance(i + 100) - s.tilt.y * (2 + 8 * near) * dpi};
            dl.circle(at, (0.45f + 0.8f * near) * dpi, s.ink.fade((0.10f + 0.45f * twinkle) * smooth(s.t * 1.5f)));
        }
        // now and then one falls
        constexpr float kEvery = 4.3f;
        const auto nth = static_cast<std::uint32_t>((s.drift + 1.6f) / kEvery);
        const float p = std::fmod(s.drift + 1.6f, kEvery) / 0.75f;
        if (p < 1) {
            const Vec2 a{x0 + W * (0.05f + 0.6f * chance(nth + 77)), y0 + H * (0.03f + 0.18f * chance(nth + 177))}, way{W * 0.26f, H * 0.17f};
            const Vec2 head = a + way * p;
            for (int k = 0; k < 9; ++k) {
                const float back = static_cast<float>(k) * 0.030f;
                if (p > back) dl.line(a + way * std::max(0.0f, p - back - 0.030f), a + way * (p - back), (1.7f - 0.15f * static_cast<float>(k)) * dpi, s.ink.fade(0.85f * (1 - p) * (1 - static_cast<float>(k) / 9)));
            }
            soft_light(dl, head, 9 * dpi, s.ink, 0.6f * (1 - p));
        }
    }

    /// It rises behind the horizon, cut into bands that widen toward its foot.
    void sun() const {
        const float r = H * 0.40f, up = smooth(s.t / 1.5f), breath = 1 + 0.012f * std::sin(s.drift * 1.7f);
        const Vec2 c{mid - s.tilt.x * W * 0.018f, horizon - r * (0.42f * up - 0.95f * (1 - up)) - s.tilt.y * H * 0.015f};
        const Tone hot = mix(s.third, colors::white, s.dark ? 0.12f : 0.0f);
        soft_light(dl, c, r * (1.7f + 0.5f * s.load), mix(s.from, s.third, 0.5f), (0.20f + 0.34f * s.load) * (s.dark ? 1.0f : 0.7f) * up);
        constexpr int kBands = 144, kStripe = 14;
        const float each = 2 * r / static_cast<float>(kBands);
        for (int i = 0; i < kBands; ++i) {
            const float part = static_cast<float>(i) / static_cast<float>(kBands), gap = std::clamp((part - 0.36f) * 1.25f, 0.0f, 0.62f);
            // the gaps wander down it
            const float phase = std::fmod(static_cast<float>(i) - s.drift * 5 + 10.0f * kStripe * 40, static_cast<float>(kStripe));
            if (phase < static_cast<float>(kStripe) * gap) continue;
            const float a = std::round(c.y - r + static_cast<float>(i) * each), b = std::min(std::round(c.y - r + static_cast<float>(i + 1) * each), horizon);
            if (b <= a) continue;
            if (a >= horizon) break;
            const auto half = [&](float y) { const float d = y - c.y; return std::sqrt(std::max(0.0f, r * r - d * d)) * breath; };
            const Tone tone = whole(mix(hot, s.from, smooth(part * 1.25f)));
            dl.quad({c.x - half(a), a}, {c.x + half(a), a}, {c.x + half(b), b}, {c.x - half(b), b}, tone.fade((s.dark ? 0.80f : 0.55f) * up));
        }
    }

    // ── the land ──
    static constexpr float kFar = 6;

    void land() const {
        struct Spot { Vec2 at; float high; };
        std::array<Spot, Hills::kCols + 1> far{}, near{};
        const Hills& hills = *s.hills;
        const int rows = hills.rows, cols = hills.cols;
        // its colours, by the way across and by height
        static constexpr int kAcross = 24, kHigh = 16;
        struct Pair { Tone line, fill; };
        std::array<Pair, (kAcross + 1) * (kHigh + 1)> tones{};
        for (int a = 0; a <= kAcross; ++a)
            for (int k = 0; k <= kHigh; ++k) {
                const float high = static_cast<float>(k) / kHigh;
                const Tone tone = mix(mix(s.from, s.to, static_cast<float>(a) / kAcross), s.third, smooth((high - 0.55f) * 2));
                tones[static_cast<std::size_t>(a * (kHigh + 1) + k)] = {whole(tone), whole(mix(s.ground, tone, 0.05f + 0.20f * high))};
            }
        dl.fill_rect(Rect{x0, horizon, W, y0 + H - horizon}, s.ground);
        soft_light(dl, {mid, horizon}, W * 0.42f, mix(s.from, s.third, 0.4f), (0.20f + 0.15f * s.load) * (s.dark ? 1.0f : 0.6f));
        for (int i = 0; i <= rows; ++i) {
            const float depth = 1 - (static_cast<float>(i) + s.step - 1) / static_cast<float>(rows - 1);   // 1 at the horizon
            const float z = 1 + std::clamp(depth, -0.12f, 1.0f) * (kFar - 1), closer = (1 / z - 1 / kFar) / (1 - 1 / kFar);
            const float grown = smooth((s.t - 0.25f - 0.030f * static_cast<float>(i)) / 0.9f) * std::clamp((1.02f - depth) * 9, 0.0f, 1.0f);
            const float line_y = horizon + (y0 + H - horizon) * closer * 1.06f;
            const float rise = H * 0.62f / z * (1 - smooth((closer - 0.12f) / 0.88f));   // flat where it reaches us, or the edge would lift off
            for (int c = 0; c <= cols; ++c) {
                const float across = static_cast<float>(c) / static_cast<float>(cols) * 2 - 1;
                float h = hills.at(i, c) * grown;
                Vec2 p{mid + across * W * 0.5f * kFar / z - s.tilt.x * W * 0.03f * closer, line_y};
                for (const Blast& b : s.blasts) {   // a blow runs over it as a wave
                    const Vec2 o = of(b);
                    const float d = std::hypot(p.x - o.x, (p.y - o.y) * 1.6f) - b.age * W * 0.75f, wide = W * 0.055f;
                    if (std::abs(d) < wide * 2.6f) h += 0.55f * std::exp(-(d * d) / (wide * wide) - b.age * 1.3f);
                }
                p.y -= h * rise;
                near[static_cast<std::size_t>(c)] = {p, h};
            }
            const float haze = std::clamp(0.10f + closer * 2.6f, 0.0f, 1.0f) * (s.dark ? 0.95f : 0.85f), thick = (0.7f + 0.9f * closer) * dpi;
            if (i > 0)
                for (std::size_t c = 0; c < static_cast<std::size_t>(cols); ++c) {
                    const Spot &a = far[c], &b = far[c + 1], &d = near[c], &e = near[c + 1];
                    if (std::max(b.at.x, e.at.x) < x0) continue;
                    if (std::min(a.at.x, d.at.x) > x0 + W) break;
                    const float high = std::clamp(std::max({a.high, b.high, d.high, e.high}), 0.0f, 1.0f);
                    const float across = std::clamp((d.at.x - x0) / W, 0.0f, 1.0f);
                    const Pair& tone = tones[static_cast<std::size_t>(static_cast<int>(across * kAcross + 0.5f) * (kHigh + 1) + static_cast<int>(high * kHigh + 0.5f))];
                    // solid, so that a hill hides what is behind it
                    dl.quad(a.at, b.at, e.at, d.at, tone.fill);
                    const float ink = (0.22f + 0.78f * smooth(high * 1.5f)) * haze;
                    dl.line(d.at, e.at, thick, tone.line.fade(ink));
                    dl.line(a.at, d.at, thick * 0.8f, tone.line.fade(ink * 0.55f));
                }
            far = near;
        }
        // the horizon, which flashes as the letters land
        const float landed = kLetGo + 0.5f * static_cast<float>(brand::kWordmarkCells) * kPerColumn + kFall, hit = std::exp(-std::max(0.0f, s.t - landed) * 2.4f) * smooth((s.t - landed + 0.25f) / 0.25f);
        const float thick = std::max(1.0f, std::round((1.0f + hit) * dpi));
        const Tone line = mix(mix(s.from, s.third, 0.5f), s.ink, 0.35f + 0.5f * hit);
        soft_light(dl, {mid, horizon}, W * 0.34f, line, 0.35f * hit);
        for (const float side : {-1.0f, 1.0f}) {
            const float end = mid + side * W * 0.5f, a = std::min(mid, end), b = std::max(mid, end);
            dl.quad({a, horizon}, {b, horizon}, {b, horizon + thick}, {a, horizon + thick}, line.fade(0.75f), line.fade(0.001f), {mid, 0}, {end, 0});
        }
    }

    // ── the wordmark ──
    struct Block { Vec2 at; Tone tone; float heat; std::size_t col, line; };

    /// Where a block at `p` is thrown to, and how far gone it is, 0..1.
    [[nodiscard]] std::pair<Vec2, float> thrown(Vec2 p, float u, std::uint32_t seed) const {
        Vec2 by{};
        float gone = 0;
        for (const Blast& b : s.blasts) {
            const Vec2 v = p - of(b);
            const float far = std::hypot(v.x, v.y), q = (b.age - far / (W * 1.5f)) / 2.6f;
            if (q <= 0 || q >= 1) continue;
            // out at once, a moment's float, and home
            const float out = q < 0.16f ? 1 - std::pow(1 - q / 0.16f, 3.0f) : 1 - smooth((q - 0.22f) / 0.78f);
            const float force = (2.5f + 9 * chance(seed)) * u * std::exp(-far / (15 * u)) + 0.35f * u * std::exp(-far / (60 * u));
            const float turn = std::atan2(v.y, v.x + 0.01f) + (chance(seed + 7) - 0.5f) * 1.5f + q * 3.2f * (chance(seed + 13) - 0.5f);
            by = by + Vec2{std::cos(turn), std::sin(turn)} * (force * out);
            by.y -= 1.5f * u * out * std::exp(-far / (15 * u));
            gone = std::max(gone, out * std::exp(-far / (18 * u)));
        }
        return {by, gone};
    }
    void wordmark() const {
        const float u = std::max(2.0f, std::floor(W * 0.80f / static_cast<float>(brand::kWordmarkCells))), seam = u >= 6 * dpi ? std::max(1.0f, std::round(0.6f * dpi)) : 0.0f;
        const float left = std::round(mid - u * static_cast<float>(brand::kWordmarkCells) * 0.5f), foot = horizon - std::round(H * 0.085f), fall = foot - y0 + 5 * u;
        const float shine = s.t < 1.7f ? -100.0f : std::fmod((s.drift - 1.7f) * 22.0f, 110.0f) - 12.0f;
        const float corner = std::min(u * 0.14f, 2.5f * dpi);
        // they turn a little by themselves, and toward the pointer
        const float settled = smooth((s.t - 1.0f) / 1.2f);
        const Vec2 lean{(s.tilt.x * 0.85f + 0.32f * std::sin(s.drift * 0.7f)) * settled, 0.55f + (s.tilt.y * 0.55f + 0.10f * std::cos(s.drift * 0.9f)) * settled};

        std::vector<Block> blocks;
        for (std::size_t r = 0; r < brand::kWordmark.size(); ++r) {
            const auto row = brand::cells(brand::kWordmark[r]);
            for (std::size_t c = 0; c < row.size(); ++c) {
                const auto block = [&](std::size_t half) {
                    const std::size_t ln = r * 2 + half;
                    const float since = s.t - lets_go(c, ln);
                    if (since <= 0) return;
                    const Vec2 home{left + static_cast<float>(c) * u, foot - static_cast<float>(5 - ln) * u};
                    const auto [by, gone] = thrown(home + Vec2{u * 0.5f, u * 0.5f}, u, static_cast<std::uint32_t>(c * 7 + ln));
                    const Vec2 at{std::round(home.x + by.x), std::round(home.y - above(since / kFall) * fall + by.y)};
                    const Tone base = whole(mix(s.from, s.to, static_cast<float>(c) / static_cast<float>(brand::kWordmarkCells - 1)));
                    if (since < kFall) {   // a streak where it has just been
                        const float top = std::max(y0, at.y - u * (1 + 6 * since / kFall));
                        dl.quad({at.x, top}, {at.x + u - seam, top}, {at.x + u - seam, at.y}, {at.x, at.y}, base.fade(0.001f), base.fade(0.45f), {0, top}, {0, at.y});
                    }
                    blocks.push_back({at, base, gone, c, ln});
                };
                if (row[c].upper || row[c].eighths == 8) block(0);
                if (!row[c].upper && row[c].eighths >= 4) block(1);
            }
        }
        // their light on the land, their depth, then their faces
        for (const Block& b : blocks)
            if (b.line == 4 && b.col % 4 == 0) soft_light(dl, {b.at.x, horizon + 4 * dpi}, 3.2f * u, b.tone, 0.10f * (1 - b.heat));
        const int kDeep = s.plain ? 3 : 7;
        for (int k = kDeep; k > 0; --k) {
            const float d = static_cast<float>(k) / static_cast<float>(kDeep) * u * 0.85f;
            for (const Block& b : blocks)
                dl.fill_rect(Rect{b.at.x - lean.x * d, b.at.y + lean.y * d, u - seam * 0.5f, u - seam * 0.5f}, whole(mix(b.tone, colors::black, (s.dark ? 0.58f : 0.40f) + 0.20f * static_cast<float>(k) / static_cast<float>(kDeep))), Corners{corner});
        }
        for (const Block& b : blocks) {
            const float lit = std::exp(-std::pow((static_cast<float>(b.col) + static_cast<float>(b.line) * 0.8f - shine) / 3.2f, 2.0f));
            const Tone face = whole(mix(b.tone, colors::white, std::clamp((s.dark ? 0.26f : 0.10f) * (1 - static_cast<float>(b.line) / 5) + 0.80f * lit + 0.65f * b.heat, 0.0f, 1.0f)));
            if (b.heat > 0.05f) soft_light(dl, b.at + Vec2{u * 0.5f, u * 0.5f}, u * 1.6f, b.tone, 0.45f * b.heat);
            dl.fill_rect(Rect{b.at.x, b.at.y, u - seam, u - seam}, face, Corners{corner});
        }
        // dust, where they hit
        for (std::uint32_t i = 0; i < 90; ++i) {
            const auto col = static_cast<std::size_t>(chance(i + 40) * static_cast<float>(brand::kWordmarkCells - 1));
            const float age = s.t - lets_go(col, 4) - kFall;
            if (age <= 0 || age > 0.9f) continue;
            const float vx = (chance(i + 70) - 0.5f) * 120 * dpi, vy = (40 + 95 * chance(i + 130)) * dpi, y = foot - (vy * age - 150 * dpi * age * age);
            dl.circle({left + static_cast<float>(col) * u + vx * age, y}, (0.7f + 1.0f * chance(i + 210)) * dpi, mix(s.from, s.to, static_cast<float>(col) / 40.0f).fade(0.9f * (1 - age / 0.9f)));
        }
    }

    void blows() const {
        for (const Blast& b : s.blasts) {
            const Vec2 o = of(b);
            const float r = b.age * W * 0.75f, left = std::exp(-b.age * 3.0f);
            if (b.age < 0.35f) soft_light(dl, o, W * (0.10f + 0.5f * b.age), colors::white, 0.75f * (1 - b.age / 0.35f));
            if (left > 0.03f && r > 1) {
                dl.ring(o, r, (1 + 5 * left) * dpi, mix(s.third, colors::white, 0.4f).fade(0.65f * left));
                dl.ring(o, r * 0.82f, (0.5f + 2 * left) * dpi, s.to.fade(0.45f * left));
            }
            for (std::uint32_t i = 0; i < 70; ++i) {
                const float life = 0.5f + 1.1f * chance(i + 31), p = b.age / life;
                if (p >= 1) continue;
                const float turn = 6.2832f * chance(i + 401), fast = W * (0.10f + 0.42f * chance(i + 733)), run = fast * (1 - std::pow(1 - p, 2.2f));
                const Vec2 way{std::cos(turn), std::sin(turn)}, at = o + way * run + Vec2{0, H * 0.22f * p * p};
                dl.line(at, at - way * ((1 - p) * 9 * dpi), (0.6f + 1.4f * chance(i + 91)) * dpi, mix(i % 3 == 0 ? s.third : i % 3 == 1 ? s.from : s.to, colors::white, 0.45f * (1 - p)).fade(1 - p));
            }
        }
    }
};

void paint_scene(DrawList& dl, const Rect& f, const void* user) {
    const Painter p(dl, f, *static_cast<const Scene*>(user));
    p.sky();
    p.sun();
    p.land();
    p.wordmark();
    p.blows();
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

    static Node stage(const Model& m, float w, float high) {
        const Theme& t = th();
        const Hues hue = hues(t);
        const Snapshot& s = m.snap;
        auto scene = std::make_shared<Scene>();
        scene->t = m.about_t;
        scene->drift = m.about_drift;
        scene->unit = g_unit;
        scene->step = std::clamp(m.about_since / sample_seconds(), 0.0f, 1.0f);
        scene->load = static_cast<float>(std::clamp(s.cpu.total.v, 0.0, 1.0));
        scene->tilt = m.about_tilt;
        scene->blasts = m.blasts;
        scene->dark = worn().dark();
        scene->plain = g_desk.plain && g_desk.plain();
        const Tone ground = mix(t.background, scene->dark ? colors::black : colors::white, scene->dark ? 0.45f : 0.5f);
        scene->ground = ground;
        scene->from = legible(hue.mem, ground, 3.0f);
        scene->to = legible(hue.cpu, ground, 3.0f);
        scene->third = hue.tx;
        scene->ink = t.text_primary;
        struct Raised { unsigned changes = 0; bool plain = false; std::shared_ptr<const Hills> hills; };
        static thread_local Raised last;
        if (!last.hills || last.changes != m.changes || last.plain != scene->plain) {
            std::vector<std::vector<float>> cores;
            for (const auto& c : s.cpu.cores) if (c.hist_len > 0) cores.push_back(ring_values(c.history, c.hist_len));
            if (cores.empty()) cores.push_back(ring_values(s.cpu.total_history, s.cpu.total_hist_len));   // not known apart
            last = {m.changes, scene->plain, raise(cores, m.samples, scene->plain)};
        }
        scene->hills = last.hills;
        const Vec2 px{to_px(w), to_px(high)};
        const std::string hills = s.cpu.cores.size() > 1 ? "The hills are your " + std::to_string(s.cpu.cores.size()) + " cores, live" : "The hills are your CPU, live";
        return (z(node((z(telemetry_detail::fill_canvas<Scene>(&paint_scene, scene)) | size(w, high)).build()),
                  h(node(txt(hills, Tier::fine, t.text_secondary)), spacer(), node(txt("Click it", Tier::fine, t.text_secondary))) | width(w - 24) | height(16) | absolute(12, high - 23))
                | size(w, high) | shrink(0) | clip | radius(t.rounded(3)) | bg(ground) | border(t.stroke(1), mix(t.border, hue.mem, 0.35f))
                | pointer_cursor | label("rockbottom") | id_of("about-scene")
                | on_click([px](const Clicked& c) {
                      return change([at = Vec2{c.local.x / px.x, c.local.y / px.y}](Model& x) {
                          if (!stir(x)) return;
                          if (x.blasts.size() >= 4) x.blasts.erase(x.blasts.begin());
                          x.blasts.push_back({at});
                      });
                  })).build();
    }

    static Node draw(const Model& m) {
        const Snapshot& s = m.snap;
        const float width_ = std::min(720.0f, window().x - 24);
        const bool two = width_ > 480;
        const float high = std::floor(width_ * 0.47f);
        const Shrunk fit(high + (two ? 284.0f : 340.0f));
        const Theme& t = th();
        const float w = std::min(720.0f, window().x - 24), iw = w - 28;

        const ProcInfo* self = find(m, self_pid());
        std::vector<Node> machine = list(subhead("This machine"), fact("Processor", s.cpu.model.empty() ? "\u2013" : ui::fmt::short_model(s.cpu.model)), fact("Cores", std::to_string(s.cpu.logical)), fact("Memory", humanize_bytes(s.mem.total)),
                                         fact("Graphics", s.gpus.empty() || s.gpus.front().name.empty() ? "\u2013" : s.gpus.front().name), fact("System", s.system.empty() ? s.kernel : s.system), fact("Awake for", ui::fmt::age(s.uptime_sec)));
        std::vector<Node> program = list(subhead("This program"), fact("Version", kVersion), fact("Uses right now", self ? ui::fmt::fixed1(self->cpu) + "% of one core" : "\u2013"), fact("And memory", self ? humanize_bytes(self->footprint.value ? self->footprint : self->rss) : "\u2013"),
                                         fact("Has looked", std::to_string(m.samples) + (m.samples == 1 ? " time" : " times")), fact("Themes", std::to_string(all_looks().size())), fact("Made by", "Ayush Bhat, MIT License"));
        std::vector<Node> b = list(stage(m, iw, high),
                                   (h(node(txt(std::string(brand::pitch(m.have ? static_cast<int>(model::read_all(s).level) : 0)), Tier::large, t.text_primary, true))) | justify(Justify::center) | width(pct(100)) | pad(2, 0, 0, 0)).build(),
                                   (v(node(abreast(iw - 12, list(column(std::move(machine), 0), column(std::move(program), 0)), 200, 32))) | pad(0, 6) | width(pct(100)) | shrink(0)).build());
        std::vector<Node> acts = list(link("GitHub", two ? "Copy GitHub link" : "GitHub link", kHome), link(two ? "Report a problem" : "Report", two ? "Copy issues link" : "Issues link", "https://github.com/1ay1/rockbottom/issues/new"));
        if (two) {
            acts.push_back(deed("Copy details", nullptr, ButtonVariant::secondary, Copy{details(m), "the details"}));
            acts.push_back(deed("Again", "Space", ButtonVariant::secondary, change([](Model& x) { replay(x); })));
        }
        acts.push_back(filling(m.toast.empty() ? nothing() : txt(m.toast, Tier::small, t.text_secondary)));
        acts.push_back(deed("Close", two ? "Esc" : nullptr, ButtonVariant::primary, change([](Model& x) { x.about = false; })));
        b.push_back((h(std::move(acts)) | gap(8) | align(Align::center) | pad(2, 6, 4, 6) | width(pct(100)) | shrink(0)).build());
        return sheet(column(std::move(b), 12), 720, 14);
    }
};

}  // namespace

Node about(const App::Model& m) { return About::draw(m); }

}  // namespace rockbottom::gui
