// The glyphs that show a state by themselves (sound, network, Bluetooth, battery, the bell...): one
// drawing each, whose overlays (muted, headphones, charging, no internet...) are slots in its Lottie
// file and fade in and out, and whose level (volume, charge, signal) is the frame it stands on. Made
// in the glyph tool, brought in by scripts/import-glyphs.py.
//
// The buttons' own (Settings, Lock, Power, SwitchUser) have no state: each plays through once when the
// pointer comes onto its button, and ends as it began. DayNight is a sun or a moon and turns from one
// into the other. TileFloat shows tiled (0) or floating (100), previews the other pose once on hover,
// and turns back on leave if the mode did not change. Previous and Next play once on pointer entry or
// Previous and Next charge on hover and fire on click (once per mouseover), then play direct while hovering
// or without hover; Previous's "restart" overlay selects its restart sequence.
// Control, More, Notification, and AppsClose use level (0 closed, 100 open) with charge/fire/back-charge/reset
// on hover+click and direct morph when toggled without hover (or held with "direct" in `on`).
// Direction words in `on`: "" (right), "dirDown", "dirLeft", "dirUp" (mapped to arrowAngle for AppsClose).
#pragma once

#include "ui/kit/ui.hpp"

#include <cstdint>
#include <string>

namespace stillwater::ui::kit {

struct StateGlyph {
    enum Kind : uint8_t { None, Audio, Battery, Network, Notification, Clipboard, Desktop, Bluetooth, DayNight, Settings, Lock, Power, SwitchUser, TileFloat, Previous, Next, Control, More, AppsClose, Agent } kind = None;
    float level = 0;       // 0..100: the volume, the charge, the signal (see wifiLevel); DayNight: 0 day, 100 night
    std::string on;        // the overlays shown, a space between: "muted headphones". Not in the files: Bluetooth's
                           // "off" (the crossed icon in its place), DayNight's "warm" (in the warm light's colour)
    bool alarm = false;    // the battery's level in the error colour
    uint32_t plays = 0;    // counts up: the glyph plays through once (the bell rings, a clip lands)
    explicit operator bool() const { return kind != None; }
    bool operator==(const StateGlyph &) const = default;
};

// Which side's window-button dots TileFloat shows: right or left when all buttons sit there, none when split.
inline const char *tileFloatControls(const winbuttons::Layout &l) {
    return (!l.right.empty() && l.left.empty()) ? "controlsRight"
         : (!l.left.empty() && l.right.empty()) ? "controlsLeft"
         : "";
}

// Wi-Fi stands on one of three pictures: all arcs, one arc, the dot alone.
inline float wifiLevel(int strength) { return strength >= 67 ? 100.f : strength >= 34 ? 50.f : 0.f; }

// `on` flags for TileFloat: window-button side (right/left/none) and portrait layout when height > width.
inline std::string tileFloatOn(const winbuttons::Layout &l, int32_t width, int32_t height) {
    std::string s = tileFloatControls(l);
    if (height > width) {
        if (!s.empty()) s += ' ';
        s += "vertical";
    }
    return s;
}

// Bar edge (0 right, 1 left, 2 bottom, 3 top) -> popout direction word (empty = right).
inline const char *barPopoutDir(int edge) {
    switch (edge) {
    case 0: return "dirLeft";
    case 2: return "dirUp";
    case 3: return "dirDown";
    default: return "";
    }
}

// `key` names the instance: its level and overlays ease under it ("<slot>:<key>", so a bar that
// knows `key` as a target redraws only there). For a glyph that plays under the pointer it is also the
// id of the region the pointer comes onto. `ground`: what lies behind (the ring cut round the
// battery's bolt). `opacity` as a whole. `body`: the glyph's own colour where it isn't the surface's.
void drawStateGlyph(Ui &ui, const std::string &key, Box b, const StateGlyph &g, Rgba ground, float opacity = 1, const Rgba *body = nullptr);

}  // namespace stillwater::ui::kit
