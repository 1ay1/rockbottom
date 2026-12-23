#pragma once
// gui/everything.hpp — "Show all": any list that a page cuts short, whole, in a
// sheet of its own with a search and columns to sort by. One table for all of
// them, so they work alike. The rows are made in everything.cpp.

#include "app.hpp"

namespace rockbottom::gui {

/// The sheet for m.all.
[[nodiscard]] Node everything(const App::Model& m);

}  // namespace rockbottom::gui
