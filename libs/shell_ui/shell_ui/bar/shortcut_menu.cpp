#include "shell_ui/bar/shortcut_menu.hpp"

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
constexpr float kW = 192, kPad = 4, kRowH = 34, kGapRows = 2;
constexpr float kGap = 8;
constexpr uint32_t kCloseMs = 400, kEscape = 0xff1b;
}  // namespace

ShortcutMenu::ShortcutMenu(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu), heroSheet_(host) {}

ShortcutMenu::~ShortcutMenu() {
    if (closeTimer_) host_.timerCancel(closeTimer_);
    destroyNode();
}

float ShortcutMenu::height() const {
    const float n = float(cfg_.rows.size());
    return kPad * 2 + kRowH * n + kGapRows * std::max(0.f, n - 1);
}

void ShortcutMenu::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    closing_ = false;
    heroSheet_.reset();
}

void ShortcutMenu::open(const hero::Launch &l) {
    if (open_ || cfg_.rows.empty()) return;
    if (canvas_) destroyNode();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    open_ = true;
    ui_.reset();
    const float W = float(cfg_.screenWidth), H = float(cfg_.screenHeight);
    const bool has = frame::hasOrigin(l);
    // Under the bar, its right edge on the button's; beside the islands, its bottom on the button's.
    const ms_rect r = frame::cardPlace(cfg_, kW, height(), l, has ? float(l.origin.x + l.origin.w) - kW : W - kGap - kW,
                                       has ? float(l.origin.y + l.origin.h) + 6 : cfg_.top + kGap,
                                       has ? float(l.origin.y + l.origin.h) - height() : H - kGap - height());
    x_ = float(r.x), y_ = float(r.y);
    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) {
        open_ = false;
        return;
    }
    host_.nodeSet(canvas_, frame::cardNode(cfg_, r, material_));
    host_.canvasSize(canvas_, int32_t(std::round(kW * float(cfg_.scale))), int32_t(std::round(height() * float(cfg_.scale))), false);
    host_.canvasDamage(canvas_);
    heroSheet_.open(canvas_, frame::cardSpec(cfg_, r), l);
    ui_.pointerMove(px_ - x_, py_ - y_);
}

void ShortcutMenu::close() {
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
void ShortcutMenu::pick(const std::string &what) {
    open_ = false;
    ui_.pointerLeave();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    if (heroSheet_.live()) hero::release(host_, canvas_);
    destroyNode();
    if (handler_) handler_(what);
}

void ShortcutMenu::update(const ShortcutMenuConfig &cfg) {
    const bool redo = cfg.scale != cfg_.scale || cfg.z != cfg_.z || cfg.rows.size() != cfg_.rows.size();
    const bool repaint = redo || !(cfg.theme == cfg_.theme) || cfg.rows != cfg_.rows;
    cfg_ = cfg;
    if (!canvas_ || closing_) return;
    if (redo) {
        host_.nodeSet(canvas_, Node().z(cfg_.z).instant());
        host_.canvasSize(canvas_, int32_t(std::round(kW * float(cfg_.scale))), int32_t(std::round(height() * float(cfg_.scale))), false);
    }
    if (repaint) host_.canvasDamage(canvas_);
}

ms_rect ShortcutMenu::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(x_), int32_t(y_), int32_t(kW), int32_t(height())};
}

void ShortcutMenu::setGlass(uint32_t material) {
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

bool ShortcutMenu::contains(double x, double y) const { return open_ && x >= x_ && x < x_ + kW && y >= y_ && y < y_ + height(); }

void ShortcutMenu::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    ui_.pointerMove(x - x_, y - y_);
    if (ui_.takeDirty() && canvas_) host_.canvasDamage(canvas_);
}

bool ShortcutMenu::button(uint32_t button, bool pressed) {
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
        for (const ShortcutMenuConfig::Row &r : cfg_.rows)
            if (r.enabled && e.is(r.id)) return pick(std::string(r.id)), true;  // (its rows may be others by then)
    }
    if (ui_.takeDirty() && canvas_) host_.canvasDamage(canvas_);
    return mine;
}

bool ShortcutMenu::key(uint32_t sym) {
    if (!open_ || sym != kEscape) return false;
    close();
    return true;
}

bool ShortcutMenu::timer(ms_handle t) {
    if (!t || t != closeTimer_) return false;
    closeTimer_ = 0;
    if (!open_) destroyNode();
    return true;
}

bool ShortcutMenu::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (open_) heroSheet_.landed();
    return true;
}

void ShortcutMenu::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = float(t.width) / kW;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, kW, height());
    const Palette &P = ui_.pal();
    rect(ui_, {0, 0, kW, height()}, cfg_.radius, fade(P.surfaceContainerHigh, hero::cardAlpha(cfg_.theme)), 1, P.outlineVariant);
    float y = kPad;
    for (const ShortcutMenuConfig::Row &q : cfg_.rows) {
        ListRowSpec r;
        r.icon = q.icon, r.text = q.text, r.enabled = q.enabled, r.checked = q.chosen;
        if (q.chosen) r.trailingIcon = "check";
        listRow(ui_, q.id, {kPad, y, kW - 2 * kPad, kRowH}, r);
        y += kRowH + kGapRows;
    }
    ui_.end();
    c->restore();
    painting.done();
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
