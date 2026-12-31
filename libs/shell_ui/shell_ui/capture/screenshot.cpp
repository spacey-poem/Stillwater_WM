#include "shell_ui/capture/screenshot.hpp"

#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace stillwater::ui {

using namespace kit;

namespace {
// ImageEditorView.qml's measures.
constexpr float kStageMargin = 32, kStageGapAbove = 16, kBarH = 52, kBarBottom = 24, kBarPad = 8, kBtn = 36, kSwatch = 22;
constexpr float kOcrW = 380, kOcrMargin = 24, kSlop = 10;
constexpr float kZoomPct = 52, kZoomBarW = 3 * kBtn + kZoomPct + 3 * 4 + 2 * kBarPad, kBarGap = 12;
constexpr float kZoomStep = 1.25f, kZoomMost = 8;  // device px per image px at most
constexpr uint32_t kCloseMs = 260, kToastMs = 2500, kBlinkMs = 530, kScrollMs = 16;
constexpr float kTextSizes[] = {16, 24, 36, 52, 72};
constexpr int kTextSizeCount = int(sizeof(kTextSizes) / sizeof(kTextSizes[0]));
constexpr SkColor kSwatches[] = {0xFFF44336, 0xFFFFC107, 0xFF4CAF50, 0xFF2196F3, 0xFFFFFFFF, 0xFF000000};
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kEnter = 0xff8d;
constexpr uint32_t kShiftL = 0xffe1, kShiftR = 0xffe2, kCtrlL = 0xffe3, kCtrlR = 0xffe4, kMiddleButton = 0x112;

bool modifierKey(uint32_t sym) { return (sym >= 0xffe1 && sym <= 0xffee) || sym == 0xfe03 || sym == 0xff7f || sym == 0xfe11; }
// Let through: the function keys, the media and hardware keys, Print.
bool systemKey(uint32_t sym) { return (sym >= 0xffbe && sym <= 0xffe0) || sym >= 0x1008ff00 || sym == 0xff61; }
// + and - (1, -1), the keypad's too.
int zoomKey(uint32_t sym) { return sym == '+' || sym == '=' || sym == 0xffab ? 1 : sym == '-' || sym == '_' || sym == 0xffad ? -1 : 0; }
bool is(uint32_t sym, char c) { return sym == uint32_t(c) || sym == uint32_t(c - 'a' + 'A'); }

Rgba rgba(SkColor c) { return {SkColorGetR(c) / 255.f, SkColorGetG(c) / 255.f, SkColorGetB(c) / 255.f, SkColorGetA(c) / 255.f}; }

// The pixel grid at `s` device px per logical px.
float snap(float v, double s) { return float(std::round(v * s) / s); }
}  // namespace

ScreenshotEditor::ScreenshotEditor(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu), color_(kSwatches[0]) {}

ScreenshotEditor::~ScreenshotEditor() {
    for (ms_handle t : {closeTimer_, toastTimer_, blinkTimer_, repeatTimer_, scrollTimer_})
        if (t) host_.timerCancel(t);
    destroyNode();
}

void ScreenshotEditor::send(ShotAction a) {
    if (handler_) handler_(a);
}

void ScreenshotEditor::damageAll() {
    if (canvas_) host_.canvasDamage(canvas_);
}

void ScreenshotEditor::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    closing_ = false;
}

sk_sp<SkTypeface> ScreenshotEditor::face() { return gpu_.ui(700); }

// ── Opening and closing ─────────────────────────────────────────────────────────

void ScreenshotEditor::open(sk_sp<SkImage> image, double scale) {
    if (!image) return;
    if (canvas_) destroyNode();  // the last one still fading out
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    image_ = std::move(image);
    imgScale_ = scale > 0 ? scale : 1.0;
    imgW_ = image_->width(), imgH_ = image_->height();
    tool_ = Tool::Crop;
    cropX_ = 0, cropY_ = 0, cropW_ = float(imgW_), cropH_ = float(imgH_);
    busy_ = false;
    status_.clear();
    scroll_ = scrollX_ = zoom_ = 0;
    ctrl_ = shift_ = false;
    follow_ = true;
    annotations_.clear();
    pending_.reset();
    draft_.reset();
    draftOriginal_.reset();
    draftOriginalIndex_ = -1;
    drag_ = Drag::None;
    ocrOpen_ = ocrBusy_ = ocrFocused_ = false;
    ocrError_.clear();
    ocrText_.setText({});
    toastShown_ = false;
    open_ = true;
    ui_.reset();

    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) {
        open_ = false;
        return;
    }
    host_.nodeSet(canvas_, Node().screen().rect(cfg_.x, cfg_.y, cfg_.w, cfg_.h).z(cfg_.z).catchPointer(true).opacity(0.f).instant());
    host_.canvasSize(canvas_, int32_t(std::round(cfg_.w * cfg_.scale)), int32_t(std::round(cfg_.h * cfg_.scale)), false);
    host_.nodeSet(canvas_, Node().opacity(1.f).curve(MS_CURVE_WINDOW_FADE));
    ui_.pointerMove(px_ - cfg_.x, py_ - cfg_.y);
    if (!blinkTimer_) blinkTimer_ = host_.timerStart(kBlinkMs, true);
    damageAll();
}

void ScreenshotEditor::openBusy(sk_sp<SkImage> image, double scale, const std::string &status) {
    open(std::move(image), scale);
    if (!open_) return;
    busy_ = true;
    status_ = status;
    damageAll();
}

void ScreenshotEditor::setImage(sk_sp<SkImage> image) {
    if (!open_ || !image) return;
    image_ = std::move(image);
    imgW_ = image_->width(), imgH_ = image_->height();
    cropX_ = 0, cropY_ = 0, cropW_ = float(imgW_), cropH_ = float(imgH_);
    if (follow_) scroll_ = scrollX_ = 1e9f;  // clamped by the layout: the end
    damageAll();
}

void ScreenshotEditor::setStatus(const std::string &status) {
    status_ = status;
    damageAll();
}

void ScreenshotEditor::ready(const std::string &message) {
    if (!open_) return;
    busy_ = false;
    status_.clear();
    if (!message.empty()) toast(message);
    damageAll();
}

void ScreenshotEditor::close() {
    if (!open_) return;
    open_ = false;
    busy_ = false;
    draft_.reset();
    draftOriginal_.reset();
    repeatStop();
    if (blinkTimer_) host_.timerCancel(blinkTimer_), blinkTimer_ = 0;
    if (toastTimer_) host_.timerCancel(toastTimer_), toastTimer_ = 0;
    ui_.pointerLeave();
    if (canvas_) {
        host_.nodeSet(canvas_, Node().catchPointer(false).opacity(0.f).curve(MS_CURVE_WINDOW_FADE));
        closing_ = true;
        if (closeTimer_) host_.timerCancel(closeTimer_);
        closeTimer_ = host_.timerStart(kCloseMs, false);
    }
    image_.reset();
    send({"closed"});
}

