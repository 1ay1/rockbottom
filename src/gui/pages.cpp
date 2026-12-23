// gui/pages.cpp — App::view. Apart from main.cpp, so that changing how a page
// looks doesn't compile the window backend again.

#include "pages.hpp"

namespace rockbottom::gui {

Node App::view(const Model& m) { return Pages::draw(m); }

}  // namespace rockbottom::gui
