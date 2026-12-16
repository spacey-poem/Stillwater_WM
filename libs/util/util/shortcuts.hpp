// User shortcuts and key remaps: shortcuts.conf in the config folder
// ($XDG_CONFIG_HOME/myshell), shared by the plugin (policy/shortcuts.cpp,
// which acts on them) and the Settings app (Input > Keyboard, which edits
// them and sends RELOAD_SHORTCUTS). No dependencies beyond the C++ library.
//
// A line per binding:
//   <mods> <keysym> <action> [argument...]
//   super+shift 0x73 screenshot
//   - 0xffc4 remap 0x1008ff13          F7 acts as the Volume up key
//   ctrl+alt 0x74 exec foot             a command line, the rest of the line
// <mods>: "-" or shift, ctrl, alt, super joined by '+'. <keysym>: hex.
// '#' starts a comment line. Unknown actions and malformed lines are skipped.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::shortcuts {

// The plugin's key() modifier bits (plugin.h MS_MOD_*), minus MS_MOD_MAIN
// (an alias of Super or Alt): a binding names the real keys.
enum : uint32_t { kShift = 1u << 0, kCtrl = 1u << 1, kAlt = 1u << 2, kSuper = 1u << 3, kModMask = 0xfu };

struct Binding {
    uint32_t mods = 0;
    uint32_t sym = 0;
    std::string action;  // an Action id
    std::string arg;     // remap: the target keysym (hex); exec: the command line
    bool operator==(const Binding &) const = default;
};

// What a shortcut can do. `key`: the action is that key pressed (the
// plugin runs it through its own key handling, so the shell's OSD and its
// claim on the media keys apply), 0 when the plugin does it directly.
struct Action {
    const char *id, *title, *icon, *group;
    uint32_t key;
};
const std::vector<Action> &actions();
const Action *action(std::string_view id);

// The keys a key can be remapped to: the multimedia and system keys. The
// plugin presses the target key; when nothing in the compositor takes it
// (play/pause and the like are usually the apps'), it runs `fallback`
// (an Action id, or null: nothing).
struct RemapTarget {
    uint32_t sym;
    const char *title, *icon, *fallback;
};
const std::vector<RemapTarget> &remapTargets();
const RemapTarget *remapTarget(uint32_t sym);

// Letters match whatever Shift did to them (A and a are one key).
uint32_t normalizeSym(uint32_t sym);
bool isModifierSym(uint32_t sym);
// True when `b` fires for this press.
bool matches(const Binding &b, uint32_t sym, uint32_t mods);

std::string modsText(uint32_t mods);  // "super+shift", "-" for none
uint32_t parseMods(std::string_view);
std::string hex(uint32_t sym);        // "0x1008ff13"

std::vector<Binding> parse(std::string_view text);
std::string serialize(const std::vector<Binding> &);
std::vector<Binding> load(const std::string &path);
// Written whole through a temporary file and a rename.
bool save(const std::string &path, const std::vector<Binding> &);

}  // namespace stillwater::shortcuts
