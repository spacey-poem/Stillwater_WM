// The shell's palette for the plugin's own drawing: app_theme.json, which
// telemetry-service's appearance code writes whenever the theme changes
// (its MyShell.Ui Theme roles: the Material scheme, dark or light, the UI
// font). No Qt: the file is the contract, as for the shell's apps
// (sdk/include/myshell/themesource.h in the MyShell repo).
#pragma once

#include "util/window_buttons.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace stillwater::ui {

struct Rgba {
    float r = 0, g = 0, b = 0, a = 1;
    bool operator==(const Rgba &) const = default;
};

// Qt.alpha(c, a).
inline Rgba alpha(Rgba c, float a) { return {c.r, c.g, c.b, a}; }
// Qt.tint(base, over): over composited onto base.
inline Rgba tint(Rgba base, Rgba over) {
    const float a = over.a;
    return {base.r + (over.r - base.r) * a, base.g + (over.g - base.g) * a, base.b + (over.b - base.b) * a, base.a};
}

// A named curve of the motion style (Theme.motion in the QML; the user picks
// the style in Settings): a Qt BezierSpline (control, control, end per
// segment, from 0,0 to 1,1) and its duration, plain and firm (no overshoot).
struct Motion {
    std::vector<float> curve, firmCurve;
    int duration = 250, firmDuration = 250;
    float omega = 0;  // the style's spring stiffness (DockSpring's), 0 if the file has none
    bool operator==(const Motion &) const = default;
};

struct ThemeMaps {
    std::map<std::string, Rgba> scheme;
    std::map<std::string, Rgba> schemes[2];  // [0] light, [1] dark, from "schemes"
    std::map<std::string, Motion> motion;    // "quick", "standard", "fade", ...

    bool operator==(const ThemeMaps &o) const {
        return scheme == o.scheme &&
               schemes[0] == o.schemes[0] &&
               schemes[1] == o.schemes[1] &&
               motion == o.motion;
    }
};

inline std::shared_ptr<const ThemeMaps> emptyThemeMaps() {
    static const auto empty = std::make_shared<ThemeMaps>();
    return empty;
}

struct Style;  // ui/style.hpp

struct Theme {
    uint64_t stamp = 0;
    bool dark = false;
    bool glass = true;        // blurPopouts
    bool glassWindows = true; // blurWindows
    bool islands = true;      // glassStyle == "islands": the cards may be translucent
    float cardOpacity = 1.f;  // surfaceOpacity.card / 100 (Theme.glassCardOpacity)
    bool glassDock = false;   // blurDock (Settings > Blur > Dock): the dock and the islands on glass
    float dockOpacity = 0.6f; // surfaceOpacity.dock / 100 (Theme.dockOpacity: the dock's tint over its blur)
    bool glassBar = false;    // blurBar / [Blur] bar (Settings > Blur > Top bar): the top bar on glass, tinted by dockOpacity
    float sheetOpacity = -1;  // surfaceOpacity.shelf / 100 (Theme.glassSheetOpacity); -1 automatic
    float barOpacity = -1;    // surfaceOpacity.bar / 100: a window's titlebar over its glass; -1 not set (titlebarOpacity())
    float titlebarOpacity() const { return barOpacity >= 0 ? barOpacity : 0.65f; }  // Settings' default
    std::string font = "Sans Serif";
    winbuttons::Layout windowButtons;  // [WindowButtons] layout: which buttons a window has, and at which end (kit/window_chrome.hpp)
    // The glass lens (TelemetryService.conf [Blur] lens*, Settings > Windows > Glass lens: what the
    // compositor's glass uses), for glass an app draws itself (ui/glass_panel.hpp).
    float lensBand = 14.f;    // px from the edge the bend reaches
    float lensBend = 10.f;    // px at the edge (0: no lens)
    float lensCurve = 2.2f;   // the bend's curve, 1 linear .. 8
    bool lensRgbSplit = false;
    // The rim's bloom ([Frame] bloomStrength*/bloomReflect*Pct; [0] light, [1] dark): how much a
    // glass's ring is lit (0: not at all).
    float bloomStrength[2] = {0.25f, 0.25f};
    float bloomReflect[2] = {1.f, 1.f};
    float ringLight() const { return bloomStrength[dark ? 1 : 0] * bloomReflect[dark ? 1 : 0]; }