void ScreenshotEditor::update(const ShotConfig &cfg) {
    const bool resize = cfg.x != cfg_.x || cfg.y != cfg_.y || cfg.w != cfg_.w || cfg.h != cfg_.h || cfg.scale != cfg_.scale || cfg.z != cfg_.z;
    const bool themed = !(cfg.theme == cfg_.theme) || cfg.radius != cfg_.radius;
    cfg_ = cfg;
    if (!canvas_ || closing_) return;
    if (resize) {
        host_.nodeSet(canvas_, Node().rect(cfg_.x, cfg_.y, cfg_.w, cfg_.h).z(cfg_.z).instant());
        host_.canvasSize(canvas_, int32_t(std::round(cfg_.w * cfg_.scale)), int32_t(std::round(cfg_.h * cfg_.scale)), false);
    }
    if (resize || themed) damageAll();
}

bool ScreenshotEditor::timer(ms_handle t) {
    if (scrollTimer_ && t == scrollTimer_) {
        // Faster the farther past the edge.
        const SkPoint past = open_ ? dragPast(layout()) : SkPoint{0, 0};
        const auto speed = [](float d) { return std::clamp(d * 1.2f, -28.f, 28.f); };
        if (past == SkPoint{0, 0} || !scrollView(speed(past.x()), speed(past.y()))) {
            host_.timerCancel(scrollTimer_);
            scrollTimer_ = 0;
        } else {
            pointer(px_, py_);
        }
        return true;
    }
    if (!t) return false;
    if (t == closeTimer_) {
        closeTimer_ = 0;
        if (!open_) destroyNode();
        return true;
    }
    if (t == toastTimer_) {
        toastTimer_ = 0;
        toastShown_ = false;
        damageAll();
        return true;
    }
    if (t == blinkTimer_) {
        if (typing() || ocrFocused_ || busy_) damageAll();
        return true;
    }
    if (t == repeatTimer_) {
        if (!repeating_) {
            int32_t rate = 25, delay = 600;
            host_.keyRepeat(rate, delay);
            repeating_ = true;
            repeatTimer_ = host_.timerStart(uint32_t(std::max(1, 1000 / std::max(1, rate))), true);
        }
        if (open_ && handleKey(repeatSym_, repeatMods_)) damageAll();
        else repeatStop();
        return true;
    }
    return false;
}

void ScreenshotEditor::toast(const std::string &msg) {
    toast_ = msg;
    toastShown_ = true;
    if (toastTimer_) host_.timerCancel(toastTimer_);
    toastTimer_ = host_.timerStart(kToastMs, false);
    damageAll();
}

void ScreenshotEditor::ocrDone(const std::string &text, const std::string &error) {
    ocrBusy_ = false;
    std::string t = text;
    while (!t.empty() && (t.back() == '\n' || t.back() == ' ' || t.back() == '\f')) t.pop_back();
    ocrText_.setText(t);
    ocrError_ = !error.empty() ? error : t.empty() ? "No text found in the selection." : "";
    damageAll();
}

// ── What it does ────────────────────────────────────────────────────────────────

SkIRect ScreenshotEditor::cropRect() const {
    return SkIRect::MakeXYWH(int(std::lround(cropX_)), int(std::lround(cropY_)), int(std::lround(cropW_)), int(std::lround(cropH_)));
}

bool ScreenshotEditor::cropIsFull() const { return cropX_ <= 0 && cropY_ <= 0 && cropW_ >= imgW_ && cropH_ >= imgH_; }

void ScreenshotEditor::setCrop(int x, int y, int w, int h) {
    cropX_ = float(std::clamp(x, 0, imgW_));
    cropY_ = float(std::clamp(y, 0, imgH_));
    cropW_ = float(std::clamp(w, 1, imgW_ - int(cropX_)));
    cropH_ = float(std::clamp(h, 1, imgH_ - int(cropY_)));
    damageAll();
}

void ScreenshotEditor::addAnnotation(const shot::Annotation &a) {
    shot::Annotation c = a;
    if (c.kind == shot::Kind::Text) shot::measure(c, face());
    annotations_.push_back(std::move(c));
    damageAll();
}

void ScreenshotEditor::save() {
    if (!open_ || busy_) return;
    commitText();
    ShotAction a{"save", cropRect()};
    a.layer = shot::layer(a.crop, annotations_, face(), a.layerAt);
    send(a);
}

void ScreenshotEditor::copy(bool closeAfter) {
    if (!open_ || busy_) return;
    commitText();
    ShotAction a{"copy", cropRect()};
    a.layer = shot::layer(a.crop, annotations_, face(), a.layerAt);
    a.close = closeAfter;
    send(a);
}

void ScreenshotEditor::runOcr() {
    if (!open_ || ocrBusy_ || busy_) return;
    ocrOpen_ = true;
    ocrBusy_ = true;
    ocrError_.clear();
    ocrText_.setText({});
    ShotAction a{"ocr", cropRect()};
    a.scale = imgScale_;
    send(a);
    damageAll();
}

void ScreenshotEditor::undo() {
    if (annotations_.empty()) return;
    annotations_.pop_back();
    damageAll();
}

void ScreenshotEditor::setTool(Tool t) {
    if (t == tool_) return;
    commitText();
    tool_ = t;
    damageAll();
}

void ScreenshotEditor::setColor(SkColor c) {
    color_ = c;
    if (draft_) draft_->color = c, draft_->halo = shot::haloFor(c);
    if (tool_ == Tool::Crop) setTool(Tool::Pen);
    damageAll();
}

void ScreenshotEditor::setTextSize(int i) {
    textSizeIndex_ = std::clamp(i, 0, kTextSizeCount - 1);
    if (draft_) draft_->size = std::round(kTextSizes[textSizeIndex_] * float(imgScale_));
    damageAll();
}

std::string ScreenshotEditor::describe() const {
    if (!open_) return "screenshot editor closed";
    const char *tools[] = {"crop", "pen", "highlighter", "rect", "arrow", "text"};
    const SkIRect r = cropRect();
    std::string busy;
    // For tests: the size, and where the picture, the stage and the zoom bar are (screen px).
    const Layout l = layout();
    const auto n = [](float v) { return std::to_string(int(std::lround(v))); };
    const auto box = [&](const Box &b) { return n(float(cfg_.x) + b.x) + "," + n(float(cfg_.y) + b.y) + " " + n(b.w) + "x" + n(b.h); };
    const std::string where = " zoom " + n(l.vs * float(cfg_.scale) * 100) + "% picture " + box(l.image) + " stage " + box(l.stage) + " zoombar " + box(l.zoomBar);
    if (busy_) {
        // Where Stop is.
        const float x = l.toolbar.right() - kBarPad - 2 * kBtn - 4, y = l.toolbar.y + l.toolbar.h / 2;
        busy = "screenshot editor busy (" + status_ + ") stop " + std::to_string(cfg_.x + int(x + kBtn / 2)) + "," + std::to_string(cfg_.y + int(y)) + " ";
    }
    return (busy_ ? busy : std::string("screenshot editor open ")) + std::to_string(imgW_) + "x" + std::to_string(imgH_) + " scale " + std::to_string(imgScale_) + " tool " +
           tools[int(tool_)] + " crop " + std::to_string(r.x()) + "," + std::to_string(r.y()) + " " + std::to_string(r.width()) + "x" +
           std::to_string(r.height()) + where + " annotations " + std::to_string(annotations_.size()) +
           (!ocrOpen_ ? std::string() : ocrBusy_ ? " ocr: recognizing" : !ocrError_.empty() ? " ocr error: " + ocrError_ : " ocr: " + ocrText_.text());
}

// ── Text labels ─────────────────────────────────────────────────────────────────

