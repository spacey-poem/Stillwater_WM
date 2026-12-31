#include "shell_ui/base/carry_icon.hpp"

#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPicture.h"
#include "include/core/SkRRect.h"
#include "include/core/SkRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/GrBackendSurface.h"
#include "include/gpu/ganesh/GrRecordingContext.h"
#include "include/gpu/ganesh/SkImageGanesh.h"
#include "include/gpu/ganesh/gl/GrGLBackendSurface.h"
#include "include/gpu/ganesh/gl/GrGLTypes.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace stillwater::ui {

namespace {
constexpr float kZoomTo = 0.85f;  // the window's zoom at the card
constexpr float kIconFrom = 2.f;  // the icon's size at the start (faded out)

float clamp01(float v) { return std::clamp(v, 0.f, 1.f); }
float lerp(float a, float b, float t) { return a + (b - a) * t; }
// Ease-out cubic.
float ease(float t) {
    t = clamp01(t);
    const float u = 1.f - t;
    return 1.f - u * u * u;
}
// The original's HeroBox: the window's picture zooms from kRevealZoomFrom, the origin's picture
// (the card's icon) is gone by kOriginOutT of the way, the panel's (the window) in over
// kPanelInFromT..kPanelInToT.
constexpr float kRevealZoomFrom = 0.92f, kOriginOutT = 0.3f, kPanelInFromT = 0.05f, kPanelInToT = 0.35f;
// The card's body over the window's content is gone by here: later than the content is all there, so the
// one's colour turns into the other's over most of the way.
constexpr float kBodyOutT = 0.9f;
float ramp(float v, float a, float b) { return clamp01((v - a) / (b - a)); }
const SkSamplingOptions kLinear(SkFilterMode::kLinear, SkMipmapMode::kLinear);
}  // namespace

CarryIcon::CarryIcon(const Host &host, Gpu &gpu, AppIcons::IconPath iconPath) : host_(host), gpu_(gpu), icons_(host, gpu, std::move(iconPath)) {}

CarryIcon::~CarryIcon() {
    for (auto &[node, s] : nodes_) {
        if (s.snap) host_.nodeDestroy(s.snap);
        gpu_.forget(node);
        host_.nodeDestroy(node);
    }
}

ms_handle CarryIcon::create(const std::string &appId, int texPx) {
    const ms_handle node = host_.nodeCreate(MS_NODE_CANVAS);
    if (!node) return 0;
    State s;
    s.app = appId;
    s.mode = Icon;
    nodes_[node] = std::move(s);
    host_.canvasSize(node, texPx, texPx, false);  // damages it whole
    return node;
}

ms_handle CarryIcon::createPickup(const std::string &appId, ms_handle snap, sk_sp<SkImage> picture, int w, int h, double scale, float gx, float gy,
                                  float cardW, float cardH, float cardRadius, float iconPx, float radius, const float fill[4], bool liveBlur,
                                  float picOpacity) {
    const ms_handle node = w > 0 && h > 0 ? host_.nodeCreate(MS_NODE_CANVAS) : 0;
    if (!node) {
        if (snap) host_.nodeDestroy(snap);
        return 0;
    }
    State s;
    s.app = appId;
    s.mode = Pickup;
    s.snap = snap;
    s.picture = std::move(picture);
    s.w = float(w);
    s.h = float(h);
    s.gx = std::clamp(gx, 0.f, s.w);
    s.gy = std::clamp(gy, 0.f, s.h);
    s.cardW = cardW;
    s.cardH = cardH;
    s.cardRadius = cardRadius;
    s.iconPx = iconPx;
    s.radius = radius;
    std::copy(fill, fill + 4, s.fill);
    s.liveBlur = liveBlur;
    s.picOpacity = std::clamp(picOpacity, 0.f, 1.f);
    nodes_[node] = std::move(s);
    host_.canvasSize(node, std::max(1, int(std::lround(w * scale))), std::max(1, int(std::lround(h * scale))), false);
    host_.nodeBloom(node, -1.f, 8.f, MS_CURVE_INSTANT);  // the global look
    if (auto still = std::make_unique<GlassStill>(host_, gpu_); still->open(node, float(w), float(h), scale)) nodes_[node].still = std::move(still);
    setProgress(node, 0.f);
    return node;
}

