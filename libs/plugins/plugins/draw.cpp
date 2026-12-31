// The shared drawing callbacks (draw.hpp): theme, surface, draw, images, controls on the kit.
#include "plugins/draw.hpp"
#include "ui/picture.hpp"

#include "plugins/package.hpp"
#include "ui/kit/icon.hpp"
#include "ui/kit/media.hpp"
#include "ui/kit/menu.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/palette.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkData.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkStream.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTextBlob.h"
#include "include/core/SkVertices.h"
#include "include/effects/SkDashPathEffect.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkImageFilters.h"
#include "include/encode/SkJpegEncoder.h"
#include "include/encode/SkPngEncoder.h"
#include "include/encode/SkWebpEncoder.h"

#include <algorithm>
#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <optional>

namespace stillwater::plugins::draw {

Owner::~Owner() = default;


bool Owner::alive() const { return p && swr_plugin_alive(p); }

Canvas *Owner::paintCanvas(uint64_t cookie) const {
    return painting && reinterpret_cast<uint64_t>(painting) == cookie ? painting : nullptr;
}

Canvas *Owner::canvas(uint64_t cookie) const {
    if (Canvas *c = paintCanvas(cookie)) return c;
    // Raster cookies carry the top bit: they never collide with a Canvas's address.
    if (auto it = rasters.find(cookie); it != rasters.end()) return &it->second->canvas;
    return nullptr;
}

namespace {

constexpr uint32_t kMaxImageSide = 4096;
constexpr uint32_t kMaxRasterSide = 8192;
constexpr uint64_t kMaxRasterPixels = 96ull << 20;  // all of an owner's rasters together
constexpr uint64_t kRasterBit = 1ull << 63;

Owner &I(void *ctx) { return *static_cast<Owner *>(ctx); }

uint32_t argb(ui::Rgba c) {
    auto b = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.f, 1.f) * 255.f)); };
    return b(c.a) << 24 | b(c.r) << 16 | b(c.g) << 8 | b(c.b);
}
ui::Rgba rgba(swr_color c) { return {float((c >> 16) & 255) / 255.f, float((c >> 8) & 255) / 255.f, float(c & 255) / 255.f, float(c >> 24) / 255.f}; }
SkColor sk(swr_color c) { return SkColor(c); }  // both 0xAARRGGBB
SkRect skr(swr_rect r) { return SkRect::MakeXYWH(r.x, r.y, r.w, r.h); }
bool sane(float v) { return std::isfinite(v) && std::fabs(v) < 1e6f; }
bool sane(swr_rect r) { return sane(r.x) && sane(r.y) && sane(r.w) && sane(r.h) && r.w >= 0 && r.h >= 0; }

SkRRect rrect(swr_rect r, swr_radii k) {
    const SkVector rad[4] = {{k.tl, k.tl}, {k.tr, k.tr}, {k.br, k.br}, {k.bl, k.bl}};
    SkRRect rr;
    rr.setRectRadii(skr(r), rad);
    return rr;
}

SkPaint paintOf(swr_paint p) {
    SkPaint sp;
    sp.setAntiAlias(true);
    sp.setColor(sk(p.color));
    if (p.stroke_width > 0) {
        sp.setStyle(SkPaint::kStroke_Style);
        sp.setStrokeWidth(std::min(p.stroke_width, 256.f));
    }
    return sp;
}

kit::Font fontOf(const swr_text_style &s) {
    const int w = s.weight == SWR_WEIGHT_BOLD ? 700 : s.weight == SWR_WEIGHT_MEDIUM ? 500 : 400;
    return {std::clamp(s.size, 4.f, 256.f), w};
}

// The canvas for a drawing call (the paint in progress or a raster), or null.
Canvas *C(void *ctx, swr_cookie cookie) { return I(ctx).canvas(cookie); }
// The paint in progress only: controls and kit text need its ui and surface.
Canvas *CP(void *ctx, swr_cookie cookie) { return I(ctx).paintCanvas(cookie); }

// A colour as drawn on `cookie`: a blinded plugin's reference colour is the person's on the paint
// canvas (never read back), and stays itself on a raster (which can be).
swr_color tone(void *ctx, swr_cookie cookie, swr_color c) {
    Owner &o = I(ctx);
    return o.blinded() && o.paintCanvas(cookie) ? unblind(o.theme(), c) : c;
}
swr_paint tone(void *ctx, swr_cookie cookie, swr_paint p) {
    p.color = tone(ctx, cookie, p.color);
    return p;
}

// The plugin's transform, from the paint's base: where a local rect lands in the scope.
kit::Box mapped(const Canvas &cv, swr_rect r) {
    SkM44 inv;
    if (!cv.base.invert(&inv)) return {r.x, r.y, r.w, r.h};
    const SkM44 rel = inv * cv.c->getLocalToDevice();
    const SkV4 a = rel.map(r.x, r.y, 0, 1), b = rel.map(r.x + r.w, r.y + r.h, 0, 1);
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::fabs(b.x - a.x), std::fabs(b.y - a.y)};
}

// Draws at the paint's base matrix (the scope's): what kit controls need, their hits being there.
// The plugin's clip limits the hits too, so a control scrolled half out of a clipped list doesn't
// take clicks outside it (over a header drawn earlier).
struct AtBase {
    Canvas &cv;
    std::optional<kit::Ui::Scope> scope;
    explicit AtBase(Canvas &c) : cv(c) {
        cv.c->save();
        cv.c->setMatrix(cv.base);
        if (cv.ui) {
            const SkRect lc = cv.c->getLocalClipBounds();
            scope.emplace(*cv.ui, kit::Box{lc.x(), lc.y(), lc.width(), lc.height()}, 0.f, 0.f, false);
        }
    }
    ~AtBase() {
        scope.reset();
        cv.c->restore();
    }
};

// A file under the plugin's assets/ (canonical, inside it), or "".
std::string assetPath(const Owner &owner, const std::string &name) {
    namespace fs = std::filesystem;
    if (name.rfind("assets/", 0) != 0 || name.find("..") != std::string::npos) return {};
    std::error_code ec;
    const fs::path root = fs::canonical(fs::path(owner.packageDir) / "assets", ec);
    if (ec) return {};
    const fs::path p = fs::canonical(fs::path(owner.packageDir) / name, ec);
    if (ec || !fs::is_regular_file(p, ec)) return {};
    const auto rel = p.lexically_relative(root);
    if (rel.empty() || *rel.begin() == "..") return {};
    return p.string();
}

sk_sp<SkImage> decodeImage(const uint8_t *bytes, size_t n) {
    if (!bytes || n == 0 || n > 32u << 20) return nullptr;
    sk_sp<SkImage> img = ui::picture::ofBytes(bytes, n, {.most = int(kMaxImageSide)});
    if (!img || img->width() <= 0 || img->height() <= 0 || uint32_t(img->width()) > kMaxImageSide || uint32_t(img->height()) > kMaxImageSide) return nullptr;
    return img->makeRasterImage(nullptr);  // decoded now, not at every draw
}

// ---- theme ----

void realPalette(const ui::Theme &theme, uint32_t out[10]) {
    const kit::Palette P = kit::Palette::from(theme);
    const ui::Rgba v[10] = {P.background, P.surfaceContainer, P.surfaceContainerHighest, P.colorOnSurface, P.colorOnSurfaceVariant,
                            P.primary, P.colorOnPrimary, P.tertiary, P.outlineVariant, P.errorColor};
    for (int i = 0; i < 10; ++i) out[i] = argb(v[i]);
}

void cbPalette(void *ctx, swr_palette *out) {
    if (I(ctx).blinded()) {
        const uint32_t *r = referencePalette(I(ctx).theme().dark);
        *out = {r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9]};
        return;
    }
    const kit::Palette P = kit::Palette::from(I(ctx).theme());
    out->background = argb(P.background);
    out->surface = argb(P.surfaceContainer);
    out->surface_variant = argb(P.surfaceContainerHighest);
    out->on_surface = argb(P.colorOnSurface);
    out->on_surface_variant = argb(P.colorOnSurfaceVariant);
    out->primary = argb(P.primary);
    out->on_primary = argb(P.colorOnPrimary);
    out->accent = argb(P.tertiary);
    out->outline = argb(P.outlineVariant);
    out->error = argb(P.errorColor);
}

void cbMetrics(void *ctx, swr_metrics *out) {
    Owner &o = I(ctx);
    out->radius = kit::radiusMd;
    out->window_radius = o.blinded() ? 18.f : o.windowRadius();  // the person's choice: not a blinded plugin's to know
    out->font_size = 14;
    out->scale = o.scale();
}

int32_t cbDark(void *ctx) { return I(ctx).theme().dark; }

// ---- surface ----

swr_extent cbSurfaceExtent(void *ctx, swr_cookie s) {
    const Surface *sf = I(ctx).surface(s);
    return sf ? swr_extent{sf->w, sf->h} : swr_extent{0, 0};
}

void cbSurfaceInvalidate(void *ctx, swr_cookie s) {
    if (Surface *sf = I(ctx).surface(s); sf && sf->wake) sf->wake();
}

void cbSurfaceRequestFrame(void *ctx, swr_cookie s) {
    if (Surface *sf = I(ctx).surface(s)) {
        sf->wantsFrame = true;
        I(ctx).frameWanted(*sf);
    }
}

void cbSurfaceClose(void *ctx, swr_cookie s) {
    if (Surface *sf = I(ctx).surface(s)) {
        sf->closeAsked = true;
        I(ctx).closeWanted(*sf);  // the host acts once this call is over
    }
}

// ---- canvas ----

swr_extent cbCanvasExtent(void *ctx, swr_cookie c) {
    const Canvas *cv = C(ctx, c);
    return cv ? swr_extent{cv->w, cv->h} : swr_extent{0, 0};
}

void cbSave(void *ctx, swr_cookie c) {
    if (Canvas *cv = C(ctx, c); cv && cv->stack.size() < 64) {
        cv->c->save();
        cv->stack.push_back(1);
    }
}

void cbRestore(void *ctx, swr_cookie c) {
    Canvas *cv = C(ctx, c);
    if (!cv || cv->stack.size() <= 1) return;
    for (int i = 0; i < cv->stack.back(); ++i) cv->c->restore();
    cv->stack.pop_back();
}

void cbTranslate(void *ctx, swr_cookie c, float dx, float dy) {
    if (Canvas *cv = C(ctx, c); cv && sane(dx) && sane(dy)) cv->c->translate(dx, dy);
}

void cbScale(void *ctx, swr_cookie c, float sx, float sy) {
    if (Canvas *cv = C(ctx, c); cv && sane(sx) && sane(sy) && std::fabs(sx) > 1e-4f && std::fabs(sy) > 1e-4f) cv->c->scale(sx, sy);
}

void cbClip(void *ctx, swr_cookie c, swr_rect r, swr_radii k) {
    if (Canvas *cv = C(ctx, c); cv && sane(r)) cv->c->clipRRect(rrect(r, k), true);
}

void cbOpacity(void *ctx, swr_cookie c, float alpha) {
    if (Canvas *cv = C(ctx, c); cv && cv->stack.back() < 16) {
        cv->c->saveLayerAlphaf(nullptr, std::clamp(alpha, 0.f, 1.f));
        ++cv->stack.back();
    }
}

void cbClear(void *ctx, swr_cookie c, swr_color col) {
    if (Canvas *cv = C(ctx, c)) {
        SkPaint p;
        p.setColor(sk(tone(ctx, c, col)));
        p.setBlendMode(SkBlendMode::kSrc);
        cv->c->drawRect(SkRect::MakeWH(cv->w, cv->h), p);
    }
}

void cbRect(void *ctx, swr_cookie c, swr_rect r, swr_radii k, swr_paint p) {
    if (Canvas *cv = C(ctx, c); cv && sane(r)) cv->c->drawRRect(rrect(r, k), paintOf(tone(ctx, c, p)));
}

void cbOval(void *ctx, swr_cookie c, swr_rect r, swr_paint p) {
    if (Canvas *cv = C(ctx, c); cv && sane(r)) cv->c->drawOval(skr(r), paintOf(tone(ctx, c, p)));
}

void cbLine(void *ctx, swr_cookie c, swr_point a, swr_point b, swr_paint p) {
    Canvas *cv = C(ctx, c);
    if (!cv || !sane(a.x) || !sane(a.y) || !sane(b.x) || !sane(b.y)) return;
    SkPaint sp = paintOf(tone(ctx, c, p));
    sp.setStyle(SkPaint::kStroke_Style);
    if (p.stroke_width <= 0) sp.setStrokeWidth(1);
    cv->c->drawLine(a.x, a.y, b.x, b.y, sp);
}

void cbPath(void *ctx, swr_cookie c, const swr_path_cmd *cmds, size_t n, swr_paint p) {
    Canvas *cv = C(ctx, c);
    if (!cv || n == 0 || n > 65536) return;
    SkPathBuilder b;
    for (size_t i = 0; i < n; ++i) {
        const swr_path_cmd &k = cmds[i];
        for (const auto &pt : k.p)
            if (!sane(pt.x) || !sane(pt.y)) return;
        switch (k.verb) {
        case SWR_PATH_MOVE: b.moveTo(k.p[0].x, k.p[0].y); break;
        case SWR_PATH_LINE: b.lineTo(k.p[0].x, k.p[0].y); break;
        case SWR_PATH_QUAD: b.quadTo(k.p[0].x, k.p[0].y, k.p[1].x, k.p[1].y); break;
        case SWR_PATH_CUBIC: b.cubicTo(k.p[0].x, k.p[0].y, k.p[1].x, k.p[1].y, k.p[2].x, k.p[2].y); break;
        case SWR_PATH_CLOSE: b.close(); break;
        default: break;
        }
    }
    cv->c->drawPath(b.detach(), paintOf(tone(ctx, c, p)));
}

void cbText(void *ctx, swr_cookie c, swr_str s, swr_point at, const swr_text_style *style) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !s.ptr || s.len == 0 || s.len > 16384 || !sane(at.x) || !sane(at.y)) return;
    kit::Ui &ui = *cv->ui;
    const kit::Font f = fontOf(*style);
    const std::string text = str(s);
    const bool limited = style->has_max_width && style->max_width > 0;
    std::vector<std::string> lines;
    if (limited) lines = kit::wrap(ui, text, f, style->max_width, style->max_lines ? int(style->max_lines) : 1000);
    else if (style->max_lines == 1) lines = {text};
    else {
        size_t a = 0;
        while (a <= text.size()) {
            size_t e = text.find('\n', a);
            if (e == std::string::npos) e = text.size();
            lines.push_back(text.substr(a, e - a));
            a = e + 1;
            if (style->max_lines && lines.size() >= style->max_lines) break;
        }
    }
    SkFont font(ui.gpu().ui(f.weight), f.size);
    SkFontMetrics fm;
    font.getMetrics(&fm);
    const float lh = kit::lineHeight(ui, f);
    const kit::Align al = style->align == SWR_ALIGN_CENTER ? kit::Align::Center : style->align == SWR_ALIGN_END ? kit::Align::Right : kit::Align::Left;
    float x = at.x;
    if (limited && al == kit::Align::Center) x += style->max_width / 2;
    else if (limited && al == kit::Align::Right) x += style->max_width;
    float baseline = at.y - fm.fAscent;
    for (const std::string &l : lines) {
        kit::text(ui, l, x, baseline, f, rgba(tone(ctx, c, style->color)), al);
        baseline += lh;
    }
}