int ScreenshotEditor::textAt(SkPoint p) const {
    for (int i = int(annotations_.size()) - 1; i >= 0; --i) {
        const shot::Annotation &a = annotations_[size_t(i)];
        if (a.kind != shot::Kind::Text || a.pts.empty()) continue;
        const float x = a.pts[0].x(), y = a.pts[0].y(), pad = a.size * 0.2f;
        if (p.x() >= x - pad && p.x() <= x + a.w + pad && p.y() >= y - pad && p.y() <= y + a.h + pad) return i;
    }
    return -1;
}

void ScreenshotEditor::beginText(SkPoint p) {
    commitText();
    shot::Annotation a;
    a.kind = shot::Kind::Text;
    a.color = color_;
    a.halo = shot::haloFor(color_);
    a.size = std::round(kTextSizes[textSizeIndex_] * float(imgScale_));
    a.pts = {p};
    draft_ = a;
    edit_.clear(host_.timeMs());
    damageAll();
}

// Lifts a label off the list back into the edit.
void ScreenshotEditor::editText(int index) {
    commitText();
    if (index < 0 || index >= int(annotations_.size())) return;
    draftOriginal_ = annotations_[size_t(index)];
    draftOriginalIndex_ = index;
    annotations_.erase(annotations_.begin() + index);
    draft_ = draftOriginal_;
    edit_.set(draft_->text, host_.timeMs());
    edit_.cursor = edit_.text.size();
    damageAll();
}

void ScreenshotEditor::commitText() {
    if (!draft_) return;
    shot::Annotation a = *draft_;
    a.text = edit_.text;
    while (!a.text.empty() && std::isspace(static_cast<unsigned char>(a.text.back()))) a.text.pop_back();
    draft_.reset();
    if (!a.text.empty()) {
        shot::measure(a, face());
        const size_t at = draftOriginal_ ? std::min(size_t(draftOriginalIndex_), annotations_.size()) : annotations_.size();
        annotations_.insert(annotations_.begin() + long(at), a);
    }
    draftOriginal_.reset();
    draftOriginalIndex_ = -1;
    edit_.clear(host_.timeMs());
    damageAll();
}

void ScreenshotEditor::cancelText() {
    if (!draft_) return;
    draft_.reset();
    if (draftOriginal_) annotations_.insert(annotations_.begin() + long(std::min(size_t(draftOriginalIndex_), annotations_.size())), *draftOriginal_);
    draftOriginal_.reset();
    draftOriginalIndex_ = -1;
    edit_.clear(host_.timeMs());
    damageAll();
}

// ── Layout ──────────────────────────────────────────────────────────────────────

static float toolbarWidth(bool textTool, bool busy) {
    // Tools (6, +2 for the text size), a divider, six swatches, a divider, four actions, a divider, (busy: stop,) close.
    const int buttons = 6 + (textTool ? 2 : 0) + 4 + 1 + (busy ? 1 : 0);
    const int items = buttons + 6 + 3;
    return float(buttons) * kBtn + 6 * kSwatch + 3 * 1 + float(items - 1) * 4 + 2 * kBarPad;
}

ScreenshotEditor::Layout ScreenshotEditor::layout() const {
    Layout l;
    const float W = float(cfg_.w), H = float(cfg_.h);
    if (ocrOpen_) l.ocr = {W - kOcrMargin - kOcrW, kOcrMargin, kOcrW, H - 2 * kOcrMargin};
    const float right = ocrOpen_ ? l.ocr.x : W;
    l.toolbar.h = kBarH;
    l.toolbar.y = H - kBarBottom - kBarH;
    l.stage = {kStageMargin, kStageMargin, std::max(1.f, right - 2 * kStageMargin), std::max(1.f, l.toolbar.y - kStageGapAbove - kStageMargin)};
    l.toolbar.w = toolbarWidth(tool_ == Tool::Text, busy_);
    l.toolbar.x = std::round(l.stage.cx() - l.toolbar.w / 2);
    const float one = float(1.0 / std::max(0.1, cfg_.scale));  // never past 1:1 device px
    // The zoom bar at the stage's right, beside the toolbar (which moves over for it); no room: above it.
    l.zoomBar = {l.stage.right() - kZoomBarW, l.toolbar.y, kZoomBarW, kBarH};
    if (l.toolbar.right() + kBarGap > l.zoomBar.x) {
        const float over = l.zoomBar.x - kBarGap - l.toolbar.w;
        if (over >= kBarGap) {
            l.toolbar.x = std::floor(over);
        } else {
            l.zoomBar.y -= kBarH + kBarGap;
            l.stage.h = std::max(1.f, l.stage.h - kBarH - kBarGap);
        }
    }
    l.one = one;
    if (imgW_ > 0 && imgH_ > 0) {
        const float byWidth = std::min(l.stage.w / float(imgW_), one), byHeight = std::min(l.stage.h / float(imgH_), one);
        l.fit = l.whole = std::min(byWidth, byHeight);
        // A tall picture (a scroll capture) fitted whole would be a sliver: as wide as fits, and it
        // scrolls; a wide one (sideways) as tall as fits, and it scrolls sideways.
        if (l.whole < byWidth * 0.5f) l.fit = byWidth;
        else if (l.whole < byHeight * 0.5f) l.fit = byHeight;
        l.vs = zoom_ > 0 ? std::max(zoom_, l.whole) : l.fit;
    }
    const float iw = float(imgW_) * l.vs, ih = float(imgH_) * l.vs;
    l.maxScroll = ih - l.stage.h > 0.5f ? ih - l.stage.h : 0;
    l.maxScrollX = iw - l.stage.w > 0.5f ? iw - l.stage.w : 0;
    const float top = l.maxScroll > 0 ? l.stage.y - std::clamp(scroll_, 0.f, l.maxScroll) : l.stage.cy() - ih / 2;
    const float leftX = l.maxScrollX > 0 ? l.stage.x - std::clamp(scrollX_, 0.f, l.maxScrollX) : l.stage.cx() - iw / 2;
    l.image = {snap(leftX, cfg_.scale), snap(top, cfg_.scale), iw, ih};
    return l;
}

void ScreenshotEditor::zoomTo(float z, float ax, float ay, bool stops) {
    if (busy_ || !image_) return;
    const Layout l = layout();
    if (stops)
        for (const float at : {l.fit, l.one})
            if ((z - at) * (l.vs - at) < 0) {
                z = at;
                break;
            }
    z = std::clamp(z, l.whole, std::max(l.one * kZoomMost, l.fit));
    const float ix = std::clamp((ax - l.image.x) / l.vs, 0.f, float(imgW_)), iy = std::clamp((ay - l.image.y) / l.vs, 0.f, float(imgH_));
    zoom_ = std::fabs(z - l.fit) < l.fit * 1e-3f ? 0.f : z;
    const Layout n = layout();
    scrollX_ = std::clamp(ix * n.vs - (ax - n.stage.x), 0.f, n.maxScrollX);
    scroll_ = std::clamp(iy * n.vs - (ay - n.stage.y), 0.f, n.maxScroll);
    damageAll();
}

void ScreenshotEditor::zoomStep(float notches) {
    const Layout l = layout();
    zoomTo(l.vs * std::pow(kZoomStep, notches), l.stage.cx(), l.stage.cy(), true);
}

