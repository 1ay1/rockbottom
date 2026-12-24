#pragma once
// gui/look.hpp — what the window wears.
//
// A Look is a mayag theme plus two things a theme doesn't carry: the colours
// its charts use, and the light behind its panels. look.cpp builds them all:
// the designed ones first, then every terminal scheme the terminal rb offers.

#include <mayag/mayag.hpp>
#include <mayag/widget/sheet.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace rockbottom::gui {

/// One colour per subject, the same subject on every page.
struct Hues {
    mayag::Color<mayag::Srgb> cpu, mem, gpu, disk, write, rx, tx, eff;
};

struct Look {
    std::string  id;             // what the settings file and --theme say
    std::string  name;
    mayag::Theme theme;
    Hues         hue;
    float        light = 0;      // how strongly its backdrop glows, 0: a flat ground
    bool         designed = false;

    [[nodiscard]] bool dark() const { return theme.mode == mayag::Mode::dark; }
};

/// Every look: the designed ones, then the schemes by name. The first is the default.
[[nodiscard]] const std::vector<Look>& all_looks();
/// The look with this id or name, however it is capitalised, or -1.
[[nodiscard]] int look_index(std::string_view id);
/// The same, but near enough will do: "tokyonight", "mocha".
[[nodiscard]] int find_look(std::string_view name);
[[nodiscard]] int  saved_look();
/// Whether what was saved is to follow the system's light or dark.
[[nodiscard]] bool saved_follow();
/// What is kept with it.
struct Kept {
    float       zoom = 1.0f;       // the text size
    int         refresh = 1000;    // milliseconds between samples
    std::string font, figures;     // the family words are set in, and numbers; empty: rb's own choice
};
[[nodiscard]] Kept saved_rest();
/// `i` -1: whichever the system is in.
void               save_look(int i, const Kept& rest);
inline constexpr int kFastest = 250, kSlowest = 5000;   // as in the terminal version

// ── the look being drawn ────────────────────────────────────────────────

namespace look_detail { inline thread_local const Look* worn = nullptr; }

/// Draws everything built while it lives in `k`'s chart colours.
struct Wearing {
    const Look* before;
    explicit Wearing(const Look& k) : before(look_detail::worn) { look_detail::worn = &k; }
    ~Wearing() { look_detail::worn = before; }
    Wearing(const Wearing&) = delete;
    Wearing& operator=(const Wearing&) = delete;
};
[[nodiscard]] inline const Look& worn() { return look_detail::worn ? *look_detail::worn : all_looks().front(); }
[[nodiscard]] inline const Hues& hues(const mayag::Theme&) { return worn().hue; }

[[nodiscard]] inline bool is_glass(const mayag::Theme& t) { return t.sheet == &mayag::sheets::glass(); }

/// A load as a colour: `calm` while there is headroom, then warning, shading
/// into danger. mayag's own ramp starts at the theme's accent, and an orange or
/// red accent would make an idle machine look alarmed. Calm to warning is a
/// step, not a blend: halfway from blue to amber is grey.
[[nodiscard]] inline mayag::Color<mayag::Srgb> load_tone(const mayag::Theme& t, mayag::Color<mayag::Srgb> calm, float v) {
    if (v < 0.75f) return calm;
    return mayag::mix(t.warning, t.danger, std::clamp((v - 0.84f) / 0.08f, 0.0f, 1.0f));
}

}  // namespace rockbottom::gui
