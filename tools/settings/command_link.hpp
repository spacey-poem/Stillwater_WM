#pragma once

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include <algorithm>
#include <string>

namespace settings {

// Clickable terminal command link: shows a small terminal icon and the command in primary color
// with an underline (stronger on hover) and a subtle hover pill, opening the docked terminal
// with the command typed in on click.
inline float commandLinkHeight() { return 24.f; }

inline void commandLink(stillwater::ui::kit::Ui &ui, const std::string &id, float x, float y, float maxW,
                        const std::string &cmd) {
    using namespace stillwater::ui::kit;
    const auto &P = ui.pal();
    const Font f = type::bodySmall;
    const float iconPad = 18.f;
    const std::string shown = elided(ui, cmd, f, std::max(24.f, maxW - iconPad - 12.f));
    const float tw = textWidth(ui, shown, f);
    const float w = std::min(maxW, iconPad + tw + 12.f);
    const Box box{x, y, w, commandLinkHeight()};

    stateLayer(ui, id, box, 6.f, P.primary, {.zoomHover = false});
    ui.tip(id, "Open in terminal");

    const bool over = ui.hovered(id);
    const auto col = P.primary;
    glyph(ui, "terminal", box.x + 11.f, box.cy(), 14, col);
    const float tx = box.x + iconPad + 4.f;
    const float baseY = midBaseline(ui, f, box.y, box.h);
    text(ui, shown, tx, baseY, f, col);
    fill(ui, {tx, baseY + 2.5f, tw, over ? 1.5f : 1.f}, 0, fade(col, over ? 0.95f : 0.55f));
}

}  // namespace settings