void ScreenshotEditor::zoomFit() {
    const Layout l = layout();
    zoomTo(zoom_ > 0 ? l.fit : l.whole, l.stage.cx(), l.stage.cy(), false);
}

bool ScreenshotEditor::scrollView(float dx, float dy) {
    const Layout l = layout();
    const float x = std::clamp(scrollX_, 0.f, l.maxScrollX), y = std::clamp(scroll_, 0.f, l.maxScroll);
    scrollX_ = std::clamp(x + dx, 0.f, l.maxScrollX);
    scroll_ = std::clamp(y + dy, 0.f, l.maxScroll);
    // Busy: back at its end, it follows again.
    follow_ = scroll_ >= l.maxScroll - 1 && scrollX_ >= l.maxScrollX - 1;
    if (scrollX_ == x && scroll_ == y) return false;
    damageAll();
    return true;
}

SkPoint ScreenshotEditor::dragPast(const Layout &l) const {
    const bool shape = drag_ == Drag::Stroke && pending_ && (pending_->kind == shot::Kind::Rect || pending_->kind == shot::Kind::Arrow);
    if (drag_ != Drag::CropNew && drag_ != Drag::CropMove && drag_ != Drag::CropResize && !shape && !(drag_ == Drag::TextPress && textMoved_)) return {0, 0};
    const float vx = float(px_) - float(cfg_.x), vy = float(py_) - float(cfg_.y);
    const auto past = [](float v, float a, float b) { return v < a - kSlop ? v - (a - kSlop) : v > b + kSlop ? v - (b + kSlop) : 0.f; };
    // An edge resized sideways doesn't scroll down.
    const bool sides = drag_ != Drag::CropResize || edges_.l || edges_.r, ends = drag_ != Drag::CropResize || edges_.t || edges_.b;
    return {l.maxScrollX > 0 && sides ? past(vx, l.stage.x, l.stage.right()) : 0.f, l.maxScroll > 0 && ends ? past(vy, l.stage.y, l.stage.bottom()) : 0.f};
}

SkPoint ScreenshotEditor::toImage(float vx, float vy, const Layout &l) const {
    return {std::clamp((vx - l.image.x) / l.vs, 0.f, float(imgW_)), std::clamp((vy - l.image.y) / l.vs, 0.f, float(imgH_))};
}

ScreenshotEditor::Drag ScreenshotEditor::hitCrop(float vx, float vy, const Layout &l, Edges &e) const {
    const float x0 = l.image.x + cropX_ * l.vs, y0 = l.image.y + cropY_ * l.vs;
    const float x1 = l.image.x + (cropX_ + cropW_) * l.vs, y1 = l.image.y + (cropY_ + cropH_) * l.vs;
    const bool inY = vy >= y0 - kSlop && vy <= y1 + kSlop, inX = vx >= x0 - kSlop && vx <= x1 + kSlop;
    e = {inY && std::fabs(vx - x0) <= kSlop, inY && std::fabs(vx - x1) <= kSlop, inX && std::fabs(vy - y0) <= kSlop, inX && std::fabs(vy - y1) <= kSlop};
    // A crop narrower than the slop: the far edge, so it can still grow.
    if (e.l && e.r) e.l = false;
    if (e.t && e.b) e.t = false;
    if (e.any()) return Drag::CropResize;
    if (!cropIsFull() && vx > x0 && vx < x1 && vy > y0 && vy < y1) return Drag::CropMove;
    return Drag::CropNew;
}

void ScreenshotEditor::setCropFrom(SkPoint a, SkPoint b) {
    cropX_ = std::round(std::min(a.x(), b.x()));
    cropY_ = std::round(std::min(a.y(), b.y()));
    cropW_ = std::round(std::fabs(b.x() - a.x()));
    cropH_ = std::round(std::fabs(b.y() - a.y()));
}

// ── Input ───────────────────────────────────────────────────────────────────────

void ScreenshotEditor::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    const float vx = float(x) - float(cfg_.x), vy = float(y) - float(cfg_.y);
    ui_.pointerMove(vx, vy);
    if (Event e = ui_.drag()) onEvent(e);
    bool dirty = ui_.takeDirty();
    if (drag_ == Drag::Pan) {
        const Layout l = layout();
        scrollX_ = std::clamp(panScroll_.x() - (vx - panFrom_.x()), 0.f, l.maxScrollX);
        scroll_ = std::clamp(panScroll_.y() - (vy - panFrom_.y()), 0.f, l.maxScroll);
        dirty = true;
    } else if (drag_ != Drag::None) {
        const Layout l = layout();
        // Past the stage's edge: at the edge, and the picture scrolls under it (timer()).
        const SkPoint p = toImage(std::clamp(vx, l.stage.x, l.stage.right()), std::clamp(vy, l.stage.y, l.stage.bottom()), l);
        if (!scrollTimer_ && dragPast(l) != SkPoint{0, 0}) scrollTimer_ = host_.timerStart(kScrollMs, true);
        switch (drag_) {
        case Drag::CropNew: setCropFrom(press_, p); break;
        case Drag::CropMove:
            cropX_ = std::round(std::clamp(startCrop_.x() + p.x() - press_.x(), 0.f, float(imgW_) - startCrop_.width()));
            cropY_ = std::round(std::clamp(startCrop_.y() + p.y() - press_.y(), 0.f, float(imgH_) - startCrop_.height()));
            break;
        case Drag::CropResize: {
            const float x0 = edges_.l ? p.x() : startCrop_.left(), x1 = edges_.r ? p.x() : startCrop_.right();
            const float y0 = edges_.t ? p.y() : startCrop_.top(), y1 = edges_.b ? p.y() : startCrop_.bottom();
            setCropFrom({x0, y0}, {x1, y1});
            break;
        }
        case Drag::Stroke:
            if (pending_) {
                if (pending_->kind == shot::Kind::Pen || pending_->kind == shot::Kind::Highlighter) pending_->pts.push_back(p);
                else pending_->pts.back() = p;
            }
            break;
        case Drag::TextPress:
            if (textIndex_ >= 0 && textIndex_ < int(annotations_.size())) {
                const float dx = p.x() - press_.x(), dy = p.y() - press_.y();
                if (textMoved_ || (std::fabs(dx) + std::fabs(dy)) * l.vs >= 3) {
                    textMoved_ = true;
                    annotations_[size_t(textIndex_)].pts = {{textStart_.x() + dx, textStart_.y() + dy}};
                }
            }
            break;
        case Drag::Pan:
        case Drag::None: break;
        }
        dirty = true;
    }
    if (dirty) damageAll();
}