sk_sp<SkColorFilter> tintFilter(swr_color c) { return SkColorFilters::Blend(sk(c), SkBlendMode::kSrcIn); }

void cbIcon(void *ctx, swr_cookie c, swr_str nameS, swr_rect r, int32_t hasTint, swr_color tint) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || r.w <= 0 || r.h <= 0) return;
    Owner &inst = I(ctx);
    const std::string name = str(nameS);
    const float scale = inst.scale();
    const int px = std::clamp(int(std::ceil(std::max(r.w, r.h) * scale)), 1, 512);
    std::string path;
    if (name.rfind("app:", 0) == 0) path = inst.appIconPath(name.substr(4));
    else if (name.rfind("assets/", 0) == 0) path = assetPath(inst, name);
    const bool app = name.rfind("app:", 0) == 0;
    if (!path.empty() || app) {
        sk_sp<SkImage> img = path.empty() ? nullptr : kit::iconImage(path, px);
        if (!img && app) img = kit::letterIcon(cv->ui->gpu(), name.substr(4), px <= 32 ? 32 : px <= 64 ? 64 : px <= 128 ? 128 : 256);  // never a gap
        if (!img) return;
        SkPaint p;
        p.setAntiAlias(true);
        if (hasTint) p.setColorFilter(tintFilter(tone(ctx, c, tint)));
        cv->c->drawImageRect(img, skr(r), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &p);
        return;
    }
    if (name.rfind("assets/", 0) == 0 || !plugins::validLocalId(name)) return;
    const ui::Rgba col = hasTint ? rgba(tone(ctx, c, tint)) : cv->ui->pal().colorOnSurface;
    kit::glyph(*cv->ui, name, r.x + r.w / 2, r.y + r.h / 2, std::min(r.w, r.h), col);
}

void cbImage(void *ctx, swr_cookie c, swr_cookie image, swr_rect r, swr_radii k) {
    Canvas *cv = C(ctx, c);
    if (!cv || !sane(r)) return;
    auto it = I(ctx).images.find(image);
    if (it == I(ctx).images.end()) return;
    cv->c->save();
    cv->c->clipRRect(rrect(r, k), true);
    cv->c->drawImageRect(it->second, skr(r), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
    cv->c->restore();
}

void cbShadow(void *ctx, swr_cookie c, swr_rect r, swr_radii k, float elevation) {
    Canvas *cv = C(ctx, c);
    if (!cv || !sane(r) || !(elevation > 0)) return;
    const float e = std::min(elevation, 48.f);
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(SkColorSetARGB(uint8_t(std::min(90.f, 30.f + e * 3.f)), 0, 0, 0));
    p.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 1.f + e * 0.7f));
    swr_rect moved = r;
    moved.y += e * 0.4f;
    cv->c->drawRRect(rrect(moved, k), p);
}

// No live blur inside a canvas yet: the theme's glass tint (what the islands look like over blur).
void cbGlass(void *ctx, swr_cookie c, swr_rect r, swr_radii k) {
    Canvas *cv = C(ctx, c);
    if (!cv || !sane(r)) return;
    const kit::Palette P = kit::Palette::from(I(ctx).theme());
    SkPaint p;
    p.setAntiAlias(true);
    const ui::Rgba g = ui::alpha(P.surfaceContainer, 0.72f);
    p.setColor(SkColor(argb(g)));
    cv->c->drawRRect(rrect(r, k), p);
}

swr_extent cbMeasureText(void *ctx, swr_str s, const swr_text_style *style) {
    Owner &inst = I(ctx);
    if (!s.ptr || s.len == 0) return {0, 0};
    const kit::Font f = fontOf(*style);
    ui::Gpu *gpu = inst.painting ? &inst.painting->ui->gpu() : inst.gpu();
    if (!gpu) return {f.size * 0.55f * float(s.len), f.size * 1.3f};
    // As kit::text draws it: whole-pixel advances here would be neither its width nor, the shaped text
    // being kept, its spacing.
    SkFont font = kit::skFont(*gpu, f, false);
    SkFontMetrics fm;
    font.getMetrics(&fm);
    const float lh = std::ceil(fm.fDescent - fm.fAscent);
    const std::string text = str(s);
    if (inst.painting && style->has_max_width && style->max_width > 0) {
        const auto lines = kit::wrap(*inst.painting->ui, text, f, style->max_width, style->max_lines ? int(style->max_lines) : 1000);
        float w = 0;
        for (const auto &l : lines) w = std::max(w, gpu->shapeText(l, font).advance);
        return {w, lh * float(std::max<size_t>(1, lines.size()))};
    }
    const float w = gpu->shapeText(text, font).advance;
    if (style->has_max_width && style->max_width > 0 && w > style->max_width) {
        float n = std::ceil(w / style->max_width);
        if (style->max_lines) n = std::min(n, float(style->max_lines));
        return {style->max_width, lh * n};
    }
    return {w, lh};
}

// ---- images ----

swr_cookie keep(Owner &inst, sk_sp<SkImage> img, swr_out *err) {
    if (!img) {
        swr_out_str(err, S(std::string("not an image this host can read (PNG, JPEG, WebP, SVG; at most 4096 px a side)")));
        return 0;
    }
    if (inst.images.size() >= inst.maxImages()) {
        swr_out_str(err, S("too many images (" + std::to_string(inst.maxImages()) + ")"));
        return 0;
    }
    const swr_cookie id = inst.nextImage++;
    inst.images[id] = std::move(img);
    return id;
}

swr_cookie cbImageFromRgba(void *ctx, uint32_t w, uint32_t h, swr_bytes px, swr_out *err) {
    if (w == 0 || h == 0 || w > kMaxImageSide || h > kMaxImageSide || px.len != size_t(w) * h * 4) {
        swr_out_str(err, S(std::string("width * height * 4 bytes, at most 4096 px a side")));
        return 0;
    }
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::Make(int(w), int(h), kRGBA_8888_SkColorType, kUnpremul_SkAlphaType))) return 0;
    std::memcpy(bm.getPixels(), px.ptr, px.len);
    bm.setImmutable();
    return keep(I(ctx), bm.asImage(), err);
}

swr_cookie cbImageDecode(void *ctx, swr_bytes bytes, uint32_t *w, uint32_t *h, swr_out *err) {
    sk_sp<SkImage> img = decodeImage(bytes.ptr, bytes.len);
    if (img) *w = uint32_t(img->width()), *h = uint32_t(img->height());
    return keep(I(ctx), std::move(img), err);
}

void cbImageDrop(void *ctx, swr_cookie image) { I(ctx).images.erase(image); }

// ---- controls ----

Surface::Control &note(Canvas &cv, const std::string &id, Surface::Control::Kind kind) {
    Surface::Control &k = cv.surface->controls[id];
    k = {};
    k.kind = kind;
    return k;
}

void cbButton(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str label, swr_str icon, uint32_t emphasis) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Button);
    const kit::Box b = mapped(*cv, r);
    kit::PillSpec s;
    s.text = str(label);
    if (icon.ptr && plugins::validLocalId(str(icon))) s.icon = str(icon);
    s.variant = emphasis == SWR_EMPHASIS_TONAL ? kit::PillVariant::Tonal
                : emphasis == SWR_EMPHASIS_OUTLINED ? kit::PillVariant::Outlined
                : emphasis == SWR_EMPHASIS_TEXT ? kit::PillVariant::Text
                                                : kit::PillVariant::Filled;
    s.compact = b.h < 40;
    s.width = b.w;
    AtBase at(*cv);
    kit::pillButton(*cv->ui, cv->surface->prefix() + cid, b.x, b.y + (b.h - kit::pillHeight(s)) / 2, s);
}

void cbIconButton(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str icon) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Button);
    const kit::Box b = mapped(*cv, r);
    kit::IconButtonSpec s;
    s.icon = plugins::validLocalId(str(icon)) ? str(icon) : "help";
    s.size = std::max(16.f, std::min(b.w, b.h));
    AtBase at(*cv);
    kit::iconButton(*cv->ui, cv->surface->prefix() + cid, b.x + (b.w - s.size) / 2, b.y + (b.h - s.size) / 2, s);
}

void cbToggle(void *ctx, swr_cookie c, swr_str id, swr_rect r, int32_t on) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Toggle).on = on != 0;
    const kit::Box b = mapped(*cv, r);
    AtBase at(*cv);
    // The kit's switch is 52 x 32: at the rect's right, centred on its height.
    kit::toggleSwitch(*cv->ui, cv->surface->prefix() + cid, b.right() - 52, b.y + (b.h - 32) / 2, on != 0);
}

void cbSlider(void *ctx, swr_cookie c, swr_str id, swr_rect r, float v, float lo, float hi) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr || !sane(v) || !sane(lo) || !sane(hi) || !(hi > lo)) return;
    const std::string cid = str(id);
    Surface::Control &k = note(*cv, cid, Surface::Control::Slider);
    k.min = lo;
    k.max = hi;
    const kit::Box b = mapped(*cv, r);
    kit::ThinSliderSpec s;
    s.value = std::clamp((v - lo) / (hi - lo), 0.f, 1.f);
    AtBase at(*cv);
    kit::thinSlider(*cv->ui, cv->surface->prefix() + cid, b, s);
}

// A focus or select the plugin asked for this control (controls.focus/select), taken off the list.
bool takeFocusAsk(Canvas &cv, const std::string &id, Owner::FocusAsk *out) {
    auto &asks = cv.owner->focusAsks;
    for (auto it = asks.begin(); it != asks.end(); ++it)
        if (it->id == id) {
            if (out) *out = *it;
            asks.erase(it);
            return true;
        }
    return false;
}

void cbFocus(void *ctx, swr_str id, int32_t select, uint32_t start, uint32_t end) {
    if (!id.ptr || id.len > 64) return;
    auto &asks = I(ctx).focusAsks;
    if (asks.size() >= 16) asks.erase(asks.begin());  // never piles up for ids no paint draws
    asks.push_back({str(id), select != 0, start, end});
}

// Shared LineEdit setup for textField and searchField.
kit::LineEdit prepareLineEdit(Canvas &cv, const std::string &cid, swr_str text, bool &focused) {
    Surface &sf = *cv.surface;
    kit::LineEdit &e = sf.edits[cid];
    focused = sf.focusedField == cid;
    // While it has the keyboard the field is the host's; otherwise the plugin's text stands.
    if (!focused && e.text != str(text)) e.set(str(text), cv.ui->now());
    if (takeFocusAsk(cv, cid, nullptr)) {
        if (sf.focusedField != cid) {
            sf.focusedField = cid;
            sf.preedit.clear();
            sf.owner->keyboardChanged(sf);
        }
        focused = true;
    }
    if (focused && !sf.preedit.empty()) {
        kit::LineEdit shown = e;
        const size_t at = shown.all ? 0 : std::min(shown.cursor, shown.text.size());
        if (shown.all) shown.text.clear(), shown.all = false;
        shown.text.insert(at, sf.preedit);
        shown.cursor = at + (sf.preeditCursor < 0 ? sf.preedit.size() : std::min<size_t>(size_t(sf.preeditCursor), sf.preedit.size()));
        return shown;
    }
    return e;
}

// A field's drop region ("<id>/drop", apart from its press region), lit while a drag is over it.
void fieldTakesDrops(Canvas &cv, const std::string &cid, const kit::Box &b) {
    cv.ui->hit(cv.surface->prefix() + cid + "/drop", b, 0, kit::kDrop);
    if (cv.surface->dropId == cid) kit::rect(*cv.ui, b, cv.ui->shapeRadius(b.h), kit::transparent(), 2.f, cv.ui->pal().primary);
}

void cbTextField(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str text, swr_str placeholder) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Field).box = mapped(*cv, r);
    bool focused = false;
    const kit::LineEdit shown = prepareLineEdit(*cv, cid, text, focused);
    kit::TextFieldSpec s;
    s.placeholder = str(placeholder);
    s.focused = focused;
    const kit::Box b = mapped(*cv, r);
    AtBase at(*cv);
    kit::textField(*cv->ui, cv->surface->prefix() + cid, b, shown, s);
    fieldTakesDrops(*cv, cid, b);
}

void cbSearchField(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str text, swr_str placeholder) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::SearchField).box = mapped(*cv, r);
    bool focused = false;
    const kit::LineEdit shown = prepareLineEdit(*cv, cid, text, focused);
    kit::SearchSpec s;
    s.placeholder = str(placeholder);
    s.focused = focused;
    const kit::Box b = mapped(*cv, r);
    AtBase at(*cv);
    kit::searchField(*cv->ui, cv->surface->prefix() + cid, b, shown, s);
    fieldTakesDrops(*cv, cid, b);
}

void cbChip(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str label, swr_str icon, int32_t selected) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Button);
    kit::ChipSpec s;
    s.text = str(label);
    if (icon.ptr && plugins::validLocalId(str(icon))) s.icon = str(icon);
    s.checkable = true;
    s.selected = selected != 0;
    const kit::Box b = mapped(*cv, r);
    AtBase at(*cv);
    kit::chip(*cv->ui, cv->surface->prefix() + cid, b.x, b.y + (b.h - 32.f) * 0.5f, s);
}

void cbSegmented(void *ctx, swr_cookie c, swr_str id, swr_rect r, const swr_segment *options, size_t n_options, swr_str value) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr || (!options && n_options > 0)) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Segmented);
    std::vector<kit::Segment> opts;
    opts.reserve(n_options);
    for (size_t i = 0; i < n_options; ++i) {
        kit::Segment seg;
        seg.value = str(options[i].value);
        seg.label = str(options[i].label);
        if (options[i].icon.ptr && plugins::validLocalId(str(options[i].icon))) seg.icon = str(options[i].icon);
        opts.push_back(std::move(seg));
    }
    const kit::Box b = mapped(*cv, r);
    AtBase at(*cv);
    kit::segmented(*cv->ui, cv->surface->prefix() + cid, b.x, b.y + (b.h - 36.f) * 0.5f, opts, str(value));
}

