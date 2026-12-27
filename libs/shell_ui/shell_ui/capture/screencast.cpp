#include "shell_ui/capture/screencast.hpp"

#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

namespace {
// RecordRegionOverlay.qml's measures.
constexpr int32_t kMinSize = 64;
constexpr float kHandle = 14, kHandleSlop = 6, kBarH = 40, kBtnH = 30, kPillH = 32, kStopH = 24;
constexpr float kFrameGap = 3, kFrameBorder = 2;
constexpr uint32_t kDoubleClickMs = 400;
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kEnter = 0xff8d, kLeft = 0xff51, kUp = 0xff52, kRight = 0xff53, kDown = 0xff54;
const Font kBtnFont = type::bodySmall;   // 12 px
const Font kTimeFont = type::bodySmall;
const Font kStopFont = type::labelSmall;  // 11 px

int32_t even(double v) { return int32_t(std::lround(v / 2) * 2); }
bool modifierKey(uint32_t sym) { return (sym >= 0xffe1 && sym <= 0xffee) || sym == 0xfe03 || sym == 0xff7f || sym == 0xfe11; }
bool systemKey(uint32_t sym) { return (sym >= 0xffbe && sym <= 0xffe0) || sym >= 0x1008ff00 || sym == 0xff61; }

std::string clockText(uint64_t secs) {
    const uint64_t m = secs / 60, s = secs % 60;
    return std::to_string(m) + ":" + (s < 10 ? "0" : "") + std::to_string(s);
}

struct Btn {
    std::string id, icon, label;
};
float btnWidth(Ui &ui, const Btn &b) {
    return 20 + (b.icon.empty() ? 0 : 16 + 4) + textWidth(ui, b.label, kBtnFont);
}
}  // namespace

ScreencastOverlay::ScreencastOverlay(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

ScreencastOverlay::~ScreencastOverlay() {
    if (tick_) host_.timerCancel(tick_);
    destroyAll();
}

void ScreencastOverlay::destroyAll() {
    for (ms_handle *n : {&select_, &frame_, &pill_}) {
        if (!*n) continue;
        gpu_.forget(*n);
        host_.nodeDestroy(*n);
        *n = 0;
    }
}

void ScreencastOverlay::update(const CastConfig &cfg) {
    const bool moved = cfg.x != cfg_.x || cfg.y != cfg_.y || cfg.w != cfg_.w || cfg.h != cfg_.h || cfg.scale != cfg_.scale || cfg.z != cfg_.z;
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (phase_ == Phase::Idle) return;
    if (moved) {
        if (phase_ == Phase::Select) clamp();  // a recording's region is the core's, fixed
        place();
    }
    if (moved || themed)
        for (ms_handle n : {select_, frame_, pill_}) damage(n);
}

// ── Placing ─────────────────────────────────────────────────────────────────────

void ScreencastOverlay::clamp() {
    const int32_t W = cfg_.w, H = cfg_.h;
    rw_ = std::max(kMinSize, std::min(even(rw_), W - W % 2));
    rh_ = std::max(kMinSize, std::min(even(rh_), H - H % 2));
    rx_ = std::max(0, std::min(rx_, W - rw_));
    ry_ = std::max(0, std::min(ry_, H - rh_));
}

void ScreencastOverlay::setRegion(int32_t x, int32_t y, int32_t w, int32_t h) {
    rx_ = x, ry_ = y, rw_ = w, rh_ = h;
    clamp();
    damage(select_);
}

void ScreencastOverlay::begin(ms_rect focus, int32_t w, int32_t h, bool audio) {
    if (phase_ == Phase::Recording) return;
    destroyAll();
    focus_ = focus;
    audio_ = audio;
    rw_ = w > 0 ? w : 1280, rh_ = h > 0 ? h : 720;
    const double cx = focus.w > 0 ? focus.x + focus.w / 2.0 : cfg_.w / 2.0;
    const double cy = focus.h > 0 ? focus.y + focus.h / 2.0 : cfg_.h / 2.0;
    rx_ = int32_t(std::lround(cx - rw_ / 2.0));
    ry_ = int32_t(std::lround(cy - rh_ / 2.0));
    clamp();
    phase_ = Phase::Select;
    drag_ = Drag::None;
    ui_.reset();
    select_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!select_) {
        phase_ = Phase::Idle;
        return;
    }
    host_.nodeSet(select_, Node().screen().rect(cfg_.x, cfg_.y, cfg_.w, cfg_.h).z(cfg_.z).catchPointer(true).opacity(1.f).instant());
    host_.canvasSize(select_, int32_t(std::round(cfg_.w * cfg_.scale)), int32_t(std::round(cfg_.h * cfg_.scale)), false);
    ui_.pointerMove(px_ - cfg_.x, py_ - cfg_.y);
    damage(select_);
}

