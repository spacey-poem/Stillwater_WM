#include "shell_ui/bar/status_glyphs.hpp"

#include <algorithm>

namespace stillwater::ui {

using kit::StateGlyph;

namespace {
bool noInternet(const svc::Network &n) { return n.internet == 1 || n.internet == 2 || n.internet == 3; }
}  // namespace

bool networkTrouble(const svc::Network &n) {
    if (!n.present) return true;
    if (n.wiredPrimary) return noInternet(n);
    return n.connecting || !n.failedSsid.empty() || n.portal || !n.wifiConnected || noInternet(n);
}

StateGlyph audioGlyph(const svc::Audio &a) {
    StateGlyph g{StateGlyph::Audio, float(std::clamp(a.outVolume, 0, 100)), "", false, 0};
    if (!a.present || a.outMuted) g.on = "muted ";
    // What it plays through; plain speakers say nothing.
    if (a.outKind == "headphones") g.on += "headphones";
    else if (a.outBluetooth) g.on += "wireless";
    else if (a.outKind == "laptop" || a.outKind == "hdmi" || a.outKind == "network") g.on += a.outKind;
    if (!g.on.empty() && g.on.back() == ' ') g.on.pop_back();
    return g;
}

StateGlyph networkGlyph(const svc::Network &n) {
    StateGlyph g{StateGlyph::Network, 100, "", false, 0};
    if (n.present && n.wiredPrimary) {
        g.on = noInternet(n) ? "lan noInternet" : "lan";
        return g;
    }
    g.on = "wifi";
    if (!n.present || !n.wifiEnabled) g.on += " disconnected";
    else if (n.connecting) g.on += " connecting";
    else if (!n.failedSsid.empty()) g.on += " error";
    else if (!n.wifiConnected) g.on += " disconnected";
    else {
        g.level = kit::wifiLevel(n.strength);
        if (n.portal || noInternet(n)) g.on += " noInternet";
    }
    return g;
}

StateGlyph batteryGlyph(const svc::Battery &b) {
    return {StateGlyph::Battery, float(std::clamp(b.percent, 0, 100)), b.charging ? "charging" : b.plugged ? "plugged" : "", batteryLow(b), 0};
}

StateGlyph bluetoothGlyph(const svc::Bluetooth &b) {
    StateGlyph g{StateGlyph::Bluetooth, 0, "", false, 0};
    if (!b.powered) g.on = "off";
    else g.on = std::string(b.discovering ? "scanning " : b.connected > 0 ? "connected " : "") +  // the waves run where the dots stand
                 (b.discoverable ? "visible " : "");
    if (!g.on.empty() && g.on.back() == ' ') g.on.pop_back();
    return g;
}

StateGlyph displayGlyph(bool dark, bool warm) { return {StateGlyph::DayNight, dark ? 100.f : 0.f, warm ? "warm" : "", false, 0}; }

StateGlyph shortcutGlyph(const std::string &id) {
    return {id == "settings" ? StateGlyph::Settings : id == "accounts" ? StateGlyph::SwitchUser : id == "power" ? StateGlyph::Power : StateGlyph::None, 0, "", false, 0};
}

}  // namespace stillwater::ui
