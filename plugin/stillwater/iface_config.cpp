// Settings files, the same as the original compositor's (server.cpp,
// input_prefs.cpp), so the two share them:
//   dock_width.conf        <width>
//   shell_layout.conf      <uid> <sidebar|topbar> [compact]   (one per account; mac/ultra read as these)
//   input.conf             key=value per line

#include "util/config.hpp"
#include "util/machine_config.hpp"

#include "interface.hpp"
#include "util/account.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace stillwater::iface {

// A machine setting (util/machine_config.hpp): its machine file when that folder exists.
static std::string machineOrConfig(std::string_view file) {
    const std::string m = stillwater::machinePath(std::string(file));
    return m.empty() ? configPath(file) : m;
}

// InputPrefs' keys and defaults (input_prefs.hpp), in its order.
static const char *const kInputDefaults[][2] = {
    {"mouse_speed", "0"},    {"mouse_accel", "1"},    {"mouse_scroll", "1"},
    {"mouse_natural", "0"},  {"touchpad_speed", "0"}, {"touchpad_scroll", "1"},
    {"touchpad_swipe", "1"}, {"tap_to_click", "1"},   {"touchpad_natural", "1"},
    {"mouse_debounce_ms", "0"}, {"wheel_debounce_ms", "0"},
    // A pen: its buttons and its other end (ms_pen_action), how soft it feels.
    {"pen_button", "1"}, {"pen_button2", "2"}, {"pen_eraser", "3"}, {"pen_pressure", "0"},
    // The keyboard (pushInput's key_modes): sticky modifiers and how long they wait, a
    // double-tapped Shift as Caps Lock, what the Caps Lock key is (ms_caps_key).
    {"sticky_keys", "0"},    {"sticky_ms", "3000"},   {"shift_caps", "0"},
    {"caps_key", "0"},       {"debounce_ms", "0"},    {"games_keys_off", "1"},
    // A game on a workspace of its own (Super+-), and while it has the focus only workspace keys.
    {"game_workspace", "1"},
    // Floating containers, and small always-on-top windows put in one (roles/float_containers.cpp).
    {"float_containers", "1"}, {"float_on_top", "1"},
    // The on-screen keyboard (glue/osk_glue.cpp): floating, not at the edge; the left edge; the floating one's place.
    {"osk_float", "0"}, {"osk_left", "0"}, {"osk_top", "0"}, {"osk_box", "-"},
    // When it comes by itself: never, a text field touched, clicked too; whether password fields show and say the keys.
    {"osk_auto", "1"}, {"osk_secret", "0"},
    // The screen turns with the machine (glue/rotation_glue.cpp): when, held as it is, how the sensor sits.
    {"rotate_auto", "1"}, {"rotate_lock", "0"}, {"rotate_hand", "0"}, {"rotate_up", "0"}, {"rotate_flip", "0"},
    // Full UI mode (experimental; roles/floating.cpp): each workspace tiled or its windows over one another;
    // whether a new one starts the second way; the numbered ones left otherwise than they start ("3,t5": 3 floating,
    // 5 tiled; "-": none).
    {"floating_windows", "0"}, {"floating_start", "0"}, {"floating_numbers", "-"},
    // There an X11 app's windows open on a floating workspace (roles/x11_places.cpp).
    {"x11_floating", "1"},
};

void Interface::loadSettings() {
    if (std::ifstream in(machineOrConfig("dock_width.conf")); in) {
        int w = 0;
        if (in >> w) settings_.dockWidth = std::clamp(w, 32, 96);
    }
    settings_.sideIcon = std::clamp(settings_.dockWidth, 54, 76) - 12;  // (before it had a size of its own it went by the breadth)
    if (std::ifstream in(machineOrConfig("side_icon.conf")); in) {
        int px = 0;
        if (in >> px) settings_.sideIcon = std::clamp(px, 28, 64);
    }
    if (std::ifstream in(machineOrConfig("island_icon.conf")); in) {
        int px = 0;
        if (in >> px) settings_.islandIcon = std::clamp(px, 20, 44);
    }
    loadShellLayout();
    for (auto &kv : kInputDefaults) settings_.input[kv[0]] = kv[1];
    settings_.input["MYSHELL_SENTENCE_GESTURES_ENABLED"] = "0";
    if (std::ifstream in(machineOrConfig("input.conf")); in) {
        std::string line;
        while (std::getline(in, line)) {
            auto eq = line.find('=');
            if (eq != std::string::npos && settings_.input.count(line.substr(0, eq))) settings_.input[line.substr(0, eq)] = line.substr(eq + 1);
        }
    }
}

