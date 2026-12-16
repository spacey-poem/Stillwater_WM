#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace stillwater::video {

struct Choice {
    std::string value, label;
};

struct PlayerOption {
    std::string key, mpv, group, label, help;
    bool live = true;
    std::vector<Choice> choices;
};

using PrefMap = std::map<std::string, std::string>;

struct PlayerConfig {
    std::string preset = "balanced";
    PrefMap custom;
    PrefMap active;
};

// All tunable options for the compositor's built-in vo=libmpv OpenGL video player.
const std::vector<PlayerOption> &playerOptions();
const std::vector<Choice> &playerPresets();
std::string presetDescription(const std::string &preset);

PrefMap defaultPrefs();
PrefMap presetPrefs(const std::string &name);
PrefMap resolvePrefs(const std::string &preset, const PrefMap &custom, bool powerSaver);

std::string playerConfPath();
PlayerConfig readPlayerPrefs();
bool writePlayerPrefs(const std::string &preset, const PrefMap &custom, const PrefMap &active);

// Translates a resolved preference map into (mpv_option, value) pairs.
std::vector<std::pair<std::string, std::string>> mpvOptionsFor(const PrefMap &prefs);
// Translates a single changed option into (mpv_option, value) pairs for live updates.
std::vector<std::pair<std::string, std::string>> mpvOptionFor(const std::string &key, const std::string &value);

}  // namespace stillwater::video
