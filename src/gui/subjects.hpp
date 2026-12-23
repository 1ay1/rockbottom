#pragma once
// gui/subjects.hpp — the pages about one subject each: CPU, Memory, Disks,
// Network, Graphics, Sensors, Users. Drawn in subjects.cpp.

#include "app.hpp"

namespace rockbottom::gui {

/// The page m.page names, `w` by `tall`; empty for the pages that aren't one of these.
[[nodiscard]] Node subject_page(const App::Model& m, float w, float tall);

}  // namespace rockbottom::gui
