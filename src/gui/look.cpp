// gui/look.cpp — building every look.
//
// Designed looks state their own surfaces. The terminal schemes come from
// maya's registry (the same 615 the terminal rb offers): a scheme says what its
// red, green and background are, and from_scheme() works out the rest (panels,
// lines, quiet text, chart colours) so that all of them read equally well.

#include "look.hpp"

#include "../core/config.hpp"

#include <maya/style/schemes.hpp>

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <system_error>

namespace rockbottom::gui {

namespace {

using namespace mayag;
using Ink = Color<Srgb>;

/// mayag's themes are drawn for 14 px text; a monitor is denser than that, so
/// all of them come down alike and keep their differences. Quiet text is held
/// to a contrast that can still be read.
Theme fit(Theme t) {
    t.font_size *= 13.0f / 14.0f;
    t.text_primary = t.readable(t.text_primary, 7.0f);
    t.text_secondary = t.readable(t.text_secondary, 4.5f);
    t.text_disabled = t.readable(t.text_disabled, 3.2f);
    // Black on a deep red reads as a mistake; white does as soon as it can be read.
    if (contrast_ratio(colors::white, t.danger) >= 3.6f) t.on_danger = colors::white;
    // And dark ink on a bright accent goes all the way, not to the first grey that will do.
    if (luminance(t.on_accent) < luminance(t.accent)) t.on_accent = legible(t.on_accent, t.accent, 9.0f);
    return t;
}

/// The house chart colours, leaning `pull` of the way to the theme's accent.
Hues house_hues(const Theme& t, float pull) {
    const bool dark = t.mode == Mode::dark;
    const auto pick = [&](Ink on_dark, Ink on_light) { return t.readable(mix(dark ? on_dark : on_light, t.accent, pull), 3.0f); };
    return {pick(rgb<0x6EA8FF>, rgb<0x2563EB>), pick(rgb<0xB98CFF>, rgb<0x7C3AED>), pick(rgb<0x5BE38E>, rgb<0x15803D>), pick(rgb<0x5CD5FF>, rgb<0x0284C7>),
            pick(rgb<0xFF7AC6>, rgb<0xC026A3>), pick(rgb<0x3FE0C5>, rgb<0x0F766E>), pick(rgb<0xFF9F5A>, rgb<0xC2570C>), pick(rgb<0x3FE0C5>, rgb<0x0F766E>)};
}

Hues own_hues(const Theme& t, Hues h) {
    for (Ink* c : {&h.cpu, &h.mem, &h.gpu, &h.disk, &h.write, &h.rx, &h.tx, &h.eff}) *c = t.readable(*c, 3.0f);
    return h;
}

struct Ground { Ink back, panel, raised, line, text, soft, faint; };
Theme paint(Theme t, const Ground& g) {
    t.background = g.back;
    t.surface = g.panel;
    t.surface_raised = g.raised;
    t.overlay = g.raised;
    t.border = g.line;
    t.border_strong = mix(g.line, g.text, 0.22f);
    t.text_primary = g.text;
    t.text_secondary = g.soft;
    t.text_disabled = g.faint;
    return t;
}
void set_status(Theme& t, Ink ok, Ink warn, Ink bad, Ink info) {
    t.success = ok;
    t.warning = warn;
    t.danger = bad;
    t.info = info;
    t.on_success = mayag::detail::contrasting_on(ok, 4.5f);
    t.on_warning = mayag::detail::contrasting_on(warn, 4.5f);
    t.on_danger = mayag::detail::contrasting_on(bad, 4.5f);
}

// ── designed ────────────────────────────────────────────────────────────

Look designed(const char* id, const char* name, Theme t, float light, float pull = 0.10f) {
    t = fit(t);
    return {id, name, t, house_hues(t, pull), light, true};
}
Look designed(const char* id, const char* name, Theme t, float light, const Hues& h) {
    t = fit(t);
    return {id, name, t, own_hues(t, h), light, true};
}

Look rockbottom_dark() {
    Theme t = paint(make_theme(rgb<0x6EA8FF>, Mode::dark), {rgb<0x080A10>, rgb<0x10141D>, rgb<0x1A2030>, rgb<0x222A3A>, rgb<0xE9EDF5>, rgb<0x9FAABD>, rgb<0x66728A>});
    set_status(t, rgb<0x5BE38E>, rgb<0xFFD36B>, rgb<0xFF5A78>, rgb<0x5CD5FF>);
    return designed("dark", "Rockbottom", t, 0.80f, 0.0f);
}
Look rockbottom_light() {
    Theme t = paint(make_theme(rgb<0x2563EB>, Mode::light), {rgb<0xF1F4F9>, rgb<0xFFFFFF>, rgb<0xFFFFFF>, rgb<0xE1E6EE>, rgb<0x131824>, rgb<0x51607A>, rgb<0x7D899E>});
    return designed("light", "Rockbottom Light", t, 0.70f, 0.0f);
}
/// Green and violet over a cold night.
Look northern() {
    Theme t = paint(looks::tuned({.accent = rgb<0x4FE3C1>, .roundness = 1.3f}, {.accent_fill = 0.14f, .glow = 0.35f, .outline = 0.5f}),
                    {rgb<0x050B14>, rgb<0x0B1522>, rgb<0x13202F>, rgb<0x1B2B3C>, rgb<0xE6F4F1>, rgb<0x93ADB5>, rgb<0x5D7783>});
    set_status(t, rgb<0x5FF0A0>, rgb<0xFFD479>, rgb<0xFF6B81>, rgb<0x64C8FF>);
    return designed("northern", "Northern Lights", t, 1.35f,
                    Hues{rgb<0x4FE3C1>, rgb<0xA98BFF>, rgb<0x7CF29A>, rgb<0x5FC4FF>, rgb<0xF08BE0>, rgb<0x4FE3C1>, rgb<0xFFB86B>, rgb<0x7CF29A>});
}
/// Pink and cyan, lit from within.
Look neon() {
    Theme t = paint(looks::tuned({.accent = rgb<0xFF4FD8>, .roundness = 0.8f}, {.accent_fill = 0.20f, .accent_edge = 0.9f, .glow = 0.8f, .outline = 0.8f}),
                    {rgb<0x0B0616>, rgb<0x150C26>, rgb<0x211338>, rgb<0x382058>, rgb<0xF6EBFF>, rgb<0xB79CD6>, rgb<0x7E659E>});
    set_status(t, rgb<0x3DFFB0>, rgb<0xFFE45E>, rgb<0xFF4B6E>, rgb<0x36E2FF>);
    return designed("neon", "Neon", t, 1.6f,
                    Hues{rgb<0x36E2FF>, rgb<0xFF4FD8>, rgb<0x3DFFB0>, rgb<0x7B8CFF>, rgb<0xFF4FD8>, rgb<0x36E2FF>, rgb<0xFFA24F>, rgb<0xB38CFF>});
}
/// Pixels off: for OLED, and for dark rooms.
Look black() {
    Theme t = paint(looks::tuned({.accent = rgb<0xF2F2F2>, .depth = 0.0f}, {.accent_fill = 0.12f, .outline = 0.5f, .gradient = 0.0f}),
                    {rgb<0x000000>, rgb<0x000000>, rgb<0x141414>, rgb<0x242424>, rgb<0xF5F5F5>, rgb<0xA6A6A6>, rgb<0x6E6E6E>});
    set_status(t, rgb<0x4ADE80>, rgb<0xFACC15>, rgb<0xF87171>, rgb<0x60A5FA>);
    return designed("black", "Black", t, 0.0f, 0.0f);
}
/// Late sun on warm stone.
Look dusk() {
    Theme t = paint(looks::tuned({.accent = rgb<0xFF9466>, .roundness = 1.3f}, {.accent_fill = 0.16f, .glow = 0.25f, .outline = 0.5f}),
                    {rgb<0x120B12>, rgb<0x1D131C>, rgb<0x2A1C28>, rgb<0x3A2836>, rgb<0xFBEDE8>, rgb<0xC0A3A8>, rgb<0x86696F>});
    set_status(t, rgb<0x9BE38A>, rgb<0xFFD166>, rgb<0xFF5D6C>, rgb<0x8EC5FF>);
    return designed("dusk", "Dusk", t, 1.3f,
                    Hues{rgb<0xFF9466>, rgb<0xD68BFF>, rgb<0x9BE38A>, rgb<0xFFC46B>, rgb<0xFF7AA8>, rgb<0x8EC5FF>, rgb<0xFFB25E>, rgb<0xF5A8C8>});
}
/// Morning haze: soft blue and rose behind white.
Look haze() {
    Theme t = paint(looks::tuned({.accent = rgb<0x5B5BD6>, .mode = Mode::light, .roundness = 1.4f, .depth = 0.8f}, {.accent_fill = 0.12f, .outline = 0.4f}),
                    {rgb<0xF0F1FA>, rgb<0xFFFFFF>, rgb<0xFFFFFF>, rgb<0xE2E3F0>, rgb<0x1A1B30>, rgb<0x565A7C>, rgb<0x8286A3>});
    return designed("haze", "Haze", t, 1.4f,
                    Hues{rgb<0x5B5BD6>, rgb<0xC2478F>, rgb<0x1E8E5A>, rgb<0x0E84C8>, rgb<0xD6409F>, rgb<0x0C8A86>, rgb<0xD0661B>, rgb<0x1E8E5A>});
}

/// mayag's dark themes hold their status colours down, for buttons. Here they
/// are thin bars and small figures, and a dim amber turns to mud.
Theme lit(Theme t) {
    set_status(t, rgb<0x5BE38E>, rgb<0xFFCB5C>, rgb<0xFF5F74>, rgb<0x5CD5FF>);
    return t;
}
/// Coals. Its calm is orange, so its warning is a pale yellow and its danger pink.
Look ember() {
    Theme t = themes::ember;
    set_status(t, rgb<0xA5DB7A>, rgb<0xFFE27A>, rgb<0xFF4D6D>, rgb<0xFFB48A>);
    return designed("ember", "Ember", t, 1.2f,
                    Hues{rgb<0xFF8A3D>, rgb<0xE98BC0>, rgb<0xA5DB7A>, rgb<0xFFB870>, rgb<0xFF7A8A>, rgb<0xF2C46D>, rgb<0xFF7A4D>, rgb<0xF2C46D>});
}
Look forest() {
    return designed("forest", "Forest", lit(themes::forest), 1.1f,
                    Hues{rgb<0x5FD68B>, rgb<0x9CC7FF>, rgb<0xB6E36A>, rgb<0x5CCFC4>, rgb<0xE79BC4>, rgb<0x5CCFC4>, rgb<0xF0A868>, rgb<0xB6E36A>});
}
Look orchid() {
    return designed("orchid", "Orchid", lit(themes::orchid), 1.2f,
                    Hues{rgb<0xC08CFF>, rgb<0xFF8AD0>, rgb<0x7DE0B0>, rgb<0x8FA8FF>, rgb<0xFF8AD0>, rgb<0x7FD4FF>, rgb<0xFFAF7A>, rgb<0x8FA8FF>});
}
Look terminal() {   // a phosphor screen has one colour; only trouble gets another
    Theme t = looks::terminal();
    set_status(t, t.success, rgb<0xFFD75F>, rgb<0xFF6B5E>, t.info);
    return designed("terminal", "Terminal", t, 0.0f, 0.55f);
}

// ── terminal schemes ────────────────────────────────────────────────────

Ink ink(maya::LitColor c) {
    const auto x = c.to_rgb();
    return rgb8(x.r(), x.g(), x.b());
}

Look from_scheme(std::string_view name, const maya::Theme& s) {
    const Ink paper = ink(s.background), text = ink(s.text);
    const bool dark = luminance(paper) < 0.18f;
    // Panels stand a step in front of the ground: lighter in the dark, and in
    // the light the scheme's own paper on a slightly greyer ground.
    const Ink panel = dark ? mix(paper, text, 0.045f) : paper;
    const Ink back = dark ? mix(paper, colors::black, 0.18f) : mix(paper, text, 0.055f);

    // The accent marks things, so it has to stand off the panel. Of the
    // scheme's two candidates take the livelier one.
    const Ink a = ink(s.primary), b = ink(s.accent);
    const auto chroma = [](Ink c) { return c.to<Oklch>().c1; };
    const Ink accent = legible(chroma(a) + 0.02f >= chroma(b) ? a : b, panel, 3.2f);

    Theme t = paint(make_theme(accent, dark ? Mode::dark : Mode::light),
                    {back, panel, mix(panel, text, 0.06f), mix(panel, text, 0.13f), text, mix(text, panel, 0.32f), mix(text, panel, 0.52f)});
    const Ink good = ink(s.success), warn = ink(s.warning), bad = ink(s.error), info = ink(s.info);
    set_status(t, good, warn, bad, info);
    t = fit(t);
    const Hues h{ink(s.primary), ink(s.accent), good, info, mix(ink(s.accent), bad, 0.5f), mix(info, good, 0.5f), mix(warn, bad, 0.35f), ink(s.secondary)};
    return {std::string(name), std::string(name), t, own_hues(t, h), 0.75f, false};
}

std::vector<Look> build() {
    std::vector<Look> k;
    k.reserve(24 + std::size(maya::theme::schemes));
    k.push_back(rockbottom_dark());
    k.push_back(northern());
    k.push_back(neon());
    k.push_back(dusk());
    k.push_back(black());
    k.push_back(designed("midnight", "Midnight", lit(themes::midnight), 0.8f));
    k.push_back(ember());
    k.push_back(forest());
    k.push_back(orchid());
    k.push_back(designed("glass", "Glass", lit(looks::glass()), 2.2f));
    k.push_back(designed("refined", "Refined", lit(looks::refined()), 0.0f));
    k.push_back(terminal());
    k.push_back(designed("square", "Square", lit(themes::square), 0.0f));
    k.push_back(designed("compact", "Compact", lit(themes::compact), 0.0f));
    k.push_back(rockbottom_light());
    k.push_back(haze());
    k.push_back(designed("daylight", "Daylight", themes::daylight, 0.7f));
    k.push_back(designed("paper", "Paper", themes::paper, 0.5f, 0.22f));
    k.push_back(designed("soft", "Soft", themes::soft, 1.1f));
    k.push_back(designed("brutal", "Brutal", looks::brutal(), 0.0f));
    for (const auto& s : maya::theme::schemes) k.push_back(from_scheme(s.name, *s.theme));
    return k;
}

bool same_word(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

// The chosen look lives beside rb's own config, in a file of its own: rb
// rewrites its config from what it read at startup, so a line of ours in there
// would be lost whenever both are open.
std::filesystem::path look_file() { return fs_path(Config::dir_path()) / "gui-theme"; }

}  // namespace

const std::vector<Look>& all_looks() {
    static const std::vector<Look> k = build();
    return k;
}

int look_index(std::string_view id) {
    const auto& k = all_looks();
    for (std::size_t i = 0; i < k.size(); ++i) if (same_word(id, k[i].id) || same_word(id, k[i].name)) return static_cast<int>(i);
    return -1;
}

int saved_look() {
    std::ifstream f(look_file());
    std::string id;
    return std::getline(f, id) ? std::max(0, look_index(id)) : 0;
}
Kept saved_rest() {
    Kept k;
    std::ifstream f(look_file());
    std::string line;
    if (!std::getline(f, line)) return k;   // the theme
    if (std::getline(f, line))
        if (const int percent = std::atoi(line.c_str()); percent >= 80 && percent <= 180) k.zoom = static_cast<float>(percent) / 100.0f;   // whole, so no locale writes it with a comma
    if (std::getline(f, line))
        if (const int ms = std::atoi(line.c_str()); ms >= kFastest && ms <= kSlowest) k.refresh = ms;
    if (std::getline(f, line)) k.font = line;
    if (std::getline(f, line)) k.figures = line;
    return k;
}
void save_look(int i, const Kept& rest) {
    std::error_code ec;
    std::filesystem::create_directories(look_file().parent_path(), ec);
    std::ofstream f(look_file(), std::ios::trunc);
    if (f) f << (i < 0 ? std::string("auto") : all_looks()[static_cast<std::size_t>(i)].id) << "\n" << static_cast<int>(rest.zoom * 100 + 0.5f) << "\n" << rest.refresh << "\n" << rest.font << "\n" << rest.figures << "\n";
}
bool saved_follow() {
    std::ifstream f(look_file());
    std::string id;
    return std::getline(f, id) && id == "auto";
}
int find_look(std::string_view name) {
    if (const int i = look_index(name); i >= 0) return i;
    // letters and digits only, so "tokyonight" finds "Tokyo Night"
    const auto bare = [](std::string_view s) {
        std::string out;
        for (const char c : s) if (std::isalnum(static_cast<unsigned char>(c))) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    };
    const std::string want = bare(name);
    if (want.empty()) return -1;
    const auto& k = all_looks();
    for (std::size_t i = 0; i < k.size(); ++i) if (bare(k[i].name) == want) return static_cast<int>(i);
    for (std::size_t i = 0; i < k.size(); ++i) if (bare(k[i].name).find(want) != std::string::npos) return static_cast<int>(i);
    return -1;
}

}  // namespace rockbottom::gui