ms_handle CarryIcon::createHero(const std::string &appId, ms_handle snap, sk_sp<SkImage> picture, int w, int h, double scale, float gx, float gy,
                                float cardW, float cardH, float cardRadius, float iconPx, float radius, const float fill[4], float picOpacity) {
    // The node: the window and the card about (gx, gy), whichever sticks out further.
    const float l = std::min(0.f, gx - cardW / 2), t = std::min(0.f, gy - cardH / 2);
    const float r = std::max(float(w), gx + cardW / 2), b = std::max(float(h), gy + cardH / 2);
    const int nw = int(std::ceil(r - l)), nh = int(std::ceil(b - t));
    const ms_handle node = w > 0 && h > 0 ? host_.nodeCreate(MS_NODE_CANVAS) : 0;
    if (!node) {
        if (snap) host_.nodeDestroy(snap);
        return 0;
    }
    State s;
    s.app = appId;
    s.mode = Hero;
    s.snap = snap;
    s.picture = std::move(picture);
    s.w = float(w);
    s.h = float(h);
    s.ox = -l;
    s.oy = -t;
    s.nw = float(nw);
    s.nh = float(nh);
    s.gx = s.ox + gx;
    s.gy = s.oy + gy;
    s.cardW = cardW;
    s.cardH = cardH;
    s.cardRadius = cardRadius;
    s.iconPx = iconPx;
    s.radius = radius;
    std::copy(fill, fill + 4, s.fill);
    s.picOpacity = std::clamp(picOpacity, 0.f, 1.f);
    nodes_[node] = std::move(s);
    host_.canvasSize(node, std::max(1, int(std::lround(nw * scale))), std::max(1, int(std::lround(nh * scale))), false);
    host_.nodeBloom(node, -1.f, 8.f, MS_CURVE_INSTANT);  // the global look
    if (auto still = std::make_unique<GlassStill>(host_, gpu_); still->open(node, float(nw), float(nh), scale)) nodes_[node].still = std::move(still);
    setProgress(node, 0.f);
    return node;
}

void CarryIcon::titlebar(ms_handle node, float h, float width, std::function<sk_sp<SkPicture>()> bar) {
    auto it = nodes_.find(node);
    if (it == nodes_.end() || h <= 0 || width <= 0 || h >= it->second.h) return;
    it->second.barH = h;
    it->second.barW = width;
    it->second.bar = std::move(bar);
}

void CarryIcon::drawWindow(SkCanvas *cv, const State &s, const sk_sp<SkImage> &picture, const SkRect &at, float alpha, float opacity) {
    SkRect content = at;
    if (s.barPicture) content.fTop += s.barH * at.height() / s.h;
    SkPaint p;
    p.setAlphaf(alpha * opacity);
    cv->drawImageRect(picture, content, kLinear, &p);
    if (!s.barPicture) return;
    cv->save();
    cv->translate(at.fLeft, at.fTop);
    cv->scale(at.width() / s.barW, (content.fTop - at.fTop) / s.barPicture->cullRect().height());
    SkPaint over;
    over.setAlphaf(alpha);
    cv->drawPicture(s.barPicture, nullptr, alpha < 1.f ? &over : nullptr);
    cv->restore();
}

bool CarryIcon::heroOrigin(ms_handle node, float &cx, float &cy, int &w, int &h) const {
    auto it = nodes_.find(node);
    if (it == nodes_.end() || it->second.mode != Hero) return false;
    cx = it->second.gx;
    cy = it->second.gy;
    w = int(it->second.nw);
    h = int(it->second.nh);
    return true;
}

// A Hero node's box at spring position p (0 the window, 1 the card), in node px, and its radius.
static SkRect heroBox(float ox, float oy, float w, float h, float gx, float gy, float cw, float ch, float p) {
    return SkRect::MakeXYWH(lerp(ox, gx - cw / 2, p), lerp(oy, gy - ch / 2, p), lerp(w, cw, p), lerp(h, ch, p));
}

