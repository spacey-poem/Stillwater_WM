// Menus: the card a menu sits on, its rows, and Unfurl.
//
// Unfurl: a row whose text doesn't fit (it ends in "…") grows a tooltip-like
// bubble while the pointer is on it. The bubble starts exactly where the text is
// and extends rightwards to show all of it; when the screen edge leaves no room
// it extends leftwards instead. It is brisk both ways, takes no clicks (they go
// through to the row under it), has its own colour (the inverse surface) and a
// shadow that falls on the menu as well. `unfurl()` works for any row or label.
#pragma once

#include <string>

#include "ui/kit/controls.hpp"
#include "ui/kit/ui.hpp"

namespace stillwater::ui::kit {

struct MenuItem {
    std::string id, label, icon, shortcut;
    bool destructive = false, separator = false, checked = false;
};

// The card: shadow, fill and outline, and a region that keeps the pointer from
// the page behind it. Call it before the rows (they draw over it).
void menuCard(Ui &ui, const std::string &id, Box b, float radius = radiusMd);

// One row (a listRow) that unfurls when its label is cut short.
Box menuRow(Ui &ui, Box b, const MenuItem &item, float radius = radiusSm, float leftPadding = 10.f);

// Unfurl for any text. `slot` is the box the text is drawn in (an elided label
// has the slot's width), `id` the region whose hover opens it (draw this after
// that region was registered, every frame). Returns true while it is showing.
bool unfurl(Ui &ui, const std::string &id, const std::string &str, Box slot, Font font = type::bodyMedium);

}  // namespace stillwater::ui::kit