void ScreencastOverlay::cancel() {
    if (phase_ != Phase::Select) return;
    phase_ = Phase::Idle;
    destroyAll();
    if (handler_) handler_({"cancel"});
}

void ScreencastOverlay::record() {
    if (phase_ != Phase::Select) return;
    // The dim leaves the screen before the first frame is read back (that's the next one).
    if (select_) {
        gpu_.forget(select_);
        host_.nodeDestroy(select_);
        select_ = 0;
    }
    phase_ = Phase::Idle;
    if (handler_) handler_({"record", {rx_, ry_, rw_, rh_}, audio_});
}

void ScreencastOverlay::recording(ms_rect region, uint64_t startMs) {
    destroyAll();
    rx_ = region.x, ry_ = region.y, rw_ = region.w, rh_ = region.h;
    startMs_ = startMs;
    phase_ = Phase::Recording;
    pillUi_.reset();
    frame_ = host_.nodeCreate(MS_NODE_CANVAS);
    pill_ = host_.nodeCreate(MS_NODE_CANVAS);
    place();
    // The time and the dot move once a second: one small repaint, little for the recording to see.
    if (!tick_) tick_ = host_.timerStart(1000, true);
}

void ScreencastOverlay::ended() {
    if (phase_ != Phase::Recording) return;
    phase_ = Phase::Idle;
    if (tick_) host_.timerCancel(tick_), tick_ = 0;
    destroyAll();
}

// The pill: under the region, else over it, else inside its bottom.
// Measured with the UI font directly: this runs outside a paint (a Ui frame has no font then).
static float measure(Gpu &gpu, const std::string &s, Font f) {
    SkFont font(gpu.ui(f.weight), f.size);
    font.setSubpixel(true);
    return font.measureText(s.data(), s.size(), SkTextEncoding::kUTF8);
}

Box ScreencastOverlay::pillBox() {
    const float w = 8 + 10 + 8 + std::ceil(measure(gpu_, "000:00", kTimeFont)) + 8 + 16 + 14 + 2 + std::ceil(measure(gpu_, "Stop", kStopFont)) + 8;
    const float below = float(ry_ + rh_) + 10, above = float(ry_) - kPillH - 10;
    const float x = std::max(8.f, std::min(float(cfg_.w) - w - 8, float(rx_) + (float(rw_) - w) / 2));
    const float y = below + kPillH <= float(cfg_.h) - 8 ? below : above >= 8 ? above : float(ry_ + rh_) - kPillH - 12;
    return {std::round(x), std::round(y), std::round(w), kPillH};
}

void ScreencastOverlay::place() {
    if (phase_ != Phase::Recording) return;
    if (frame_) {
        const float d = kFrameGap + kFrameBorder;
        const int32_t fx = int32_t(std::floor(rx_ - d)), fy = int32_t(std::floor(ry_ - d));
        const int32_t fw = int32_t(std::ceil(rw_ + 2 * d)), fh = int32_t(std::ceil(rh_ + 2 * d));
        host_.nodeSet(frame_, Node().screen().rect(cfg_.x + fx, cfg_.y + fy, fw, fh).z(cfg_.z).catchPointer(false).opacity(1.f).instant());
        host_.canvasSize(frame_, int32_t(std::round(fw * cfg_.scale)), int32_t(std::round(fh * cfg_.scale)), false);
        damage(frame_);
    }
    if (pill_) {
        pill_box_ = pillBox();
        host_.nodeSet(pill_, Node().screen().rect(cfg_.x + int32_t(pill_box_.x), cfg_.y + int32_t(pill_box_.y), int32_t(pill_box_.w), int32_t(pill_box_.h))
                                 .radius(kPillH / 2).z(cfg_.z).shadow(true).catchPointer(true).opacity(1.f).instant());
        host_.canvasSize(pill_, int32_t(std::round(pill_box_.w * cfg_.scale)), int32_t(std::round(pill_box_.h * cfg_.scale)), false);
        damage(pill_);
    }
}