void cbPlayButton(void *ctx, swr_cookie c, swr_str id, swr_rect r, int32_t playing, int32_t loading) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Button);
    kit::PlaySpec s;
    s.playing = playing != 0;
    s.loading = loading != 0;
    const kit::Box b = mapped(*cv, r);
    s.size = std::max(24.f, std::min(b.w, b.h));
    AtBase at(*cv);
    kit::playButton(*cv->ui, cv->surface->prefix() + cid, b.x + (b.w - s.size) * 0.5f, b.y + (b.h - s.size) * 0.5f, s);
}

void cbScrollBar(void *ctx, swr_cookie c, swr_str id, swr_rect r, float offset, float content, float viewport, int32_t horizontal) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr || !sane(offset) || !sane(content) || !sane(viewport)) return;
    const std::string cid = str(id);
    Surface::Control &k = note(*cv, cid, Surface::Control::ScrollBar);
    k.on = horizontal != 0;
    k.min = 0.f;
    k.max = std::max(0.f, content - viewport);
    const kit::Box b = mapped(*cv, r);
    AtBase at(*cv);
    kit::scrollBar(*cv->ui, cv->surface->prefix() + cid, b, {offset, content, viewport, horizontal != 0, true});
}

void cbMenuCard(void *ctx, swr_cookie c, swr_str id, swr_rect r) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const kit::Box b = mapped(*cv, r);
    AtBase at(*cv);
    kit::menuCard(*cv->ui, cv->surface->prefix() + str(id), b);
}

void cbMenuRow(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str label, swr_str icon, swr_str shortcut,
               int32_t checked, int32_t destructive) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Row);
    kit::MenuItem item;
    item.id = cv->surface->prefix() + cid;
    item.label = str(label);
    if (icon.ptr && plugins::validLocalId(str(icon))) item.icon = str(icon);
    if (shortcut.ptr) item.shortcut = str(shortcut);
    item.checked = checked != 0;
    item.destructive = destructive != 0;
    const kit::Box b = mapped(*cv, r);
    AtBase at(*cv);
    kit::menuRow(*cv->ui, b, item);
}

void cbListRow(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str title, swr_str subtitle, swr_str icon) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Row);
    kit::ListRowSpec s;
    s.text = str(title);
    if (subtitle.ptr) s.supportingText = str(subtitle);
    if (icon.ptr && plugins::validLocalId(str(icon))) s.icon = str(icon);
    const kit::Box b = mapped(*cv, r);
    AtBase at(*cv);
    kit::listRow(*cv->ui, cv->surface->prefix() + cid, b, s);
}

// A side pane's row: the theme's radius (the window radius, never past a third of the height:
// not a pill), selection filling from the click point and emptying the same way (kit centerFill).
void cbNavRow(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str title, swr_str icon, int32_t selected) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    note(*cv, cid, Surface::Control::Row);
    kit::ListRowSpec s;
    s.text = str(title);
    if (icon.ptr && plugins::validLocalId(str(icon))) s.icon = str(icon);
    s.checked = selected != 0;
    s.centerFill = true;
    const kit::Box b = mapped(*cv, r);
    s.radius = cv->ui->shapeRadius(b.h);
    AtBase at(*cv);
    kit::listRow(*cv->ui, cv->surface->prefix() + cid, b, s);
}

// ---- content controls (control_ex; ui/kit/media.hpp) ----

constexpr size_t kMaxDragText = 1u << 20;

sk_sp<SkImage> imageOf(void *ctx, swr_cookie image) {
    if (!image) return nullptr;
    auto it = I(ctx).images.find(image);
    return it == I(ctx).images.end() ? nullptr : it->second;
}

std::string icon(swr_str s, const char *dflt) {
    std::string n = str(s);
    return !n.empty() && plugins::validLocalId(n) ? n : std::string(dflt);
}

std::vector<kit::RowAction> rowActions(const swr_control_call &k) {
    std::vector<kit::RowAction> out;
    for (size_t i = 0; i < std::min<size_t>(k.n_items, 8); ++i) {
        const swr_control_item &it = k.items[i];
        if (!it.value.ptr || it.value.len == 0 || it.value.len > 64) continue;
        out.push_back({str(it.value), icon(it.icon, "help"), str(it.label), it.flag != 0});
    }
    return out;
}

kit::MediaRowSpec rowSpec(void *ctx, const swr_control_call &k) {
    kit::MediaRowSpec s;
    s.image = imageOf(ctx, k.image);
    s.placeholder = icon(k.icon, "image");
    s.artW = sane(k.a) ? std::clamp(k.a, 0.f, 512.f) : 0.f;
    s.artH = sane(k.b) ? std::clamp(k.b, 0.f, 512.f) : 0.f;
    s.title = str(k.title);
    s.meta = str(k.subtitle);
    s.body = str(k.body);
    s.bodyLines = sane(k.c) ? std::clamp(int(k.c), 0, 20) : 2;
    s.dimmed = k.flags & 1;
    s.selected = k.flags & 2;
    s.actions = rowActions(k);
    return s;
}

int32_t cbControlEx(void *ctx, const swr_control_call *call) {
    if (!call) return -1;
    const swr_control_call &k = *call;
    Canvas *cv = CP(ctx, k.canvas);
    if (!cv || !sane(k.r)) return -1;
    kit::Ui &ui = *cv->ui;
    const std::string cid = str(k.id);
    const bool hasId = !cid.empty() && cid.size() <= 128;
    const std::string kid = cv->surface->prefix() + cid;
    const kit::Box b = mapped(*cv, k.r);
    auto out = [&](float v) {
        if (k.value_out) *k.value_out = v;
    };
    switch (k.op) {
    case SWR_CONTROL_ART: {
        kit::ArtSpec s;
        s.image = imageOf(ctx, k.image);
        s.placeholder = icon(k.icon, "image");
        if (sane(k.a) && k.a >= 0) s.radius = k.a;
        s.round = k.flags & 1;
        AtBase at(*cv);
        kit::art(ui, b, s);
        return 0;
    }
    case SWR_CONTROL_MEDIA_TILE: {
        if (!hasId) return -1;
        note(*cv, cid, Surface::Control::Parts);
        kit::MediaTileSpec s;
        s.image = imageOf(ctx, k.image);
        s.title = str(k.title);
        s.subtitle = str(k.subtitle);
        s.placeholder = icon(k.icon, "image");
        s.aspect = sane(k.a) && k.a > 0 ? std::clamp(k.a, 0.2f, 4.f) : 1.5f;
        s.progress = sane(k.b) ? k.b : -1.f;
        s.round = k.flags & 1;
        s.menu = k.flags & 2;
        s.loading = k.flags & 4;
        s.enabled = !(k.flags & 8);
        s.selected = k.flags & 16;
        for (size_t i = 0; i < std::min<size_t>(k.n_items, 4); ++i) s.badges.push_back({icon(k.items[i].icon, "circle"), k.items[i].flag != 0});
        AtBase at(*cv);
        kit::mediaTile(ui, kid, b, s);
        return 0;
    }
    case SWR_CONTROL_TILE_HEIGHT:
        out(kit::mediaTileHeight(ui, std::max(0.f, k.r.w), sane(k.a) && k.a > 0 ? std::clamp(k.a, 0.2f, 4.f) : 1.5f));
        return 0;
    case SWR_CONTROL_SHELF_HEADER: {
        if (!hasId) return -1;
        note(*cv, cid, Surface::Control::Parts);
        kit::ShelfHeaderSpec s;
        s.title = str(k.title);
        s.subtitle = str(k.subtitle);
        if (k.extra.ptr) s.action = str(k.extra);
        s.paging = k.flags & 1;
        s.canBack = k.flags & 2;
        s.canForward = k.flags & 4;
        AtBase at(*cv);
        kit::shelfHeader(ui, kid, b, s);
        return 0;
    }
    case SWR_CONTROL_HERO: {
        if (!hasId) return -1;
        note(*cv, cid, Surface::Control::Parts);
        kit::HeroSpec s;
        s.image = imageOf(ctx, k.image);
        s.title = str(k.title);
        s.meta = str(k.subtitle);
        s.body = str(k.body);
        s.eyebrow = str(k.extra);
        for (size_t i = 0; i < std::min<size_t>(k.n_items, 4); ++i) {
            const swr_control_item &it = k.items[i];
            if (!it.value.ptr || it.value.len == 0 || it.value.len > 64) continue;
            s.actions.push_back({str(it.value), str(it.label), it.icon.ptr ? icon(it.icon, "") : std::string()});
        }
        AtBase at(*cv);
        kit::heroBanner(ui, kid, b, s);
        return 0;
    }
    case SWR_CONTROL_BACKDROP: {
        AtBase at(*cv);
        kit::backdrop(ui, b, imageOf(ctx, k.image), sane(k.a) ? std::clamp(k.a, 0.f, 1.f) : 0.55f);
        return 0;
    }
    case SWR_CONTROL_RATING: {
        if (!hasId) return -1;
        if (k.flags & 1) note(*cv, cid, Surface::Control::Rating).box = {b.x, b.y, kit::ratingWidth(b.h), b.h};
        kit::RatingSpec s;
        s.value = sane(k.a) ? k.a : 0.f;
        s.editable = k.flags & 1;
        AtBase at(*cv);
        kit::rating(ui, kid, b, s);
        return 0;
    }
    case SWR_CONTROL_PROGRESS: {
        AtBase at(*cv);
        kit::progressBar(ui, b, {sane(k.a) ? k.a : 0.f});
        return 0;
    }
    case SWR_CONTROL_MEDIA_ROW: {
        if (!hasId) return -1;
        note(*cv, cid, Surface::Control::Parts);
        const kit::MediaRowSpec s = rowSpec(ctx, k);
        AtBase at(*cv);
        kit::mediaRow(ui, kid, b, s);
        return 0;
    }
    case SWR_CONTROL_ROW_HEIGHT:
        out(kit::mediaRowHeight(ui, std::max(0.f, k.r.w), rowSpec(ctx, k)));
        return 0;
    case SWR_CONTROL_DISCLOSURE: {
        if (!hasId) return -1;
        note(*cv, cid, Surface::Control::Parts);
        kit::DisclosureSpec s;
        s.title = str(k.title);
        s.subtitle = str(k.subtitle);
        s.expanded = k.flags & 1;
        s.progress = sane(k.a) ? k.a : -1.f;
        s.actions = rowActions(k);
        AtBase at(*cv);
        kit::disclosure(ui, kid, b, s);
        return 0;
    }
    case SWR_CONTROL_PAGE_STATE: {
        if (!hasId) return -1;
        note(*cv, cid, Surface::Control::Parts);
        kit::PageStateSpec s;
        s.loading = k.flags & 1;
        s.icon = icon(k.icon, "info");
        s.title = str(k.title);
        s.message = str(k.subtitle);
        if (k.extra.ptr) s.action = str(k.extra);
        AtBase at(*cv);
        kit::pageState(ui, kid, b, s);
        return 0;
    }
    case SWR_CONTROL_SKELETON: {
        AtBase at(*cv);
        kit::skeleton(ui, b, sane(k.a) && k.a >= 0 ? k.a : kit::radiusMd);
        return 0;
    }
    case SWR_CONTROL_CARD: {
        AtBase at(*cv);
        kit::card(ui, b);
        return 0;
    }
    case SWR_CONTROL_ICON_BUTTON: {
        if (!hasId) return -1;
        note(*cv, cid, Surface::Control::Button);
        kit::IconButtonSpec s;
        s.icon = icon(k.icon, "help");
        const uint32_t look = k.flags & 3;
        s.variant = look == SWR_EMPHASIS_FILLED ? kit::Variant::Filled
                    : look == SWR_EMPHASIS_TONAL ? kit::Variant::Tonal
                    : look == SWR_EMPHASIS_OUTLINED ? kit::Variant::Outlined
                                                    : kit::Variant::Standard;
        s.checkable = true;
        s.checked = k.flags & 16;
        s.size = std::max(16.f, std::min(b.w, b.h));
        s.radius = ui.shapeRadius(s.size);
        s.tip = str(k.title);
        AtBase at(*cv);
        kit::iconButton(ui, kid, b.x + (b.w - s.size) / 2, b.y + (b.h - s.size) / 2, s);
        return 0;
    }
    case SWR_CONTROL_EASE: {
        if (!hasId || !sane(k.a)) return -1;
        const std::string key = kid + "#ease";
        static const char *const curves[] = {"standard", "quick", "emphasized", "fade"};
        if (k.flags == 4) {
            ui.snap(key, k.a);
            out(ui.ease(key, k.a));
        } else {
            out(ui.ease(key, k.a, curves[std::min<uint32_t>(k.flags, 3)], true));
        }
        return 0;
    }
    case SWR_CONTROL_CHIP_WIDTH: {
        kit::ChipSpec s;
        s.text = str(k.title);
        if (k.icon.ptr && k.icon.len) s.icon = icon(k.icon, "");
        s.checkable = true;
        s.selected = k.flags & 1;
        out(kit::chipWidth(ui, s));
        return 0;
    }
    case SWR_CONTROL_SEGMENTED_WIDTH: {
        std::vector<kit::Segment> opts;
        for (size_t i = 0; i < std::min<size_t>(k.n_items, 32); ++i) {
            kit::Segment seg;
            seg.value = str(k.items[i].value);
            seg.label = str(k.items[i].label);
            if (k.items[i].icon.ptr && k.items[i].icon.len) seg.icon = icon(k.items[i].icon, "");
            opts.push_back(std::move(seg));
        }
        out(kit::segmentedWidth(ui, opts));
        return 0;
    }
    case SWR_CONTROL_SEEK_SLIDER: {
        if (!hasId) return -1;
        const float dur = sane(k.b) && k.b > 0.f ? k.b : 0.f;
        const float pos = sane(k.a) && dur > 0.f ? std::clamp(k.a, 0.f, dur) : 0.f;
        Surface::Control &ctl = note(*cv, cid, Surface::Control::Slider);
        ctl.min = 0.f;
        ctl.max = dur > 0.f ? dur : 1.f;
        kit::ThinSliderSpec s;
        s.enabled = dur > 0.f;
        s.value = dur > 0.f ? pos / dur : 0.f;
        if (dur > 0.f) {
            const float ptr = kit::thinSliderPointer(ui, kid, b);
            s.tipText = kit::clockSpan(double(ptr) * double(dur));
        }
        AtBase at(*cv);
        kit::thinSlider(ui, kid, b, s);
        return 0;
    }
    case SWR_CONTROL_TOAST: {
        const std::string msg = str(k.title);
        if (msg.empty() || b.w <= 0.f || b.h <= 0.f) return 0;
        const kit::Palette &P = ui.pal();
        const auto bg = (k.flags == 2) ? P.errorContainer : (k.flags == 1) ? P.secondaryContainer : P.inverseSurface;
        const auto fg = (k.flags == 2) ? P.colorOnErrorContainer : (k.flags == 1) ? P.colorOnSecondaryContainer : P.inverseOnSurface;
        const std::string ic = k.icon.ptr && k.icon.len ? icon(k.icon, "") : std::string();
        const kit::Font font = kit::type::bodyMedium;
        const float maxW = std::min(b.w - 32.f, 520.f);
        if (maxW < 80.f) return 0;
        const float iconPad = ic.empty() ? 0.f : 26.f;
        const float tw = kit::textWidth(ui, msg, font);
        const float pillW = std::clamp(tw + iconPad + 32.f, 120.f, maxW);
        const float pillH = 40.f;
        const kit::Box box{b.cx() - pillW / 2.f, b.bottom() - pillH - 16.f, pillW, pillH};
        const float rad = ui.shapeRadius(pillH);
        AtBase at(*cv);
        kit::rect(ui, box, rad, bg, P.dark ? 0.f : 1.f, kit::fade(P.outlineVariant, 0.5f));
        float tx = box.x + 16.f;
        if (!ic.empty()) {
            kit::glyph(ui, ic, tx + 9.f, box.cy(), 18.f, fg);
            tx += iconPad;
        }
        kit::label(ui, msg, {tx, box.y, std::max(0.f, box.right() - 16.f - tx), box.h}, font, fg);
        return 0;
    }
    case SWR_CONTROL_DRAG_TEXT: {
        if (!hasId || k.body.len > kMaxDragText) return -1;
        note(*cv, cid, Surface::Control::DragText).text = str(k.body);
        AtBase at(*cv);
        ui.hit(kid, b, 0, kit::kDrag | kit::kNoHover);
        return 0;
    }
    case SWR_CONTROL_DROP_TEXT: {
        if (!hasId) return -1;
        note(*cv, cid, Surface::Control::DropText);
        AtBase at(*cv);
        ui.hit(kid, b, 0, kit::kDrop);
        out(cv->surface->dropId == cid ? 1.f : 0.f);
        return 0;
    }
    case SWR_CONTROL_REGION: {
        if (!hasId || !ui.access()) return hasId ? 0 : -1;  // nobody asks: the plugin's drawing is all there is to it
        static constexpr kit::Role kRoles[] = {kit::Role::Button, kit::Role::Link, kit::Role::ListItem, kit::Role::Tab,
                                               kit::Role::Toggle, kit::Role::MenuItem, kit::Role::Heading};
        const uint32_t kind = k.flags & 0xff;
        if (kind >= std::size(kRoles)) return -1;
        kit::Access a;
        a.role = kRoles[kind];
        a.name = str(k.title);
        a.description = str(k.subtitle);
        const bool on = k.flags & SWR_REGION_SELECTED, enabled = !(k.flags & SWR_REGION_DISABLED);
        a.states = kit::accIf(!enabled, kit::kAccDisabled) | kit::accIf(k.flags & SWR_REGION_OPENS_MENU, kit::kAccPopup);
        if (a.role == kit::Role::Toggle) a.states |= kit::kAccCheckable | kit::accIf(on, kit::kAccChecked);
        else if (on) a.states |= kit::kAccSelectable | kit::kAccSelected;
        if (k.flags & SWR_REGION_HAS_MENU) a.actions |= kit::kAccMenu;
        AtBase at(*cv);
        if (enabled && a.role != kit::Role::Heading) {
            note(*cv, cid, Surface::Control::Region).box = b;
            // Its press and release reach the plugin as the surface's own do
            ui.hit(kid, b, 0, kit::kClick | kit::kDrag | kit::kRightClick | kit::kNoHover);
        }
        ui.describe(kid, b, std::move(a));
        return 0;
    }
    case SWR_CONTROL_GROUP: {
        if (!hasId || cv->groups.size() >= 16) return -1;
        static constexpr kit::Role kRoles[] = {kit::Role::Panel, kit::Role::ToolBar, kit::Role::List, kit::Role::Menu, kit::Role::Dialog};
        if (k.flags >= std::size(kRoles)) return -1;
        const kit::Role role = kRoles[k.flags];
        const std::string key = "app/" + cid;
        cv->groups.push_back(std::make_unique<kit::Ui::Group>(ui, key.c_str(), role, str(k.title)));
        if (role == kit::Role::Menu || role == kit::Role::Dialog) cv->surface->scope = key, cv->surface->scopeIsMenu = role == kit::Role::Menu;
        return 0;
    }
    case SWR_CONTROL_GROUP_END:
        if (cv->groups.empty()) return -1;
        cv->groups.pop_back();
        return 0;
    case SWR_CONTROL_NAME:
        if (!hasId) return -1;
        ui.call(kid, str(k.title), str(k.subtitle));
        return 0;
    case SWR_CONTROL_TEXT_INPUT:
        cv->surface->ownField = {true, (k.flags & 1) != 0, b};
        return 0;
    default:
        return -1;
    }
}

