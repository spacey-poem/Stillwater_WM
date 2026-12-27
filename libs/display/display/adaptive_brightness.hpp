// Two-tone content-adaptive brightness for the panel (the original's
// adaptive_brightness.cpp, on the core's luminance grid and nodes).
//
// The backlight sits at one of two levels: normal ("base", what
// screen-backlight last set, in its state file) or boosted (the raw level in
// screen_brightness_boosted beside it, base × 1.25 until set, or the
// calibration's when following it), crossfading between them (fade_ms,
// smoothstep in the log domain). While boosted, the shroud holds back
// whatever shouldn't get the boost, at the user's opacity; mid-fade it
// scales with the backlight (shown delay_ms late, as a slow panel shows it).
// The shroud is a colour transform in the core (host shroud_set /
// item_shroud), not nodes: each item's own colours are scaled, so it follows
// every motion, menus and popups go with their window, and what shows
// through a translucent item is under its own item's shroud.
//
// Two tones. The UI (the shell's chrome, popouts, desktop, the lock screen,
// the plugin's nodes: the default cover) is light in a light theme and dark
// in a dark one. Each window is dark or bright from its mean linear
// luminance (hysteresis: dark below 0.06, bright again above 0.15),
// measured on the cells of the grid under the part of it that shows, its
// own shroud divided back out; unmeasured counts as bright. Video players
// (PiP windows and their controls, prefs.videoBoost) are dark, never
// measured. The rule: nothing light is ever shown unshrouded on a boosted
// backlight, and anything dark that shows boosts it.
//   - Boosted while a dark window or a dark UI is on the panel; light UI
//     and bright windows then under the shroud, dark ones not.
//   - A fullscreen window decides alone. Overview open: base.
//   - Someone else writing the backlight (the idle dim, brightnessctl)
//     pauses it until the backlight is back at base or a new base is set.
//   - The user's levels: a `screen-backlight set` (the state file) is the
//     new normal, the shell's boosted slider writes screen_brightness_
//     boosted; both are watched (inotify, read every 100 ms) and taken at
//     once, the panel staying as far into the boost as it was (no drop to
//     normal and fade back). Unclaimed brightness keys step the level on
//     screen here (stepScreen), never through the script while adapting.
// Not carried from the original: menus measured apart from their window,
// writing on the frame commit (written on the tick instead).
#pragma once

#include "display/backlight_model.hpp"
#include "stillwater/plugin.hpp"

#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace stillwater::iface {

struct AdaptivePrefs {
    bool enabled = false;
    double shroudAlpha = 0.10;
    int fadeMs = 1000;
    int delayMs = 0;
    double curve = 1.0;
    std::string points = "-";
    bool model = false;
    bool videoBoost = true;
    bool set(const std::string &key, const std::string &value);
    std::string serialize() const;
};

class AdaptiveBrightness {
public:
    // How it reaches the rest of the plugin.
    struct Env {
        const Host *host;
        const World *world;
        std::function<void(const std::string &)> broadcast;
        // A video player's window: PiP, or a player's controls over its video.
        std::function<bool(const Window &)> isVideo;
        std::function<bool()> overviewOpen;
    };
    explicit AdaptiveBrightness(Env env);
    ~AdaptiveBrightness();

