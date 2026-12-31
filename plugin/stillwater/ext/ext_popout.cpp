// A bar widget's popout (ext_popout.hpp): the tray menu's card (shell_ui/bar/tray_menu.cpp) with the
// plugin's popout surface inside.
#include "ext/ext_popout.hpp"
#include "shell_ui/base/frame_style.hpp"

#include "ui/bar_theme.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkRRect.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ext {

namespace {
constexpr uint32_t kCloseMs = 350;
constexpr float kGap = 6.f;
constexpr uint32_t kEscape = 0xff1b;
constexpr uint32_t kGlideTickMs = 8;
}  // namespace

Popout::Popout(const stillwater::Host &host, ui::Gpu &gpu, ui::Dnd *dnd, Instance &inst, const plugins::BarWidgetDecl &d)
    : host_(host), gpu_(gpu), dnd_(dnd), inst_(&inst), decl_(d), key_("ext:" + inst.id() + "/" + d.id), sheet_(host), appMenu_(d.id.rfind("bar:app-menu", 0) == 0) {}

Popout::~Popout() {
    if (dnd_) dnd_->forget(this);
    if (closeTimer_) host_.timerCancel(closeTimer_);
    if (glideTimer_) host_.timerCancel(glideTimer_);
    dropSurface();
    destroyNode();
}

void Popout::destroyNode() {
    if (!canvas_) return;
    if (dnd_) dnd_->target(canvas_, nullptr);
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    closing_ = false;
    sheet_.reset();
}

// The plugin's object and the surface go (the canvas keeps its last picture while it fades).
void Popout::dropSurface() {
    if (!surface_) return;
    if (inst_) {
        if (surface_->obj && inst_->alive()) {
            Surface *s = surface_;
            guarded(*inst_, "drop", [&] { return swr_obj_drop(inst_->p, s->obj); });
        }
        auto &v = inst_->surfaces;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const auto &p) { return p.get() == surface_; }), v.end());
    }
    surface_ = nullptr;
}

void Popout::orphan() {
    dropSurface();
    inst_ = nullptr;
    if (open_) close();
}

void Popout::damage() {
    stale_ = true;
    show();
}

void Popout::show() {
    if (canvas_) host_.canvasDamage(canvas_);
}

ms_rect Popout::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)};
}

bool Popout::contains(double x, double y) const { return open_ && x >= x_ && x < x_ + w_ && y >= y_ && y < y_ + h_; }

ms_rect Popout::place() {
    const float W = float(cfg_.screenWidth > 0 ? cfg_.screenWidth : 1280);
    const float H = float(cfg_.screenHeight > 0 ? cfg_.screenHeight : 800);
    w_ = std::round(std::clamp(decl_.popoutW, 160.f, W - 2 * kGap));
    h_ = std::round(std::clamp(decl_.popoutH, appMenu_ ? 40.f : 80.f, std::max(80.f, H - cfg_.top - 2 * kGap)));
    const ui::hero::Launch &l = launch_;
    const bool has = ui::frame::hasOrigin(l);
    return ui::frame::cardPlace(cfg_, w_, h_, l, !has ? (W - w_) / 2 : appMenu_ ? float(l.origin.x) : float(l.origin.x + l.origin.w / 2) - w_ / 2,
                                           has ? float(l.origin.y + l.origin.h) + kGap : cfg_.top + kGap,
                                           has ? float(l.origin.y) : H - kGap - h_);
}

void Popout::put(const ms_rect &r) {
    x_ = float(r.x), y_ = float(r.y);
    host_.nodeSet(canvas_, Node().rect(r.x, r.y, r.w, r.h).instant());
    host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    if (sheet_.live()) sheet_.replace(canvas_, ui::frame::cardSpec(cfg_, r));
    ui_.pointerMove(px_ - x_, py_ - y_);
    damage();
}

void Popout::again(const ui::hero::Launch &l) {
    if (!open_ || !canvas_) return;
    if (ui::frame::hasOrigin(l)) launch_ = l;
    const ms_rect was = box(), r = place();
    if (r.x == was.x && r.y == was.y && r.w == was.w && r.h == was.h) return;
    glideEnd();
    put(r);
}