swr_status tell(Surface &s, const std::string &id, const swr_control_value &v) {
    Owner &o = *s.owner;
    return o.call("control", [&] { return swr_obj_control(o.p, s.obj, S(id), &v); });
}
void cbSurfaceBeginMove(void *ctx, swr_cookie s) {
    if (Surface *sf = I(ctx).surface(s)) I(ctx).moveWanted(*sf);
}

// A multi-line editor the host keeps: the plugin's text replaces it only when the plugin changes it.
void cbTextArea(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str text, swr_str placeholder) {
    Canvas *cv = CP(ctx, c);
    if (!cv || !sane(r) || !id.ptr) return;
    const std::string cid = str(id);
    Surface &sf = *cv->surface;
    const kit::Box b = mapped(*cv, r);
    note(*cv, cid, Surface::Control::Area).box = b;
    kit::TextArea &a = sf.areas[cid];
    std::string &seen = sf.areaText[cid];
    std::string t = str(text);
    if (t.size() > (4u << 20)) t.resize(4u << 20);
    if (t != seen) {
        if (a.text() != t) a.setText(t, std::min(a.cursor(), t.size()));  // a new page, a reset
        seen = std::move(t);
    }
    while (true) {
        Owner::FocusAsk ask;
        if (!takeFocusAsk(*cv, cid, &ask)) break;
        if (ask.select) {
            const size_t n = a.text().size();
            size_t from = std::min<size_t>(ask.start, n), to = std::min<size_t>(std::max(ask.start, ask.end), n);
            while (from > 0 && (static_cast<unsigned char>(a.text()[from]) & 0xC0) == 0x80) --from;  // on characters
            while (to < n && (static_cast<unsigned char>(a.text()[to]) & 0xC0) == 0x80) ++to;
            a.select(from, to);
            a.reveal(true);
        } else if (sf.focusedField != cid) {
            sf.focusedField = cid;
            sf.preedit.clear();
            sf.owner->keyboardChanged(sf);
        }
    }
    kit::TextAreaSpec s;
    s.placeholder = str(placeholder);
    s.focused = sf.focusedField == cid;
    s.persistentSelection = true;  // a find's match shows while the find field types
    a.setPreedit(s.focused ? sf.preedit : std::string(), sf.preeditCursor);
    AtBase at(*cv);
    // The wheel first, then presses and drags (the caret, the selection) over the same box.
    cv->ui->hit(sf.prefix() + cid + "/wheel", b, 0, kit::kWheel);
    cv->ui->hit(sf.prefix() + cid, b, 0, kit::kDrag | kit::kNoHover | kit::kDrop);
    a.draw(*cv->ui, b, s);
}

}  // namespace

// ---- background decoding ----

Decoder::Decoder() {
    fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    const unsigned n = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 2u);
    for (unsigned i = 0; i < n; ++i) workers_.emplace_back([this] { work(); });
}

Decoder::~Decoder() {
    {
        std::lock_guard<std::mutex> l(mu_);
        stop_ = true;
        jobs_.clear();
    }
    cv_.notify_all();
    for (std::thread &t : workers_) t.join();
    if (fd_ >= 0) close(fd_);
}

uint32_t Decoder::submit(std::vector<uint8_t> bytes, uint32_t maxSide) {
    std::lock_guard<std::mutex> l(mu_);
    const uint32_t t = next_++;
    jobs_.push_back({t, std::move(bytes), maxSide});
    cv_.notify_one();
    return t;
}

void Decoder::work() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait(l, [this] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        sk_sp<SkImage> img = decodeImage(job.bytes.data(), job.bytes.size());
        if (img && job.maxSide > 0 && uint32_t(std::max(img->width(), img->height())) > job.maxSide) {
            const float k = float(job.maxSide) / float(std::max(img->width(), img->height()));
            const SkImageInfo info = img->imageInfo().makeWH(std::max(1, int(std::lround(img->width() * k))),
                                                             std::max(1, int(std::lround(img->height() * k))));
            SkBitmap bm;
            if (bm.tryAllocPixels(info) && img->scalePixels(bm.pixmap(), SkSamplingOptions(SkCubicResampler::Mitchell()))) {
                bm.setImmutable();
                img = bm.asImage();
            }
        }
        {
            std::lock_guard<std::mutex> l(mu_);
            if (stop_) return;
            finished_.push_back({job.ticket, img != nullptr});
            if (img) {
                done_[job.ticket] = std::move(img);
                while (done_.size() > kMaxDone) done_.erase(done_.begin());
            }
        }
        const uint64_t one = 1;
        [[maybe_unused]] const ssize_t w = write(fd_, &one, sizeof(one));
    }
}

std::vector<std::pair<uint32_t, bool>> Decoder::finished() {
    uint64_t n;
    while (read(fd_, &n, sizeof(n)) > 0) {
    }
    std::lock_guard<std::mutex> l(mu_);
    return std::exchange(finished_, {});
}

sk_sp<SkImage> Decoder::take(uint32_t ticket) {
    std::lock_guard<std::mutex> l(mu_);
    auto it = done_.find(ticket);
    if (it == done_.end()) return nullptr;
    sk_sp<SkImage> img = std::move(it->second);
    done_.erase(it);
    return img;
}

uint32_t nextSurfaceSerial() {
    static uint32_t n = 1;
    return n++;
}

// ---- an input method (text-input-v3) ----

namespace {
void areaEdited(Surface &s, const std::string &id);  // below, with the area's callbacks

// A byte offset moved back onto a character's start.
size_t onChar(const std::string &t, size_t i) {
    i = std::min(i, t.size());
    while (i > 0 && i < t.size() && (static_cast<unsigned char>(t[i]) & 0xC0) == 0x80) --i;
    return i;
}

// ---- the extended draw API (swr_draw_call) ----

int32_t fail(swr_out *err, const std::string &why) {
    swr_out_str(err, S(why));
    return -1;
}

SkBlendMode blendOf(uint32_t b) {
    switch (b) {
    case SWR_BLEND_MULTIPLY: return SkBlendMode::kMultiply;
    case SWR_BLEND_SCREEN: return SkBlendMode::kScreen;
    case SWR_BLEND_OVERLAY: return SkBlendMode::kOverlay;
    case SWR_BLEND_DARKEN: return SkBlendMode::kDarken;
    case SWR_BLEND_LIGHTEN: return SkBlendMode::kLighten;
    case SWR_BLEND_PLUS: return SkBlendMode::kPlus;
    case SWR_BLEND_SOURCE: return SkBlendMode::kSrc;
    case SWR_BLEND_CLEAR: return SkBlendMode::kClear;
    case SWR_BLEND_DEST_IN: return SkBlendMode::kDstIn;
    case SWR_BLEND_DEST_OUT: return SkBlendMode::kDstOut;
    case SWR_BLEND_SOURCE_IN: return SkBlendMode::kSrcIn;
    case SWR_BLEND_SOURCE_ATOP: return SkBlendMode::kSrcATop;
    default: return SkBlendMode::kSrcOver;
    }
}

SkSamplingOptions samplingOf(uint32_t m) {
    if (m == SWR_SAMPLING_NEAREST) return SkSamplingOptions(SkFilterMode::kNearest);
    if (m == SWR_SAMPLING_SMOOTH) return SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear);
    return SkSamplingOptions(SkFilterMode::kLinear);
}

bool buildPath(const swr_path_cmd *cmds, size_t n, SkPath &out) {
    if (!cmds || n == 0 || n > 65536) return false;
    SkPathBuilder b;
    for (size_t i = 0; i < n; ++i) {
        const swr_path_cmd &k = cmds[i];
        for (const auto &pt : k.p)
            if (!sane(pt.x) || !sane(pt.y)) return false;
        switch (k.verb) {
        case SWR_PATH_MOVE: b.moveTo(k.p[0].x, k.p[0].y); break;
        case SWR_PATH_LINE: b.lineTo(k.p[0].x, k.p[0].y); break;
        case SWR_PATH_QUAD: b.quadTo(k.p[0].x, k.p[0].y, k.p[1].x, k.p[1].y); break;
        case SWR_PATH_CUBIC: b.cubicTo(k.p[0].x, k.p[0].y, k.p[1].x, k.p[1].y, k.p[2].x, k.p[2].y); break;
        case SWR_PATH_CLOSE: b.close(); break;
        default: break;
        }
    }
    out = b.detach();
    return true;
}

// A pen as an SkPaint; false for nonsense.
bool penPaint(const swr_pen *pen, SkPaint &sp, const std::function<swr_color(swr_color)> &tn) {
    if (!pen) return false;
    sp.setAntiAlias(pen->antialias != 0);
    sp.setBlendMode(blendOf(pen->blend));
    if (pen->kind == 0) {
        sp.setColor(sk(tn(pen->color)));
    } else {
        if (!pen->stops || pen->n_stops == 0 || pen->n_stops > 64) return false;
        std::vector<SkColor4f> cols;
        std::vector<float> pos;
        for (size_t i = 0; i < pen->n_stops; ++i) {
            cols.push_back(SkColor4f::FromColor(sk(tn(pen->stops[i].color))));
            pos.push_back(std::clamp(pen->stops[i].offset, 0.f, 1.f));
        }
        if (cols.size() == 1) cols.push_back(cols[0]), pos.push_back(1.f);
        const SkGradient g(SkGradient::Colors(cols, pos, SkTileMode::kClamp), {});
        if (pen->kind == 1) {
            if (!sane(pen->a.x) || !sane(pen->a.y) || !sane(pen->b.x) || !sane(pen->b.y)) return false;
            const SkPoint pts[2] = {{pen->a.x, pen->a.y}, {pen->b.x, pen->b.y}};
            sp.setShader(SkShaders::LinearGradient(pts, g));
        } else {
            if (!sane(pen->a.x) || !sane(pen->a.y) || !(pen->radius > 0) || !sane(pen->radius)) return false;
            sp.setShader(SkShaders::RadialGradient({pen->a.x, pen->a.y}, pen->radius, g));
        }
        sp.setColor(SK_ColorBLACK);
        sp.setDither(true);  // no bands where it falls slowly
    }
    if (pen->stroke_width > 0) {
        if (!sane(pen->stroke_width)) return false;
        sp.setStyle(SkPaint::kStroke_Style);
        sp.setStrokeWidth(std::min(pen->stroke_width, 4096.f));
        sp.setStrokeCap(pen->cap == 1 ? SkPaint::kRound_Cap : pen->cap == 2 ? SkPaint::kSquare_Cap : SkPaint::kButt_Cap);
        sp.setStrokeJoin(pen->join == 1 ? SkPaint::kRound_Join : pen->join == 2 ? SkPaint::kBevel_Join : SkPaint::kMiter_Join);
        if (pen->dash && pen->n_dash >= 2 && pen->n_dash <= 16 && pen->n_dash % 2 == 0) {
            std::vector<float> iv(pen->dash, pen->dash + pen->n_dash);
            bool ok = true;
            for (float v : iv) ok = ok && sane(v) && v >= 0;
            if (ok) sp.setPathEffect(SkDashPathEffect::Make(iv, sane(pen->dash_offset) ? pen->dash_offset : 0));
        }
    }
    return true;
}

