// Light/dark: the compositor's flag, and what it takes to make the rest of the
// session follow it (gsettings color-scheme + gtk-theme, KDE's kdeglobals).
// It used to be telemetry-service's AppearanceManager that did this.
#pragma once

#include <functional>
#include <string>

namespace stillwater::svc {

class ColorScheme {
public:
    struct Env {
        // Runs a shell command, detached (Host::processSpawn with a tag).
        std::function<void(const std::string &cmd, const std::string &tag)> run;
        // The flag changed (not on the first sync).
        std::function<void(bool dark)> changed;
    };
    explicit ColorScheme(Env env) : env_(std::move(env)) {}

    // -1 unknown, 0 light, 1 dark.
    int state() const { return state_; }
    bool dark() const { return state_ == 1; }

    // Adopts a remembered value (stash) without touching the system.
    void restore(int state) { state_ = state; }
    // Another account came on screen: its flag, without touching the system's settings (those
    // are the session owner's).
    // An account coming on screen with its flag: what is on screen follows, and so do its apps
    // (apply: its gsettings, gtk-theme, KDE scheme, run as it), even when the flag is the same
    // as the last account's: its own settings may say otherwise.
    void adopt(bool dark) {
        accent_.clear();  // another account's dconf: its accent is written again
        apply(dark);
        if (state_ == (dark ? 1 : 0)) return;
        state_ = dark ? 1 : 0;
        if (env_.changed) env_.changed(dark);
    }
    // The session owner's choice while another account is on screen: the system's settings
    // only (the flag, what is on screen, stays the other account's).
    void applySystem(bool dark) { apply(dark); }
    // First start with nothing remembered: reads gsettings' color-scheme once.
    void syncFromSystem();
    // The one entry point: flips the flag, writes the system's settings, fires changed().
    void set(bool dark);

    // gsettings' accent-color only (the rest of the UI follows the theme itself): the named
    // colour nearest to `hex` ("#rrggbb", the scheme's primary), written when it changed.
    void setAccent(const std::string &hex);
    // "blue", "teal", ... (GNOME's nine); "" if `hex` isn't a colour.
    static std::string accentName(const std::string &hex);

    // The commands set() runs, for tests.
    static std::string gsettingsCommand(const char *key, const char *value);
    static const char *schemeValue(bool dark) { return dark ? "prefer-dark" : "default"; }
    static const char *gtkTheme(bool dark) { return dark ? "adw-gtk3-dark" : "adw-gtk3"; }
    static const char *kdeScheme(bool dark) { return dark ? "BreezeDark" : "BreezeLight"; }

private:
    void apply(bool dark);
    Env env_;
    int state_ = -1;
    std::string accent_;  // the name last written
};

}  // namespace stillwater::svc