void Popout::resize(float width, float height) {
    if (!open_ || !canvas_ || (width == decl_.popoutW && height == decl_.popoutH)) return;
    const kit::Box was = glideTimer_ ? glideBox_ : kit::Box{x_, y_, w_, h_};
    decl_.popoutW = width, decl_.popoutH = height;
    const ms_rect r = place();
    if (glideMs_ && !hidden_ && !sheet_.live()) {
        x_ = float(r.x), y_ = float(r.y);
        ui_.pointerMove(px_ - x_, py_ - y_);
        stale_ = true;
        return glideTo(was, r);
    }
    put(r);
}

bool Popout::wantSize(const Surface &s, float width, float height) {
    if (&s != surface_ || !open_ || decl_.id.rfind("bar:", 0) != 0 || decl_.id.rfind("bar:menu", 0) == 0) return false;
    if (most_ <= 0) mostW_ = decl_.popoutW, most_ = decl_.popoutH;
    wantW_ = width > 0 ? std::clamp(std::round(width), 160.f, mostW_) : decl_.popoutW;
    want_ = std::clamp(std::round(height), appMenu_ ? 40.f : 120.f, most_);
    return true;
}

void Popout::fit() {
    if (const float h = std::exchange(want_, 0.f); h > 0) resize(wantW_, h);
}

void Popout::open(const ui::PopoutFrame &cfg, const ui::hero::Launch &l, bool hidden, bool still) {
    if (!inst_) return;
    if (canvas_) destroyNode();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    cfg_ = cfg;
    launch_ = l;
    ui_.reset();
    inside_ = false;
    held_ = 0;

    auto s = std::make_unique<Surface>();
    s->kind = Surface::Popout;
    s->owner = inst_;
    s->widget = decl_.id;
    s->serial = nextSurfaceSerial();
    s->wake = [this] { damage(); };
    surface_ = s.get();
    inst_->surfaces.push_back(std::move(s));

    const ms_rect r = place();
    x_ = float(r.x), y_ = float(r.y);

    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) {
        dropSurface();
        return;
    }
    open_ = true;
    closing_ = false;
    if (dnd_) dnd_->target(canvas_, this);
    hidden_ = hidden;
    stale_ = true;
    if (look_) host_.nodeGlass(canvas_, &look_->glass);
    host_.nodeSet(canvas_, hidden ? ui::frame::cardNode(cfg_, r, material_).opacity(0.f) : ui::frame::cardNode(cfg_, r, material_));
    host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    host_.canvasDamage(canvas_);
    if (!hidden && !still) sheet_.open(canvas_, ui::frame::cardSpec(cfg_, r), l);
    ui_.pointerMove(px_ - x_, py_ - y_);
}

// ---- from one menu to the next ----

Popout::Glide Popout::glideFrom() const {
    if (!open_ || !canvas_ || hidden_) return {};
    return {glideTimer_ ? glideBox_ : kit::Box{x_, y_, w_, h_}, content_, material_};
}

void Popout::glide(uint32_t ms, const Glide *from) {
    glideMs_ = ms;
    if (!ms || !from || !from->content || !open_ || !canvas_) return;
    glideOld_ = from->content;
    fadeAt_ = host_.timeMs();
    material_ = from->glass;
    host_.nodeSet(canvas_, Node().material(material_).instant());
    glideTo(from->box, {int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)});
}

// The canvas covers both ends on the way; the glass, the rim and the shadow go round the box in it.
void Popout::glideTo(const kit::Box &from, const ms_rect &to) {
    // Painted with the frame that shows it: from the raster thread its ground would trail the glass by a frame.
    gpu_.keepInPlace(canvas_);
    glideFrom_ = glideBox_ = from;
    glideAt_ = host_.timeMs();
    const int32_t x0 = std::min(int32_t(std::floor(from.x)), to.x), y0 = std::min(int32_t(std::floor(from.y)), to.y);
    const int32_t x1 = std::max(int32_t(std::ceil(from.right())), to.x + to.w), y1 = std::max(int32_t(std::ceil(from.y + from.h)), to.y + to.h);
    glideArea_ = {x0, y0, x1 - x0, y1 - y0};
    host_.nodeSet(canvas_, Node().rect(x0, y0, x1 - x0, y1 - y0).instant());
    host_.canvasSize(canvas_, int32_t(std::round(float(x1 - x0) * float(cfg_.scale))), int32_t(std::round(float(y1 - y0) * float(cfg_.scale))), false);
    if (!glideTimer_) glideTimer_ = host_.timerStart(kGlideTickMs, true);
    glideStep();
}