// ── Input ───────────────────────────────────────────────────────────────────────

void ScreencastOverlay::pointer(double x, double y) {
    px_ = x, py_ = y;
    const float vx = float(x) - float(cfg_.x), vy = float(y) - float(cfg_.y);
    if (phase_ == Phase::Recording) {
        pillUi_.pointerMove(vx - pill_box_.x, vy - pill_box_.y);
        if (pillUi_.takeDirty()) damage(pill_);
        return;
    }
    if (phase_ != Phase::Select) return;
    ui_.pointerMove(vx, vy);
    bool dirty = ui_.takeDirty();
    if (drag_ == Drag::Move) {
        rx_ = int32_t(std::lround(vx - grabX_));
        ry_ = int32_t(std::lround(vy - grabY_));
        clamp();
        dirty = true;
    } else if (drag_ == Drag::Resize) {
        // The opposite corner stays put; even sizes, at least kMinSize, on the screen.
        const float W = float(cfg_.w), H = float(cfg_.h);
        const float cx = std::clamp(vx, 0.f, W), cy = std::clamp(vy, 0.f, H);
        int32_t w = std::max(kMinSize, even(atLeft_ ? fixedX_ - cx : cx - fixedX_));
        int32_t h = std::max(kMinSize, even(atTop_ ? fixedY_ - cy : cy - fixedY_));
        w = std::min(w, int32_t(atLeft_ ? fixedX_ : W - fixedX_));
        h = std::min(h, int32_t(atTop_ ? fixedY_ : H - fixedY_));
        rw_ = w, rh_ = h;
        rx_ = int32_t(std::lround(atLeft_ ? fixedX_ - w : fixedX_));
        ry_ = int32_t(std::lround(atTop_ ? fixedY_ - h : fixedY_));
        dirty = true;
    }
    if (dirty) damage(select_);
}

bool ScreencastOverlay::button(uint32_t button, bool pressed) {
    const float vx = float(px_) - float(cfg_.x), vy = float(py_) - float(cfg_.y);
    if (phase_ == Phase::Recording) {
        if (!pill_box_.contains(vx, vy) && pressed) return false;
        if (pressed) {
            pillUi_.press(button);
        } else {
            const Event e = pillUi_.release(button);
            if (e.kind == Event::Click && e.is("stop") && handler_) handler_({"stop"});
        }
        pillUi_.takeDirty();
        damage(pill_);
        return true;
    }
    if (phase_ != Phase::Select) return false;
    if (!pressed) {
        onEvent(ui_.release(button));
        ui_.takeDirty();
        drag_ = Drag::None;
        damage(select_);
        return true;
    }
    const Event e = ui_.press(button);
    ui_.takeDirty();
    if (e) {  // the toolbar
        damage(select_);
        return true;
    }
    if (button != Ui::kLeftButton) return true;
    // A corner's handle: resize from it.
    for (int i = 0; i < 4; ++i) {
        const bool l = i % 2 == 0, t = i < 2;
        const float hx = float(l ? rx_ : rx_ + rw_), hy = float(t ? ry_ : ry_ + rh_);
        if (std::fabs(vx - hx) <= kHandle / 2 + kHandleSlop && std::fabs(vy - hy) <= kHandle / 2 + kHandleSlop) {
            drag_ = Drag::Resize;
            atLeft_ = l, atTop_ = t;
            fixedX_ = float(l ? rx_ + rw_ : rx_);
            fixedY_ = float(t ? ry_ + rh_ : ry_);
            return true;
        }
    }
    const bool inside = vx >= rx_ && vx < rx_ + rw_ && vy >= ry_ && vy < ry_ + rh_;
    if (inside) {
        // A double click in it records.
        const uint64_t now = host_.timeMs();
        if (now - lastPress_ < kDoubleClickMs) {
            lastPress_ = 0;
            record();
            return true;
        }
        lastPress_ = now;
        drag_ = Drag::Move;
        grabX_ = vx - float(rx_), grabY_ = vy - float(ry_);
        return true;
    }
    // Outside: centred there.
    rx_ = int32_t(std::lround(vx - rw_ / 2.0));
    ry_ = int32_t(std::lround(vy - rh_ / 2.0));
    clamp();
    damage(select_);
    return true;
}

