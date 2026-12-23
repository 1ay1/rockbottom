#pragma once
// gui/look.hpp — rb-gui's two themes and the colour each subject keeps on
// every page: CPU is always blue, memory always violet, and so on.

#include <mayag/mayag.hpp>

namespace rockbottom::gui {

[[nodiscard]] inline mayag::Theme look(bool dark) {
    using namespace mayag;
    Theme t = make_theme(dark ? rgb<0x6EA8FF> : rgb<0x2563EB>, dark ? Mode::dark : Mode::light);
    if (dark) {
        t.background     = rgb<0x090C12>;
        t.surface        = rgb<0x10141D>;
        t.surface_raised = rgb<0x181E2A>;
        t.overlay        = rgb<0x1D2432>;
        t.border         = rgb<0x202837>;
        t.text_primary   = rgb<0xE3E8F1>;
        t.text_secondary = rgb<0x9AA5B8>;
        t.text_disabled  = rgb<0x5F6B80>;
        t.success        = rgb<0x5BE38E>;
        t.warning        = rgb<0xFFD36B>;
        t.danger         = rgb<0xFF5A78>;
    } else {
        t.background = rgb<0xF2F4F8>;
        t.surface    = rgb<0xFFFFFF>;
    }
    t.font_size = 13.0f;
    return t;
}

struct Hues {
    mayag::Color<mayag::Srgb> cpu, mem, gpu, disk, write, rx, tx, eff;
};

[[nodiscard]] inline Hues hues(const mayag::Theme& t) {
    using namespace mayag;
    if (t.mode == Mode::dark)
        return {rgb<0x6EA8FF>, rgb<0xB98CFF>, rgb<0x5BE38E>, rgb<0x5CD5FF>, rgb<0xFF7AC6>, rgb<0x3FE0C5>, rgb<0xFF9F5A>, rgb<0x3FE0C5>};
    return {rgb<0x2563EB>, rgb<0x7C3AED>, rgb<0x15803D>, rgb<0x0284C7>, rgb<0xC026A3>, rgb<0x0F766E>, rgb<0xC2570C>, rgb<0x0F766E>};
}

}  // namespace rockbottom::gui
