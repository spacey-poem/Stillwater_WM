// A bar widget's popout (ext_popout.hpp): the tray menu's card (ui/tray_menu.cpp) with the
// plugin's popout surface inside.
#include "ext/ext_popout.hpp"
#include "ui/frame_style.hpp"

#include "ui/bar_theme.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ext {

namespace {
constexpr uint32_t kCloseMs = 350;
constexpr float kGap = 6.f;
constexpr uint32_t kEscape = 0xff1b;
}  // namespace

Popout::Popout(const stillwater::Host &host, ui::Gpu &gpu, ui::Dnd *dnd, Instance &inst, const plugins::BarWidgetDecl &d)
    : host_(host), gpu_(gpu), dnd_(dnd), inst_(&inst), decl_(d), key_("ext:" + inst.id() + "/" + d.id), sheet_(host) {}

Popout::~Popout() {
    if (dnd_) dnd_->forget(this);
    if (closeTimer_) host_.timerCancel(closeTimer_);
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
    if (canvas_) host_.canvasDamage(canvas_);
}

ms_rect Popout::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)};
}

bool Popout::contains(double x, double y) const { return open_ && x >= x_ && x < x_ + w_ && y >= y_ && y < y_ + h_; }

void Popout::open(const ui::PopoutFrame &cfg, const ui::hero::Launch &l) {
    if (!inst_) return;
    if (canvas_) destroyNode();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    cfg_ = cfg;
    launch_ = l;
    ui_.reset();

    auto s = std::make_unique<Surface>();
    s->kind = Surface::Popout;
    s->owner = inst_;
    s->widget = decl_.id;
    s->serial = nextSurfaceSerial();
    s->wake = [this] { damage(); };
    surface_ = s.get();
    inst_->surfaces.push_back(std::move(s));

    const float W = float(cfg_.screenWidth > 0 ? cfg_.screenWidth : 1280);
    const float H = float(cfg_.screenHeight > 0 ? cfg_.screenHeight : 800);
    w_ = std::round(std::clamp(decl_.popoutW, 160.f, W - 2 * kGap));
    h_ = std::round(std::clamp(decl_.popoutH, 80.f, std::max(80.f, H - cfg_.top - 2 * kGap)));
    const bool has = ui::frame::hasOrigin(l);
    const ms_rect r = ui::frame::cardPlace(cfg_, w_, h_, l, has ? float(l.origin.x + l.origin.w / 2) - w_ / 2 : (W - w_) / 2,
                                           has ? float(l.origin.y + l.origin.h) + kGap : cfg_.top + kGap,
                                           has ? float(l.origin.y) : H - kGap - h_);
    x_ = float(r.x), y_ = float(r.y);

    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) {
        dropSurface();
        return;
    }
    open_ = true;
    closing_ = false;
    if (dnd_) dnd_->target(canvas_, this);
    host_.nodeSet(canvas_, ui::frame::cardNode(cfg_, r, material_));
    host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    host_.canvasDamage(canvas_);
    sheet_.open(canvas_, ui::frame::cardSpec(cfg_, r), l);
    ui_.pointerMove(px_ - x_, py_ - y_);
}

void Popout::close() {
    if (!open_) return;
    open_ = false;
    ui_.pointerLeave();
    dropSurface();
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

void Popout::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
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
        const kit::Event e = ui_.press(button);
        if (surface_ && !e.id.empty()) surfaceEvent(*surface_, e);
        ui_.takeDirty();
        damage();
        return true;
    }
    const bool mine = contains(px_, py_);
    const kit::Event e = ui_.release(button);
    if (surface_ && !e.id.empty()) surfaceEvent(*surface_, e);
    if (ui_.takeDirty()) damage();
    if (open_ && decl_.autoClose && e.kind == kit::Event::Click && surface_ && e.id != surface_->prefix()) close();
    return mine;
}

bool Popout::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    const uint32_t m = mods & (SWR_MOD_SHIFT | SWR_MOD_CTRL | SWR_MOD_ALT | SWR_MOD_SUPER);  // MS_MOD_* share the bits
    if (surface_ && surfaceKey(*surface_, sym, m, (m & (SWR_MOD_CTRL | SWR_MOD_SUPER)) ? std::string() : kit::keysymText(sym))) return true;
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
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    const float s = float(t.width) / std::max(1.f, w_);
    c->scale(s, s);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, w_, h_);
    const kit::Palette &P = ui_.pal();
    if (!ui::drawStyledFrame(c, ui::FrameKind::Popout, SkRect::MakeWH(w_, h_)))  // a bar style's outline (ui/frame_style.hpp)
        kit::fill(ui_, {0, 0, w_, h_}, cfg_.radius, ui::alpha(P.windowCard, cfg_.theme.glass ? 0.55f : 0.96f));
    bool ok = false;
    if (surface_) ok = ext::paintSurface(*surface_, ui_, {0, 0, w_, h_});
    if (!ok) {
        const std::string why = !inst_ ? "" : !inst_->error.empty() ? inst_->id() + " stopped" : "";
        if (!why.empty())
            kit::text(ui_, why, w_ / 2, kit::midBaseline(ui_, {12.5f, 400}, 0, h_), {12.5f, 400}, P.colorOnSurfaceVariant, kit::Align::Center);
    }
    ui_.end();
    c->restore();
    painting.done();
    if (ui_.moving()) damage();
}

}  // namespace stillwater::ext