// The window's picture there: about its own centre.
static SkRect heroPicture(float ox, float oy, float w, float h, float p) {
    const float z = lerp(1.f, kRevealZoomFrom, p);
    return SkRect::MakeXYWH(ox + w / 2 - w * z / 2, oy + h / 2 - h * z / 2, w * z, h * z);
}

float CarryIcon::heroContent(float hero) { return ramp(hero, kPanelInFromT, kPanelInToT); }
float CarryIcon::heroBody(float hero) {
    const float x = ramp(hero, 0.f, kBodyOutT);
    return 1.f - x * x * (3.f - 2.f * x);
}

bool CarryIcon::heroNow(ms_handle node, ms_frect &box, ms_frect &picture) const {
    auto it = nodes_.find(node);
    if (it == nodes_.end() || it->second.mode != Hero) return false;
    const State &s = it->second;
    const SkRect b = heroBox(s.ox, s.oy, s.w, s.h, s.gx, s.gy, s.cardW, s.cardH, s.t), p = heroPicture(s.ox, s.oy, s.w, s.h, s.t);
    const float k = s.zoom;
    box = {b.fLeft * k, b.fTop * k, b.width() * k, b.height() * k};
    picture = {p.fLeft * k, p.fTop * k, p.width() * k, p.height() * k};
    return true;
}

// Where the window's clip is at progress e (0..1, eased), in node px: its box zoomed about the
// anchor, closing onto the card square centred on the anchor. Never empty: window (or the body)
// is always inside it.
static SkRect clipAt(float w, float h, float gx, float gy, float cw, float ch, float e, float *zoom) {
    const float z = lerp(1.f, kZoomTo, e);
    if (zoom) *zoom = z;
    const SkRect pic = SkRect::MakeLTRB(gx - gx * z, gy - gy * z, gx + (w - gx) * z, gy + (h - gy) * z);
    const SkRect c = SkRect::MakeXYWH(gx - cw / 2, gy - ch / 2, cw, ch);
    return SkRect::MakeLTRB(lerp(pic.fLeft, c.fLeft, e), lerp(pic.fTop, c.fTop, e), lerp(pic.fRight, c.fRight, e), lerp(pic.fBottom, c.fBottom, e));
}

void CarryIcon::setProgress(ms_handle node, float t) {
    auto it = nodes_.find(node);
    if (it == nodes_.end() || it->second.mode == Icon) return;
    State &s = it->second;
    s.t = clamp01(t);
    if (s.still) s.still->damage();
    // The outline goes with the paint (paint()): the interface's own process may have to hold a paint back for a
    // frame, and glass told here was a step ahead of the picture in it (a ring round the shrinking window).
    if (!s.painted) outline(node, s);
    host_.canvasDamage(node);
}

// The glass, shadow and rim round the box exactly where it is drawn (rounded to whole px they stepped a pixel at a
// time against the drawing at scale 1).
void CarryIcon::outline(ms_handle node, const State &s) {
    SkRect c;
    float r;
    // One material the whole way for the card: what it shrinks into is what it stays (switching from the desktop
    // picture to the live blur on landing changed its colour).
    uint32_t material = MS_MATERIAL_LIVE;
    if (s.mode == Hero) {
        c = heroBox(s.ox, s.oy, s.w, s.h, s.gx, s.gy, s.cardW, s.cardH, s.t);
        c = SkRect::MakeXYWH(c.fLeft * s.zoom, c.fTop * s.zoom, c.width() * s.zoom, c.height() * s.zoom);
        r = lerp(s.radius, s.cardRadius, s.t) * s.zoom;
    } else {
        const float e = ease(s.t);
        c = clipAt(s.w, s.h, s.gx, s.gy, s.cardW, s.cardH, e, nullptr);
        r = lerp(s.radius, s.cardRadius, e);
        // Live blur the whole way when the window has glass; otherwise desktop blur while closing in,
        // live blur once it is the card.
        if (!s.liveBlur && s.t < 1.f) material = MS_MATERIAL_DESKTOP;
    }
    const ms_fshape shape{{c.fLeft, c.fTop, std::max(1.f, c.width()), std::max(1.f, c.height())}, r, 0};
    host_.nodeSet(node, Node().shapesF(&shape, 1).material(material).rim(true).shadow(true).instant());
}

