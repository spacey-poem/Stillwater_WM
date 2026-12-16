// Mouse & touchpad: the core's input prefs over myshell-wm.sock, the same
// commands the Qt Settings' PointerPage sends (WindowManagerClient):
//   GET_INPUT            -> EVENT:INPUT key=value ...
//   SET_INPUT key value  -> the plugin saves input.conf and applies it to the devices
// The keys and defaults are the plugin's (util/config.cpp kInputDefaults).
#pragma once
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace settings {

using InputPrefs = std::map<std::string, double>;

// The defaults, every key present.
const InputPrefs &inputDefaults();
// Settings > Keyboard's keys in the same set (sticky modifiers, Shift double tap, the Caps
// Lock key: the plugin's key_modes), apart so the Mouse page's reset leaves them be.
const InputPrefs &keyboardDefaults();
// The core's current set over the socket; empty when it didn't answer.
InputPrefs fetchInputPrefs();
// Parses "EVENT:INPUT k=v k=v" (exposed for the test).
InputPrefs parseInputEvent(const std::string &line);
bool sendInputPref(const std::string &key, double value);

// Sticky modifiers in games (the plugin's policy/game_keys.cpp):
//   GET_GAME_KEYS                       -> EVENT:GAME_KEYS {"on","apps","last","detected"}
//   SET_GAME_APPS add|remove <app id>   the person's list (game_apps.conf), saved by the plugin
struct GameKeys {
    bool reached = false, on = true;
    std::vector<std::string> apps;  // the person's list
    std::string last;               // the last focused app other than Settings
    std::vector<std::pair<std::string, std::string>> detected;  // open apps taken for games: app id, why
    bool operator==(const GameKeys &) const = default;
};
GameKeys parseGameKeys(const std::string &line);
GameKeys fetchGameKeys();
bool sendGameApp(const std::string &verb, const std::string &app);

// A connection to myshell-wm.sock (250 ms send/receive timeouts), -1 when
// the compositor isn't there; and a whole line written to it.
int connectWm();
bool sendLine(int fd, const std::string &line);

}  // namespace settings
