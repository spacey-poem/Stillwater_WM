// What the system's state looks like as a glyph (ui/kit/state_glyph.hpp): the bar's status icons and
// the control menu's buttons and tabs draw the same ones.
#pragma once

#include "services/ui_service.hpp"
#include "ui/kit/state_glyph.hpp"

namespace stillwater::ui {

// Below this the battery is low: its percent stands beside the icon, in the error colour.
inline constexpr int kBatteryLow = 20;
inline bool batteryLow(const svc::Battery &b) { return b.present && !b.plugged && b.percent < kBatteryLow; }
// Whether the network wants a look: connecting, failed, off, or no way through to the internet.
bool networkTrouble(const svc::Network &n);

kit::StateGlyph audioGlyph(const svc::Audio &a);
kit::StateGlyph networkGlyph(const svc::Network &n);
kit::StateGlyph batteryGlyph(const svc::Battery &b);
kit::StateGlyph bluetoothGlyph(const svc::Bluetooth &b);
// The display's: a sun in the light theme, a moon in the dark one, in the warm light's colour while that is on.
kit::StateGlyph displayGlyph(bool dark, bool warm);
// A shortcut's own glyph, by its id (none: its icon).
kit::StateGlyph shortcutGlyph(const std::string &id);

}  // namespace stillwater::ui
