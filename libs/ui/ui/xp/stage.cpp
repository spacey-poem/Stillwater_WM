#include "ui/xp/stage.hpp"

#include "ui/control_popout.hpp"
#include "ui/hero.hpp"
#include "ui/skia_gpu.hpp"
#include "ui/topbar.hpp"

#include "include/core/SkBBHFactory.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkRRect.h"
#include "include/effects/SkImageFilters.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace stillwater::ui::xp {

namespace {
float lerp(float a, float b, float t) { return a + (b - a) * t; }
constexpr float kWeight = 0.70710678f;  // a quarter circle's conic weight
}  // namespace

Stage::Stage(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

Stage::~Stage() {
    sheet_ = Idle;  // the popout dismissed by setStage() below is not ours to animate
    if (finishTimer_) host_.timerCancel(finishTimer_);
    if (bar_) bar_->setStage(nullptr);
    if (control_) control_->setStage(nullptr);
    if (canvas_) {
        gpu_.forget(canvas_);
        host_.nodeDestroy(canvas_);
    }
}

void Stage::bind(TopBar *bar, ControlPopout *control) {
    bar_ = bar;
    control_ = control;
    if (bar_) bar_->setStage(this);
    if (control_) control_->setStage(this);
}

bool Stage::glass() const { return hero::translucentBar(theme_); }

void Stage::configure(int32_t width, double scale, const Theme &theme, float z, float sigma, float radius, float top) {
    const bool geom = width != W_ || scale != scale_ || z != z_ || top != top_ || radius != radius_ || !canvas_;
    const bool glassChanged = hero::translucentBar(theme) != glassOn_;
    const bool themed = !(theme == theme_);
    W_ = width, scale_ = scale, z_ = z, sigma_ = sigma, radius_ = radius, top_ = top;
    theme_ = theme;
    if (W_ <= 0) return;
    if (geom || glassChanged) {
        layoutCanvas();
    } else if (themed && canvas_) {
        host_.canvasDamage(canvas_);
    }
}

// The canvas: the screen's width, the bar's height at rest, the bar plus the tallest sheet while
// one is out. Resized only here (never while painting).
void Stage::layoutCanvas() {
    if (W_ <= 0) return;
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    const int32_t h = sheet_ == Idle ? int32_t(std::ceil(top_)) : int32_t(std::ceil(top_ + float(spec_.panel.h)));
    logicalH_ = h;
    texW_ = int32_t(std::lround(W_ * scale_));
    texH_ = int32_t(std::lround(h * scale_));
    glassOn_ = glass();
    host_.nodeSet(canvas_, Node().screen().rect(0, 0, W_, h).z(z_).shadow(true).rim(false).material(MS_MATERIAL_NONE).instant());
    host_.canvasSize(canvas_, texW_, texH_, false);
    // A compose canvas either way (it is how the plugin draws the whole texture); with no glass it
    // asks for one pixel of what is under it, so the capture costs nothing.
    if (glassOn_) host_.canvasBackdrop(canvas_, ms_rect{0, 0, texW_, texH_}, int32_t(std::ceil(3.f * sigma_ * float(scale_))));
    else host_.canvasBackdrop(canvas_, ms_rect{0, 0, 1, 1}, 0);
    applyNode(boxAt(host_.timeMs()));
    host_.canvasDamage(canvas_);
}

Stage::Box Stage::boxAt(uint64_t now) const {
    Box b;
    if (sheet_ == Idle) return b;
    const float p = std::clamp(open_.at(now), 0.f, 1.f);
    const float fx = spec_.origin.w > 0 ? float(spec_.origin.x) : float(spec_.panel.x);
    const float fw = spec_.origin.w > 0 ? float(spec_.origin.w) : float(spec_.panel.w);
    b.x = lerp(fx, float(spec_.panel.x), p);
    b.w = lerp(fw, float(spec_.panel.w), p);
    b.y = top_;
    b.h = std::min(float(spec_.panel.h), std::max(0.f, boxH_.at(now) * p));
    b.k = p;
    return b;
}

// The strip, the box (square at the strip, round at the bottom) and the fillets joining them, as
// one body, in canvas px.
SkPath Stage::outlineOf(const Box &b, float s) const {
    SkPathBuilder pb;
    pb.setFillType(SkPathFillType::kWinding);
    pb.addRect(SkRect::MakeWH(float(W_), top_));
    if (b.h > 0.5f && b.w > 0.5f) {
        const float r = std::min({radius_ * b.k, b.h * 0.5f, b.w * 0.5f});
        const SkVector radii[4] = {{0, 0}, {0, 0}, {r, r}, {r, r}};
        SkRRect rr;
        rr.setRectRadii(SkRect::MakeXYWH(b.x, b.y, b.w, b.h), radii);
        pb.addRRect(rr);
        const float f = std::min(r, b.h);
        if (f > 0.5f) {
            // The corner between the strip's underside and the box's side, the circle taken out of it.
            pb.moveTo(b.x - f, b.y).lineTo(b.x, b.y).lineTo(b.x, b.y + f).conicTo({b.x, b.y}, {b.x - f, b.y}, kWeight).close();
            const float x = b.x + b.w;
            pb.moveTo(x + f, b.y).lineTo(x, b.y).lineTo(x, b.y + f).conicTo({x, b.y}, {x + f, b.y}, kWeight).close();
        }
    }
    return pb.detach().makeTransform(SkMatrix::Scale(s, s));
}

// The sheet's edge, open at the strip: the fillet, down the side, round the bottom, up, the fillet.
SkPath Stage::rimOf(const Box &b, float s) const {
    if (b.h <= 0.5f || b.w <= 0.5f) return {};
    const float r = std::min({radius_ * b.k, b.h * 0.5f, b.w * 0.5f});
    const float f = std::min(r, b.h);
    const float x0 = b.x, x1 = b.x + b.w, y0 = b.y, y1 = b.y + b.h;
    SkPathBuilder pb;
    pb.moveTo(x0 - f, y0).conicTo({x0, y0}, {x0, y0 + f}, kWeight);
    pb.lineTo(x0, y1 - r).conicTo({x0, y1}, {x0 + r, y1}, kWeight);
    pb.lineTo(x1 - r, y1).conicTo({x1, y1}, {x1, y1 - r}, kWeight);
    pb.lineTo(x1, y0 + f).conicTo({x1, y0}, {x1 + f, y0}, kWeight);
    return pb.detach().makeTransform(SkMatrix::Scale(s, s));
}

// The node's shadow follows the strip and the box; the pointer is caught on what is drawn.
void Stage::applyNode(const Box &b) {
    if (!canvas_) return;
    // The sheet's shadow where Skia draws the sheet, fractions kept (whole px stepped at scale 1).
    ms_fshape shapes[2];
    uint32_t n = 0;
    shapes[n++] = {ms_frect{0.f, 0.f, float(W_), std::ceil(top_)}, 0.f, 0};
    const bool out = sheet_ != Idle && b.h > 0.5f;
    if (out) shapes[n++] = {ms_frect{b.x, b.y, b.w, b.h}, radius_ * b.k, 0};
    std::vector<ms_rect> rs = barCatch_;
    if (!barCatchOn_) rs.clear();
    if (sheet_ == Opening || sheet_ == Open) rs.push_back({spec_.panel.x, int32_t(top_), spec_.panel.w, int32_t(std::ceil(std::max(spec_.boxH, b.h)))});
    else if (out) rs.push_back({int32_t(std::floor(b.x)), int32_t(std::floor(b.y)), int32_t(std::ceil(b.w)), int32_t(std::ceil(b.h))});
    Node nd = Node().shapesF(shapes, n);
    if (rs.empty()) nd.catchPointer(false);
    else nd.catchRects(rs.data(), uint32_t(rs.size()));
    host_.nodeSet(canvas_, nd);
}

void Stage::barDamage(const ms_rect *r) {
    if (!canvas_) return;
    if (!r) {
        host_.canvasDamage(canvas_, ms_rect{0, 0, texW_, int32_t(std::ceil(top_ * float(scale_)))});
        return;
    }
    host_.canvasDamage(canvas_, *r);
}

void Stage::barCatch(const std::vector<ms_rect> &rects, bool on) {
    barCatch_ = rects;
    barCatchOn_ = on;
    if (canvas_) applyNode(boxAt(host_.timeMs()));
}

// The sheet's area: its box and the fillets round it.
void Stage::damageArea(const Box &) {
    if (!canvas_) return;
    const float s = float(scale_), reach = radius_ + 3.f;
    const float x0 = std::max(0.f, float(spec_.panel.x) - reach), x1 = std::min(float(W_), float(spec_.panel.x + spec_.panel.w) + reach);
    const float fx0 = spec_.origin.w > 0 ? std::min(x0, float(spec_.origin.x) - reach) : x0;
    const float fx1 = spec_.origin.w > 0 ? std::max(x1, float(spec_.origin.x + spec_.origin.w) + reach) : x1;
    const int32_t px0 = std::max(0, int32_t(std::floor(std::max(0.f, fx0) * s))), px1 = std::min(texW_, int32_t(std::ceil(std::min(float(W_), fx1) * s)));
    const int32_t py0 = std::max(0, int32_t(std::floor((top_ - 2.f) * s)));
    if (px1 > px0 && texH_ > py0) host_.canvasDamage(canvas_, ms_rect{px0, py0, px1 - px0, texH_ - py0});
}

void Stage::sheetDamage() {
    if (sheet_ != Idle) damageArea(Box{});
}

void Stage::sheetOpen(const SheetSpec &spec) {
    const uint64_t now = host_.timeMs();
    const bool wasIdle = sheet_ == Idle;
    if (finishTimer_) host_.timerCancel(finishTimer_), finishTimer_ = 0;
    spec_ = spec;
    if (wasIdle) {
        open_ = Anim(0.f);
        boxH_ = Anim(spec.boxH);
    } else {
        boxH_.set(spec.boxH, theme_.curve("standard"), true, now);
    }
    sheet_ = Opening;
    open_.set(1.f, theme_.curve("emphasized"), true, now);
    layoutCanvas();  // taller for the sheet (a reopen mid-close is the same size)
}

void Stage::sheetClose() {
    if (sheet_ == Idle || sheet_ == Closing) return;
    sheet_ = Closing;
    open_.set(0.f, theme_.curve("emphasized"), true, host_.timeMs());
    sheetDamage();
}

void Stage::sheetHeight(float h) {
    if (sheet_ == Idle) return;
    spec_.boxH = h;
    boxH_.set(h, theme_.curve("standard"), true, host_.timeMs());
    sheetDamage();
}

// The popout dropped its sheet at once (another took it over, or the close ran long).
void Stage::sheetGone() {
    if (sheet_ == Idle) return;
    finishClose();
}

void Stage::finishClose() {
    if (finishTimer_) host_.timerCancel(finishTimer_), finishTimer_ = 0;
    sheet_ = Idle;
    open_ = Anim(0.f);
    boxH_ = Anim(0.f);
    layoutCanvas();
}

bool Stage::timer(ms_handle t) {
    if (!t || t != finishTimer_) return false;
    finishTimer_ = 0;
    if (sheet_ != Closing) return true;
    if (control_) control_->stageSettled(false);
    finishClose();
    return true;
}

// Before the frame: the bar's and the sheet's frame as Skia's draw list, and what compose needs.
void Stage::record(const ms_canvas_target &t) {
    if (!canvas_ || !bar_ || !gpu_.ready()) return;
    const uint64_t now = host_.timeMs();
    const float s = float(scale_);
    // The grow's end: landed (open), or shut (the canvas shrinks from a timer, never while painting).
    if (sheet_ == Opening && !open_.moving(now)) {
        sheet_ = Open;
        if (control_) control_->stageSettled(true);
    }
    if (sheet_ == Closing && !open_.moving(now) && !finishTimer_) finishTimer_ = host_.timerStart(1, false);
    const Box box = boxAt(now);

    SkPictureRecorder rec;
    SkRTreeFactory bbh;
    SkCanvas *c = rec.beginRecording(SkRect::MakeWH(float(t.width), float(t.height)), &bbh);
    bar_->record(c, s, now);
    if (sheet_ != Idle && control_ && box.h > 0.5f) {
        c->save();
        c->scale(s, s);
        const float r = std::min({radius_ * box.k, box.h * 0.5f, box.w * 0.5f});
        const SkVector radii[4] = {{0, 0}, {0, 0}, {r, r}, {r, r}};
        SkRRect rr;
        rr.setRectRadii(SkRect::MakeXYWH(box.x, box.y, box.w, box.h), radii);
        c->clipRRect(rr, true);
        // The sheet's own px: its top-left at its panel's.
        c->translate(float(spec_.panel.x), top_);
        control_->record(c, now);
        c->restore();
    }
    auto sc = std::make_shared<Scene>();
    sc->content = rec.finishRecordingAsPicture();
    sc->outline = outlineOf(box, s);
    sc->rimPath = rimOf(box, s);
    const Rgba f = glass() ? alpha(theme_.windowShelf(), hero::barOpacity(theme_)) : theme_.windowCard();
    sc->fill[0] = f.r, sc->fill[1] = f.g, sc->fill[2] = f.b, sc->fill[3] = f.a;
    sc->sigma = glass() ? sigma_ * s : 0.f;
    sc->rimWidth = std::max(1.f, s);
    if (theme_.dark) sc->rim[0] = sc->rim[1] = sc->rim[2] = 1.f, sc->rim[3] = 0.12f;
    else sc->rim[0] = sc->rim[1] = sc->rim[2] = 0.f, sc->rim[3] = 0.10f;
    scene_ = std::move(sc);

    // On its way: the shadow and the pointer follow the box, and the next frame comes.
    if (sheet_ != Idle) {
        applyNode(box);
        if (open_.moving(now) || boxH_.moving(now)) damageArea(box);
    }
}

// While the frame is built, no host calls: the backdrop (the core's texture, borrowed), blurred
// by Skia, the tint, the picture, the rim; only inside the damage.
bool Stage::compose(const ms_canvas_target &t, const ms_canvas_backdrop &b) {
    const std::shared_ptr<Scene> sc = scene_;
    if (!sc || !sc->content) return false;
    SkSurface *surface = gpu_.begin(canvas_, t);
    if (!surface) return false;
    SkCanvas *c = surface->getCanvas();
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i) clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    sk_sp<SkImage> under;
    if (sc->sigma > 0.f && b.texture.texture) under = gpu_.borrow(b.texture.texture, b.texture.format, b.texture.width, b.texture.height);
    c->save();
    c->clipRect(clip);
    c->clear(SK_ColorTRANSPARENT);
    c->save();
    c->clipPath(sc->outline, true);
    if (under) {
        SkPaint blur;
        blur.setImageFilter(SkImageFilters::Blur(sc->sigma, sc->sigma, SkTileMode::kClamp, nullptr));
        c->drawImageRect(under, SkRect::MakeWH(float(b.used_w), float(b.used_h)), SkRect::MakeXYWH(float(b.rect.x), float(b.rect.y), float(b.rect.w), float(b.rect.h)),
                         SkSamplingOptions(SkFilterMode::kLinear), &blur, SkCanvas::kStrict_SrcRectConstraint);
    }
    c->drawColor(SkColor4f{sc->fill[0], sc->fill[1], sc->fill[2], sc->fill[3]});
    c->restore();
    if (0) fprintf(stderr, "XPDBG compose clip %f %f %f %f cull %f %f %f %f ops %d under %d\n", clip.x(), clip.y(), clip.right(), clip.bottom(), sc->content->cullRect().left(), sc->content->cullRect().top(), sc->content->cullRect().right(), sc->content->cullRect().bottom(), sc->content->approximateOpCount(), under ? 1 : 0);
    c->drawPicture(sc->content);
    if (!sc->rimPath.isEmpty()) {
        SkPaint rim;
        rim.setStyle(SkPaint::kStroke_Style);
        rim.setStrokeWidth(sc->rimWidth);
        rim.setAntiAlias(true);
        rim.setColor4f({sc->rim[0], sc->rim[1], sc->rim[2], sc->rim[3]});
        c->drawPath(sc->rimPath, rim);
    }
    c->restore();
    gpu_.end(surface);
    return true;
}

}  // namespace stillwater::ui::xp