void ScreencastOverlay::onEvent(const Event &e) {
    if (e.kind != Event::Click) return;
    if (e.is("fit") && focus_.w > 0) {
        rx_ = focus_.x, ry_ = focus_.y, rw_ = focus_.w, rh_ = focus_.h;
        clamp();
    } else if (e.is("cancel")) {
        cancel();
    } else if (e.is("audio")) {
        audio_ = !audio_;
    } else if (e.is("record")) {
        record();
    }
}

bool ScreencastOverlay::key(uint32_t sym, uint32_t mods) {
    if (phase_ != Phase::Select) return false;
    if (modifierKey(sym) || systemKey(sym) || (mods & MS_MOD_LOGO)) return false;
    const int32_t step = (mods & MS_MOD_SHIFT) ? 10 : 1;
    switch (sym) {
    case kEscape: cancel(); return true;
    case kReturn:
    case kEnter: record(); return true;
    case 'a':
    case 'A': audio_ = !audio_; break;
    case kLeft: rx_ -= step; break;
    case kRight: rx_ += step; break;
    case kUp: ry_ -= step; break;
    case kDown: ry_ += step; break;
    default: return true;  // modal: nothing reaches the app under it
    }
    clamp();
    damage(select_);
    return true;
}

bool ScreencastOverlay::timer(ms_handle t) {
    if (!t || t != tick_) return false;
    damage(pill_);
    return true;
}

// ── Drawing ─────────────────────────────────────────────────────────────────────

Box ScreencastOverlay::toolbarBox() {
    const std::vector<Btn> btns = {{"fit", "fit_screen", "Fit to app"}, {"cancel", "", "Cancel"}, {"audio", audio_ ? "volume_up" : "volume_off", "Audio"}, {"record", "screen_record", "Record"}};
    float w = 12;
    for (size_t i = 0; i < btns.size(); ++i) w += btnWidth(ui_, btns[i]) + (i ? 4 : 0);
    const float below = float(ry_ + rh_) + 10, above = float(ry_) - kBarH - 34;
    const float x = std::max(8.f, std::min(float(cfg_.w) - w - 8, float(rx_) + (float(rw_) - w) / 2));
    const float y = below + kBarH <= float(cfg_.h) - 8 ? below : above >= 8 ? above : float(ry_ + rh_) - kBarH - 12;
    return {std::round(x), std::round(y), w, kBarH};
}

void ScreencastOverlay::drawSelect() {
    const Palette &P = ui_.pal();
    const float W = float(cfg_.w), H = float(cfg_.h);
    const float x0 = float(rx_), y0 = float(ry_), x1 = float(rx_ + rw_), y1 = float(ry_ + rh_);
    const Rgba dim{0, 0, 0, 0.5f};
    fill(ui_, {0, 0, W, y0}, 0, dim);
    fill(ui_, {0, y1, W, H - y1}, 0, dim);
    fill(ui_, {0, y0, x0, y1 - y0}, 0, dim);
    fill(ui_, {x1, y0, W - x1, y1 - y0}, 0, dim);
    stroke(ui_, {x0, y0, x1 - x0, y1 - y0}, 0, 2, P.primary);
    for (int i = 0; i < 4; ++i) {
        const float hx = i % 2 == 0 ? x0 : x1, hy = i < 2 ? y0 : y1;
        circle(ui_, hx, hy, kHandle / 2, P.colorOnPrimary);
        circle(ui_, hx, hy, kHandle / 2 - 2, P.primary);
    }
    // The size, over the region's top-left.
    const std::string size = std::to_string(rw_) + " \xC3\x97 " + std::to_string(rh_);
    const Font sf = type::labelSmall;
    const float sw = textWidth(ui_, size, sf) + 12;
    if (y0 >= 22 + 6) {
        const Box b{x0 + 12, y0 - 6 - 22, sw, 22};
        fill(ui_, b, 6, P.primary);
        label(ui_, size, b, sf, P.colorOnPrimary, Align::Center);
    }

    // The toolbar.
    const Box bar = toolbarBox();
    rect(ui_, bar, kBarH / 2, P.surfaceContainerHigh, 1, P.outlineVariant);
    float x = bar.x + 6;
    auto button = [&](const Btn &b, bool enabled, Rgba fillOn, Rgba ink, bool filled) {
        const float w = btnWidth(ui_, b);
        const Box box{x, bar.y + (kBarH - kBtnH) / 2, w, kBtnH};
        const bool hot = enabled && ui_.hit(b.id, box, kBtnH / 2, uint32_t(kClick));
        const float o = enabled ? 1.f : 0.4f;
        if (filled) fill(ui_, box, kBtnH / 2, fade(fillOn, o));
        else if (hot) fill(ui_, box, kBtnH / 2, P.surfaceVariant);
        float cx = box.x + 10;
        if (!b.icon.empty()) {
            glyph(ui_, b.icon, cx + 8, box.cy(), 16, fade(ink, o));
            cx += 16 + 4;
        }
        text(ui_, b.label, cx, midBaseline(ui_, kBtnFont, box.y, box.h), kBtnFont, fade(ink, o));
        x += w + 4;
    };
    button({"fit", "fit_screen", "Fit to app"}, focus_.w > 0, {}, P.colorOnSurface, false);
    button({"cancel", "", "Cancel"}, true, {}, P.colorOnSurface, false);
    button({"audio", audio_ ? "volume_up" : "volume_off", "Audio"}, true, P.secondaryContainer, audio_ ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant, audio_);
    button({"record", "screen_record", "Record"}, true, P.errorColor, P.colorOnError, true);
}

