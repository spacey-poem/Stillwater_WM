// App icons for the plugin's canvases (the top bar, the sidebar's dock), and the effects their
// icons move with (docs/canvas.md, "Icon animations").
//
// An icon is the theme's SVG, parsed once with Skia's svg module and rasterized at the size it is
// drawn at, rounded up to a power of two (32..512 device px): a zoom stays crisp, a frame costs
// one image draw. A PNG (or an SVG Skia can't read) comes from the core's rasterizer
// (host.iconRgba) at 128 px. An app with no icon, or one that can't be read, is its letter on a tile (kit::letterIcon),
// never a picture that says something is broken.
//
// The effects are subtle on purpose: nothing overshoots.
//   spawn     scale 0.8 -> 1, fades in, blur 4 -> 0 px, then one soft sheen sweeps across
//   destroy   scale 1 -> 0.85, fades out, blur 0 -> 4 px
//   glide     an icon changing role (pinned <-> running, running <-> minimized) moves as one
//             object on a shallow arc, its scale dipping a little mid-way and its shadow lifting
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkPoint.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>

class SkImage;

namespace stillwater::ui {

class AppIcons {
public:
    using IconPath = std::function<std::string(const std::string &)>;
    AppIcons(const Host &host, Gpu &gpu, IconPath path);
    ~AppIcons();

    // How an icon is drawn this frame.
    struct Fx {
        float opacity = 1;
        float blur = 0;     // logical px (Gaussian sigma)
        float sheen = -1;   // 0..1: a soft band's place across the icon (< 0: none)
        float shadow = 0;   // the drop shadow's alpha (0: none)
        float lift = 0;     // 0..1: the shadow cast from higher (a glide)
    };

    // A new frame: how many icons may be loaded in it (the rest wait for the next).
    void frame(int budget) { budget_ = budget; }
    // `key`'s icon (or its letter) drawn into `r` (the canvas's current coordinates). False when
    // it isn't loaded yet: ask again next frame (the caller wakes its Ui).
    bool draw(kit::Ui &ui, const std::string &key, const SkRect &r, const Fx &fx);
    // A picture of `key` about `px` device px wide (null until loaded), for code that draws it itself.
    sk_sp<SkImage> image(const std::string &key, int px = 128);
    bool known(const std::string &key) const { return entries_.count(key) > 0; }

private:
    struct Entry;  // app_icons.cpp: the parsed SVG (or the bitmap) and its rasters
    Entry *load(const std::string &key);
    sk_sp<SkImage> raster(Entry &e, int px);

    const Host &host_;
    Gpu &gpu_;
    IconPath path_;
    std::map<std::string, std::unique_ptr<Entry>> entries_;
    std::set<std::string> reported_;
    int budget_ = 6;
};

// The motion curves of the effects, as plain functions of a progress (0..1), so each bar keeps its
// progress where it keeps its other eased values.
namespace icon_fx {
// Arriving (p 0 -> 1) or leaving (p 1 -> 0): the scale, and the Fx.
float spawnScale(float p);
float destroyScale(float p);
AppIcons::Fx presence(float p, bool leaving, float shadow);
// The sheen's place for a clock that runs 0 -> 1 after the arrival (< 0: none yet or done).
float sheen(float t);
// A glide from `a` to `b` (centres) at progress t: the centre on a shallow arc bowed away from the
// axis it travels, `bow` px at the middle; the scale dip; the shadow's lift.
SkPoint arc(SkPoint a, SkPoint b, float t, float bow);
float glideScale(float t);
float glideLift(float t);
}  // namespace icon_fx

}  // namespace stillwater::ui