void Popout::glideStep() {
    const float t = std::clamp(float(host_.timeMs() - glideAt_) / float(std::max(1u, glideMs_)), 0.f, 1.f);
    if (t >= 1.f) return glideEnd();
    // Off at once, as the pointer is there already, and settling softly.
    const float k = 1.f - (1.f - t) * (1.f - t) * (1.f - t);
    const auto mix = [k](float a, float b) { return a + (b - a) * k; };
    glideBox_ = {mix(glideFrom_.x, x_), mix(glideFrom_.y, y_), mix(glideFrom_.w, w_), mix(glideFrom_.h, h_)};
    const ms_fshape s{{glideBox_.x - float(glideArea_.x), glideBox_.y - float(glideArea_.y), glideBox_.w, glideBox_.h}, cfg_.radius};
    const ms_rect in{int32_t(x_) - glideArea_.x, int32_t(y_) - glideArea_.y, int32_t(w_), int32_t(h_)};
    host_.nodeSet(canvas_, Node().shapesF(&s, 1).catchRects(&in, 1).instant());
    show();
}

void Popout::glideEnd() {
    if (!glideTimer_) return;
    host_.timerCancel(glideTimer_);
    glideTimer_ = 0;
    glideOld_ = nullptr;
    if (!canvas_) return;
    host_.nodeSet(canvas_, Node().rect(int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)).shapesF(nullptr, 0).catchPointer(true).instant());
    host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    show();
}

void Popout::landed() {
    if (!hidden_ || !canvas_) return;
    hidden_ = false;
    host_.nodeSet(canvas_, Node().opacity(1.f).instant());  // as the flight's last frame: its picture, glass, rim and shadow
}

void Popout::close() {
    if (!open_) return;
    glideEnd();
    open_ = false;
    ui_.pointerLeave();
    if (inst_) inst_->actsLeft = 0;
    const bool gone = inst_ && canvas_ && poursAway && poursAway();
    dropSurface();
    if (gone) destroyNode();
    if (!canvas_) return;
    if (dnd_) dnd_->target(canvas_, nullptr);
    host_.nodeSet(canvas_, Node().catchPointer(false).instant());
    if (sheet_.live()) sheet_.close();
    else host_.nodeSet(canvas_, Node().opacity(0.f).curve(MS_CURVE_WINDOW_FADE));
    closing_ = true;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = host_.timerStart(kCloseMs, false);
}

void Popout::update(const ui::PopoutFrame &cfg) {
    const bool redo = cfg.scale != cfg_.scale || cfg.z != cfg_.z;
    const bool repaint = redo || !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (!canvas_ || closing_) return;
    if (redo) {
        glideEnd();
        host_.nodeSet(canvas_, Node().z(cfg_.z).instant());
        host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    }
    if (repaint) damage();
}