sk_sp<SkImageFilter> effectsOf(const swr_effect *fx, size_t n, const std::function<swr_color(swr_color)> &tn) {
    sk_sp<SkImageFilter> f;
    for (size_t i = 0; i < n && i < 16; ++i) {
        const swr_effect &e = fx[i];
        switch (e.kind) {
        case 0:
            if (sane(e.a) && sane(e.b) && (e.a > 0 || e.b > 0))
                f = SkImageFilters::Blur(std::clamp(e.a, 0.f, 512.f), std::clamp(e.b, 0.f, 512.f), SkTileMode::kDecal, f);
            break;
        case 1:
            if (sane(e.a) && sane(e.b) && sane(e.c) && e.c >= 0) {
                const float s = std::min(e.c, 512.f);
                f = SkImageFilters::DropShadow(e.a, e.b, s, s, SkColor4f::FromColor(sk(tn(e.color))), nullptr, f);
            }
            break;
        case 2:
            if (e.matrix) {
                float m[20];
                bool ok = true;
                for (int k = 0; k < 20; ++k) ok = ok && std::isfinite(m[k] = e.matrix[k]);
                if (ok) f = SkImageFilters::ColorFilter(SkColorFilters::Matrix(m, SkColorFilters::Clamp::kYes), f);
            }
            break;
        case 3:
            if (sane(e.a) && e.a >= 1) {
                const float steps = std::clamp(e.a, 1.f, 255.f);
                uint8_t table[256];
                for (int v = 0; v < 256; ++v)
                    table[v] = uint8_t(std::clamp(std::floor(float(v) / 255.f * steps + 0.5f) / steps * 255.f, 0.f, 255.f) + 0.5f);
                f = SkImageFilters::ColorFilter(SkColorFilters::Table(table), f);
            }
            break;
        case 4:
            if (sane(e.a) && e.a > 0) {
                const float a = std::min(e.a, 8.f);
                const float k[9] = {0, -a / 2, 0, -a / 2, 1 + 2 * a, -a / 2, 0, -a / 2, 0};
                f = SkImageFilters::MatrixConvolution({3, 3}, k, 1.f, 0.f, {1, 1}, SkTileMode::kClamp, false, f);
            }
            break;
        case 5:
            if (sane(e.a) && e.a > 1) {
                const float c = std::min(e.a, 1024.f);
                const SkSamplingOptions nearest(SkFilterMode::kNearest);
                f = SkImageFilters::MatrixTransform(SkMatrix::Scale(1 / c, 1 / c), nearest, f);
                f = SkImageFilters::MatrixTransform(SkMatrix::Scale(c, c), nearest, f);
            }
            break;
        default: break;
        }
    }
    return f;
}

ui::Gpu *gpuFor(void *ctx, Canvas *cv) {
    if (cv && cv->ui) return &cv->ui->gpu();
    if (I(ctx).painting && I(ctx).painting->ui) return &I(ctx).painting->ui->gpu();
    return I(ctx).gpu();
}

bool fontOfCall(void *ctx, Canvas *cv, const swr_font *f, SkFont &out, ui::Gpu *&gpu) {
    if (!f || !sane(f->size) || f->size <= 0) return false;
    gpu = gpuFor(ctx, cv);
    if (!gpu) return false;
    const int weight = std::clamp(int(f->weight ? f->weight : 400), 100, 1000);
    const int width = std::clamp(int(f->width ? f->width : 5), 1, 9);
    const std::string family = str(f->family);
    if (family.size() > 128) return false;
    sk_sp<SkTypeface> face = gpu->face(family, SkFontStyle(weight, width, f->italic ? SkFontStyle::kItalic_Slant : SkFontStyle::kUpright_Slant));
    out = SkFont(face, std::min(f->size, 4096.f));
    out.setSubpixel(true);
    out.setEdging(SkFont::Edging::kAntiAlias);
    return true;
}

int32_t cbDrawEx(void *ctx, const swr_draw_call *k, swr_out *out, swr_out *err) {
    if (!k) return fail(err, "no call");
    Owner &inst = I(ctx);
    const auto tn = [&](swr_color col) { return tone(ctx, k->canvas, col); };
    switch (k->op) {
    case SWR_DRAW_ROTATE: {
        Canvas *cv = C(ctx, k->canvas);
        if (cv && sane(k->a)) cv->c->rotate(k->a);
        return 0;
    }
    case SWR_DRAW_CLIP_PATH: {
        Canvas *cv = C(ctx, k->canvas);
        SkPath path;
        if (cv && buildPath(k->cmds, k->n_cmds, path)) cv->c->clipPath(path, true);
        return 0;
    }
    case SWR_DRAW_LAYER: {
        Canvas *cv = C(ctx, k->canvas);
        if (!cv || cv->stack.size() >= 64) return 0;
        SkPaint p;
        p.setAlphaf(std::clamp(std::isfinite(k->a) ? k->a : 1.f, 0.f, 1.f));
        p.setBlendMode(blendOf(k->mode));
        if (k->effects && k->n_effects) p.setImageFilter(effectsOf(k->effects, k->n_effects, tn));
        SkRect bounds;
        const bool hasBounds = k->has_r1 && sane(k->r1);
        if (hasBounds) bounds = skr(k->r1);
        cv->c->saveLayer(SkCanvas::SaveLayerRec(hasBounds ? &bounds : nullptr, &p));
        cv->stack.push_back(1);
        return 0;
    }
    case SWR_DRAW_PATH: {
        Canvas *cv = C(ctx, k->canvas);
        SkPath path;
        SkPaint p;
        if (cv && buildPath(k->cmds, k->n_cmds, path) && penPaint(k->pen, p, tn)) cv->c->drawPath(path, p);
        return 0;
    }
    case SWR_DRAW_IMAGE: {
        Canvas *cv = C(ctx, k->canvas);
        if (!cv || !sane(k->r1) || !sane(k->r2)) return 0;
        auto it = inst.images.find(k->image);
        if (it == inst.images.end()) return 0;
        // No edge antialiasing: tiles drawn side by side meet without seams (a smooth outer edge
        // comes from clip-path). The fast constraint lets sampling read just past `src`: tiles
        // carry a pixel of their neighbours (an apron) so they blend across the join.
        SkPaint p;
        p.setAntiAlias(false);
        p.setAlphaf(std::clamp(std::isfinite(k->a) ? k->a : 1.f, 0.f, 1.f));
        cv->c->drawImageRect(it->second, skr(k->r1), skr(k->r2), samplingOf(k->mode), &p, SkCanvas::kFast_SrcRectConstraint);
        return 0;
    }
    case SWR_DRAW_MESH: {
        Canvas *cv = C(ctx, k->canvas);
        if (!cv || !k->vertices || !k->indices) return 0;
        sk_sp<SkImage> img;
        if (k->image) {
            auto it = inst.images.find(k->image);
            if (it == inst.images.end()) return 0;
            img = it->second;
        }
        drawMesh(cv->c, k->vertices, k->n_vertices, k->indices, k->n_indices, img, k->a, k->mode, k->w, tn);
        return 0;
    }
    case SWR_DRAW_RUN: {
        Canvas *cv = C(ctx, k->canvas);
        if (!cv || !k->text.ptr || k->text.len == 0 || k->text.len > 16384 || !sane(k->r1.x) || !sane(k->r1.y)) return 0;
        SkFont font;
        ui::Gpu *gpu = nullptr;
        SkPaint p;
        if (!fontOfCall(ctx, cv, k->font, font, gpu) || !penPaint(k->pen, p, tn)) return 0;
        const ui::Gpu::ShapedText t = gpu->shapeText(str(k->text), font);
        if (t.blob) cv->c->drawTextBlob(t.blob, k->r1.x, k->r1.y, p);
        return 0;
    }
    case SWR_DRAW_FONT_METRICS: {
        SkFont font;
        ui::Gpu *gpu = nullptr;
        if (!k->metrics_out || !fontOfCall(ctx, nullptr, k->font, font, gpu)) return fail(err, "no fonts here");
        SkFontMetrics fm;
        font.getMetrics(&fm);
        k->metrics_out[0] = -fm.fAscent;
        k->metrics_out[1] = fm.fDescent;
        k->metrics_out[2] = fm.fDescent - fm.fAscent + fm.fLeading;
        return 0;
    }
    case SWR_DRAW_MEASURE_RUN: {
        SkFont font;
        ui::Gpu *gpu = nullptr;
        if (!k->text.ptr || k->text.len > 16384 || !fontOfCall(ctx, nullptr, k->font, font, gpu)) return fail(err, "no fonts here");
        const std::vector<float> stops = gpu->caretStops(str(k->text), font);
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(stops.data()), stops.size() * sizeof(float)});
        return 0;
    }
    case SWR_DRAW_HAS_FONT: {
        ui::Gpu *gpu = gpuFor(ctx, nullptr);
        const std::string family = str(k->text);
        return gpu && family.size() <= 128 && gpu->hasFamily(family) ? 1 : 0;
    }
    case SWR_DRAW_RASTER_NEW: {
        if (!k->cookie_out) return fail(err, "no cookie");
        if (k->w == 0 || k->h == 0 || k->w > kMaxRasterSide || k->h > kMaxRasterSide)
            return fail(err, "1 to 8192 px a side");
        uint64_t used = 0;
        for (const auto &[id, r] : inst.rasters) used += uint64_t(r->canvas.w) * uint64_t(r->canvas.h);
        if (inst.rasters.size() >= 16 || used + uint64_t(k->w) * k->h > kMaxRasterPixels)
            return fail(err, "too many rasters at once (drop the ones done with)");
        auto r = std::make_unique<Owner::Raster>();
        r->surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(int(k->w), int(k->h)));
        if (!r->surface) return fail(err, "out of memory");
        r->surface->getCanvas()->clear(SK_ColorTRANSPARENT);
        r->canvas.owner = &inst;
        r->canvas.c = r->surface->getCanvas();
        r->canvas.base = SkM44();
        r->canvas.w = float(k->w);
        r->canvas.h = float(k->h);
        const uint64_t id = kRasterBit | inst.nextRaster++;
        inst.rasters[id] = std::move(r);
        *k->cookie_out = id;
        return 0;
    }
    case SWR_DRAW_RASTER_DROP:
        inst.rasters.erase(k->canvas);
        return 0;
    case SWR_DRAW_RASTER_SNAPSHOT: {
        auto it = inst.rasters.find(k->canvas);
        if (it == inst.rasters.end() || !k->cookie_out) return fail(err, "no such raster");
        sk_sp<SkImage> img = it->second->surface->makeImageSnapshot();
        if (img) {
            if (k->w_out) *k->w_out = uint32_t(img->width());
            if (k->h_out) *k->h_out = uint32_t(img->height());
        }
        const swr_cookie id = keep(inst, std::move(img), err);
        if (!id) return -1;
        *k->cookie_out = id;
        return 0;
    }
    case SWR_DRAW_TIP: {  // controls.tip: the kit's tooltip on a control drawn earlier in this paint
        Canvas *cv = CP(ctx, k->canvas);
        if (!cv || !k->text.ptr) return 0;
        const std::string t = str(k->text);
        const size_t sep = t.find('\x1f');
        if (sep == std::string::npos || sep == 0) return 0;
        const kit::Ui::TipSide side = k->mode == 1   ? kit::Ui::TipSide::Below
                                      : k->mode == 2 ? kit::Ui::TipSide::Right
                                      : k->mode == 3 ? kit::Ui::TipSide::Left
                                                     : kit::Ui::TipSide::Above;
        cv->ui->tip(cv->surface->prefix() + t.substr(0, sep), t.substr(sep + 1), side);
        return 0;
    }
    case SWR_DRAW_IMAGE_DECODE_LATER: {
        if (!inst.decodesLater()) return fail(err, "this host decodes only at once (image.decode)");
        if (!k->data.ptr || k->data.len == 0 || k->data.len > 32u << 20) return fail(err, "no picture (or over 32 MiB)");
        if (!k->cookie_out) return fail(err, "no ticket out");
        if (!inst.decoder) inst.decoder = std::make_unique<Decoder>();
        *k->cookie_out = inst.decoder->submit(std::vector<uint8_t>(k->data.ptr, k->data.ptr + k->data.len), k->w);
        return 0;
    }
    case SWR_DRAW_IMAGE_TAKE: {
        if (!inst.decoder || !k->cookie_out) return fail(err, "no such picture");
        sk_sp<SkImage> img = inst.decoder->take(uint32_t(k->image));
        if (!img) return fail(err, "no such picture (it failed, or was taken)");
        const int iw = img->width(), ih = img->height();
        const swr_cookie id = keep(inst, std::move(img), err);
        if (!id) return -1;
        *k->cookie_out = id;
        if (k->w_out) *k->w_out = uint32_t(iw);
        if (k->h_out) *k->h_out = uint32_t(ih);
        return 0;
    }
    case SWR_DRAW_IMAGE_PIXELS:
    case SWR_DRAW_IMAGE_ENCODE: {
        auto it = inst.images.find(k->image);
        if (it == inst.images.end()) return fail(err, "no such image");
        sk_sp<SkImage> img = it->second->makeRasterImage(nullptr);
        if (!img) return fail(err, "can't read that image");
        if (k->op == SWR_DRAW_IMAGE_PIXELS) {
            const SkImageInfo info = SkImageInfo::Make(img->width(), img->height(), kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
            std::vector<uint8_t> px(size_t(img->width()) * img->height() * 4);
            if (!img->readPixels(info, px.data(), size_t(img->width()) * 4, 0, 0)) return fail(err, "can't read that image");
            swr_out_bytes(out, {px.data(), px.size()});
            return 0;
        }
        SkPixmap pm;
        if (!img->peekPixels(&pm)) return fail(err, "can't read that image");
        SkDynamicMemoryWStream ws;
        bool ok = false;
        const int q = int(std::clamp(k->w ? k->w : 90u, 1u, 100u));
        if (k->mode == 1) {
            SkJpegEncoder::Options o;
            o.fQuality = q;
            o.fAlphaOption = SkJpegEncoder::AlphaOption::kBlendOnBlack;
            ok = SkJpegEncoder::Encode(&ws, pm, o);
        } else if (k->mode == 2) {
            SkWebpEncoder::Options o;
            o.fQuality = float(q);
            ok = SkWebpEncoder::Encode(&ws, pm, o);
        } else {
            SkPngEncoder::Options o;
            o.fZLibLevel = 4;
            ok = SkPngEncoder::Encode(&ws, pm, o);
        }
        if (!ok) return fail(err, "couldn't encode that image");
        sk_sp<SkData> data = ws.detachAsData();
        swr_out_bytes(out, {data->bytes(), data->size()});
        return 0;
    }
    case SWR_DRAW_SCROLL_BOX_BEGIN: {
        Canvas *cv = CP(ctx, k->canvas);
        if (!cv || !cv->surface || !cv->ui || !sane(k->r1) || !sane(k->r2.h) || !sane(k->a)) return 0;
        const std::string id = str(k->text);
        if (id.empty() || k->r1.w <= 0.f || k->r1.h <= 0.f) return 0;
        if (cv->scrollStack.size() >= 8) return 0;

        constexpr float kTileH = 512.f;
        constexpr float kMargin = 512.f;
        const float contentH = std::max(1.f, k->r2.h);
        const float sy = k->a;
        auto &cache = cv->surface->scrollBoxes[id];
        // Read by assistive technology, always live: a picture handed over tells no text.
        const bool scrollingNow = cache.hasPrevScroll && std::abs(sy - cache.prevScroll) > 0.001f && !cv->ui->accessOn();
        cache.hasPrevScroll = true;

        Canvas::ActiveScrollBox active;
        active.id = id;
        active.viewport = {k->r1.x, k->r1.y, k->r1.w, k->r1.h};
        active.contentH = contentH;
        active.scrollY = sy;
        active.hash = k->image;
        active.handover = scrollingNow;

        if (!scrollingNow) {
            // At rest: hand back to live direct rendering (animations, hover ripples, etc.)
            // and release temporary scroll FBOs.
            cache.tiles.clear();
            cache.picture.reset();
            cache.prevScroll = sy;
            const float snappedSy = kit::pixelOffset(*cv->ui, sy);
            cv->c->save();
            cv->c->clipRect(active.viewport.sk());
            cv->c->translate(active.viewport.x, active.viewport.y - snappedSy);
            active.recordScope = std::make_unique<kit::Ui::Scope>(
                *cv->ui, active.viewport, 0.f, 0.f, false);
            cv->scrollStack.push_back(std::move(active));
            return 1;
        }

        // Scrolling: handover to bounded FBO tiles covering [bandTop, bandBot].
        const float bandTop = std::max(0.f, std::floor((sy - kMargin) / kTileH) * kTileH);
        const float bandBot = std::min(contentH, std::ceil((sy + active.viewport.h + kMargin) / kTileH) * kTileH);
        const bool needRecord = !cache.picture || cache.hash != k->image ||
                                std::abs(cache.w - k->r1.w) >= 0.5f ||
                                std::abs(cache.contentH - contentH) >= 0.5f ||
                                bandTop < cache.bandTop - 0.5f || bandBot > cache.bandBot + 0.5f;
        active.recording = needRecord;

        if (needRecord) {
            cache.bandTop = bandTop;
            cache.bandBot = bandBot;
            cache.recordScroll = sy;
            active.savedCanvas = cv->c;
            active.savedBase = cv->base;
            active.savedStack = std::move(cv->stack);
            active.savedControls = std::move(cv->surface->controls);
            cv->surface->controls.clear();
            cv->stack = {0};
            active.hitMark = cv->ui->hitCount();
            active.recorder = std::make_unique<SkPictureRecorder>();
            SkCanvas *rc = active.recorder->beginRecording(SkRect::MakeLTRB(0.f, bandTop, k->r1.w, std::max(bandTop + 1.f, bandBot)));
            cv->c = rc;
            cv->ui->swapCanvas(rc);
            active.recordScope = std::make_unique<kit::Ui::Scope>(
                *cv->ui, kit::Box{0.f, bandTop, k->r1.w, std::max(1.f, bandBot - bandTop)},
                k->r1.x, k->r1.y - sy, false);
            cv->base = rc->getLocalToDevice();
        }
        cv->scrollStack.push_back(std::move(active));
        return needRecord ? 1 : 0;
    }
    case SWR_DRAW_SCROLL_BOX_END: {
        Canvas *cv = CP(ctx, k->canvas);
        if (!cv || !cv->surface || !cv->ui || cv->scrollStack.empty()) return 0;
        Canvas::ActiveScrollBox active = std::move(cv->scrollStack.back());
        cv->scrollStack.pop_back();

        if (!active.handover) {
            active.recordScope.reset();
            cv->c->restore();
            return 0;
        }

        auto &cache = cv->surface->scrollBoxes[active.id];
        if (active.recording) {
            while (cv->stack.size() > 1) {
                for (int i = 0; i < cv->stack.back(); ++i) cv->c->restore();
                cv->stack.pop_back();
            }
            cache.hits = cv->ui->takeHitsFrom(active.hitMark);
            active.recordScope.reset();
            cv->ui->swapCanvas(active.savedCanvas);
            cv->c = active.savedCanvas;
            cv->base = active.savedBase;
            cv->stack = std::move(active.savedStack);
            cache.controls = std::move(cv->surface->controls);
            cv->surface->controls = std::move(active.savedControls);
            cache.picture = active.recorder->finishRecordingAsPicture();
            cache.hash = active.hash;
            cache.w = active.viewport.w;
            cache.contentH = active.contentH;
            cache.tiles.clear();
        }

        if (!cache.picture) return 0;

        constexpr float kTileH = 512.f;
        const SkMatrix &m = cv->c->getTotalMatrix();
        const float devScale = std::max(0.5f, float(std::hypot(m.getScaleX(), m.getSkewY())));
        const float sy = active.scrollY;
        cache.prevScroll = sy;

        for (const auto &[cid, ctrl] : cache.controls) {
            cv->surface->controls[cid] = ctrl;
        }
        cv->ui->replayHits(cache.hits, active.viewport, 0.f, cache.recordScroll - sy);

        const float totalH = std::max(1.f, active.contentH);
        const float visTop = std::max(0.f, sy);
        const float visBot = std::min(totalH, sy + active.viewport.h);
        const int firstTile = std::max(0, int(std::floor(visTop / kTileH)));
        const int lastTile = std::max(firstTile, int(std::floor(std::max(0.f, visBot - 0.001f) / kTileH)));

        ++cache.frame;
        cv->c->save();
        cv->c->clipRect(active.viewport.sk());

        for (int t = firstTile; t <= lastTile; ++t) {
            const float tileTopY = float(t) * kTileH;
            const float tileH = std::min(kTileH, std::max(1.f, totalH - tileTopY));
            const int pxW = std::max(1, int(std::ceil(active.viewport.w * devScale)));
            const int pxH = std::max(1, int(std::ceil(tileH * devScale)));
            // On the device grid as a whole (viewport + scroll): tiles are rasterized at phase 0.
            SkPoint at{active.viewport.x, active.viewport.y + tileTopY - sy};
            {
                const SkMatrix m = cv->c->getTotalMatrix();
                if (m.getScaleX() > 0 && m.getScaleY() > 0 && m.getSkewX() == 0 && m.getSkewY() == 0)
                    at = {(std::round(m.getTranslateX() + at.fX * m.getScaleX()) - m.getTranslateX()) / m.getScaleX(),
                          (std::round(m.getTranslateY() + at.fY * m.getScaleY()) - m.getTranslateY()) / m.getScaleY()};
            }
            const SkRect dst = SkRect::MakeXYWH(at.fX, at.fY, float(pxW) / devScale, float(pxH) / devScale);

            auto it = cache.tiles.find(t);
            if (it != cache.tiles.end() && it->second.hash == cache.hash && it->second.image &&
                std::abs(it->second.w - active.viewport.w) < 0.5f && std::abs(it->second.h - tileH) < 0.5f &&
                std::abs(it->second.scale - devScale) < 0.01f) {
                it->second.lastUsedFrame = cache.frame;
                const SkRect src = SkRect::MakeWH(float(pxW), float(pxH));
                cv->c->drawImageRect(it->second.image, src, dst, SkSamplingOptions(SkFilterMode::kLinear),
                                     nullptr, SkCanvas::kFast_SrcRectConstraint);
            } else {
                const SkImageInfo info = SkImageInfo::MakeN32Premul(pxW, pxH);
                if (sk_sp<SkSurface> off = cv->c->makeSurface(info)) {
                    SkCanvas *oc = off->getCanvas();
                    oc->clear(SK_ColorTRANSPARENT);
                    oc->scale(devScale, devScale);
                    oc->translate(0.f, -tileTopY);
                    oc->drawPicture(cache.picture);
                    cache.tiles[t] = {cache.hash, active.viewport.w, tileH, devScale, off->makeImageSnapshot(), cache.frame};
                    const SkRect src = SkRect::MakeWH(float(pxW), float(pxH));
                    cv->c->drawImageRect(cache.tiles[t].image, src, dst, SkSamplingOptions(SkFilterMode::kLinear),
                                         nullptr, SkCanvas::kFast_SrcRectConstraint);
                } else {
                    cv->c->save();
                    cv->c->clipRect(dst);
                    cv->c->translate(active.viewport.x, active.viewport.y - sy);
                    cv->c->drawPicture(cache.picture);
                    cv->c->restore();
                    cv->surface->pendingScrollTiles.push_back({active.id, t, cache.hash, active.viewport.w, tileH, devScale, cache.picture});
                }
            }
        }

        cv->c->restore();

        // Keep FBO memory strictly bounded to the active scroll band.
        for (auto it = cache.tiles.begin(); it != cache.tiles.end();) {
            if (it->first < firstTile - 1 || it->first > lastTile + 1) it = cache.tiles.erase(it);
            else ++it;
        }
        return 0;
    }
    default:
        return fail(err, "unknown draw call");
    }
}

}  // namespace