bool ScreenshotEditor::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    const Layout l = layout();
    const float vx = float(px_) - float(cfg_.x), vy = float(py_) - float(cfg_.y);
    if (pressed) {
        Event e = ui_.press(button);
        ui_.takeDirty();
        if (busy_) {
            // Capturing: only Stop and Close (onEvent), the picture isn't for editing yet.
            if (e) onEvent(e);
            damageAll();
            return true;
        }
        if (e) {
            ocrFocused_ = e.is("ocrtext");
            onEvent(e);
            damageAll();
            return true;
        }
        if (drag_ != Drag::None) return true;  // another button is dragging
        ocrFocused_ = false;
        if (l.ocr.contains(vx, vy) || l.toolbar.contains(vx, vy) || l.zoomBar.contains(vx, vy)) return true;
        if (button == kMiddleButton && (l.maxScroll > 0 || l.maxScrollX > 0)) {
            drag_ = Drag::Pan;
            dragButton_ = button;
            panFrom_ = {vx, vy};
            panScroll_ = {std::clamp(scrollX_, 0.f, l.maxScrollX), std::clamp(scroll_, 0.f, l.maxScroll)};
            return true;
        }
        if (button != Ui::kLeftButton) return true;
        dragButton_ = button;
        if (!l.image.inset(-kSlop).contains(vx, vy) || !l.stage.inset(-kSlop).contains(vx, vy)) {
            // Off the image: a click there just ends the label being typed.
            commitText();
            return true;
        }
        const SkPoint p = toImage(std::clamp(vx, l.stage.x, l.stage.right()), std::clamp(vy, l.stage.y, l.stage.bottom()), l);
        press_ = p;
        switch (tool_) {
        case Tool::Crop:
            drag_ = hitCrop(vx, vy, l, edges_);
            startCrop_ = SkRect::MakeXYWH(cropX_, cropY_, cropW_, cropH_);
            break;
        case Tool::Text:
            drag_ = Drag::TextPress;
            textMoved_ = false;
            if (typing()) {
                // A click off the label being typed just commits it.
                commitText();
                textIndex_ = -2;
                break;
            }
            textIndex_ = textAt(p);
            if (textIndex_ >= 0) textStart_ = annotations_[size_t(textIndex_)].pts[0];
            break;
        default: {
            // Widths in image px, sized in logical px so they look the same at any output scale.
            shot::Annotation a;
            a.kind = tool_ == Tool::Pen ? shot::Kind::Pen : tool_ == Tool::Highlighter ? shot::Kind::Highlighter : tool_ == Tool::Rect ? shot::Kind::Rect : shot::Kind::Arrow;
            a.color = color_;
            a.width = (tool_ == Tool::Highlighter ? 16.f : 3.f) * float(imgScale_);
            a.pts = {p, p};
            pending_ = a;
            drag_ = Drag::Stroke;
            break;
        }
        }
        damageAll();
        return true;
    }
    // The release.
    onEvent(ui_.release(button));
    if (busy_) {
        drag_ = Drag::None;
        ui_.takeDirty();
        damageAll();
        return true;
    }
    ui_.takeDirty();
    if (drag_ != Drag::None && button != dragButton_) return true;
    const Drag d = drag_;
    drag_ = Drag::None;
    switch (d) {
    case Drag::CropNew:
    case Drag::CropMove:
    case Drag::CropResize:
        // A click (or a sliver) resets to the whole image rather than leave an unusable crop.
        if (cropW_ < 4 || cropH_ < 4) cropX_ = 0, cropY_ = 0, cropW_ = float(imgW_), cropH_ = float(imgH_);
        break;
    case Drag::TextPress:
        if (textIndex_ == -1) beginText(press_);
        else if (textIndex_ >= 0 && !textMoved_) editText(textIndex_);
        textIndex_ = -1;
        break;
    case Drag::Stroke:
        if (pending_) {
            const SkPoint a = pending_->pts.front(), b = pending_->pts.back();
            const bool moved = std::fabs(b.x() - a.x()) + std::fabs(b.y() - a.y()) > 2;
            // A bare click with the pen is a dot; with a rectangle or an arrow nothing.
            if (moved || pending_->kind == shot::Kind::Pen || pending_->kind == shot::Kind::Highlighter) annotations_.push_back(*pending_);
            pending_.reset();
        }
        break;
    case Drag::Pan:
    case Drag::None: break;
    }
    damageAll();
    return true;
}

bool ScreenshotEditor::axis(double dx, double dy, int32_t v120x, int32_t v120y, uint32_t source) {
    if (!open_) return false;
    const Layout l = layout();
    const float vx = float(px_) - float(cfg_.x), vy = float(py_) - float(cfg_.y);
    float x = float(kit::scrollDelta(dx, v120x, source)), y = float(kit::scrollDelta(dy, v120y, source));
    if (ocrOpen_ && l.ocr.contains(vx, vy)) {
        ocrText_.scrollBy(y);
        damageAll();
        return true;
    }
    if (ctrl_) {
        if (y != 0) zoomTo(l.vs * std::pow(kZoomStep, -y / 48), vx, vy, true);
    } else {
        // Shift, or a picture only wider than the stage: the wheel moves it sideways.
        if (x == 0 && (shift_ || l.maxScroll <= 0)) std::swap(x, y);
        scrollView(x, y);
    }
    if (drag_ != Drag::None && drag_ != Drag::Pan) pointer(px_, py_);  // what is dragged stays under the pointer
    return true;  // nothing under it gets the wheel
}

bool ScreenshotEditor::pinch(uint32_t phase, double scale, double dx, double dy) {
    if (!open_ || busy_ || !image_) return false;
    if (phase == MS_GESTURE_BEGIN) {
        const Layout l = layout();
        pinching_ = true;
        pinchStartZoom_ = l.vs;
        pinchAnchorX_ = float(px_) - float(cfg_.x);
        pinchAnchorY_ = float(py_) - float(cfg_.y);
        pinchImgX_ = std::clamp((pinchAnchorX_ - l.image.x) / l.vs, 0.f, float(imgW_));
        pinchImgY_ = std::clamp((pinchAnchorY_ - l.image.y) / l.vs, 0.f, float(imgH_));
        return true;
    }
    if (!pinching_) return false;
    if (phase == MS_GESTURE_UPDATE) {
        pinchAnchorX_ += float(dx);
        pinchAnchorY_ += float(dy);
        const Layout l = layout();
        const float z = std::clamp(pinchStartZoom_ * float(scale), l.whole, std::max(l.one * kZoomMost, l.fit));
        zoom_ = std::fabs(z - l.fit) < l.fit * 1e-3f ? 0.f : z;
        const Layout n = layout();
        scrollX_ = std::clamp(pinchImgX_ * n.vs - (pinchAnchorX_ - n.stage.x), 0.f, n.maxScrollX);
        scroll_ = std::clamp(pinchImgY_ * n.vs - (pinchAnchorY_ - n.stage.y), 0.f, n.maxScroll);
        damageAll();
        return true;
    }
    pinching_ = false;
    return true;
}