void CarryIcon::setZoom(ms_handle node, float k) {
    if (auto it = nodes_.find(node); it != nodes_.end() && it->second.mode == Hero && k > 0.f) it->second.zoom = k;
}

void CarryIcon::retarget(ms_handle node, float cardW, float cardH, float cardRadius, float iconPx) {
    auto it = nodes_.find(node);
    if (it == nodes_.end() || it->second.mode != Pickup) return;
    it->second.cardW = cardW;
    it->second.cardH = cardH;
    it->second.cardRadius = cardRadius;
    it->second.iconPx = iconPx;
    setProgress(node, it->second.t);
}

void CarryIcon::toIcon(ms_handle node, int texPx) {
    auto it = nodes_.find(node);
    if (it == nodes_.end() || it->second.mode == Icon) return;
    it->second.mode = Icon;
    it->second.picture.reset();
    it->second.still.reset();
    dropSnap(it->second);
    host_.nodeSet(node, Node().shapes(nullptr, 0).material(MS_MATERIAL_NONE).rim(false).shadow(false).instant());
    host_.canvasSize(node, texPx, texPx, false);
}

void CarryIcon::dropSnap(State &s) {
    if (s.snap) host_.nodeDestroy(s.snap);
    s.snap = 0;
}

// The SNAPSHOT node's picture as an image over the core's own texture (borrowed: no copy, no
// upload; Skia must not delete it). Made each paint: the handle is cheap, the texture stays.
sk_sp<SkImage> CarryIcon::snapImage(SkCanvas *cv, ms_handle snap) const {
    ms_texture tx{};
    if (!snap || !host_.nodeTexture(snap, tx) || tx.width <= 0 || tx.height <= 0) return nullptr;
    GrGLTextureInfo info;
    info.fTarget = 0x0DE1;  // GL_TEXTURE_2D
    info.fID = tx.texture;
    info.fFormat = tx.format;
    const GrBackendTexture bt = GrBackendTextures::MakeGL(tx.width, tx.height, skgpu::Mipmapped::kNo, info);
    return SkImages::BorrowTextureFrom(cv->recordingContext(), bt, kTopLeft_GrSurfaceOrigin, kRGBA_8888_SkColorType, kPremul_SkAlphaType, nullptr);
}

void CarryIcon::destroy(ms_handle node) {
    if (!node) return;
    if (auto it = nodes_.find(node); it != nodes_.end()) dropSnap(it->second);
    nodes_.erase(node);
    gpu_.forget(node);
    host_.nodeDestroy(node);
}