bool drawMesh(SkCanvas *c, const swr_vertex *vertices, size_t nVertices, const uint16_t *indices, size_t nIndices, const sk_sp<SkImage> &img,
              float alpha, uint32_t blend, uint32_t sampling, const std::function<swr_color(swr_color)> &tn) {
    if (nVertices == 0 || nVertices > 65535 || nIndices == 0 || nIndices > 393210 || nIndices % 3) return false;
    const int nv = int(nVertices), ni = int(nIndices);
    for (int i = 0; i < ni; ++i)
        if (indices[i] >= nv) return false;
    SkVertices::Builder b(SkVertices::kTriangles_VertexMode, nv, ni,
                          SkVertices::kHasColors_BuilderFlag | (img ? SkVertices::kHasTexCoords_BuilderFlag : 0));
    if (!b.isValid()) return false;
    const float iw = img ? float(img->width()) : 0, ih = img ? float(img->height()) : 0;
    auto toneOf = [&](swr_color col) { return tn ? tn(col) : col; };
    swr_color last = 0, toned = toneOf(0);  // neighbours mostly share a colour: a blinded plugin's is looked up once
    for (int i = 0; i < nv; ++i) {
        const swr_vertex &v = vertices[i];
        if (!sane(v.x) || !sane(v.y) || !sane(v.u) || !sane(v.v)) return false;
        b.positions()[i] = {v.x, v.y};
        if (img) b.texCoords()[i] = {v.u * iw, v.v * ih};
        if (v.color != last) last = v.color, toned = toneOf(v.color);
        b.colors()[i] = sk(toned);
    }
    std::memcpy(b.indices(), indices, size_t(ni) * sizeof(uint16_t));
    SkPaint p;
    p.setAlphaf(std::clamp(std::isfinite(alpha) ? alpha : 1.f, 0.f, 1.f));
    p.setBlendMode(blendOf(blend));
    if (img) p.setShader(img->makeShader(SkTileMode::kClamp, SkTileMode::kClamp, samplingOf(sampling)));
    p.setDither(true);
    // The vertices' colours are the destination here: alone without an image, times it with one.
    c->drawVertices(b.detach(), img ? SkBlendMode::kModulate : SkBlendMode::kDst, p);
    return true;
}

bool textState(const Surface &s, TextState &out) {
    if (s.focusedField.empty()) return false;
    const std::string &id = s.focusedField;
    std::string text;
    size_t cursor = 0, anchor = 0;
    if (auto a = s.areas.find(id); a != s.areas.end()) {
        out.multiline = true;
        text = a->second.text();
        cursor = a->second.cursor();
        anchor = a->second.hasSelection() ? (a->second.selectionStart() == cursor ? a->second.selectionEnd() : a->second.selectionStart()) : cursor;
        out.caret = a->second.caretBox();
        if (out.caret.w <= 0) {
            auto c = s.controls.find(id);
            if (c != s.controls.end()) out.caret = c->second.box;
        }
    } else if (auto e = s.edits.find(id); e != s.edits.end()) {
        out.multiline = false;
        text = e->second.text;
        cursor = std::min(e->second.cursor, text.size());
        anchor = e->second.all ? 0 : cursor;
        auto c = s.controls.find(id);
        if (c != s.controls.end()) out.caret = c->second.box;
    } else {
        return false;
    }
    // At most ~4000 bytes (text-input-v3's limit), around the caret, on characters.
    constexpr size_t kMax = 3800;
    size_t from = 0, to = text.size();
    if (to > kMax) {
        from = onChar(text, cursor > kMax / 2 ? cursor - kMax / 2 : 0);
        to = onChar(text, std::min(text.size(), from + kMax));
    }
    out.surrounding = text.substr(from, to - from);
    out.cursor = uint32_t(std::clamp(cursor, from, to) - from);
    out.anchor = uint32_t(std::clamp(anchor, from, to) - from);
    return true;
}

void imePreedit(Surface &s, const std::string &text, int cursor) {
    if (s.preedit == text && s.preeditCursor == cursor) return;
    s.preedit = s.focusedField.empty() ? std::string() : text;
    s.preeditCursor = cursor;
    if (s.wake) s.wake();
}

