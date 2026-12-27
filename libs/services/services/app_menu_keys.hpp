#pragma once
// Parses normalized shortcut strings ("Ctrl+S", "Ctrl+Shift+P", "Ctrl+K Ctrl+O", "Alt+Left", "F11")
// into X11 keysym chord sequences for MS_REMOTE_KEYSYM dispatch.
// Strict: returns an empty vector if any token or chord isn't recognized, so a partial/wrong
// shortcut is never sent to an app. Pure C++20, no external dependencies.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::svc {

struct KeyStroke {
    bool ctrl = false;
    bool alt = false;
    bool shift = false;
    bool super = false;
    uint32_t keysym = 0;  // X11 keysym (XK_*)
    bool operator==(const KeyStroke &) const = default;
};

// Parses one or more whitespace-separated chords. Returns empty on any invalid token.
std::vector<KeyStroke> parseShortcutSequence(std::string_view text);

// Canonical display form ("Ctrl+K Ctrl+O"), or "" if invalid.
std::string canonicalShortcut(std::string_view text);

}  // namespace stillwater::svc
