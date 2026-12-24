#pragma once
// gui/panel.hpp — the panel a click on the tray icon opens (see panel.cpp).

#include "app.hpp"

namespace rockbottom::gui {

[[nodiscard]] Node panel(const App::Model& m);
/// How large it wants to be in this look, in pixels. It makes do with less
/// height by listing fewer apps.
[[nodiscard]] Vec2 panel_size(int look, float zoom);

}  // namespace rockbottom::gui