void imeCommit(Surface &s, const std::string &text, uint32_t before, uint32_t after) {
    if (s.focusedField.empty() || !s.owner || !s.owner->alive()) return;
    const std::string id = s.focusedField;
    const uint64_t now = s.owner->nowMs();
    if (auto it = s.areas.find(id); it != s.areas.end()) {
        kit::TextArea &a = it->second;
        if (before || after) {
            const std::string &t = a.text();
            const size_t c = a.cursor();
            const size_t from = onChar(t, c > before ? c - before : 0), to = onChar(t, std::min(t.size(), size_t(c) + after));
            if (to > from) {
                a.select(from, to);
                a.eraseSelection(now);
            }
        }
        if (!text.empty()) a.insert(text, now);
        if (before || after || !text.empty()) areaEdited(s, id);
    } else if (auto e = s.edits.find(id); e != s.edits.end()) {
        kit::LineEdit &f = e->second;
        const std::string was = f.text;
        if (before || after) {
            if (f.all) f.text.clear(), f.cursor = 0, f.all = false;
            const size_t c = std::min(f.cursor, f.text.size());
            const size_t from = onChar(f.text, c > before ? c - before : 0), to = onChar(f.text, std::min(f.text.size(), c + after));
            f.text.erase(from, to - from);
            f.cursor = from;
        }
        if (!text.empty()) f.insert(text, now);
        if (f.text != was) {
            swr_control_value v{};
            v.kind = SWR_CONTROL_EDITED;
            v.text = S(f.text);
            tell(s, id, v);
        }
    }
    if (s.wake) s.wake();
}

const uint32_t *referencePalette(bool dark) {
    // Material's baseline schemes: background, surface, surface-variant, on-surface,
    // on-surface-variant, primary, on-primary, accent, outline, error. Each colour distinct.
    static const uint32_t kDark[10] = {0xff1c1b1f, 0xff2b2930, 0xff49454f, 0xffe6e1e5, 0xffcac4d0,
                                       0xffd0bcff, 0xff381e72, 0xffccc2dc, 0xff938f99, 0xfff2b8b5};
    static const uint32_t kLight[10] = {0xfffffbfe, 0xfff3edf7, 0xffe7e0ec, 0xff1c1b1f, 0xff49454f,
                                        0xff6750a4, 0xffffffff, 0xff7d5260, 0xff79747e, 0xffb3261e};
    return dark ? kDark : kLight;
}

uint32_t unblind(const ui::Theme &theme, uint32_t c) {
    const uint32_t *ref = referencePalette(theme.dark);
    for (int i = 0; i < 10; ++i)
        if ((ref[i] & 0xffffff) == (c & 0xffffff)) {
            uint32_t real[10];
            realPalette(theme, real);
            // The real colour's own alpha times the plugin's.
            const uint32_t a = ((real[i] >> 24) * (c >> 24) + 127) / 255;
            return a << 24 | (real[i] & 0xffffff);
        }
    return c;
}

swr_cookie giveImage(Owner &o, sk_sp<SkImage> img) {
    if (!img || o.images.size() >= o.maxImages()) return 0;
    const swr_cookie id = o.nextImage++;
    o.images[id] = std::move(img);
    return id;
}

void fillCallbacks(swr_host &h) {
    h.theme_palette = cbPalette;
    h.theme_metrics = cbMetrics;
    h.theme_dark = cbDark;
    h.surface_extent = cbSurfaceExtent;
    h.surface_invalidate = cbSurfaceInvalidate;
    h.surface_request_frame = cbSurfaceRequestFrame;
    h.surface_close = cbSurfaceClose;
    h.canvas_extent = cbCanvasExtent;
    h.canvas_save = cbSave;
    h.canvas_restore = cbRestore;
    h.canvas_translate = cbTranslate;
    h.canvas_scale = cbScale;
    h.canvas_clip = cbClip;
    h.canvas_opacity = cbOpacity;
    h.canvas_clear = cbClear;
    h.canvas_rect = cbRect;
    h.canvas_oval = cbOval;
    h.canvas_line = cbLine;
    h.canvas_path = cbPath;
    h.canvas_text = cbText;
    h.canvas_icon = cbIcon;
    h.canvas_image = cbImage;
    h.canvas_shadow = cbShadow;
    h.canvas_glass = cbGlass;
    h.measure_text = cbMeasureText;
    h.image_from_rgba = cbImageFromRgba;
    h.image_decode = cbImageDecode;
    h.image_drop = cbImageDrop;
    h.control_button = cbButton;
    h.control_icon_button = cbIconButton;
    h.control_toggle = cbToggle;
    h.control_slider = cbSlider;
    h.control_text_field = cbTextField;
    h.control_list_row = cbListRow;
    if (h.struct_size >= offsetof(swr_host, app_quit) + sizeof(h.app_quit)) {
        h.control_text_area = cbTextArea;
        h.surface_begin_move = cbSurfaceBeginMove;
    }
    if (h.struct_size >= offsetof(swr_host, control_focus) + sizeof(h.control_focus)) h.control_focus = cbFocus;
    if (h.struct_size >= offsetof(swr_host, control_nav_row) + sizeof(h.control_nav_row)) h.control_nav_row = cbNavRow;
    if (h.struct_size >= offsetof(swr_host, draw_ex) + sizeof(h.draw_ex)) h.draw_ex = cbDrawEx;
    if (h.struct_size >= offsetof(swr_host, control_menu_row) + sizeof(h.control_menu_row)) {
        h.control_chip = cbChip;
        h.control_segmented = cbSegmented;
        h.control_search_field = cbSearchField;
        h.control_play_button = cbPlayButton;
        h.control_scroll_bar = cbScrollBar;
        h.control_menu_card = cbMenuCard;
        h.control_menu_row = cbMenuRow;
    }
    if (h.struct_size >= offsetof(swr_host, control_ex) + sizeof(h.control_ex)) h.control_ex = cbControlEx;
}

bool paintSurface(Surface &s, kit::Ui &ui, const kit::Box &box) {
    Owner &o = *s.owner;
    if (!o.alive() || s.failed || !s.obj || !ui.canvas()) return false;
    s.w = box.w;
    s.h = box.h;
    s.ui = &ui;
    kit::Ui::Scope scope(ui, box, box.x, box.y);
    // Presses on the surface outside any control: the plugin's pointer events.
    // kDrag: the press and its release come back as such (a plain click region gives a Click only).
    ui.hit(s.prefix(), {0, 0, box.w, box.h}, 0, kit::kDrag | kit::kRightClick | kit::kNoHover);
    SkCanvas *c = ui.canvas();
    Canvas cv;
    cv.owner = &o;
    cv.surface = &s;
    cv.ui = &ui;
    cv.c = c;
    cv.base = c->getLocalToDevice();
    cv.w = box.w;
    cv.h = box.h;
    const int count = c->getSaveCount();
    if (s.wantsFrame) {
        s.wantsFrame = false;
        const uint64_t now = o.nowMs();
        o.call("frame", [&] { return swr_obj_frame(o.p, s.obj, now); });
    }
    s.controls.clear();
    s.ownField = {};
    s.scope.clear();
    s.scopeIsMenu = false;
    s.pendingScrollTiles.clear();
    o.painting = &cv;
    const swr_status st = o.call("paint", [&] { return swr_obj_paint(o.p, s.obj, reinterpret_cast<swr_cookie>(&cv)); });
    o.painting = nullptr;
    while (!cv.groups.empty()) cv.groups.pop_back();  // left open: the innermost first
    c->restoreToCount(count);
    return st == SWR_OK;
}

namespace {

void setFocus(Surface &s, const std::string &id) {
    if (s.focusedField == id) return;
    s.focusedField = id;
    s.preedit.clear();
    s.owner->keyboardChanged(s);
    if (s.wake) s.wake();
}

// Clicks in a row at one place (a double click selects a word, a triple the line).
int clickCount(Surface &s, const std::string &id, float x, float y, uint64_t now) {
    struct Last { std::string key; float x = -1e4f, y = -1e4f; uint64_t at = 0; int n = 0; };
    static Last last;
    const std::string key = s.prefix() + id;
    if (key == last.key && now - last.at < 400 && std::fabs(x - last.x) < 6 && std::fabs(y - last.y) < 6) last.n = last.n % 3 + 1;
    else last.n = 1;
    last.key = key, last.x = x, last.y = y, last.at = now;
    return last.n;
}

void areaEdited(Surface &s, const std::string &id) {
    kit::TextArea &a = s.areas[id];
    s.areaText[id] = a.text();  // the plugin's echo of it doesn't reset the editor
    swr_control_value v{};
    v.kind = SWR_CONTROL_EDITED;
    v.text = S(a.text());
    tell(s, id, v);
}

// The press (s.textPress) has moved far enough: the host starts the drag. `what`: what is dragged,
// in the control's box.
void beginTextDrag(Surface &s, const kit::Event &e, kit::Box what) {
    if (!s.ui || !s.ui->dragging(e.id) || s.textPress.text.empty()) return;
    const SkPoint p = s.ui->pointer();
    if (what.w <= 0 || what.h <= 0) what = {0, 0, e.w, e.h};
    const float hotX = std::clamp(s.textPress.x - what.x, 0.f, what.w), hotY = std::clamp(s.textPress.y - what.y, 0.f, what.h);
    Surface::TextDrag d = std::move(s.textPress);
    s.textPress = {};
    if (!s.owner->startTextDrag(s, d.text, what.moved(p.fX - e.x, p.fY - e.y), hotX, hotY)) return;
    s.textDrag = std::move(d);
    s.ui->cancelPress();
}

// What was dropped, as an editor takes it: valid UTF-8 (a bad byte goes), "\n" line ends, no other
// control characters but tabs. `line`: one line (line ends become spaces).
std::string droppedText(const std::string &t, bool line) {
    std::string out;
    out.reserve(t.size());
    for (size_t i = 0; i < t.size();) {
        const unsigned char c = static_cast<unsigned char>(t[i]);
        if (c < 0x80) {
            ++i;
            if (c == '\r') {
                if (i < t.size() && t[i] == '\n') continue;
                out += line ? ' ' : '\n';
            } else if (c == '\n') out += line ? ' ' : '\n';
            else if (c == '\t' || (c >= 0x20 && c != 0x7f)) out += char(c);
            continue;
        }
        const size_t n = c >= 0xf0 && c < 0xf5 ? 4 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xc2 && c < 0xe0 ? 2 : 0;
        bool ok = n && i + n <= t.size();
        uint32_t cp = n ? c & (0xffu >> (n + 1)) : 0;
        for (size_t k = 1; ok && k < n; ++k) {
            const unsigned char d = static_cast<unsigned char>(t[i + k]);
            ok = (d & 0xc0) == 0x80;
            cp = (cp << 6) | (d & 0x3f);
        }
        // Overlong forms, surrogates and past the last code point aren't UTF-8.
        ok = ok && !(n == 3 && (cp < 0x800 || (cp >= 0xd800 && cp < 0xe000))) && !(n == 4 && (cp < 0x10000 || cp > 0x10ffff));
        if (!ok) {
            ++i;
            continue;
        }
        out.append(t, i, n);
        i += n;
    }
    return out;
}

// The control that takes a drop at the ui's pointer ("" none); `at`: its region, the pointer in it.
std::string dropTarget(Surface &s, kit::Event &at) {
    if (!s.ui || !s.obj || !s.owner || !s.owner->alive()) return {};
    at = s.ui->underEvent(kit::kDrop);
    const std::string prefix = s.prefix();
    if (at.id.compare(0, prefix.size(), prefix) != 0) return {};
    std::string id = at.id.substr(prefix.size());
    if (s.controls.count(id)) return id;
    const size_t slash = id.rfind('/');  // a field's "/drop"
    if (slash == std::string::npos) return {};
    id.resize(slash);
    return s.controls.count(id) ? id : std::string();
}

}  // namespace

bool surfaceDragOver(Surface &s) {
    kit::Event at;
    const std::string id = dropTarget(s, at);
    if (id != s.dropId) {
        surfaceDragLeave(s);
        s.dropId = id;
        if (s.wake) s.wake();
    }
    if (id.empty()) return false;
    if (s.controls[id].kind == Surface::Control::Area) {
        kit::TextArea &a = s.areas[id];
        if (const size_t pos = a.positionAt(*s.ui, at.x, at.y); pos != a.dropCaretAt()) {
            a.dropCaret(pos);
            if (s.wake) s.wake();
        }
    }
    return true;
}

void surfaceDragLeave(Surface &s) {
    if (s.dropId.empty()) return;
    if (auto a = s.areas.find(s.dropId); a != s.areas.end()) a->second.dropCaret(std::string::npos);
    s.dropId.clear();
    if (s.wake) s.wake();
}

bool surfaceDrop(Surface &s, const std::string &raw) {
    kit::Event at;
    const std::string id = dropTarget(s, at);
    surfaceDragLeave(s);
    if (id.empty()) return false;
    const Surface::Control::Kind kind = s.controls[id].kind;
    const uint64_t now = s.owner->nowMs();
    const std::string text = droppedText(raw, kind == Surface::Control::Field || kind == Surface::Control::SearchField);
    if (text.empty()) return false;
    if (kind == Surface::Control::Area) {
        kit::TextArea &a = s.areas[id];
        const size_t pos = a.positionAt(*s.ui, at.x, at.y), from = s.textDrag.from, to = s.textDrag.to;
        setFocus(s, id);
        if (s.textDrag.id == id && to <= a.text().size() && a.text().compare(from, to - from, s.textDrag.text) == 0) {
            // Its own selection, within it: moved (on itself: nothing to do).
            if (pos >= from && pos <= to) return true;
            std::string t = a.text();
            t.erase(from, to - from);
            const size_t into = pos > to ? pos - (to - from) : pos;
            t.insert(into, s.textDrag.text);
            a.assign(t, into, into + s.textDrag.text.size(), now);
        } else {
            a.setCursor(pos);
            a.insert(text, now);
            a.select(pos, pos + text.size());  // what came in, selected
        }
        areaEdited(s, id);
    } else if (kind == Surface::Control::DropText) {
        swr_control_value v{};
        v.kind = SWR_CONTROL_EDITED;
        v.text = S(text);
        tell(s, id, v);
    } else {
        setFocus(s, id);
        kit::LineEdit &e = s.edits[id];
        e.insert(text, now);
        swr_control_value v{};
        v.kind = SWR_CONTROL_EDITED;
        v.text = S(e.text);
        tell(s, id, v);
    }
    if (s.wake) s.wake();
    return true;
}

void surfaceDragEnded(Surface &s) { s.textDrag = {}; }

