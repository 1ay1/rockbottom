// gui/pages.cpp — App::view. Apart from main.cpp, so that changing how a page
// looks doesn't compile the window backend again.

#include "pages.hpp"
#include "panel.hpp"

namespace rockbottom::gui {

Node App::view(const Model& m) { return g_panel ? panel(m) : Pages::draw(m); }

}  // namespace rockbottom::gui
