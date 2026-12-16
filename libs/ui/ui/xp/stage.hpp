#pragma once
// The experimental Skia UI (docs/xp-ui.md): the top bar and its control sheet in ONE canvas.
//
// The canvas is as wide as the screen and as tall as the bar at rest; with the sheet out, as
// tall as the bar plus the sheet can get. Skia does everything inside it:
//   - before the frame (record): the bar and the sheet run their frame (layout, hover, the
//     sheet's grow animation) into an SkPicture, and the Stage keeps the outline, tint and
//     blur it wants (a Scene);
//   - while the frame is built (compose, no host calls): backdrop (the core's own texture,
//     zero copy) blurred by Skia, tint, the picture, rim, into the canvas's own texture.
// The core adds only the variable-penumbra shadow (the node's shapes) and shows the texture.
#include "stillwater/plugin.hpp"

#include "include/core/SkPath.h"
#include "include/core/SkPicture.h"

#include "ui/bar_theme.hpp"
#include "ui/motion.hpp"
#include "ui/xp/host.hpp"

#include <array>
#include <memory>
#include <vector>

namespace stillwater::ui {
class Gpu;
class TopBar;
class ControlPopout;
}  // namespace stillwater::ui

namespace stillwater::ui::xp {

// What compose draws from: filled while recording, read (only) while composing.
struct Scene {
    SkPath outline;           // canvas px: the bar and the sheet as one body
    SkPath rimPath;           // canvas px: the open line round the sheet (none: empty)
    sk_sp<SkPicture> content;
    float fill[4] = {0, 0, 0, 1};  // straight RGBA over the blurred backdrop
    float sigma = 0;          // px at the output's resolution; 0: no blur
    float rimWidth = 1.f;
    float rim[4] = {1, 1, 1, 0.1f};
};

class Stage final : public SheetHost, public BarSink {
public:
    Stage(const Host &host, Gpu &gpu);
    ~Stage();
    ms_handle canvas() const { return canvas_; }
    void bind(TopBar *bar, ControlPopout *control);
    // Output width (logical px), scale, theme, the shadow's height, the glass's blur (sigma, logical
    // px), the sheet's corner radius, the bar's height.
    void configure(int32_t width, double scale, const Theme &theme, float z, float sigma, float radius, float top);
    bool timer(ms_handle t);

    // Core callbacks.
    void record(const ms_canvas_target &t);
    bool compose(const ms_canvas_target &t, const ms_canvas_backdrop &b);

    // BarSink
    void barDamage(const ms_rect *r) override;
    void barCatch(const std::vector<ms_rect> &rects, bool on) override;
    // SheetHost
    void sheetOpen(const SheetSpec &spec) override;
    void sheetClose() override;
    void sheetHeight(float h) override;
    void sheetDamage() override;
    void sheetGone() override;
    bool sheetLive() const { return sheet_ != Idle; }

private:
    enum Sheet { Idle, Opening, Open, Closing };
    struct Box {
        float x = 0, y = 0, w = 0, h = 0, k = 0;  // logical px; k: the corners' share
    };
    Box boxAt(uint64_t now) const;
    SkPath outlineOf(const Box &b, float scale) const;
    SkPath rimOf(const Box &b, float scale) const;
    bool glass() const;
    void layoutCanvas();
    void applyNode(const Box &b);
    void damageArea(const Box &b);
    void finishClose();

    const Host &host_;
    Gpu &gpu_;
    ms_handle canvas_ = 0, finishTimer_ = 0;
    TopBar *bar_ = nullptr;
    ControlPopout *control_ = nullptr;
    Theme theme_;
    int32_t W_ = 0;
    double scale_ = 1.0;
    float z_ = 2.f, sigma_ = 14.f, radius_ = 18.f, top_ = 34.f;
    int32_t texW_ = 0, texH_ = 0, logicalH_ = 0;
    bool glassOn_ = false;

    Sheet sheet_ = Idle;
    SheetSpec spec_{};
    Anim open_{0.f};     // 0 shut .. 1 open: the box grows out of its button
    Anim boxH_{0.f};     // the box's height (logical px), follows the content
    float fillet_ = 0;
    ms_rect lastDamage_{};
    std::vector<ms_rect> barCatch_;
    bool barCatchOn_ = false;
    std::shared_ptr<Scene> scene_;
};

}  // namespace stillwater::ui::xp