void Popout::setGlass(uint32_t material) {
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

void Popout::allowAct() {
    if (inst_) inst_->allowAct(host_.timeMs());
}

// The plugin's own pointer events (sdk/wit/ui.wit pointer-event), as an app's window has them; a
// press and its release come through the kit (surfaceEvent).
void Popout::tell(uint32_t kind, float dy) {
    if (!surface_ || !surface_->obj || !inst_ || !inst_->alive()) return;
    swr_pointer_event e{};
    e.kind = kind;
    e.pos = {float(px_ - x_), float(py_ - y_)};
    e.dy = dy;
    Surface *s = surface_;
    guarded(*inst_, "pointer", [&] { return swr_obj_pointer(inst_->p, s->obj, &e, nullptr); });
}

void Popout::pointer(double x, double y) {
    const bool moved = x != px_ || y != py_;
    px_ = x, py_ = y;
    if (!open_) return;
    const bool in = contains(x, y);
    if (in || held_) {
        if (held_ && moved) allowAct();
        if (!inside_) tell(SWR_POINTER_ENTER);
        else if (moved) tell(SWR_POINTER_MOTION);
        inside_ = true;
    } else if (inside_) {
        inside_ = false;
        tell(SWR_POINTER_LEAVE);
    }
    ui_.pointerMove(x - x_, y - y_);
    if (surface_)
        if (const kit::Event e = ui_.drag()) surfaceEvent(*surface_, e);  // a selection, a slider, a text drag
    if (ui_.takeDirty()) damage();
}

// ---- text drags ----

uint32_t Popout::dndOver(double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool, uint32_t &mime) {
    const int i = ui::Dnd::pickText(mimes);
    if (!open_ || !surface_ || i < 0 || !(actions & MS_DND_COPY)) {
        dndLeave();
        return 0;
    }
    ui_.pointerMove(x, y);
    if (!plugins::draw::surfaceDragOver(*surface_)) return 0;
    mime = uint32_t(i);
    return MS_DND_COPY;
}

void Popout::dndLeave() {
    if (surface_) plugins::draw::surfaceDragLeave(*surface_);
}

void Popout::dndDrop(double x, double y, std::string_view mime, std::string_view data, uint32_t, bool) {
    if (!open_ || !surface_) return;
    ui_.pointerMove(x, y);  // where it was dropped: the data may have taken a while to come
    plugins::draw::surfaceDrop(*surface_, ui::Dnd::textOf(mime, data));
    ui_.pointerMove(px_ - x_, py_ - y_);
    damage();
}

void Popout::dndEnd(bool, uint32_t) {
    if (surface_) plugins::draw::surfaceDragEnded(*surface_);
}

bool Popout::startTextDrag(const Surface &s, const std::string &text, const kit::Box &box, float hotX, float hotY) {
    if (!dnd_ || !open_ || &s != surface_) return false;
    // The part of it that is on the canvas follows the pointer, as drawn.
    const float x0 = std::max(0.f, box.x), y0 = std::max(0.f, box.y), x1 = std::min(w_, box.right()), y1 = std::min(h_, box.bottom());
    ui::Dnd::Icon ic;
    if (x1 > x0 && y1 > y0) {
        const float k = float(cfg_.scale);
        ic.canvas = canvas_;
        ic.crop = {int32_t(std::round(x0 * k)), int32_t(std::round(y0 * k)), int32_t(std::round((x1 - x0) * k)), int32_t(std::round((y1 - y0) * k))};
        ic.w = x1 - x0, ic.h = y1 - y0;
        ic.hotX = std::clamp(box.x + hotX - x0, 0.f, ic.w), ic.hotY = std::clamp(box.y + hotY - y0, 0.f, ic.h);
        ic.radius = 6.f;
    }
    return dnd_->startText(this, text, MS_DND_COPY, ic, px_, py_);
}

bool Popout::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    if (pressed) {
        if (!contains(px_, py_)) {
            close();
            return false;  // the press goes on (it may be the button that opened it: that reopens nothing)
        }
        ++held_;
        allowAct();
        const kit::Event e = ui_.press(button);
        if (surface_ && !e.id.empty()) surfaceEvent(*surface_, e);
        ui_.takeDirty();
        damage();
        return true;
    }
    const bool mine = contains(px_, py_);
    if (held_) --held_, allowAct();
    const kit::Event e = ui_.release(button);
    if (surface_ && !e.id.empty()) surfaceEvent(*surface_, e);
    if (ui_.takeDirty()) damage();
    if (open_ && decl_.autoClose && e.kind == kit::Event::Click && surface_ && e.id != surface_->prefix()) close();
    return mine;
}

// The wheel over it: a host text area under the pointer, else the plugin's.
bool Popout::axis(double dy, int32_t v120y, uint32_t source) {
    if (!open_ || !contains(px_, py_)) return false;
    const float d = float(kit::scrollDelta(dy, v120y, source));
    if (d == 0 || !surface_) return true;
    allowAct();
    if (!plugins::draw::surfaceScroll(*surface_, float(px_ - x_), float(py_ - y_), d)) tell(SWR_POINTER_SCROLL, d);
    return true;
}

bool Popout::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    allowAct();
    const uint32_t m = mods & (SWR_MOD_SHIFT | SWR_MOD_CTRL | SWR_MOD_ALT | SWR_MOD_SUPER);  // MS_MOD_* share the bits
    // (Super's are the system's: Super+A shuts the bar's own Control menu again.)
    if (surface_ && !(m & SWR_MOD_SUPER) && surfaceKey(*surface_, sym, m, (m & SWR_MOD_CTRL) ? std::string() : kit::keysymText(sym))) return true;
    if (appMenu_ && (sym == 0xff51 || sym == 0xff53)) return false;  // Left, Right: to the title beside it (extPopoutKey)
    if (sym == kEscape) {
        close();
        return true;
    }
    // Every other key stays with the popout while it is open (as the tray menu's), but a Super
    // chord, Print and the XF86 keys (volume, brightness, power) go on.
    if (sym == 0xff61 || (sym >= 0x1008ff00 && sym <= 0x1008ffff)) return false;
    return !(mods & (MS_MOD_LOGO | MS_MOD_MAIN));
}

