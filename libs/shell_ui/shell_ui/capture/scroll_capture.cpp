#include "shell_ui/capture/scroll_capture.hpp"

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
constexpr float kPillW = 460, kPillH = 48, kBottom = 28;
constexpr uint32_t kEscape = 0xff1b, kDoneMs = 8000, kTickMs = 500;
const Font kTextFont = type::bodyMedium;

std::string thousands(int n) {
    std::string s = std::to_string(n);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}
}  // namespace

ScrollCaptureOverlay::ScrollCaptureOverlay(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

ScrollCaptureOverlay::~ScrollCaptureOverlay() {
    if (doneTimer_) host_.timerCancel(doneTimer_);
    if (tick_) host_.timerCancel(tick_);
    destroy(pick_);
    destroy(pill_);
}

void ScrollCaptureOverlay::destroy(ms_handle &n) {
    if (!n) return;
    gpu_.forget(n);
    host_.nodeDestroy(n);
    n = 0;
}

void ScrollCaptureOverlay::emit(const std::string &verb, double x, double y) {
    if (handler_) handler_({verb, x, y});
}

void ScrollCaptureOverlay::update(const ScrollCapConfig &cfg) {
    const bool moved = cfg.x != cfg_.x || cfg.y != cfg_.y || cfg.w != cfg_.w || cfg.h != cfg_.h || cfg.scale != cfg_.scale || cfg.z != cfg_.z;
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (phase_ == Phase::Idle) return;
    if (moved && pick_) {
        host_.nodeSet(pick_, Node().screen().rect(cfg_.x, cfg_.y, cfg_.w, cfg_.h).z(cfg_.z).catchPointer(true).opacity(1.f).instant());
        host_.canvasSize(pick_, int32_t(std::round(cfg_.w * cfg_.scale)), int32_t(std::round(cfg_.h * cfg_.scale)), false);
    }
    if (moved) placePill();
    if (moved || themed) damage(pick_), damage(pill_);
}

// ── Phases ──────────────────────────────────────────────────────────────────────

void ScrollCaptureOverlay::begin() {
    if (phase_ == Phase::Running) return;
    close();
    phase_ = Phase::Pick;
    ui_.reset();
    hover_ = hitTest_ ? hitTest_(px_, py_) : ms_rect{};
    pick_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!pick_) {
        phase_ = Phase::Idle;
        return;
    }
    host_.nodeSet(pick_, Node().screen().rect(cfg_.x, cfg_.y, cfg_.w, cfg_.h).z(cfg_.z).catchPointer(true).opacity(1.f).instant());
    host_.canvasSize(pick_, int32_t(std::round(cfg_.w * cfg_.scale)), int32_t(std::round(cfg_.h * cfg_.scale)), false);
    ui_.pointerMove(px_ - cfg_.x, py_ - cfg_.y);
    damage(pick_);
}

void ScrollCaptureOverlay::running() {
    destroy(pick_);
    if (doneTimer_) host_.timerCancel(doneTimer_), doneTimer_ = 0;
    phase_ = Phase::Running;
    rows_ = 0;
    capturing_ = false;
    pillUi_.reset();
    if (!pill_) pill_ = host_.nodeCreate(MS_NODE_CANVAS);
    placePill();
    if (!tick_) tick_ = host_.timerStart(kTickMs, true);
}

void ScrollCaptureOverlay::progress(int rows, bool capturing) {
    if (phase_ != Phase::Running) return;
    rows_ = rows;
    capturing_ = capturing;
    damage(pill_);
}

void ScrollCaptureOverlay::done(bool saved, const std::string &text) {
    destroy(pick_);
    if (tick_) host_.timerCancel(tick_), tick_ = 0;
    phase_ = Phase::Done;
    saved_ = saved;
    doneText_ = text;
    pillUi_.reset();
    if (!pill_) pill_ = host_.nodeCreate(MS_NODE_CANVAS);
    placePill();
    if (doneTimer_) host_.timerCancel(doneTimer_);
    doneTimer_ = host_.timerStart(kDoneMs, false);
}

void ScrollCaptureOverlay::close() {
    if (doneTimer_) host_.timerCancel(doneTimer_), doneTimer_ = 0;
    if (tick_) host_.timerCancel(tick_), tick_ = 0;
    destroy(pick_);
    destroy(pill_);
    phase_ = Phase::Idle;
}

// ── Layout ──────────────────────────────────────────────────────────────────────

// Bottom centre of the screen (output px).
Box ScrollCaptureOverlay::pillBox() {
    const float w = std::min(kPillW, float(cfg_.w) - 16);
    return {std::round((float(cfg_.w) - w) / 2), std::round(float(cfg_.h) - kBottom - kPillH), w, kPillH};
}

