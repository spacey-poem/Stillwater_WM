// Settings > System > Display > Rotation: the built-in screen turns with the machine (the interface's
// glue/rotation_glue.cpp). There only where the machine has an accelerometer. What is held up is shown live: the page asks
// for it every so often, and the interface reads the sensor while it does.
#include "app.hpp"

#include <algorithm>

namespace settings {

using namespace kit;

bool App::rotationEvent(const std::string &id) {
    if (id.rfind("display/rotate/", 0) != 0) return false;
    const std::string what = id.substr(15);
    if (what == "mode/0" || what == "mode/1" || what == "mode/2") setPointerPref("rotate_auto", what.back() - '0');
    else if (what == "flip" || what == "flip/sw") setPointerPref("rotate_flip", pointerPref("rotate_flip") != 0 ? 0 : 1);
    else if (what == "upright" && rotation_.side >= 0) sendWmRotationUpright();
    refreshRotation();
    return true;
}

void App::refreshRotation() {
    auto got = fetchWmRotation();
    if (got == rotation_) return;
    const bool turned = got.side != rotation_.side || got.turns != rotation_.turns;
    rotation_ = std::move(got);
    if (turned && !monitors_.empty())
        if (auto m = fetchWmMonitors(); !m.empty()) monitors_ = std::move(m);
    dirty_ = true;
}

void App::rotationCard(float x, float &y, float w) {
    if (!rotation_.there()) return;
    const auto &P = ui_.pal();
    const float inner = w - 32;
    const int mode = int(pointerPref("rotate_auto"));
    // One with no switch and no touchscreen isn't a tablet: 1 is off there, and on where there is one.
    std::vector<std::pair<std::string, ChipSpec>> when;
    const auto add = [&](const char *v, const char *text, bool on) { when.push_back({v, {.text = text, .checkable = true, .selected = on}}); };
    if (rotation_.folds) {
        add("0", "Never", mode == 0), add("1", "When folded as a tablet", mode == 1), add("2", "Always", mode == 2);
    } else {
        const bool on = mode == 2 || (mode == 1 && rotation_.touch);
        add("0", "Off", !on), add("2", "On", on);
    }
    static constexpr const char *kHeld[] = {"Held upright", "Held with its left side up", "Held upside down", "Held with its right side up"};
    std::string held = rotation_.side < 0 ? "Lying flat" : kHeld[rotation_.side];
    held += " · " + (rotation_.axes ? rotation_.sensor + ", " + (rotation_.axes == 2 ? "two" : "three") + " axes" : rotation_.sensor);
    if (rotation_.turns && rotation_.locked) held += " · locked by the bar's shortcut";

    section("rotation", "Rotation", x, y, w);
    const float whenH = 52 + chipRows(ui_, "", when, 0, 0, inner, false) + 8, rowH = 64;
    card({x, y, w, whenH + 1 + rowH + 1 + rowH});
    label(ui_, "Turn the screen with the device", {x + 16, y + 8, inner, 20}, type::titleSmall, P.colorOnSurface);
    label(ui_, held, {x + 16, y + 28, inner, 18}, type::bodySmall, P.colorOnSurfaceVariant);
    chipRows(ui_, "display/rotate/mode/", when, x + 16, y + 52, inner, true);
    y += whenH;
    const auto divide = [&] { fill(ui_, {x + 16, y, inner, 1}, 0, fade(P.outlineVariant, 0.35f)), y += 1; };
    divide();
    const PillSpec set{.text = "This is upright", .variant = PillVariant::Tonal, .zoomHover = true, .enabled = rotation_.side >= 0};
    const float setW = pillWidth(ui_, set);
    listRow(ui_, "display/rotate/fix", {x + 4, y + 4, w - 8, rowH - 8},
            {.icon = "screen_rotation", .text = "Turns to the wrong side", .supportingText = "Hold the screen upright, then press the button", .trailingWidth = setW + 12, .flags = kNoHover});
    pillButton(ui_, "display/rotate/upright", x + w - 16 - setW, y + rowH / 2 - 20, set);
    y += rowH;
    divide();
    listRow(ui_, "display/rotate/flip", {x + 4, y + 4, w - 8, rowH - 8},
            {.icon = "swap_horiz", .text = "Swap left and right", .supportingText = "Upright is fine, but on its side it is upside down", .zoomHover = true, .trailingWidth = kSwitchW + 8, .flags = kClick});
    toggleSwitch(ui_, "display/rotate/flip/sw", x + w - 16 - kSwitchW, y + (rowH - kSwitchH) / 2, pointerPref("rotate_flip") != 0, true, false);
    y += rowH + 16;
}

}  // namespace settings
