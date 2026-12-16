#include "video/player_prefs.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <unistd.h>

using namespace stillwater::video;
namespace fs = std::filesystem;

namespace {
void check(bool b, const char *msg) {
    if (!b) {
        std::cerr << "Assertion failed: " << msg << "\n";
        std::exit(1);
    }
}
}  // namespace

int main() {
    check(playerOptions().size() == 21, "21 video player options");
    check(playerPresets().size() == 5, "5 presets");

    const auto def = defaultPrefs();
    const auto bal = presetPrefs("balanced");
    const auto sav = presetPrefs("saver");
    const auto qual = presetPrefs("quality");
    check(def == bal, "balanced matches defaults");
    check(sav.at("fpsCap") == "30" && sav.at("bufferMiB") == "400" && sav.at("fboFormat") == "rgba8", "saver preset");
    check(qual.at("scale") == "spline36" && qual.at("dither") == "fruit" && qual.at("toneMapping") == "bt.2390", "quality preset");

    check(resolvePrefs("auto", {}, true) == sav, "auto resolves to saver on power-saver");
    check(resolvePrefs("auto", {}, false) == bal, "auto resolves to balanced otherwise");

    PrefMap custom = bal;
    custom["scale"] = "lanczos";
    check(resolvePrefs("custom", custom, true).at("scale") == "lanczos", "custom uses user map");

    const auto mpvOpts = mpvOptionsFor(sav);
    bool hasVf = false, hasBuf = false, hasFast = false;
    for (const auto &[k, v] : mpvOpts) {
        if (k == "vf" && v == "fps=30") hasVf = true;
        if (k == "demuxer-max-bytes" && v == "400MiB") hasBuf = true;
        if (k == "vd-lavc-fast" && v == "yes") hasFast = true;
    }
    check(hasVf && hasBuf && hasFast, "mpv options mapped");

    const fs::path tmp = fs::temp_directory_path() / ("settings-player-" + std::to_string(getpid()));
    fs::remove_all(tmp);
    setenv("XDG_CONFIG_HOME", tmp.c_str(), 1);
    check(writePlayerPrefs("custom", custom, custom), "write player.conf");
    const auto loaded = readPlayerPrefs();
    check(loaded.preset == "custom", "read preset");
    check(loaded.custom.at("scale") == "lanczos", "read custom scale");
    check(loaded.active.at("scale") == "lanczos", "read active scale");
    fs::remove_all(tmp);

    std::cout << "PlayerPrefs presets, resolution, mpv mapping, and persistence verified\n";
    return 0;
}