void ScreencastOverlay::drawPill(float w, float h) {
    const Palette &P = pillUi_.pal();
    rect(pillUi_, {0, 0, w, h}, h / 2, P.surfaceContainerHigh, 1, P.outlineVariant);
    const uint64_t secs = (host_.timeMs() - startMs_) / 1000;
    // The dot steps between bright and faint with the seconds (no animation: every repaint is
    // damage the recording reads back).
    circle(pillUi_, 8 + 5, h / 2, 5, fade(P.errorColor, secs % 2 == 0 ? 1.f : 0.35f));
    float x = 8 + 10 + 8;
    text(pillUi_, clockText(secs), x, midBaseline(pillUi_, kTimeFont, 0, h), kTimeFont, P.colorOnSurface);
    x += std::ceil(textWidth(pillUi_, "000:00", kTimeFont)) + 8;
    const float sw = 16 + 14 + 2 + std::ceil(textWidth(pillUi_, "Stop", kStopFont));
    const Box stop{x, (h - kStopH) / 2, sw, kStopH};
    const bool hot = pillUi_.hit("stop", stop, kStopH / 2);
    fill(pillUi_, stop, kStopH / 2, hot ? mix(P.errorColor, {0, 0, 0, 1}, 0.1f) : P.errorColor);
    glyph(pillUi_, "stop", stop.x + 8 + 7, stop.cy(), 14, P.colorOnError, 1);
    text(pillUi_, "Stop", stop.x + 8 + 14 + 2, midBaseline(pillUi_, kStopFont, stop.y, stop.h), kStopFont, P.colorOnError);
}

void ScreencastOverlay::paint(ms_handle node, const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, node, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = float(cfg_.scale);
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    const float w = float(t.width) / s, h = float(t.height) / s;
    if (node == select_) {
        ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, w, h);
        drawSelect();
        ui_.end();
        if (ui_.moving()) damage(select_);
    } else if (node == frame_) {
        // A red frame kFrameGap outside the region.
        Ui frameUi;
        frameUi.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, w, h);
        const float d = kFrameGap + kFrameBorder;
        const float ox = float(rx_) - d - std::floor(float(rx_) - d), oy = float(ry_) - d - std::floor(float(ry_) - d);
        stroke(frameUi, {ox, oy, float(rw_) + 2 * d, float(rh_) + 2 * d}, 4, kFrameBorder, frameUi.pal().errorColor);
        frameUi.end();
    } else if (node == pill_) {
        pillUi_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, w, h);
        drawPill(w, h);
        pillUi_.end();
    }
    c->restore();
    painting.done();
}

std::string ScreencastOverlay::describe() const {
    const char *phase = phase_ == Phase::Select ? "selecting" : phase_ == Phase::Recording ? "recording" : "idle";
    std::string s = std::string("screencast ") + phase + " " + std::to_string(rx_) + "," + std::to_string(ry_) + " " + std::to_string(rw_) + "x" + std::to_string(rh_) +
                    (audio_ ? " audio" : "");
    if (phase_ == Phase::Recording) s += " for " + clockText((host_.timeMs() - startMs_) / 1000);
    return s;
}

}  // namespace stillwater::ui