void ScreenshotEditor::onEvent(const Event &e) {
    if (!e || e.kind != Event::Click) {
        if (e && e.is("ocrtext") && (e.kind == Event::Press || e.kind == Event::Drag)) {
            if (e.kind == Event::Press) ocrText_.press(ui_, e.x, e.y, false, 1);
            else ocrText_.drag(ui_, e.x, e.y);
            damageAll();
        }
        return;
    }
    std::string rest;
    if (busy_) {
        if (e.is("stop")) send({"stop"});
        else if (e.is("close")) close();
        damageAll();
        return;
    }
    if (e.is("crop")) setTool(Tool::Crop);
    else if (e.is("pen")) setTool(Tool::Pen);
    else if (e.is("highlighter")) setTool(Tool::Highlighter);
    else if (e.is("rect")) setTool(Tool::Rect);
    else if (e.is("arrow")) setTool(Tool::Arrow);
    else if (e.is("text")) setTool(Tool::Text);
    else if (e.is("smaller")) setTextSize(textSizeIndex_ - 1);
    else if (e.is("larger")) setTextSize(textSizeIndex_ + 1);
    else if (e.under("swatch/", &rest)) setColor(kSwatches[std::clamp(std::atoi(rest.c_str()), 0, 5)]);
    else if (e.is("zoomout")) zoomStep(-1);
    else if (e.is("zoomin")) zoomStep(1);
    else if (e.is("zoomfit")) zoomFit();
    else if (e.is("zoompct")) {
        const Layout l = layout();
        zoomTo(l.one, l.stage.cx(), l.stage.cy(), false);
    } else if (e.is("undo")) undo();
    else if (e.is("ocr")) runOcr();
    else if (e.is("copy")) copy(false);
    else if (e.is("save")) save();
    else if (e.is("close")) close();
    else if (e.is("ocrcopy")) {
        if (!ocrText_.text().empty()) send({.verb = "copytext", .text = ocrText_.text()});
        toast("Text copied");
    } else if (e.is("ocrhide")) {
        ocrOpen_ = false;
        ocrFocused_ = false;
    }
    damageAll();
}

bool ScreenshotEditor::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    if (sym == kCtrlL || sym == kCtrlR) ctrl_ = true;
    else if (sym == kShiftL || sym == kShiftR) shift_ = true;
    else ctrl_ = mods & MS_MOD_CTRL, shift_ = mods & MS_MOD_SHIFT;
    if (modifierKey(sym) || systemKey(sym) || (mods & MS_MOD_LOGO)) return false;
    repeatStop();
    if (busy_) {
        if (sym == kEscape) close();  // Esc: no picture (Stop keeps it)
        return true;
    }
    const bool ctrl = mods & MS_MOD_CTRL;
    const bool repeats = typing() || ocrFocused_ || (ctrl && is(sym, 'z')) || zoomKey(sym) != 0;
    if (handleKey(sym, mods) && repeats && open_ && sym != kEscape) repeatStart(sym, mods);
    damageAll();
    return true;  // modal: every key is its own
}

void ScreenshotEditor::keyUp(uint32_t sym) {
    if (sym == kCtrlL || sym == kCtrlR) ctrl_ = false;
    if (sym == kShiftL || sym == kShiftR) shift_ = false;
    repeatStop();
}

void ScreenshotEditor::repeatStart(uint32_t sym, uint32_t mods) {
    int32_t rate = 0, delay = 0;
    if (!host_.keyRepeat(rate, delay) || rate <= 0) return;
    repeatSym_ = sym, repeatMods_ = mods;
    repeating_ = false;
    repeatTimer_ = host_.timerStart(uint32_t(std::max(1, delay)), false);
}

void ScreenshotEditor::repeatStop() {
    if (repeatTimer_) host_.timerCancel(repeatTimer_);
    repeatTimer_ = 0;
    repeating_ = false;
}

bool ScreenshotEditor::handleKey(uint32_t sym, uint32_t mods) {
    const uint64_t now = host_.timeMs();
    const bool ctrl = mods & MS_MOD_CTRL, shift = mods & MS_MOD_SHIFT;
    // With Ctrl while a label is typed too.
    if (ctrl || (!typing() && !(ocrFocused_ && ocrOpen_))) {
        if (const int z = zoomKey(sym)) return zoomStep(float(z)), true;
        if (sym == '0' || sym == 0xffb0) return zoomFit(), true;
        if (sym == '1' || sym == 0xffb1) {
            const Layout l = layout();
            return zoomTo(l.one, l.stage.cx(), l.stage.cy(), false), true;
        }
    }
    // The label being typed takes the keys: Enter commits, Shift+Enter breaks the line, Esc drops it.
    if (typing()) {
        if (sym == kEscape) {
            cancelText();
            return true;
        }
        if (sym == kReturn || sym == kEnter) {
            if (shift) edit_.insert("\n", now);
            else commitText();
            return true;
        }
        if (ctrl && is(sym, 's')) {
            save();
            return true;
        }
        return edit_.key(sym, mods, now);
    }
    // The extracted text, once clicked: its own keys (Ctrl+C copies its selection).
    if (ocrFocused_ && ocrOpen_) {
        if (sym == kEscape) {
            ocrFocused_ = false;
            return true;
        }
        if (ctrl && is(sym, 'c')) {
            const std::string t = ocrText_.hasSelection() ? ocrText_.selected() : ocrText_.text();
            if (!t.empty()) send({.verb = "copytext", .text = t});
            return true;
        }
        if (ctrl && (is(sym, 'x') || is(sym, 'v'))) return false;
        return ocrText_.key(ui_, sym, mods, now) != TextArea::Key::No;
    }
    if (sym == kEscape) {
        close();
        return true;
    }
    if (sym == kReturn || sym == kEnter) {
        copy(true);
        return true;
    }
    if (ctrl) {
        if (is(sym, 'c')) copy(false);
        else if (is(sym, 's')) save();
        else if (is(sym, 'z')) undo();
        else return false;
        return true;
    }
    if (mods & MS_MOD_ALT) return false;
    if (is(sym, 'c')) setTool(Tool::Crop);
    else if (is(sym, 'p')) setTool(Tool::Pen);
    else if (is(sym, 'h')) setTool(Tool::Highlighter);
    else if (is(sym, 'r')) setTool(Tool::Rect);
    else if (is(sym, 'a')) setTool(Tool::Arrow);
    else if (is(sym, 'x')) setTool(Tool::Text);
    else if (is(sym, 't')) runOcr();
    else return false;
    return true;
}

// ── Drawing ─────────────────────────────────────────────────────────────────────

void ScreenshotEditor::drawStage(const Layout &l) {
    SkCanvas *c = ui_.canvas();
    const Palette &P = ui_.pal();
    if (!image_) {
        label(ui_, "No capture", l.stage, type::bodyMedium, {1, 1, 1, 1}, Align::Center);
        return;
    }
    // A picture larger than the stage scrolls inside it; the crop's frame and handles reach over its edge.
    c->save();
    if (l.maxScroll > 0 || l.maxScrollX > 0) c->clipRect(l.stage.sk());
    drawPicture(l);
    c->restore();
    drawCrop(l);
    if (l.maxScrollX > 0) {
        const float track = l.stage.w, thumb = std::max(24.f, track * l.stage.w / l.image.w);
        const float at = std::clamp(scrollX_, 0.f, l.maxScrollX) / l.maxScrollX;
        const float by = std::min(l.image.bottom(), l.stage.bottom()) + 8;  // past the handles
        fill(ui_, {l.stage.x + at * (track - thumb), by, thumb, 4}, 2, {1, 1, 1, 0.45f});
    }
    if (l.maxScroll > 0) {
        const float track = l.stage.h, thumb = std::max(24.f, track * l.stage.h / l.image.h);
        const float at = std::clamp(scroll_, 0.f, l.maxScroll) / l.maxScroll;
        const float bx = std::min(l.image.right(), l.stage.right()) + 10;
        fill(ui_, {bx, l.stage.y + at * (track - thumb), 4, thumb}, 2, {1, 1, 1, 0.45f});
    }
    (void)P;
}

