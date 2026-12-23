#pragma once
// gui/manage.hpp — managing processes: the window that opens over the page for
// one of them, the menu under the pointer, the question asked before anything
// is ended, the bar for several at once, and news of how it went. Drawn in
// manage.cpp, a file of its own so the pages needn't be compiled again with it.

#include "app.hpp"

namespace rockbottom::gui {

/// One process: what it is doing, its family, its connections, its controls.
[[nodiscard]] Node process_window(const App::Model& m);

/// What can be done to the process pressed, or to all the ticked ones.
[[nodiscard]] Node process_menu(const App::Model& m);

[[nodiscard]] Node question(const App::Model& m, const PendingKill& k);

/// Under the table while rows are ticked. `rows` are the ones listed.
inline constexpr float kSeveralBar = 40;
[[nodiscard]] Node several_bar(const App::Model& m, const ui::OrderedProcs& rows, float w);

/// How the last action went, `w` wide; offers force when asking didn't help.
inline constexpr float kNews = 40;
[[nodiscard]] Node news(const App::Model& m, float w);

}  // namespace rockbottom::gui
