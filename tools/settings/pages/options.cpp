#include "app.hpp"
#include "../files-neo/prefs.hpp"

namespace settings {
using namespace kit;

// Options: per-app behaviour switches. Files' click selection lives in files-neo.conf.
void App::options(float x, float &y, float w) {
    section("options", "Files", x, y, w);
    const bool neo = files::Prefs::load().toggleSelect;
    card({x, y, w, 72});
    listRow(ui_, "opt/files/select", {x + 4, y + 4, w - 8, 64}, {
        .icon = "select_all",
        .text = "New selection method",
        .supportingText = neo ? "On: a click adds the item to the selection, others stay selected"
                              : "Off: a click selects only that item and deselects the rest",
        .zoomHover = true,
        .trailingWidth = 140.f,
        .flags = kClick,
    });
    toggleSwitch(ui_, "opt/files/select/sw", x + w - 64, y + 22, neo, !readOnly_, false);
    y += 88;
}

}  // namespace settings