bool surfaceEvent(Surface &s, const kit::Event &e) {
    const std::string prefix = s.prefix();
    if (e.id.compare(0, prefix.size(), prefix) != 0) return false;
    Owner &o = *s.owner;
    if (!o.alive() || !s.obj) return true;
    std::string id = e.id.substr(prefix.size());
    const swr_mouse_button button = e.button == kit::Ui::kRightButton ? SWR_BUTTON_RIGHT : e.button == 0x112 ? SWR_BUTTON_MIDDLE : SWR_BUTTON_LEFT;
    if (e.kind == kit::Event::Press || e.kind == kit::Event::Click) {  // (most controls hear of a click only)
        const auto on = s.controls.find(id);
        const kit::Box at = on == s.controls.end() ? kit::Box{} : on->second.box;
        s.pressX = at.x + e.x, s.pressY = at.y + e.y, s.pressAt = std::max<uint64_t>(1, o.nowMs());
    }
    if (id.empty()) {
        // The surface itself: a press and its release, where they were (the hit is the whole surface).
        if (e.kind != kit::Event::Press && e.kind != kit::Event::Release) return true;
        if (e.kind == kit::Event::Press) setFocus(s, {});
        swr_pointer_event pe{};
        pe.kind = e.kind == kit::Event::Press ? SWR_POINTER_PRESS : SWR_POINTER_RELEASE;
        pe.pos = {e.x, e.y};
        pe.button = button;
        o.call("pointer", [&] { return swr_obj_pointer(o.p, s.obj, &pe, nullptr); });
        return true;
    }
    auto k = s.controls.find(id);
    std::string sub;
    if (k == s.controls.end()) {
        // A control's part (a field's "/clear", a segmented option "/value"): the control itself.
        const size_t slash = id.rfind('/');
        if (slash != std::string::npos) k = s.controls.find(id.substr(0, slash));
        if (k == s.controls.end()) return true;
        sub = id.substr(k->first.size() + 1);
        id = k->first;
    }
    const Surface::Control ctl = k->second;
    swr_control_value v{};
    switch (ctl.kind) {
    case Surface::Control::Button:
    case Surface::Control::Row:
        if (e.kind != kit::Event::Click) return true;
        v.kind = SWR_CONTROL_CLICKED;
        break;
    case Surface::Control::Toggle:
        if (e.kind != kit::Event::Click) return true;
        v.kind = SWR_CONTROL_TOGGLED;
        v.toggled = !ctl.on;
        break;
    case Surface::Control::Slider:
        if (e.kind != kit::Event::Click && e.kind != kit::Event::Drag && e.kind != kit::Event::Press) return true;
        v.kind = SWR_CONTROL_CHANGED;
        v.changed = ctl.min + e.ratio() * (ctl.max - ctl.min);
        break;
    case Surface::Control::ScrollBar: {
        if (e.kind != kit::Event::Click && e.kind != kit::Event::Drag && e.kind != kit::Event::Press) return true;
        const float r = ctl.on ? (e.w > 0 ? std::clamp(e.x / e.w, 0.f, 1.f) : 0.f)
                               : (e.h > 0 ? std::clamp(e.y / e.h, 0.f, 1.f) : 0.f);
        v.kind = SWR_CONTROL_CHANGED;
        v.changed = ctl.min + r * (ctl.max - ctl.min);
        break;
    }
    case Surface::Control::Parts:
        // A content control: the whole of it a click (a right click its menu), a part its name.
        if (e.kind != kit::Event::Click) return true;
        if (!sub.empty()) {
            v.kind = SWR_CONTROL_EDITED;
            v.text = S(sub);
        } else if (e.button == kit::Ui::kRightButton) {
            v.kind = SWR_CONTROL_EDITED;
            static const std::string kMenu = "menu";
            v.text = S(kMenu);
        } else {
            v.kind = SWR_CONTROL_CLICKED;
        }
        break;
    case Surface::Control::Rating:
        if (e.kind != kit::Event::Click || !sub.empty()) return true;
        v.kind = SWR_CONTROL_CHANGED;
        v.changed = float(kit::ratingAt(e.x, e.w));
        break;
    case Surface::Control::DragText:
        if (e.kind == kit::Event::Press) s.textPress = {id, ctl.text, e.x, e.y, 0, 0};
        else if (e.kind == kit::Event::Drag && s.textPress.id == id) beginTextDrag(s, e, {0, 0, e.w, e.h});
        if (e.kind != kit::Event::Release) return true;
        s.textPress = {};
        if (e.x < 0 || e.y < 0 || e.x >= e.w || e.y >= e.h) return true;
        v.kind = SWR_CONTROL_CLICKED;  // let go where it was pressed: a click
        break;
    case Surface::Control::DropText: return true;
    case Surface::Control::Region: {
        if (e.kind != kit::Event::Press && e.kind != kit::Event::Release) return true;
        if (e.kind == kit::Event::Press) setFocus(s, {});
        swr_pointer_event pe{};
        pe.kind = e.kind == kit::Event::Press ? SWR_POINTER_PRESS : SWR_POINTER_RELEASE;
        pe.pos = {ctl.box.x + e.x, ctl.box.y + e.y};
        pe.button = button;
        o.call("pointer", [&] { return swr_obj_pointer(o.p, s.obj, &pe, nullptr); });
        return true;
    }
    case Surface::Control::Segmented:
        if (e.kind != kit::Event::Click || sub.empty()) return true;
        v.kind = SWR_CONTROL_EDITED;
        v.text = S(sub);
        break;
    case Surface::Control::Field:
        if (e.kind == kit::Event::Press || e.kind == kit::Event::Click) setFocus(s, id);
        return true;
    case Surface::Control::SearchField:
        if (sub == "clear") {
            if (e.kind != kit::Event::Click) return true;
            s.edits[id].clear(o.nowMs());
            s.preedit.clear();
            v.kind = SWR_CONTROL_EDITED;
            v.text = S(std::string());
            tell(s, id, v);
            if (s.wake) s.wake();
            return true;
        }
        if (e.kind == kit::Event::Press || e.kind == kit::Event::Click) setFocus(s, id);
        return true;
    case Surface::Control::Area: {
        if (!s.ui) return true;
        kit::TextArea &a = s.areas[id];
        if (e.kind == kit::Event::Press && e.button != kit::Ui::kRightButton) {
            setFocus(s, id);
            s.textPress = {};
            const int clicks = clickCount(s, id, e.x, e.y, o.nowMs());
            // On the selection: a drag of it once the pointer moves, a click (the caret) if it doesn't.
            if (clicks == 1 && a.inSelection(a.positionAt(*s.ui, e.x, e.y)))
                s.textPress = {id, a.selected(), e.x, e.y, a.selectionStart(), a.selectionEnd()};
            else a.press(*s.ui, e.x, e.y, false, clicks);
        } else if (e.kind == kit::Event::Drag) {
            if (s.textPress.id == id) beginTextDrag(s, e, a.selectionBounds(*s.ui));
            else a.drag(*s.ui, e.x, e.y);
        } else if (e.kind == kit::Event::Release && s.textPress.id == id) {
            s.textPress = {};
            a.press(*s.ui, e.x, e.y, false, 1);
        }
        if (s.wake) s.wake();
        return true;
    }
    }
    tell(s, id, v);
    return true;
}

bool surfaceKey(Surface &s, uint32_t sym, uint32_t mods, const std::string &text) {
    Owner &o = *s.owner;
    if (!o.alive() || !s.obj) return false;
    const uint64_t now = o.nowMs();
    const bool ctrl = mods & SWR_MOD_CTRL;
    if (sym == 0x1008ff26u || sym == 0x1008ff27u || ((mods & SWR_MOD_ALT) && (sym == 0xff51u || sym == 0xff53u))) {
        swr_key_event ke{};
        ke.sym = sym;
        ke.mods = mods;
        ke.pressed = 1;
        int32_t handled = 0;
        o.call("key", [&] { return swr_obj_key(o.p, s.obj, &ke, &handled); });
        return handled != 0;
    }
    if (!s.focusedField.empty() && s.areas.count(s.focusedField) && s.ui) {
        const std::string id = s.focusedField;
        kit::TextArea &a = s.areas[id];
        if (sym == 0xff1b) {  // Escape: the area lets go; the plugin hears it (unhandled, the popout closes)
            setFocus(s, {});
            swr_key_event ke{};
            ke.sym = sym;
            ke.mods = mods;
            ke.pressed = 1;
            int32_t handled = 0;
            o.call("key", [&] { return swr_obj_key(o.p, s.obj, &ke, &handled); });
            return handled != 0;
        }
        const uint32_t lower = sym >= 'A' && sym <= 'Z' ? sym + 32 : sym;
        bool taken = false, edited = false;
        if (ctrl && !(mods & (SWR_MOD_ALT | SWR_MOD_SUPER)) && (lower == 'c' || lower == 'x' || lower == 'v')) {
            taken = true;
            if (lower != 'v' && a.hasSelection()) o.copyText(a.selected());
            if (lower == 'x' && a.hasSelection()) a.eraseSelection(now), edited = true;
            if (lower == 'v') {
                const std::string t = o.pasteText();
                if (!t.empty()) a.insert(t, now), edited = true;
            }
        } else {
            const kit::TextArea::Key r = a.key(*s.ui, sym, mods, now);
            taken = r != kit::TextArea::Key::No;
            edited = r == kit::TextArea::Key::Edited;
            if (!taken && !text.empty() && static_cast<unsigned char>(text[0]) >= 32 && text[0] != 127 &&
                !(mods & (SWR_MOD_CTRL | SWR_MOD_ALT | SWR_MOD_SUPER))) {
                a.insert(text, now);
                taken = edited = true;
            }
        }
        if (edited) areaEdited(s, id);
        if (taken) {
            if (s.wake) s.wake();
            return true;
        }
        // Not the area's (Ctrl+F, Ctrl+N ...): the plugin's.
    } else if (!s.focusedField.empty()) {
        kit::LineEdit &e = s.edits[s.focusedField];
        const std::string id = s.focusedField;
        swr_control_value v{};
        if (sym == 0xff1b) {  // Escape: the field lets go; the plugin hears it (a find bar closes)
            setFocus(s, {});
            swr_key_event ke{};
            ke.sym = sym;
            ke.mods = mods;
            ke.pressed = 1;
            int32_t handled = 0;
            o.call("key", [&] { return swr_obj_key(o.p, s.obj, &ke, &handled); });
            return handled != 0;
        }
        if (sym == 0xff0d || sym == 0xff8d) {  // Return
            v.kind = SWR_CONTROL_SUBMITTED;
            v.text = S(e.text);
            tell(s, id, v);
            if (s.wake) s.wake();
            return true;
        }
        const std::string before = e.text;
        const uint32_t lower = sym >= 'A' && sym <= 'Z' ? sym + 32 : sym;
        bool taken = false;
        if (ctrl && !(mods & (SWR_MOD_ALT | SWR_MOD_SUPER)) && (lower == 'c' || lower == 'x' || lower == 'v')) {
            taken = true;
            if (lower != 'v' && (e.all || !e.text.empty())) o.copyText(e.text);
            if (lower == 'x' && e.all) e.clear(now);
            if (lower == 'v') {
                std::string t = o.pasteText();
                t.erase(std::remove_if(t.begin(), t.end(), [](unsigned char ch) { return ch == '\r' || ch == '\n'; }), t.end());
                if (!t.empty()) e.insert(t, now);
            }
        } else {
            taken = e.key(sym, mods, now);
            if (!taken && !text.empty() && static_cast<unsigned char>(text[0]) >= 32 && text[0] != 127 && !(mods & (SWR_MOD_CTRL | SWR_MOD_SUPER)))
                e.insert(text, now), taken = true;
        }
        if (e.text != before) {
            v.kind = SWR_CONTROL_EDITED;
            v.text = S(e.text);
            tell(s, id, v);
        }
        if (s.wake) s.wake();
        if (taken) return true;
        // Not the field's (Up, Down, Ctrl+N ...): the plugin's.
    }
    swr_key_event ke{};
    ke.sym = sym;
    ke.mods = mods;
    ke.pressed = 1;
    if (!text.empty()) ke.text = S(text);
    int32_t handled = 0;
    o.call("key", [&] { return swr_obj_key(o.p, s.obj, &ke, &handled); });
    return handled != 0;
}

bool typing(const Surface &s, bool *area) {
    if (s.focusedField.empty() || !s.controls.count(s.focusedField)) return false;
    if (area) *area = s.areas.count(s.focusedField) > 0;
    return true;
}

Typed typed(Surface &s) {
    constexpr float kNear = 12;  // a fingertip beside the text still means it (a pill round it)
    const uint64_t now = s.pressAt ? s.owner->nowMs() : 0;
    const bool ours = typing(s);
    if (!ours && !s.ownField.on) {
        s.fieldPresses = 0;
        if (now > s.pressAt + 1000) s.pressAt = 0;  // (a plugin's own takes the keyboard a frame or two after the press)
        return {};
    }
    const kit::Box b = ours ? s.controls[s.focusedField].box : s.ownField.box;
    if (s.pressAt) {
        const bool on = s.pressX >= b.x - kNear && s.pressX < b.right() + kNear && s.pressY >= b.y - kNear && s.pressY < b.bottom() + kNear;
        if (on) ++s.fieldPresses;
        if (on || now > s.pressAt + 1000) s.pressAt = 0;
    }
    return {true, !ours && s.ownField.secret, s.fieldPresses};
}

void stopTyping(Surface &s) { setFocus(s, {}); }

void selectField(Surface &s) {
    if (const auto e = s.edits.find(s.focusedField); e != s.edits.end() && !e->second.text.empty()) e->second.all = true;
}

bool ownDrawing(const Surface &s, const std::string &id) {
    const std::string prefix = s.prefix();
    if (id.compare(0, prefix.size(), prefix) != 0) return false;
    if (id.size() == prefix.size()) return true;
    const auto k = s.controls.find(id.substr(prefix.size()));
    return k != s.controls.end() && k->second.kind == Surface::Control::Region;
}

bool surfaceScroll(Surface &s, float x, float y, float dy) {
    for (auto &[id, k] : s.controls) {
        if (k.kind != Surface::Control::Area || !k.box.contains(x, y)) continue;
        s.areas[id].scrollBy(dy);
        if (s.wake) s.wake();
        return true;
    }
    return false;
}

void flushScrollTiles(Surface &s, SkSurface *gpuSurface) {
    if (s.pendingScrollTiles.empty() || !gpuSurface) {
        s.pendingScrollTiles.clear();
        return;
    }
    for (const auto &pt : s.pendingScrollTiles) {
        auto boxIt = s.scrollBoxes.find(pt.boxId);
        if (boxIt == s.scrollBoxes.end() || boxIt->second.hash != pt.hash || !pt.picture) continue;
        auto &cache = boxIt->second;
        const int pxW = std::max(1, int(std::ceil(pt.w * pt.scale)));
        const int pxH = std::max(1, int(std::ceil(pt.h * pt.scale)));
        const SkImageInfo info = SkImageInfo::MakeN32Premul(pxW, pxH);
        if (sk_sp<SkSurface> off = gpuSurface->makeSurface(info)) {
            SkCanvas *oc = off->getCanvas();
            oc->clear(SK_ColorTRANSPARENT);
            oc->scale(pt.scale, pt.scale);
            oc->translate(0.f, -float(pt.tileIndex) * 512.f);
            oc->drawPicture(pt.picture);
            cache.tiles[pt.tileIndex] = {pt.hash, pt.w, pt.h, pt.scale, off->makeImageSnapshot(), cache.frame};
        }
    }
    s.pendingScrollTiles.clear();
}

}  // namespace stillwater::plugins::draw