// The pick-up at progress s.t, all of it in one texture (node px scaled by k), about the anchor
// (the symbolic's centre, where the window was picked up):
//  - the window's picture zooms 1 -> 0.85 about the anchor while its clip closes onto the card
//    square around it (the glass, shadow, rim and bloom follow that clip as the node's shape);
//  - the card's body fills the clip under the picture, so no part of it is ever empty;
//  - the symbolic fades in on top, shrinking from twice its size onto the card.
void CarryIcon::paintPickup(SkCanvas *cv, const State &s, const sk_sp<SkImage> &picture, const ms_canvas_target &t) {
    const float k = float(t.width) / s.w;
    cv->scale(k, k);
    const float e = ease(s.t);
    float z = 1.f;
    const SkRect clip = clipAt(s.w, s.h, s.gx, s.gy, s.cardW, s.cardH, e, &z);
    const float rad = lerp(s.radius, s.cardRadius, e);
    const SkRRect rr = SkRRect::MakeRectXY(clip, rad, rad);

    cv->save();
    cv->clipRRect(rr, true);
    const float picFade = 1.f - clamp01((s.t - 0.45f) / 0.35f);  // fading out from just before halfway: the window is the card
    // For a glass window, fade the card body in as the window fades out so the window's alpha
    // shows the live blur behind it rather than the card fill.
    const float bodyAlpha = s.liveBlur ? (1.f - picFade) : 1.f;
    if (bodyAlpha > 0.001f && s.fill[3] > 0.001f) {
        SkPaint body;
        body.setColor4f({s.fill[0], s.fill[1], s.fill[2], s.fill[3] * bodyAlpha});
        cv->drawRect(clip, body);
    }
    if (picture && picFade > 0.001f) {
        const SkRect pic = SkRect::MakeLTRB(s.gx - s.gx * z, s.gy - s.gy * z, s.gx + (s.w - s.gx) * z, s.gy + (s.h - s.gy) * z);
        drawWindow(cv, s, picture, pic, picFade, s.picOpacity);
    }
    cv->restore();

    const float ip = s.iconPx * lerp(kIconFrom, 1.f, e);
    const int texIcon = std::max(1, int(std::lround(ip * k)));
    if (sk_sp<SkImage> icon = icons_.image(s.app, texIcon)) {
        SkPaint p;
        p.setAlphaf(clamp01(e * 1.2f));
        cv->drawImageRect(icon, SkRect::MakeXYWH(s.gx - ip / 2, s.gy - ip / 2, ip, ip), kLinear, &p);
    }
}

// The original's HeroBox run backwards (window -> card), at spring position s.t: the box (the
// node's shape: glass, shadow, rim) between the window and the card, the card's body filling it;
// the window's picture where it was, zoomed (0.92 at the card .. 1) about its centre and shown
// only inside the box, gone over the last third; the icon, the card's size times how much the box
// has shrunk toward it, centred in the box, coming in over the last 30 %.
void CarryIcon::paintHero(SkCanvas *cv, const State &s, const sk_sp<SkImage> &picture, const ms_canvas_target &t) {
    const float k = float(t.width) / s.nw;
    cv->scale(k, k);
    const float hero = 1.f - s.t;  // HeroBox::progress(): 0 at the card, 1 at the window
    const SkRect box = heroBox(s.ox, s.oy, s.w, s.h, s.gx, s.gy, s.cardW, s.cardH, s.t);
    const float rad = lerp(s.radius, s.cardRadius, s.t);
    cv->save();
    cv->clipRRect(SkRRect::MakeRectXY(box, rad, rad), true);
    // At the window's end it is the window as it was: no body behind its translucent content (it lit up).
    const float picAlpha = heroContent(hero);
    if (picture && picAlpha > 0.002f) drawWindow(cv, s, picture, heroPicture(s.ox, s.oy, s.w, s.h, s.t), picAlpha, s.picOpacity);
    if (const float a = picture ? heroBody(hero) : 1.f; a > 0.002f) {
        SkPaint body;
        body.setColor4f({s.fill[0], s.fill[1], s.fill[2], s.fill[3] * a});
        cv->drawRect(box, body);
    }
    const float iconAlpha = 1.f - ramp(hero, 0.f, kOriginOutT);
    if (iconAlpha > 0.002f) {
        const float ip = s.iconPx * std::min(box.width(), box.height()) / std::max(1.f, std::min(s.cardW, s.cardH));
        if (sk_sp<SkImage> icon = icons_.image(s.app, std::max(1, int(std::lround(ip * k))))) {
            SkPaint p;
            p.setAlphaf(iconAlpha);
            cv->drawImageRect(icon, SkRect::MakeXYWH(box.centerX() - ip / 2, box.centerY() - ip / 2, ip, ip), kLinear, &p);
        }
    }
    cv->restore();
}

const CarryIcon::State *CarryIcon::still(ms_handle node) const {
    for (const auto &[n, s] : nodes_)
        if (s.still && s.still->node() == node) return &s;
    return nullptr;
}