void ScreenshotEditor::drawPicture(const Layout &l) {
    SkCanvas *c = ui_.canvas();
    // The capture (zoomed well in: its pixels as they are, to crop by).
    const bool pixels = l.vs * float(cfg_.scale) >= 2;
    c->drawImageRect(image_, l.image.sk(), pixels ? SkSamplingOptions(SkFilterMode::kNearest) : SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
    // The annotations, in image px.
    const sk_sp<SkTypeface> f = face();
    c->save();
    c->clipRect(l.image.sk());
    c->translate(l.image.x, l.image.y);
    c->scale(l.vs, l.vs);
    for (const shot::Annotation &a : annotations_) shot::draw(c, a, f);
    if (pending_) shot::draw(c, *pending_, f);
    if (draft_) {
        shot::Annotation d = *draft_;
        d.text = edit_.text;
        shot::draw(c, d, f);
    }
    c->restore();

    // Outside the crop: dimmed.
    const float x0 = l.image.x + cropX_ * l.vs, y0 = l.image.y + cropY_ * l.vs;
    const float x1 = l.image.x + (cropX_ + cropW_) * l.vs, y1 = l.image.y + (cropY_ + cropH_) * l.vs;
    const Rgba dim{0, 0, 0, 0.55f};
    fill(ui_, {l.image.x, l.image.y, l.image.w, y0 - l.image.y}, 0, dim);
    fill(ui_, {l.image.x, y1, l.image.w, l.image.bottom() - y1}, 0, dim);
    fill(ui_, {l.image.x, y0, x0 - l.image.x, y1 - y0}, 0, dim);
    fill(ui_, {x1, y0, l.image.right() - x1, y1 - y0}, 0, dim);

    // The label being typed: its caret, and a faint frame so an empty one still shows.
    if (draft_ && !draft_->pts.empty()) {
        const SkFont font = shot::textFont(f, draft_->size);
        const shot::TextMetrics m = shot::metrics(font);
        const std::string &t = edit_.text;
        const size_t cur = std::min(edit_.cursor, t.size());
        const size_t lineStart = cur == 0 ? 0 : t.rfind('\n', cur - 1) == std::string::npos ? 0 : t.rfind('\n', cur - 1) + 1;
        const int line = int(std::count(t.begin(), t.begin() + long(cur), '\n'));
        const float cx = draft_->pts[0].x() + shot::advance(font, t.substr(lineStart, cur - lineStart));
        const float cy = draft_->pts[0].y() + float(line) * m.spacing;
        // The extent: the widest line, every line.
        float w = 0;
        int lines = 1;
        for (size_t from = 0;;) {
            const size_t nl = t.find('\n', from);
            w = std::max(w, shot::advance(font, t.substr(from, nl == std::string::npos ? std::string::npos : nl - from)));
            if (nl == std::string::npos) break;
            from = nl + 1, ++lines;
        }
        const float sz = draft_->size * l.vs;
        const Box frame{l.image.x + draft_->pts[0].x() * l.vs - 4, l.image.y + draft_->pts[0].y() * l.vs - 4, std::max(w * l.vs + sz, sz * 2) + 8,
                        float(lines) * m.spacing * l.vs + 8};
        stroke(ui_, frame, 4, 1, {1, 1, 1, 0.6f});
        const bool on = ((ui_.now() - edit_.edited) / kBlinkMs) % 2 == 0;
        if (on) {
            const float cw = std::max(2.f, sz / 14);
            const Box caret{l.image.x + cx * l.vs - cw / 2, l.image.y + cy * l.vs, cw, m.spacing * l.vs};
            rect(ui_, caret, 0, rgba(draft_->color), 1, rgba(draft_->halo));
        }
    }
}

// The crop's frame, its handles (each whole while its corner is in view) and its size.
void ScreenshotEditor::drawCrop(const Layout &l) {
    SkCanvas *c = ui_.canvas();
    const Palette &P = ui_.pal();
    const float x0 = l.image.x + cropX_ * l.vs, y0 = l.image.y + cropY_ * l.vs;
    const float x1 = l.image.x + (cropX_ + cropW_) * l.vs, y1 = l.image.y + (cropY_ + cropH_) * l.vs;
    const bool cropping = tool_ == Tool::Crop && !busy_;
    const Box in = l.stage.inset(-1);
    c->save();
    c->clipRect(in.sk());
    stroke(ui_, {x0, y0, x1 - x0, y1 - y0}, 0, 1.5f, cropping ? P.primary : Rgba{1, 1, 1, 0.5f});
    c->restore();
    if (!cropping) return;
    for (int i = 0; i < 4; ++i) {
        const float hx = i % 2 == 0 ? x0 : x1, hy = i < 2 ? y0 : y1;
        if (!in.contains(hx, hy)) continue;
        circle(ui_, hx, hy, 5, P.colorOnPrimary);
        circle(ui_, hx, hy, 4, P.primary);
    }
    if (x1 < in.x || x0 > in.right() || y1 < in.y || y0 > in.bottom()) return;
    // The size, over the corner; the corner out of view: at the stage's edge.
    const SkIRect r = cropRect();
    const std::string s = std::to_string(r.width()) + " \xC3\x97 " + std::to_string(r.height());
    const Font font = type::labelSmall.px(11);
    const float tw = textWidth(ui_, s, font) + 12, th = lineHeight(ui_, font) + 6;
    const Box b{std::clamp(x0, l.stage.x, std::max(l.stage.x, l.stage.right() - tw)), std::max(y0 >= th + 6 ? y0 - th - 6 : y0 + 6, l.stage.y - th - 6), tw, th};
    fill(ui_, b, 4, {0, 0, 0, 0.7f});
    label(ui_, s, b, font, {1, 1, 1, 1}, Align::Center);
}

void ScreenshotEditor::drawToolbar(const Layout &l) {
    const Palette &P = ui_.pal();
    const Box bar = l.toolbar;
    rect(ui_, bar, radiusLg, P.surfaceContainerHigh, 1, P.outlineVariant);
    float x = bar.x + kBarPad;
    const float by = bar.y + (bar.h - kBtn) / 2;
    auto button = [&](const std::string &id, const char *icon, const std::string &tip, bool checked = false, bool enabled = true) {
        if (busy_ && id != "stop" && id != "close") enabled = false, checked = false;
        const Box b{x, by, kBtn, kBtn};
        if (checked) fill(ui_, b, 10, P.primaryContainer);
        IconButtonSpec s;
        s.icon = icon, s.size = kBtn, s.radius = 10, s.iconSize = 20, s.tip = tip, s.enabled = enabled;
        if (checked) s.iconColor = P.colorOnPrimaryContainer;
        iconButton(ui_, id, x, by, s);
        x += kBtn + 4;
    };
    auto divider = [&] {
        fill(ui_, {x, bar.y + (bar.h - 24) / 2, 1, 24}, 0, P.outlineVariant);
        x += 1 + 4;
    };
    button("crop", "crop", "Crop (C)", tool_ == Tool::Crop);
    button("pen", "draw", "Pen (P)", tool_ == Tool::Pen);
    button("highlighter", "ink_highlighter", "Highlighter (H)", tool_ == Tool::Highlighter);
    button("rect", "rectangle", "Rectangle (R)", tool_ == Tool::Rect);
    button("arrow", "arrow_outward", "Arrow (A)", tool_ == Tool::Arrow);
    button("text", "text_fields", "Text (X): click to type, drag a label to move it", tool_ == Tool::Text);
    if (tool_ == Tool::Text) {
        button("smaller", "text_decrease", "Smaller text", false, textSizeIndex_ > 0);
        button("larger", "text_increase", "Larger text", false, textSizeIndex_ < kTextSizeCount - 1);
    }
    divider();
    for (int i = 0; i < 6; ++i) {
        const Box b{x, bar.y + (bar.h - kSwatch) / 2, kSwatch, kSwatch};
        const bool on = color_ == kSwatches[i];
        const float a = busy_ ? 0.35f : 1.f;
        if (!busy_) ui_.hit("swatch/" + std::to_string(i), b.inset(-3), kSwatch / 2 + 3);
        circle(ui_, b.cx(), b.cy(), kSwatch / 2, fade(on ? P.primary : P.outline, a));
        circle(ui_, b.cx(), b.cy(), kSwatch / 2 - (on ? 3 : 1), fade(rgba(kSwatches[i]), a));
        x += kSwatch + 4;
    }
    divider();
    button("undo", "undo", "Undo (Ctrl+Z)", false, !annotations_.empty() && !typing());
    button("ocr", "document_scanner", "Extract text (T)", ocrOpen_, !ocrBusy_);
    button("copy", "content_copy", "Copy image (Ctrl+C, Enter copies and closes)");
    button("save", "save", "Save to Pictures/Screenshots (Ctrl+S)");
    divider();
    if (busy_) button("stop", "stop", "Stop: keep what's captured so far");
    button("close", "close", busy_ ? "Cancel (Esc)" : "Close (Esc)");

    // Busy: what the capture is doing, over the toolbar.
    if (busy_ && !status_.empty()) {
        const Font font = type::bodySmall;
        const float tw = textWidth(ui_, status_, font) + 24 + 16;
        const Box b{std::round(bar.cx() - tw / 2), bar.y - 12 - 32, tw, 32};
        fill(ui_, b, 16, P.surfaceContainerHighest);
        const bool on = (ui_.now() / kBlinkMs) % 2 == 0;
        circle(ui_, b.x + 16, b.cy(), 4, fade(P.primary, on ? 1.f : 0.35f));
        label(ui_, status_, {b.x + 24, b.y, b.w - 24, b.h}, font, P.colorOnSurface, Align::Center);
        return;
    }

    // The toast, over the toolbar.
    const float t = ui_.ease("toast", toastShown_ ? 1.f : 0.f, "fade");
    if (t > 0.01f && !toast_.empty()) {
        const Font font = type::bodySmall;
        const float tw = textWidth(ui_, toast_, font) + 24;
        const Box b{std::round(bar.cx() - tw / 2), bar.y - 12 - 32, tw, 32};
        fill(ui_, b, 16, fade(P.surfaceContainerHighest, t));
        label(ui_, toast_, b, font, fade(P.colorOnSurface, t), Align::Center);
    }
}

void ScreenshotEditor::drawZoomBar(const Layout &l) {
    if (!image_) return;
    const Palette &P = ui_.pal();
    const Box bar = l.zoomBar;
    rect(ui_, bar, radiusLg, P.surfaceContainerHigh, 1, P.outlineVariant);
    float x = bar.x + kBarPad;
    const float by = bar.y + (bar.h - kBtn) / 2;
    auto button = [&](const std::string &id, const char *icon, const std::string &tip, bool enabled) {
        IconButtonSpec s;
        s.icon = icon, s.size = kBtn, s.radius = 10, s.iconSize = 20, s.tip = tip, s.enabled = enabled && !busy_;
        iconButton(ui_, id, x, by, s);
        x += kBtn + 4;
    };
    button("zoomout", "zoom_out", "Zoom out (-, Ctrl+wheel)", l.vs > l.whole * 1.001f);
    const Box pct{x, by, kZoomPct, kBtn};
    if (!busy_) stateLayer(ui_, "zoompct", pct, 10, P.colorOnSurface);
    label(ui_, std::to_string(std::max(1, int(std::lround(l.vs * float(cfg_.scale) * 100)))) + "%", pct, type::labelMedium, fade(P.colorOnSurface, busy_ ? 0.38f : 1.f), Align::Center);
    x += kZoomPct + 4;
    button("zoomin", "zoom_in", "Zoom in (+, Ctrl+wheel)", l.vs < l.one * kZoomMost * 0.999f);
    const bool whole = zoom_ <= 0 && l.whole < l.fit * 0.999f;
    button("zoomfit", "fit_screen", whole ? "The whole picture (0)" : "Fit (0)", zoom_ > 0 || whole);
}

void ScreenshotEditor::drawOcr(const Layout &l) {
    if (!ocrOpen_) return;
    const Palette &P = ui_.pal();
    const Box b = l.ocr;
    rect(ui_, b, radiusLg, P.surfaceContainerHigh, 1, P.outlineVariant);
    const Box in = b.inset(14);
    text(ui_, "Extracted text", in.x, midBaseline(ui_, type::titleSmall.px(15), in.y, kBtn), type::titleSmall.px(15), P.colorOnSurface);
    IconButtonSpec s;
    s.size = kBtn, s.radius = 10, s.iconSize = 20;
    s.icon = "close", s.tip = "Hide";
    iconButton(ui_, "ocrhide", in.right() - kBtn, in.y, s);
    s.icon = "content_copy", s.tip = "Copy text", s.enabled = !ocrText_.text().empty();
    iconButton(ui_, "ocrcopy", in.right() - 2 * kBtn - 4, in.y, s);
    float y = in.y + kBtn + 10;
    if (ocrBusy_ || !ocrError_.empty()) {
        const std::vector<std::string> ls = wrap(ui_, ocrBusy_ ? "Recognizing\xE2\x80\xA6" : ocrError_, type::bodySmall, in.w, 3);
        const float lh = lineHeight(ui_, type::bodySmall);
        y = lines(ui_, ls, in.x, y + midBaseline(ui_, type::bodySmall, 0, lh), lh, type::bodySmall, ocrBusy_ ? P.colorOnSurfaceVariant : P.errorColor) + 10;
        if (ocrBusy_) ui_.wake();
    }
    const float footH = 16;
    if (!ocrText_.text().empty()) {
        const Box well{in.x, y, in.w, in.bottom() - footH - 10 - y};
        fill(ui_, well, radiusSm, P.surfaceContainerLow);
        const Box tb = well.inset(8);
        ui_.hit("ocrtext", tb, 0, kDrag | kNoHover);
        TextAreaSpec ts;
        ts.font = type::bodyMedium.px(13);
        ts.focused = ocrFocused_;
        ocrText_.draw(ui_, tb, ts);
    }
    text(ui_, "Tesseract CLI", in.x, in.bottom() - 3, type::labelSmall.px(10), fade(P.colorOnSurfaceVariant, 0.7f));
}

void ScreenshotEditor::draw() {
    const Layout l = layout();
    fill(ui_, {0, 0, float(cfg_.w), float(cfg_.h)}, 0, {0, 0, 0, 0.72f});
    drawStage(l);
    drawOcr(l);
    drawToolbar(l);
    drawZoomBar(l);
}

void ScreenshotEditor::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = cfg_.w > 0 ? float(t.width) / float(cfg_.w) : 1.f;
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i) clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, float(cfg_.w), float(cfg_.h));
    draw();
    ui_.end();
    c->restore();
    painting.done();
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