void ScrollCaptureOverlay::placePill() {
    pillBox_ = pillBox();
    if (!pill_) return;
    host_.nodeSet(pill_, Node().screen().rect(cfg_.x + int32_t(pillBox_.x), cfg_.y + int32_t(pillBox_.y), int32_t(pillBox_.w), int32_t(pillBox_.h))
                             .radius(kPillH / 2).z(cfg_.z).shadow(true).catchPointer(true).opacity(1.f).instant());
    host_.canvasSize(pill_, int32_t(std::round(pillBox_.w * cfg_.scale)), int32_t(std::round(pillBox_.h * cfg_.scale)), false);
    damage(pill_);
}

std::string ScrollCaptureOverlay::pillText() const {
    switch (phase_) {
    case Phase::Pick: return "Click the area to capture";
    case Phase::Running: return capturing_ ? "Capturing \xE2\x80\xA6 " + thousands(rows_) + " px" : "Finding the scrolling area\xE2\x80\xA6";
    case Phase::Done: return doneText_;
    case Phase::Idle: break;
    }
    return {};
}

// The pill's content at (x, y) of `ui`'s canvas.
void ScrollCaptureOverlay::drawPill(Ui &ui, float x, float y) {
    const Palette &P = ui.pal();
    const Box b{x, y, pillBox_.w, kPillH};
    rect(ui, b, kPillH / 2, P.surfaceContainerHigh, 1, P.outlineVariant);
    float lx = x + 18;
    if (phase_ == Phase::Running) {
        // A dot that steps between bright and faint (one repaint per tick).
        const bool on = (host_.timeMs() / kTickMs) % 2 == 0;
        circle(ui, lx + 5, b.cy(), 5, fade(P.primary, on ? 1.f : 0.35f));
        lx += 10 + 10;
    } else {
        glyph(ui, phase_ == Phase::Done && saved_ ? "check_circle" : "swipe_vertical", lx + 10, b.cy(), 20,
              phase_ == Phase::Done && !saved_ ? P.colorOnSurfaceVariant : P.primary);
        lx += 20 + 10;
    }
    // Buttons from the right.
    float rx = b.right() - 8;
    auto pill = [&](const std::string &id, const std::string &icon, const std::string &label, PillVariant v, bool destructive) {
        PillSpec s;
        s.text = label, s.icon = icon, s.variant = v, s.destructive = destructive;
        const float w = pillWidth(ui, s);
        rx -= w;
        pillButton(ui, id, rx, b.y + (kPillH - pillHeight(s)) / 2, s);
        rx -= 6;
    };
    switch (phase_) {
    case Phase::Pick: pill("cancel", "", "Cancel", PillVariant::Tonal, false); break;
    case Phase::Running: pill("stop", "stop", "Stop", PillVariant::Filled, true); break;
    case Phase::Done: {
        IconButtonSpec close;
        close.icon = "close";
        close.size = 32;
        rx -= 32;
        iconButton(ui, "dismiss", rx, b.y + (kPillH - 32) / 2, close);
        rx -= 6;
        if (saved_) {
            pill("copy", "content_copy", "Copy", PillVariant::Tonal, false);
            pill("open", "open_in_new", "Open", PillVariant::Filled, false);
        }
        break;
    }
    case Phase::Idle: break;
    }
    const std::string t = elided(ui, pillText(), kTextFont, std::max(20.f, rx - lx - 6));
    text(ui, t, lx, midBaseline(ui, kTextFont, b.y, b.h), kTextFont, P.colorOnSurface);
}

// ── Input ───────────────────────────────────────────────────────────────────────

void ScrollCaptureOverlay::pointer(double x, double y) {
    px_ = x, py_ = y;
    const float vx = float(x) - float(cfg_.x), vy = float(y) - float(cfg_.y);
    if (phase_ == Phase::Pick) {
        ui_.pointerMove(vx, vy);
        const ms_rect h = hitTest_ ? hitTest_(x, y) : ms_rect{};
        const bool changed = h.x != hover_.x || h.y != hover_.y || h.w != hover_.w || h.h != hover_.h;
        hover_ = h;
        // The dot follows the pointer: every move repaints (a full-screen canvas, but nothing else is drawn).
        (void)changed;
        ui_.takeDirty();
        damage(pick_);
    } else if (pill_) {
        pillUi_.pointerMove(vx - pillBox_.x, vy - pillBox_.y);
        if (pillUi_.takeDirty()) damage(pill_);
    }
}

