// Input > Keyboard's link to the compositor (plugin policy/shortcuts.cpp):
//   - KeyCapture: the shortcut setter's listening connection. While it is
//     on, the compositor sends every key press here (media and power keys
//     included) and lets nothing else act on it:
//       CAPTURE_KEYS 1|0  ->  EVENT:CAPTURED_KEY <keysym hex> <mods>
//                             EVENT:CAPTURED_KEY_UP <keysym hex> <mods>
//   - shortcuts.conf (util/shortcuts.hpp) read and written here, then
//     RELOAD_SHORTCUTS so the compositor picks it up.
//   - the names shown for keys and combinations.
#pragma once
#include "util/shortcuts.hpp"
#include <string>
#include <vector>

namespace settings {

struct CapturedKey {
    uint32_t sym = 0, mods = 0;
    bool pressed = true;
};

class KeyCapture {
public:
    ~KeyCapture() { stop(); }
    bool start();  // false: the compositor isn't reachable
    void stop();
    bool active() const { return fd_ >= 0; }
    int fd() const { return fd_; }
    // What arrived since the last call; closes itself on a hang-up.
    std::vector<CapturedKey> take();

private:
    int fd_ = -1;
    std::string buf_;
};

// Parses one EVENT:CAPTURED_KEY[_UP] line (exposed for the test).
bool parseCapturedKey(const std::string &line, CapturedKey &out);

std::string shortcutsPath();
std::vector<stillwater::shortcuts::Binding> loadShortcuts();
// Saves, then asks the compositor to reload. `reached`: it answered.
bool saveShortcuts(const std::vector<stillwater::shortcuts::Binding> &, bool &reached);

// "F7", "Volume up", "A", "Enter"
std::string keyName(uint32_t sym);
// {"Super", "Shift", "S"}
std::vector<std::string> comboParts(uint32_t mods, uint32_t sym);
std::string comboText(uint32_t mods, uint32_t sym);  // "Super + Shift + S"
// The modifier bit a modifier key sets (0 for others).
uint32_t modBitOf(uint32_t sym);

// The compositor's own bindings (policy/keys.cpp, interface.cpp onKey):
// shown for reference and to warn when a new shortcut covers one.
struct BuiltinShortcut {
    uint32_t mods, sym;
    const char *keys, *title;
};
const std::vector<BuiltinShortcut> &builtinShortcuts();
const BuiltinShortcut *builtinFor(uint32_t mods, uint32_t sym);

}  // namespace settings