// shell_layout.conf: a line per account ("<uid> <layout> [compact|ultra]");
// the account on screen's (roles/user_switch.cpp) is the one in force.
uint32_t Interface::layoutUid() const { return ownerUid(); }

void Interface::loadShellLayout() {
    settings_.shellLayout = "sidebar";
    settings_.shellCompact = 0;
    settings_.sideStyle = "islands";
    settings_.barEdge = "right";
    settings_.barStyle.clear();
    settings_.barBuiltin.clear();
    settings_.barStyleHeight = 0;
    settings_.barStyleFloat = settings_.barShrink = false;
    styleThickness_ = 0;
    std::string styleWord;
    // The compositor's file first; without a line for this account there, the account's own
    // (its mirror): a person who ran the compositor themselves before (phase 7 moved it to an
    // account of its own) keeps the layout they had.
    const std::string me = std::to_string(layoutUid());
    const std::string own = stillwater::account::configHome() + "/stillwater/shell_layout.conf";
    std::string path = configPath("shell_layout.conf");
    bool ownFile = false;
    {
        bool found = false;
        if (std::ifstream in(path); in)
            for (std::string line; std::getline(in, line);)
                if (std::istringstream f(line); (f >> line) && line == me) found = true;
        if (!found && own != path && ::access(own.c_str(), R_OK) == 0) path = own, ownFile = true;
    }
    if (std::ifstream in(path); in) {
        const bool primary = layoutUid() == primaryUid() || ownFile;
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream f(line);
            std::string first, word;
            if (!(f >> first)) continue;
            if (std::isdigit(static_cast<unsigned char>(first[0]))) {
                if (first != me || !(f >> word)) continue;
            } else {
                if (!primary) continue;
                word = first;  // the pre-per-account form: the primary's
            }
            // The density word after it is the core's to decide (normalizeShellLayout).
            if (word == "sidebar" || word == "topbar" || word == "bottombar" || word == "mac") normalizeShellLayout(word);
            // Then the sidebar's style and its bar's edge, in any order (absent: the islands).
            for (std::string w; f >> w;) {
                if (w == "islands" || w == "bar") settings_.sideStyle = w;
                else if (w == "right" || w == "left") settings_.barEdge = w;
                else if (w.rfind("style=", 0) == 0) styleWord = w.substr(6);
                else if (w.rfind("height=", 0) == 0) settings_.barStyleHeight = std::max(0, std::atoi(w.c_str() + 7));
                else if (w.rfind("builtin=", 0) == 0) settings_.barBuiltin = w.substr(8);
                else if (w == "float") settings_.barStyleFloat = true;
                else if (w == "shrink") settings_.barShrink = true;
                else if (w == "bottom" && settings_.shellLayout == "sidebar" && settings_.sideStyle == "bar") {
                    settings_.shellLayout = "bottombar";
                }
            }
        }
    }
    // An installable style (glue/bar_style_glue.cpp): the words above follow it; gone (its .so
    // removed), the words stand.
    if (!styleWord.empty()) barStyleAdopt(styleWord);
}

void Interface::saveDockWidth() const {
    if (std::ofstream out(machineOrConfig("dock_width.conf"), std::ios::trunc); out) out << settings_.dockWidth << "\n";
}

void Interface::saveIslandIcon() const {
    if (std::ofstream out(machineOrConfig("island_icon.conf"), std::ios::trunc); out) out << settings_.islandIcon << "\n";
}

void Interface::saveSideIcon() const {
    if (std::ofstream out(machineOrConfig("side_icon.conf"), std::ios::trunc); out) out << settings_.sideIcon << "\n";
}

void Interface::saveShellLayout() const {
    // Other accounts' lines are kept; ours is replaced.
    const std::string path = configPath("shell_layout.conf");
    const std::string me = std::to_string(layoutUid());
    std::string kept;
    if (std::ifstream in(path); in) {
        std::string line;
        while (std::getline(in, line)) {
            std::istringstream f(line);
            std::string first;
            if (!(f >> first) || !std::isdigit(static_cast<unsigned char>(first[0])) || first == me) continue;
            kept += line + "\n";
        }
    }
    if (std::ofstream out(path, std::ios::trunc); out) {
        out << kept << me << " " << settings_.shellLayout
            << (settings_.shellCompact == 1 ? " compact" : "") << " " << settings_.sideStyle << " "
            << settings_.barEdge << (settings_.barStyle.empty() ? "" : " style=" + settings_.barStyle)
            << (settings_.barStyle.empty() || settings_.barBuiltin.empty() ? "" : " builtin=" + settings_.barBuiltin)
            << (settings_.barStyle.empty() || settings_.barStyleHeight <= 0 ? "" : " height=" + std::to_string(settings_.barStyleHeight))
            << (settings_.barStyle.empty() || !settings_.barStyleFloat ? "" : " float") << (settings_.barShrink ? " shrink" : "") << "\n";
    }
}