bool ScrollCaptureOverlay::button(uint32_t button, bool pressed) {
    const float vx = float(px_) - float(cfg_.x), vy = float(py_) - float(cfg_.y);
    if (phase_ == Phase::Pick) {
        if (pressed) {
            ui_.press(button);
            damage(pick_);
            return true;
        }
        const Event e = ui_.release(button);
        damage(pick_);
        if (e.kind == Event::Click && e.is("cancel")) {
            close();
            emit("cancel");
            return true;
        }
        if (button != 0x110 || pillBox_.contains(vx, vy)) return true;  // BTN_LEFT, not on the pill
        if (hover_.w <= 0) return true;  // not on a window: nothing to capture
        const double x = px_, y = py_;
        destroy(pick_);  // off the screen before the capture's first picture
        phase_ = Phase::Idle;
        emit("pick", x, y);
        return true;
    }
    if (!pill_ || (phase_ != Phase::Running && phase_ != Phase::Done)) return false;
    if (!pillBox_.contains(vx, vy)) return false;
    if (pressed) {
        pillUi_.press(button);
    } else {
        const Event e = pillUi_.release(button);
        if (e.kind == Event::Click) {
            if (e.is("stop")) emit("stop");
            else if (e.is("open")) emit("open"), close();
            else if (e.is("copy")) emit("copy");
            else if (e.is("dismiss")) close();
        }
    }
    if (pillUi_.takeDirty()) damage(pill_);
    return true;
}

bool ScrollCaptureOverlay::key(uint32_t sym) {
    if (phase_ != Phase::Pick || sym != kEscape) return false;
    close();
    emit("cancel");
    return true;
}

bool ScrollCaptureOverlay::timer(ms_handle t) {
    if (!t) return false;
    if (t == tick_) return damage(pill_), true;
    if (t != doneTimer_) return false;
    doneTimer_ = 0;
    if (phase_ == Phase::Done) close();
    return true;
}

// ── Painting ────────────────────────────────────────────────────────────────────

void ScrollCaptureOverlay::paint(ms_handle node, const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, node, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = float(cfg_.scale);
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    const float w = float(t.width) / s, h = float(t.height) / s;
    if (node == pick_) {
        ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, w, h);
        const Palette &P = ui_.pal();
        const Rgba dim{0, 0, 0, 0.35f};
        if (hover_.w > 0) {
            // Dimmed but the window under the pointer, which is outlined.
            const float x0 = float(hover_.x - cfg_.x), y0 = float(hover_.y - cfg_.y);
            const float x1 = x0 + float(hover_.w), y1 = y0 + float(hover_.h);
            fill(ui_, {0, 0, w, y0}, 0, dim);
            fill(ui_, {0, y1, w, h - y1}, 0, dim);
            fill(ui_, {0, y0, x0, y1 - y0}, 0, dim);
            fill(ui_, {x1, y0, w - x1, y1 - y0}, 0, dim);
            stroke(ui_, {x0, y0, x1 - x0, y1 - y0}, cfg_.radius, 2, P.primary);
            // The point: a ring and a dot.
            const float vx = float(px_ - cfg_.x), vy = float(py_ - cfg_.y);
            circle(ui_, vx, vy, 13, Rgba{1, 1, 1, 0.9f});
            circle(ui_, vx, vy, 10, P.primary);
            circle(ui_, vx, vy, 4, Rgba{1, 1, 1, 1});
        } else {
            fill(ui_, {0, 0, w, h}, 0, dim);
        }
        pillBox_ = pillBox();
        drawPill(ui_, pillBox_.x, pillBox_.y);
        ui_.end();
        if (ui_.moving()) damage(pick_);
    } else if (node == pill_) {
        pillUi_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, w, h);
        drawPill(pillUi_, 0, 0);
        pillUi_.end();
        if (pillUi_.moving()) damage(pill_);
    }
    c->restore();
    painting.done();
}

std::string ScrollCaptureOverlay::describe() const {
    const char *names[] = {"idle", "picking", "running", "done"};
    std::string s = std::string("scrollcap ui ") + names[int(phase_)];
    if (phase_ == Phase::Pick && hover_.w > 0)
        s += " over " + std::to_string(hover_.x) + "," + std::to_string(hover_.y) + " " + std::to_string(hover_.w) + "x" + std::to_string(hover_.h);
    if (phase_ == Phase::Running) s += " " + std::to_string(rows_) + " rows";
    if (phase_ == Phase::Done) s += ": " + doneText_ + (saved_ ? " [open copy]" : "");
    if (phase_ != Phase::Idle) {
        const Box b = pillBox_.w > 0 ? pillBox_ : const_cast<ScrollCaptureOverlay *>(this)->pillBox();
        s += " pill " + std::to_string(cfg_.x + int(b.x)) + "," + std::to_string(cfg_.y + int(b.y)) + " " + std::to_string(int(b.w)) + "x" + std::to_string(int(b.h));
    }
    return s;
}

}  // namespace stillwater::ui