// The box, its body and the window's picture in it as paintHero and paintPickup have them. (Not the
// icon: the glass near a card shows its edge.)
void CarryIcon::paintStill(const State &s, const ms_canvas_target &t) {
    const auto picture = [&](SkCanvas *c) -> sk_sp<SkImage> {
        sk_sp<SkImage> of = s.snap ? snapImage(c, s.snap) : s.picture;
        if (!of || !s.barPicture) return of;
        // With its titlebar (a px a logical one is enough: it is blurred).
        const auto info = SkImageInfo::Make(int(s.w), int(s.h), kRGBA_8888_SkColorType, kPremul_SkAlphaType);
        sk_sp<SkSurface> whole = SkSurfaces::RenderTarget(c->recordingContext(), skgpu::Budgeted::kYes, info);
        if (!whole) return of;
        whole->getCanvas()->clear(SK_ColorTRANSPARENT);
        drawWindow(whole->getCanvas(), s, of, SkRect::MakeWH(s.w, s.h), 1.f, 1.f);
        return whole->makeImageSnapshot();
    };
    s.still->paint(t, picture, s.w, s.h, [&](SkCanvas *c) {
        // Asked each time: hidden from captures meanwhile, the window has no picture any more.
        ms_texture tx{};
        const float there = !s.snap || host_.nodeTexture(s.snap, tx) ? 1.f : 0.f;
        SkColor4f fill{s.fill[0], s.fill[1], s.fill[2], s.fill[3]};
        if (s.mode == Hero) {
            const float hero = 1.f - s.t;
            const SkRect box = heroBox(s.ox, s.oy, s.w, s.h, s.gx, s.gy, s.cardW, s.cardH, s.t);
            if (there > 0.f) fill.fA *= heroBody(hero);
            return s.still->box(c, box, lerp(s.radius, s.cardRadius, s.t), fill, heroPicture(s.ox, s.oy, s.w, s.h, s.t), there * heroContent(hero) * s.picOpacity);
        }
        float z = 1.f;
        const float e = ease(s.t), picFade = 1.f - clamp01((s.t - 0.45f) / 0.35f);
        const SkRect clip = clipAt(s.w, s.h, s.gx, s.gy, s.cardW, s.cardH, e, &z);
        const SkRect pic = SkRect::MakeLTRB(s.gx - s.gx * z, s.gy - s.gy * z, s.gx + (s.w - s.gx) * z, s.gy + (s.h - s.gy) * z);
        if (s.liveBlur) fill.fA *= 1.f - picFade;
        s.still->box(c, clip, lerp(s.radius, s.cardRadius, e), fill, pic, there * picFade * s.picOpacity);
    });
}

void CarryIcon::paint(ms_handle node, const ms_canvas_target &t) {
    if (const State *of = still(node)) return paintStill(*of, t);
    auto it = nodes_.find(node);
    if (it == nodes_.end() || t.width <= 0 || t.height <= 0) return;
    icons_.frame(6);  // each paint may load a few icons (the budget never refilled: the 7th app got none)
    gpu_.keepInPlace(node);  // it samples a core texture (BorrowTextureFrom) while painting
    Gpu::Painting painting(gpu_, node, t);
    if (!painting.canvas()) return;
    SkCanvas *cv = painting.canvas();
    cv->clear(SK_ColorTRANSPARENT);
    State &s = it->second;
    if (s.mode == Pickup || s.mode == Hero) {
        s.painted = true;
        if (s.bar) s.barPicture = std::exchange(s.bar, nullptr)();
        outline(node, s);
        cv->save();
        const sk_sp<SkImage> picture = s.snap ? snapImage(cv, s.snap) : s.picture;
        if (s.mode == Hero) paintHero(cv, s, picture, t);
        else paintPickup(cv, s, picture, t);
        cv->restore();
    } else if (sk_sp<SkImage> icon = icons_.image(s.app, t.width)) {
        cv->drawImageRect(icon, SkRect::MakeWH(float(t.width), float(t.height)), kLinear);
    }
    painting.done();
}

}  // namespace stillwater::ui