    std::shared_ptr<const ThemeMaps> maps = emptyThemeMaps();
    // How the kit's controls look and move ([Style] name): null is the built-in one.
    std::shared_ptr<const Style> style;
    // Without one: for what asks for a password or a yes, which has to look as people know it.
    Theme plain() const {
        Theme t = *this;
        t.style = nullptr;
        return t;
    }

    const std::map<std::string, Motion> &motion() const {
        return maps ? maps->motion : emptyThemeMaps()->motion;
    }

    // A curve by name, the style's before the theme's ("standard" if there's no such one, else a 250 ms ease).
    const Motion &curve(const std::string &name) const;

    // A scheme role ("primary", "colorOnSurface", ...); `fallback` if the
    // file didn't have it.
    Rgba role(const std::string &name, Rgba fallback = {0.5f, 0.5f, 0.5f, 1}) const;
    // Theme.qml's derived roles.
    Rgba windowCard() const { return role(dark ? "surfaceContainerHighest" : "surfaceContainerLowest"); }
    Rgba windowShelf() const { return role("surface"); }
    Rgba error() const { return role("errorColor", dark ? Rgba{0.949f, 0.722f, 0.710f, 1} : Rgba{0.702f, 0.149f, 0.118f, 1}); }
    // Theme.qml's fixed status colours.
    Rgba charging() const { return dark ? Rgba{0x81 / 255.f, 0xC9 / 255.f, 0x95 / 255.f, 1} : Rgba{0x1E / 255.f, 0x8E / 255.f, 0x3E / 255.f, 1}; }
    Rgba muted() const { return dark ? Rgba{0x8A / 255.f, 0xB4 / 255.f, 0xF8 / 255.f, 1} : Rgba{0x1A / 255.f, 0x73 / 255.f, 0xE8 / 255.f, 1}; }
    Rgba privacyAccent() const { return dark ? Rgba{0xB3 / 255.f, 0x47 / 255.f, 0, 1} : Rgba{1.f, 0xB5 / 255.f, 0x60 / 255.f, 1}; }
    Rgba onPrivacyAccent() const { return dark ? Rgba{1, 1, 1, 1} : Rgba{0x2E / 255.f, 0x15 / 255.f, 0, 1}; }
    Rgba warning() const { return dark ? Rgba{1.f, 0x94 / 255.f, 0x50 / 255.f, 1} : Rgba{0xC2 / 255.f, 0x4E / 255.f, 0, 1}; }

    bool operator==(const Theme &o) const {
        if (stamp != o.stamp ||
            dark != o.dark ||
            glass != o.glass ||
            glassWindows != o.glassWindows ||
            islands != o.islands ||
            cardOpacity != o.cardOpacity ||
            glassDock != o.glassDock ||
            dockOpacity != o.dockOpacity ||
            glassBar != o.glassBar ||
            sheetOpacity != o.sheetOpacity ||
            barOpacity != o.barOpacity ||
            lensBand != o.lensBand ||
            lensBend != o.lensBend ||
            lensCurve != o.lensCurve ||
            lensRgbSplit != o.lensRgbSplit ||
            ringLight() != o.ringLight() ||
            font != o.font || windowButtons != o.windowButtons || style != o.style) {
            return false;
        }
        if (maps == o.maps) return true;
        if (!maps || !o.maps) return false;
        return *maps == *o.maps;
    }
};

// Reads ~/.config/stillwater/app_theme.json (configPath). False if it isn't
// there or didn't parse; `out` keeps its defaults then. `styled` false: no style
// is read (the lock).
bool loadTheme(Theme &out, bool styled = true);
// The file's modification stamp (0 if none), to poll for changes.
int64_t themeStamp();
// The compositor's light/dark (-1: follow the file's isDarkMode). With the
// file's "schemes" pair (Qt writes both), loadTheme picks the matching palette
// itself, so a flip needs no Qt in between. Changing it changes themeStamp().
void setDarkOverride(int dark);

}  // namespace stillwater::ui
