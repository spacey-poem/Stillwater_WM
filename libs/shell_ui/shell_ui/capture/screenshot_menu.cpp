#include "shell_ui/capture/screenshot_menu.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

namespace {
// ScreenshotMenuPopout.qml: a 176 wide panel, 4 px in, rows 34 high, 2 apart.
constexpr float kW = 176, kPad = 4, kRowH = 34, kGapRows = 2;
constexpr float kH = kPad * 2 + kRowH * 3 + kGapRows * 2;
constexpr float kGap = 8;
constexpr uint32_t kCloseMs = 400, kEscape = 0xff1b;
}  // namespace

ScreenshotMenu::ScreenshotMenu(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu), heroSheet_(host) {}

ScreenshotMenu::~ScreenshotMenu() {
    if (closeTimer_) host_.timerCancel(closeTimer_);
    destroyNode();
}

void ScreenshotMenu::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    closing_ = false;
    heroSheet_.reset();
}

void ScreenshotMenu::open(const hero::Launch &l) {
    if (open_) return;
    if (canvas_) destroyNode();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    open_ = true;
    ui_.reset();
    const float W = float(cfg_.screenWidth), H = float(cfg_.screenHeight);
    const bool has = frame::hasOrigin(l);
    // Under the bar, its right edge on the button's; beside the islands, its bottom on the button's.
    const ms_rect r = frame::cardPlace(cfg_, kW, kH, l, has ? float(l.origin.x + l.origin.w) - kW : W - kGap - kW,
                                       has ? float(l.origin.y + l.origin.h) + 6 : cfg_.top + kGap,
                                       has ? float(l.origin.y + l.origin.h) - kH : H - kGap - kH);
    x_ = float(r.x), y_ = float(r.y);
    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) {
        open_ = false;
        return;
    }
    host_.nodeSet(canvas_, frame::cardNode(cfg_, r, material_));
    host_.canvasSize(canvas_, int32_t(std::round(kW * float(cfg_.scale))), int32_t(std::round(kH * float(cfg_.scale))), false);
    host_.canvasDamage(canvas_);
    heroSheet_.open(canvas_, frame::cardSpec(cfg_, r), l);
    ui_.pointerMove(px_ - x_, py_ - y_);
}

void ScreenshotMenu::close() {
    if (!open_) return;
    open_ = false;
    ui_.pointerLeave();
    if (!canvas_) return;
    host_.nodeSet(canvas_, Node().catchPointer(false).instant());
    if (heroSheet_.live()) heroSheet_.close();
    else host_.nodeSet(canvas_, Node().opacity(0.f).curve(MS_CURVE_WINDOW_FADE));
    closing_ = true;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = host_.timerStart(kCloseMs, false);
}

// Off the screen at once (no fade for a screenshot to catch), then the pick.
void ScreenshotMenu::pick(const std::string &what) {
    open_ = false;
    ui_.pointerLeave();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    if (heroSheet_.live()) hero::release(host_, canvas_);
    destroyNode();
    if (handler_) handler_(what);
}

void ScreenshotMenu::update(const ShotMenuConfig &cfg) {
    const bool redo = cfg.scale != cfg_.scale || cfg.z != cfg_.z;
    const bool repaint = redo || !(cfg.theme == cfg_.theme) || cfg.castEnabled != cfg_.castEnabled || cfg.scrollEnabled != cfg_.scrollEnabled;
    cfg_ = cfg;
    if (!canvas_ || closing_) return;
    if (redo) {
        host_.nodeSet(canvas_, Node().z(cfg_.z).instant());
        host_.canvasSize(canvas_, int32_t(std::round(kW * float(cfg_.scale))), int32_t(std::round(kH * float(cfg_.scale))), false);
    }
    if (repaint) host_.canvasDamage(canvas_);
}

ms_rect ScreenshotMenu::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(x_), int32_t(y_), int32_t(kW), int32_t(kH)};
}

void ScreenshotMenu::setGlass(uint32_t material) {
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

bool ScreenshotMenu::contains(double x, double y) const { return open_ && x >= x_ && x < x_ + kW && y >= y_ && y < y_ + kH; }

void ScreenshotMenu::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    ui_.pointerMove(x - x_, y - y_);
    if (ui_.takeDirty() && canvas_) host_.canvasDamage(canvas_);
}

bool ScreenshotMenu::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    if (pressed) {
        if (!contains(px_, py_)) {
            close();
            return false;
        }
        ui_.press(button);
        ui_.takeDirty();
        if (canvas_) host_.canvasDamage(canvas_);
        return true;
    }
    const bool mine = contains(px_, py_);
    const Event e = ui_.release(button);
    if (e.kind == Event::Click) {
        if (e.is("screen")) return pick("screen"), true;
        if (e.is("screencast") && cfg_.castEnabled) return pick("screencast"), true;
        if (e.is("scroll") && cfg_.scrollEnabled) return pick("scroll"), true;
    }
    if (ui_.takeDirty() && canvas_) host_.canvasDamage(canvas_);
    return mine;
}

bool ScreenshotMenu::key(uint32_t sym) {
    if (!open_ || sym != kEscape) return false;
    close();
    return true;
}

bool ScreenshotMenu::timer(ms_handle t) {
    if (!t || t != closeTimer_) return false;
    closeTimer_ = 0;
    if (!open_) destroyNode();
    return true;
}

bool ScreenshotMenu::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (open_) heroSheet_.landed();
    return true;
}

void ScreenshotMenu::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = float(t.width) / kW;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, kW, kH);
    const Palette &P = ui_.pal();
    rect(ui_, {0, 0, kW, kH}, cfg_.radius, fade(P.surfaceContainerHigh, hero::cardAlpha(cfg_.theme)), 1, P.outlineVariant);
    ListRowSpec r;
    r.icon = "screenshot_monitor", r.text = "Screenshot";
    listRow(ui_, "screen", {kPad, kPad, kW - 2 * kPad, kRowH}, r);
    r.icon = "screen_record", r.text = "Screencast", r.enabled = cfg_.castEnabled;
    listRow(ui_, "screencast", {kPad, kPad + kRowH + kGapRows, kW - 2 * kPad, kRowH}, r);
    r.icon = "swipe_vertical", r.text = "Scrolling capture", r.enabled = cfg_.scrollEnabled;
    listRow(ui_, "scroll", {kPad, kPad + 2 * (kRowH + kGapRows), kW - 2 * kPad, kRowH}, r);
    ui_.end();
    c->restore();
    painting.done();
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
