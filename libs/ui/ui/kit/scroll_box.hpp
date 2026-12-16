// FBO-backed scroll container for the UI kit.
//
// Manages eased wheel/touchpad scrolling, clamping, scrollbar interaction, and
// optional tiled offscreen FBO caching (matching the files app's folder view) so
// scrolling blits cached pixel tiles instead of re-rasterizing content every frame.
#pragma once

#include "ui/kit/ui.hpp"

#include "include/core/SkImage.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

namespace stillwater::ui::kit {

class ScrollBox {
public:
    static constexpr float kTileH = 512.f;

    // Applies a compositor / Wayland pointer axis event (wheel or touchpad).
    void wheel(double dy, int32_t v120, uint32_t source);
    // Applies a raw logical-pixel delta (e.g. keyboard PageUp/Down).
    void scrollBy(float px);
    // Jumps immediately to `px` without easing.
    void jumpTo(float px);
    void reset() { jumpTo(0.f); }

    float scroll() const { return scroll_; }
    float target() const { return target_; }
    float maxScroll() const { return maxScroll_; }
    bool animating() const { return animating_; }

    // Updates clamping, easing, kWheel hit region, and optional scrollbar for `view`.
    // Returns the current scroll offset snapped to the device pixel grid.
    float step(Ui &ui, const std::string &id, Box view, float contentH, bool drawBar = true);

    // Draws `content` into tiled offscreen FBOs (keyed by `contentHash` + tile index)
    // and blits the visible tiles into `view` at the current eased scroll offset.
    // `drawContent` receives a tile-local `Ui` whose origin is (0, 0) for the full
    // content box (0, 0, view.w, contentH).
    void draw(Ui &ui, const std::string &id, Box view, float contentH, uint64_t contentHash,
              const std::function<void(Ui &tileUi)> &drawContent, bool drawBar = true);

    void invalidate() { tiles_.clear(); }

private:
    struct Tile {
        uint64_t hash = 0;
        float w = 0.f, h = 0.f, scale = 0.f;
        sk_sp<SkImage> image;
        uint64_t lastUsedFrame = 0;
    };

    float scroll_ = 0.f;
    float target_ = 0.f;
    float maxScroll_ = 0.f;
    float prevScroll_ = 0.f;
    bool animating_ = false;
    bool wheelUsed_ = false;
    uint64_t frame_ = 0;
    std::unordered_map<int, Tile> tiles_;
};

}  // namespace stillwater::ui::kit