void Interface::saveInput() const {
    const std::string path = machineOrConfig("input.conf");
    std::vector<std::string> extra;
    if (std::ifstream in(path); in) {
        std::string line;
        while (std::getline(in, line)) {
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = line.substr(0, eq);
            bool known = false;
            for (auto &kv : kInputDefaults) {
                if (key == kv[0]) { known = true; break; }
            }
            if (!known) extra.push_back(line);
        }
    }
    if (std::ofstream out(path, std::ios::trunc); out) {
        for (auto &kv : kInputDefaults) out << kv[0] << "=" << settings_.input.at(kv[0]) << "\n";
        for (const auto &line : extra) out << line << "\n";
    }
}

// The Mouse & touchpad settings onto the core's input devices.
void Interface::pushInput() const {
    auto num = [&](const char *k, float def) {
        auto it = settings_.input.find(k);
        return it == settings_.input.end() ? def : std::strtof(it->second.c_str(), nullptr);
    };
    ms_input_config c{};
    c.mouse_speed = num("mouse_speed", 0.f);
    c.mouse_scroll = num("mouse_scroll", 1.f);
    c.touchpad_speed = num("touchpad_speed", 0.f);
    c.touchpad_scroll = num("touchpad_scroll", 1.f);
    c.touchpad_swipe = num("touchpad_swipe", 1.f);
    c.mouse_accel = num("mouse_accel", 1.f) != 0.f;
    c.mouse_natural = num("mouse_natural", 0.f) != 0.f;
    c.tap_to_click = num("tap_to_click", 1.f) != 0.f;
    c.touchpad_natural = num("touchpad_natural", 1.f) != 0.f;
    c.sentence_gestures = num("MYSHELL_SENTENCE_GESTURES_ENABLED", 0.f) != 0.f;
    c.mouse_debounce_ms = uint32_t(std::clamp(num("mouse_debounce_ms", 0.f), 0.f, 200.f));
    c.wheel_debounce_ms = uint32_t(std::clamp(num("wheel_debounce_ms", 0.f), 0.f, 500.f));
    auto act = [&](const char *k, float def) { return uint32_t(std::clamp(num(k, def), 0.f, float(MS_PEN_NOTHING))); };
    c.pen_button = act("pen_button", MS_PEN_RIGHT);
    c.pen_button2 = act("pen_button2", MS_PEN_MIDDLE);
    c.pen_eraser = act("pen_eraser", MS_PEN_ERASER);
    c.pen_pressure = num("pen_pressure", 0.f);
    host.inputConfig(c);
    keyModesPush();
}

// The keyboard settings to the core; while a game has the focus (policy/game_keys.cpp) without
// sticky modifiers and Shift's double tap, and the Caps Lock key as Caps Lock where it was the
// launcher's (a remap to another key stays).
void Interface::keyModesPush() const {
    auto num = [&](const char *k, float def) {
        auto it = settings_.input.find(k);
        return it == settings_.input.end() ? def : std::strtof(it->second.c_str(), nullptr);
    };
    ms_key_modes k{};
    k.sticky = num("sticky_keys", 0.f) != 0.f;
    k.sticky_ms = uint32_t(std::clamp(num("sticky_ms", 3000.f), 200.f, 60000.f));
    k.double_ms = 400;
    k.shift_caps = num("shift_caps", 0.f) != 0.f;
    k.caps_key = uint32_t(std::clamp(num("caps_key", 0.f), 0.f, float(MS_CAPS_OFF)));
    k.game = gameMode_ ? 1 : 0;
    k.debounce_ms = uint32_t(std::clamp(num("debounce_ms", 0.f), 0.f, 200.f));
    if (gameKeysOff()) {
        k.sticky = 0;
        k.shift_caps = 0;
        if (k.caps_key == MS_CAPS_ACTION) k.caps_key = MS_CAPS_LOCK;
    }
    host.keyModes(k);
}

}  // namespace stillwater::iface
