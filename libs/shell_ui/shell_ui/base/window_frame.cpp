#include "shell_ui/base/window_frame.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"
#include "util/icons.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

struct WindowFrame::State {
    FrameSpec spec;
    kit::Ui ui;
    int64_t themeStamp = 0;  // the theme it was painted in
    int32_t texW = 0, texH = 0;
    sk_sp<SkImage> icon;
    std::string iconFor;  // the appId `icon` was loaded for
    bool iconTried = false;
    uint64_t iconEpoch = 0;  // iface::iconEpoch() at the try: a miss looks again after an agent's answer
    bool painted = false;
};

namespace {
constexpr int kIconRaster = 64;  // px the app's icon is rasterized at, once
}  // namespace

WindowFrame::WindowFrame(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

WindowFrame::~WindowFrame() {
    for (auto &[node, s] : states_) {
        gpu_.forget(node);
        host_.nodeDestroy(node);
    }
}

ms_handle WindowFrame::create() {
    const ms_handle node = host_.nodeCreate(MS_NODE_CANVAS);
    if (node) states_[node] = std::make_unique<State>();
    return node;
}

void WindowFrame::destroy(ms_handle node) {
    if (!node) return;
    if (over_ == node) over_ = 0;
    states_.erase(node);
    gpu_.forget(node);
    host_.nodeDestroy(node);
}

void WindowFrame::configure(ms_handle node, const FrameSpec &spec) {
    auto it = states_.find(node);
    if (it == states_.end()) return;
    State &s = *it->second;
    const int64_t stamp = themeStamp();
    const bool same = s.painted && s.spec.width == spec.width && s.spec.scale == spec.scale && s.spec.appId == spec.appId &&
                      s.spec.title == spec.title && s.spec.focused == spec.focused && s.spec.glass == spec.glass &&
                      s.spec.maximized == spec.maximized && s.themeStamp == stamp;
    if (same) return;
    const bool resized = s.texW == 0 || s.spec.width != spec.width || s.spec.scale != spec.scale;
    if (s.spec.appId != spec.appId) {
        s.icon.reset();
        s.iconTried = false;
    }
    s.spec = spec;
    s.themeStamp = stamp;
    s.painted = true;
    if (resized) {
        s.texW = std::max(1, int32_t(std::lround(float(spec.width) * float(spec.scale))));
        s.texH = std::max(1, int32_t(std::lround(float(frame::kBar) * float(spec.scale))));
        host_.canvasSize(node, s.texW, s.texH, false);  // damages it whole
    } else {
        host_.canvasDamage(node);
    }
}

void WindowFrame::pointer(ms_handle node, float x, float y) {
    if (over_ && over_ != node)
        if (auto was = states_.find(over_); was != states_.end()) {
            was->second->ui.pointerLeave();
            if (was->second->ui.takeDirty()) host_.canvasDamage(over_);
        }
    auto it = states_.find(node);
    over_ = it != states_.end() ? node : 0;
    if (!over_) return;
    const bool moved = it->second->ui.pointerMove(x, y);
    if (it->second->ui.takeDirty() || moved) host_.canvasDamage(node);
}

bool WindowFrame::press(ms_handle node) {
    auto it = states_.find(node);
    if (it == states_.end()) return false;
    it->second->ui.press(Ui::kLeftButton);
    const std::string on = it->second->ui.over();
    host_.canvasDamage(node);
    return !on.empty();
}

std::string WindowFrame::release(ms_handle node) {
    auto it = states_.find(node);
    if (it == states_.end()) return {};
    const Event e = it->second->ui.release(Ui::kLeftButton);
    host_.canvasDamage(node);
    return e.kind == Event::Click ? e.id : std::string();
}

void WindowFrame::theme() {
    const int64_t stamp = themeStamp();
    if (stamp == themeStamp_) return;
    themeStamp_ = stamp;
    Theme th;
    if (loadTheme(th)) theme_ = th;
}

sk_sp<SkPicture> WindowFrame::picture(const FrameSpec &spec) {
    theme();
    State s;
    s.spec = spec;
    SkPictureRecorder recorder;
    SkCanvas *cv = recorder.beginRecording(float(std::max(1, spec.width)), float(frame::kBar));
    s.ui.begin(cv, gpu_, theme_, host_.timeMs(), 12.f, float(spec.width), float(frame::kBar));
    draw(s);
    s.ui.end();
    return recorder.finishRecordingAsPicture();
}

void WindowFrame::paint(ms_handle node, const ms_canvas_target &t) {
    auto it = states_.find(node);
    if (it == states_.end() || t.width <= 0) return;
    State &s = *it->second;
    theme();
    Gpu::Painting painting(gpu_, node, t);
    if (!painting.canvas()) return;
    SkCanvas *cv = painting.canvas();
    cv->save();
    cv->clear(SK_ColorTRANSPARENT);
    const float k = float(t.width) / float(std::max(1, s.spec.width));
    cv->scale(k, k);
    s.ui.begin(cv, gpu_, theme_, host_.timeMs(), 12.f, float(s.spec.width), float(frame::kBar));
    draw(s);
    s.ui.end();
    cv->restore();
    painting.done();
    if (s.ui.moving()) host_.canvasDamage(node);
}

void WindowFrame::draw(State &s) {
    Ui &ui = s.ui;
    SkCanvas *cv = ui.canvas();
    const Palette &P = ui.pal();
    const FrameSpec &f = s.spec;
    const float W = float(f.width), H = float(frame::kBar);
    const float ink = f.focused ? 1.f : 0.7f;

    fill(ui, {0, 0, W, H}, 0, fade(P.windowBar, f.glass ? theme_.titlebarOpacity() : 1.f));
    fill(ui, {0, H - 1, W, 1}, 0, fade(P.outlineVariant, 0.35f));

    // The app's icon at the left.
    if (!s.iconTried || (!s.icon && s.iconEpoch != iface::iconEpoch())) {
        s.iconTried = true;
        s.iconEpoch = iface::iconEpoch();
        const std::string path = iface::iconPathFor(f.appId);
        if (!path.empty()) {
            SkBitmap bm;
            bm.allocPixels(SkImageInfo::Make(kIconRaster, kIconRaster, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
            if (host_.iconRgba(path, kIconRaster, static_cast<uint8_t *>(bm.getPixels()))) s.icon = bm.asImage();
        }
    }
    if (s.icon) {
        SkPaint paint;
        paint.setAlphaf(ink);
        cv->drawImageRect(s.icon, SkRect::MakeXYWH(float(frame::kIconX), (H - frame::kIcon) / 2, frame::kIcon, frame::kIcon),
                          SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &paint);
    }

    // The title, from the icon to the buttons.
    const float tx0 = float(s.icon ? frame::kTitleX : frame::kIconX), tx1 = W - frame::kMinimizeRight - 8;
    if (!f.title.empty() && tx1 > tx0) label(ui, f.title, {tx0, 0, tx1 - tx0, H}, type::titleMedium, fade(P.colorOnSurface, ink));

    // The window's buttons, as our own apps have them.
    auto button = [&](const char *id, const char *icon, int right) {
        iconButton(ui, id, W - float(right), float(frame::kButtonY), {.icon = icon, .size = float(frame::kButton), .zoomHover = true});
    };
    button("minimize", "remove", frame::kMinimizeRight);
    button("maximize", f.maximized ? "filter_none" : "crop_square", frame::kMaximizeRight);
    button("close", "close", frame::kCloseRight);
}

}  // namespace stillwater::ui