bool Popout::timer(ms_handle t) {
    if (t && t == glideTimer_) return glideStep(), true;
    if (!t || t != closeTimer_) return false;
    closeTimer_ = 0;
    destroyNode();
    return true;
}

bool Popout::settled(ms_handle node) {
    if (!node || node != canvas_) return false;
    if (closing_) {
        if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
        destroyNode();
        return true;
    }
    sheet_.landed();
    return true;
}

void Popout::paint(const ms_canvas_target &t) {
    if (!canvas_) return;
    ui::Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const sk_sp<SkPicture> pic = picture();
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    const float s = float(t.width) / std::max(1.f, glideTimer_ ? float(glideArea_.w) : w_);
    c->scale(s, s);
    if (glideTimer_) {
        // One ground under both contents, each at the box's corner.
        const kit::Box &b = glideBox_;
        c->translate(b.x - float(glideArea_.x), b.y - float(glideArea_.y));
        c->clipRRect(SkRRect::MakeRectXY(SkRect::MakeWH(b.w, b.h), cfg_.radius, cfg_.radius), true);
        ground(c, b.w, b.h);
        const float f = glideOld_ ? std::clamp(float(host_.timeMs() - fadeAt_) / float(std::max(1u, glideMs_)), 0.f, 1.f) : 1.f;
        const auto draw = [&](const sk_sp<SkPicture> &p, float a) {
            if (!p || a <= 0.f) return;
            if (a < 1.f) c->saveLayerAlphaf(nullptr, a);
            c->drawPicture(p);
            if (a < 1.f) c->restore();
        };
        // One after the other: two texts over each other read as neither.
        draw(glideOld_, 1.f - f / 0.32f);
        draw(content_, glideOld_ ? (f - 0.3f) / 0.5f : 1.f);
    } else if (pic) c->drawPicture(pic);
    c->restore();
    painting.done();
    if (stale_) show();
}

// What it all lies on: a bar style's outline (shell_ui/base/frame_style.hpp), else the theme's card.
void Popout::ground(SkCanvas *c, float w, float h) const {
    if (ui::drawStyledFrame(c, ui::FrameKind::Popout, SkRect::MakeWH(w, h))) return;
    SkPaint p(ground_);
    p.setAntiAlias(true);
    c->drawRRect(SkRRect::MakeRectXY(SkRect::MakeWH(w, h), cfg_.radius, cfg_.radius), p);
}

// Recorded, for the canvas and for a flight that shows it on the way.
sk_sp<SkPicture> Popout::picture() {
    if (!stale_ && picture_) return picture_;
    if (closing_ && picture_) return picture_;
    stale_ = false;
    // The content by itself, then on its ground: a glide lays two contents on one.
    SkPictureRecorder rec, whole;
    SkCanvas *c = rec.beginRecording(w_, h_);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, w_, h_);
    const kit::Palette &P = ui_.pal();
    ground_ = {P.windowCard.r, P.windowCard.g, P.windowCard.b, P.windowCard.a * (dressed() ? look_->tint : cfg_.theme.glass && ui::hero::cardAlpha(cfg_.theme) < 0.999f ? 0.55f : 0.96f)};
    bool ok = false;
    if (surface_) ok = ext::paintSurface(*surface_, ui_, {0, 0, w_, h_});
    if (!ok) {
        const std::string why = !inst_ ? "" : !inst_->error.empty() ? inst_->id() + " stopped" : "";
        if (!why.empty())
            kit::text(ui_, why, w_ / 2, kit::midBaseline(ui_, {12.5f, 400}, 0, h_), {12.5f, 400}, P.colorOnSurfaceVariant, kit::Align::Center);
    }
    ui_.end();
    if (ui_.moving()) stale_ = true;
    content_ = rec.finishRecordingAsPicture();
    c = whole.beginRecording(w_, h_);
    ground(c, w_, h_);
    c->drawPicture(content_);
    picture_ = whole.finishRecordingAsPicture();
    return picture_;
}

}  // namespace stillwater::ext