    bool active() const { return prefs_.enabled && maxRaw_ > 0; }
    bool enabledPref() const { return prefs_.enabled; }
    std::string prefsReport() const;
    bool setPref(const std::string &key, const std::string &value);
    void setDarkUi(bool dark);
    void setTesting(bool on);
    void onGrid(const float *grid, uint32_t gw, uint32_t gh, uint32_t outW, uint32_t outH);
    // Somebody else has the screen (true), or it is ours again: what the panel shows is the level then.
    void away(bool on);
    // A timer of its own: true if it was.
    bool timer(ms_handle t);
    // A window the core told of (before its first frame): under the shroud
    // at once unless it's a video (the default cover is the UI's).
    void windowSeen(const Window &w);
    void windowGone(uint64_t id) {
        wins_.erase(id);
        sentCover_.erase(id);
    }
    std::string backlightState() const;
    std::string status() const;
    // The brightness keys, unclaimed: `percent` of max on the level on
    // screen (boosted, unless following the calibration: then normal, the
    // boost kept on top). False when not adapting (the script's job).
    bool stepScreen(int percent);
    // The normal level set to `percent` of max (Settings' slider), the
    // boost kept on top. False when not adapting.
    bool setScreen(int percent);
    // The normal level in percent; -1 when not adapting.
    int normalPercent() const;
    // The screen is at its boosted level now (the OSD's "boosted").
    bool boostedNow() const { return active() && boostWanted_ && !paused_ && boostLevel() > 1.0001; }
    // EVENT:LUMINANCE <output> <mean> <centre> <p90> of the last grid ("" before one).
    std::string luminanceLine() const;
    // Shrouds off, the backlight back at base (unload, disabled).
    void start();
    void stop();

private:
    struct WinState {
        bool haveY = false, dark = false;
        double yLog = 0.0, yTargetLog = 0.0;
        double cover = 1.0;  // 0 gets the boost .. 1 held at base
    };
    static constexpr double kDarkY = 0.06, kBrightY = 0.15, kFloorY = 0.002;
    static constexpr double kYFallTauS = 0.8, kLessLightTauS = 0.05, kMoreLightTauS = 0.33;
    static constexpr int kTestHoldMs = 1500, kTestMaxMs = 60000;
    static constexpr double kSettled = 0.004, kDefaultBoost = 1.25;
    static constexpr uint32_t kTickMs = 16, kPollMs = 1000, kSampleMs = 125;

    bool openDevice();
    int readRaw() const;
    int readStateLevel() const;
    bool writeRaw(int raw);
    void writeLevel(int raw);
    void adoptHardware();
    int readBoostedLevel() const;
    bool writeBoostedLevel(int raw);
    bool writeStateLevel(int raw);
    void openWatch();
    void readWatch();
    // A level changed (the normal one, the boosted one, or both): taken at
    // once, as far into the boost as before.
    void levelsChanged(bool normal, bool boosted);
    void setNormalRaw(int raw);
    double intoBoost() const;
    void applyNow();
    bool following() const { return prefs_.model && !model_.empty(); }
    double currentAlpha() const;
    int boostedRaw() const;
    double boostLevel() const;
    bool shownOnPanel(const Window &w) const;
    bool forcedDark(const Window &w) const { return prefs_.videoBoost && env_.isVideo(w); }
    bool uiExposed() const;
    bool wantBoost() const;
    void setLevelNow(double l) { level_ = rampFrom_ = rampTo_ = l; }
    double shroudLevel() const;
    double shroudT() const;
    void setPaused(bool paused);
    void scheduleTick();
    void tick();
    void poll();
    void publishState();
    void syncShrouds();
    void clearShrouds();
    double coverOf(const Window &w) const;
    std::string configPath() const;
    void load();
    void save() const;

    Env env_;
    AdaptivePrefs prefs_;
    BacklightModel model_;
    std::string sysfsDir_, stateFile_, boostedFile_;
    int maxRaw_ = 0, base_ = 0, lastWritten_ = -1, boostedSet_ = -1;
    int lastStateLevel_ = -1;
    double level_ = 1.0, rampFrom_ = 1.0, rampTo_ = 1.0;
    uint64_t rampStartMs_ = 0, lastTickMs_ = 0;
    bool paused_ = false, boostWanted_ = false, darkUi_ = false;
    uint64_t testUntilMs_ = 0, testPhaseMs_ = 0;
    bool testBoost_ = false;
    std::deque<std::pair<uint64_t, double>> levelHistory_;
    std::map<uint64_t, WinState> wins_;
    ms_handle tickTimer_ = 0, pollTimer_ = 0, watchTimer_ = 0;
    int watchFd_ = -1;
    static constexpr uint32_t kWatchMs = 100;
    // What the core has (shroud_set, item_shroud per window).
    float sentT_ = -1.f, sentDefault_ = -1.f;
    std::map<uint64_t, float> sentCover_;
    std::string sentState_;
    double mean_ = -1.0, centre_ = 0.0, p90_ = 0.0;
};

}  // namespace stillwater::iface
