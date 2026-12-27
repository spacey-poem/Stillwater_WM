// What the bars' glass shows of something in flight (a window's picture going into the bar, a carried
// card): neither the desktop's blur nor the windows' has it, and blurring it again each frame would be
// a blur a frame. It flies as a still, so it is blurred once, at a few sizes, and the blurred copies
// are drawn where it is: a box with soft edges, or bent through the mesh it is drawn with. The core
// lays this canvas into the glass of the bars and nowhere else (plugin.h glass_view, MS_GLASS_ONLY).
#pragma once

#include "stillwater/plugin.hpp"

#include "include/core/SkColor.h"
#include "include/core/SkImage.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"

#include <cstdint>
#include <functional>
#include <vector>

class SkCanvas;

namespace stillwater::ui {

class Gpu;

struct StillVertex {
    float x = 0, y = 0, u = 0, v = 0;  // u, v: 0..1 across and down the picture
};

class GlassStill {
public:
    GlassStill(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}
    ~GlassStill();
    GlassStill(const GlassStill &) = delete;
    GlassStill &operator=(const GlassStill &) = delete;

    // The stand-in for node `of` (w x h logical px): wherever that is, gone with it. False: a core
    // without glass_view, or no blur (nothing to stand in for).
    bool open(ms_handle of, float w, float h, double scale);
    void size(float w, float h, double scale);  // `of`'s, now
    void damage();                              // it looks different: painted before the next frame
    void renew() { stale_ = true; }             // `of` shows something else: its picture is asked for, and blurred, again
    ms_handle node() const { return node_; }

    // Its paint: `picture` gives the still (asked until there is one, then kept blurred until renew()), w x h logical
    // px at full size; `draw` draws with box() and mesh(), in `of`'s logical px.
    void paint(const ms_canvas_target &t, const std::function<sk_sp<SkImage>(SkCanvas *)> &picture, float w, float h,
               const std::function<void(SkCanvas *)> &draw);
    // `clip` rounded, filled `fill`, the picture lying over `pic` in it; `content`: seen only inside
    // that (the fill round it), else all over the clip. The one box of its paint.
    void box(SkCanvas *c, const SkRect &clip, float radius, SkColor4f fill, const SkRect &pic, float picAlpha, const SkRect *content = nullptr) const;
    void mesh(SkCanvas *c, const std::vector<StillVertex> &v, const std::vector<uint16_t> &i, float alpha) const;

private:
    void bake(SkCanvas *gpu, const sk_sp<SkImage> &picture, float w, float h);
    // The copies for a picture shown at `k` of its size: the larger, and how much of the next is over it.
    size_t levels(float k, float &next) const;

    const Host &host_;
    Gpu &gpu_;
    ms_handle node_ = 0;
    float w_ = 0, h_ = 0, reach_ = 0;  // logical px
    float sigma_ = 0;                  // logical px
    double scale_ = 1;
    float res_ = 0.5f;                 // its texels per physical px
    float srcW_ = 0, srcH_ = 0;
    bool stale_ = false;
    std::vector<sk_sp<SkImage>> baked_;  // blurred as shown at 1, 1/2, 1/4... of its size
};

}  // namespace stillwater::ui
