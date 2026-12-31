#include "ui/kit/media.hpp"

#include "ui/draw_util.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/effects/SkGradient.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui::kit {

namespace {

const Rgba kWhite{1, 1, 1, 1};
const Rgba kStar{0xF5 / 255.f, 0xC5 / 255.f, 0x18 / 255.f, 1};

SkRRect rr(Box b, float r) { return SkRRect::MakeRectXY(b.sk(), r, r); }

// Opacity on a group (as controls.cpp's): a layer when it isn't 1.
struct Opacity {
    Opacity(Ui &ui, Box b, float o) : ui_(ui), on_(o < 0.999f) {
        if (on_) {
            const SkRect r = b.inset(-2).sk();
            ui_.canvas()->saveLayerAlphaf(&r, std::max(0.f, o));
        }
    }
    ~Opacity() {
        if (on_) ui_.canvas()->restore();
    }
    Ui &ui_;
    bool on_;
};

// A wrapped text block from its top edge; returns the y under it.
float block(Ui &ui, const std::string &s, float x, float y, float w, Font f, Rgba color, int maxLines,
            Align align = Align::Left) {
    if (s.empty() || w <= 0) return y;
    const float lh = lineHeight(ui, f);
    const std::vector<std::string> ls = wrap(ui, s, f, w, maxLines);
    const float ax = align == Align::Left ? x : align == Align::Center ? x + w / 2 : x + w;
    lines(ui, ls, ax, y + lh * 0.8f, lh, f, color, align);
    return y + lh * float(ls.size());
}

float blockHeight(Ui &ui, const std::string &s, float w, Font f, int maxLines) {
    if (s.empty() || w <= 0) return 0;
    return lineHeight(ui, f) * float(wrap(ui, s, f, w, maxLines).size());
}

// A vertical or horizontal gradient over a box, clipped to its corners.
void gradient(Ui &ui, Box b, float radius, SkPoint a, SkPoint z, const std::vector<Rgba> &cols, const std::vector<float> &pos) {
    std::vector<SkColor4f> c;
    c.reserve(cols.size());
    for (const Rgba &k : cols) c.push_back(sk(k));
    const SkPoint pts[2] = {a, z};
    SkPaint p;
    p.setAntiAlias(true);
    p.setShader(SkShaders::LinearGradient(
        pts, SkGradient(SkGradient::Colors({c.data(), c.size()}, {pos.data(), pos.size()}, SkTileMode::kClamp), {})));
    ui.canvas()->drawRRect(rr(b, radius), p);
}

// The breathing of a loading block: 0.45..0.75.
float breathe(Ui &ui) {
    ui.wakeIn(kSlowFrameMs);
    const double t = double(ui.now() % 1600) / 1600.0;
    return 0.6f + 0.15f * float(std::sin(t * 2 * M_PI));
}

}  // namespace

// ── Art ─────────────────────────────────────────────────────────────────────────

SkRect coverSource(float iw, float ih, float bw, float bh, bool alignTop) {
    if (iw <= 0 || ih <= 0 || bw <= 0 || bh <= 0) return SkRect::MakeWH(std::max(iw, 0.f), std::max(ih, 0.f));
    const float want = bw / bh, have = iw / ih;
    if (have > want) {  // wider than the box: cut the sides
        const float w = ih * want;
        return SkRect::MakeXYWH((iw - w) / 2, 0, w, ih);
    }
    const float h = iw / want;
    return SkRect::MakeXYWH(0, alignTop ? 0 : (ih - h) / 2, iw, h);
}

void art(Ui &ui, Box b, const ArtSpec &s) {
    if (b.w <= 0 || b.h <= 0) return;
    const Palette &P = ui.pal();
    const float radius = s.round ? std::min(b.w, b.h) / 2 : s.radius;
    const float in = s.fadeKey.empty() ? (s.image ? 1.f : 0.f) : ui.ease(s.fadeKey, s.image ? 1.f : 0.f, "fade");
    SkCanvas *c = ui.canvas();
    c->save();
    c->clipRRect(rr(b, radius), true);
    if (in < 0.999f) {
        fill(ui, b, 0, fade(P.surfaceContainerHighest, s.opacity));
        if (!s.placeholder.empty()) {
            const float g = std::clamp(std::min(b.w, b.h) * 0.3f, 16.f, 48.f);
            glyph(ui, s.placeholder, b.cx(), b.cy(), g, fade(P.colorOnSurfaceVariant, 0.6f * s.opacity * (1 - in)));
        }
    }
    if (s.image && in > 0.001f) {
        SkPaint p;
        p.setAlphaf(std::clamp(in * s.opacity, 0.f, 1.f));
        const SkRect src = coverSource(float(s.image->width()), float(s.image->height()), b.w, b.h);
        c->drawImageRect(s.image, src, b.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &p,
                         SkCanvas::kFast_SrcRectConstraint);
    }
    c->restore();
}

// ── MediaTile ───────────────────────────────────────────────────────────────────

float mediaTileHeight(Ui &ui, float width, float aspect) {
    return std::round(width * aspect) + space2 + 2 * lineHeight(ui, type::titleSmall) + 2 +
           2 * lineHeight(ui, type::bodySmall);
}

void mediaTile(Ui &ui, const std::string &id, Box b, const MediaTileSpec &s) {
    const Palette &P = ui.pal();
    const Box artBox{b.x, b.y, b.w, std::round(b.w * s.aspect)};
    if (s.loading) {
        Opacity op(ui, artBox, breathe(ui));
        fill(ui, artBox, s.round ? artBox.w / 2 : radiusMd, P.surfaceContainerHighest);
        return;
    }
    // The cell: the tile and 8 px round it light under the pointer.
    const Box cell = b.inset(-space2);
    Layer layer;
    layer.enabled = s.enabled;
    layer.selected = s.selected;
    layer.flags = kClick | kRightClick;
    const bool hot = s.enabled && (ui.over(id) || ui.over(id + "/menu"));
    layer.keyboardFocus = ui.over(id + "/menu");
    stateLayer(ui, id, cell, radiusMd, P.colorOnSurface, layer);

    Opacity op(ui, b, s.enabled ? 1.f : disabledContent);
    // The art, a little smaller while pressed.
    const float k = ui.ease(id + "#press", ui.pressed(id) ? 0.98f : 1.f, "quick");
    const Box shown = artBox.scaled(k);
    ArtSpec a;
    a.image = s.image;
    a.placeholder = s.placeholder;
    a.round = s.round;
    a.fadeKey = id + "#in";
    art(ui, shown, a);
    if (s.selected) stroke(ui, shown, s.round ? shown.w / 2 : radiusMd, 2.f, P.primary);

    float by = shown.y + 6;
    for (const TileBadge &bd : s.badges) {
        const Rgba bg = bd.accent ? P.primary : P.primaryContainer;
        const Rgba fg = bd.accent ? P.colorOnPrimary : P.colorOnPrimaryContainer;
        circle(ui, shown.x + 6 + 14, by + 14, 14, bg);
        glyph(ui, bd.icon, shown.x + 20, by + 14, 17, fg, 1);
        by += 34;
    }
    if (s.progress >= 0) {
        const Box line{shown.x + space2, shown.bottom() - space2 - 4, shown.w - 2 * space2, 4};
        progressBar(ui, line, {std::clamp(s.progress, 0.f, 1.f), P.primary, Rgba{0, 0, 0, 0.45f}, id + "#prog"});
    }

    float ty = artBox.bottom() + space2;
    ty = block(ui, s.title, b.x, ty, b.w, type::titleSmall, P.colorOnSurface, 2) + 2;
    block(ui, s.subtitle, b.x, ty, b.w, type::bodySmall, P.colorOnSurfaceVariant, 2);

    if (s.menu && hot) {
        IconButtonSpec m;
        m.icon = "more_vert";
        m.size = 32;
        m.variant = Variant::Filled;
        m.radius = ui.shapeRadius(32);
        m.tip = "More";
        iconButton(ui, id + "/menu", shown.right() - 32 - 6, shown.y + 6, m);
    }
}

// ── ShelfHeader ─────────────────────────────────────────────────────────────────

void shelfHeader(Ui &ui, const std::string &id, Box b, const ShelfHeaderSpec &s) {
    const Palette &P = ui.pal();
    float right = b.right();
    if (s.paging) {
        for (int i = 1; i >= 0; --i) {
            IconButtonSpec a;
            a.icon = i ? "chevron_right" : "chevron_left";
            a.size = 32;
            a.radius = ui.shapeRadius(32);
            a.enabled = i ? s.canForward : s.canBack;
            a.tip = i ? "Next" : "Previous";
            right -= 32;
            iconButton(ui, id + (i ? "/forward" : "/back"), right, b.y + (b.h - 32) / 2, a);
            right -= space1;
        }
    }
    if (!s.action.empty()) {
        PillSpec p;
        p.text = s.action;
        p.variant = PillVariant::Text;
        const float w = pillWidth(ui, p);
        right -= w;
        pillButton(ui, id + "/action", right, b.y + (b.h - pillHeight(p)) / 2, p);
        right -= space2;
    }
    const Font head = type::titleLarge.bold(600);
    const float avail = std::max(0.f, right - b.x);
    const std::string t = elided(ui, s.title, head, avail);
    text(ui, t, b.x, midBaseline(ui, head, b.y, b.h), head, P.colorOnSurface);
    if (!s.subtitle.empty()) {
        const float tw = textWidth(ui, t, head) + space3;
        if (tw < avail)
            label(ui, s.subtitle, {b.x + tw, b.y, avail - tw, b.h}, type::bodyMedium, P.colorOnSurfaceVariant);
    }
}

// ── HeroBanner ──────────────────────────────────────────────────────────────────

void heroBanner(Ui &ui, const std::string &id, Box b, const HeroSpec &s) {
    if (b.w <= 0 || b.h <= 0) return;
    const float radius = s.radius >= 0 ? s.radius : std::max(0.f, ui.windowRadius() - 4);
    ArtSpec a;
    a.image = s.image;
    a.placeholder = "";
    a.radius = radius;
    a.fadeKey = id + "#in";
    art(ui, b, a);
    // The scrim: from the left, and from the foot.
    gradient(ui, b, radius, {b.x, 0}, {b.right(), 0}, {{0, 0, 0, 0.78f}, {0, 0, 0, 0.35f}, {0, 0, 0, 0}}, {0, 0.55f, 1});
    gradient(ui, b, radius, {0, b.y}, {0, b.bottom()}, {{0, 0, 0, 0}, {0, 0, 0, 0.45f}}, {0.5f, 1});
    Layer layer;
    stateLayer(ui, id, b, radius, kWhite, layer);

    const float pad = b.w < 520 ? space5 : 28;
    const float colW = std::min(b.w * 0.55f, 520.f) + (b.w < 520 ? b.w * 0.3f : 0);
    const bool tall = b.h > 260;
    // Laid out from the foot up: actions, body, meta, title, eyebrow.
    const Font titleF = type::displaySmall.bold(700).px(b.w < 640 ? 28 : 36);
    float h = 0;
    const float eyebrowH = s.eyebrow.empty() ? 0 : lineHeight(ui, type::labelSmall) + space2;
    const float titleH = blockHeight(ui, s.title, colW, titleF, 2);
    const float metaH = s.meta.empty() ? 0 : lineHeight(ui, type::labelLarge) + space2;
    const float bodyH = tall ? blockHeight(ui, s.body, colW, type::bodyMedium, 3) : 0;
    const float actionsH = s.actions.empty() ? 0 : 40 + 14;
    h = eyebrowH + titleH + space2 + metaH + (bodyH > 0 ? bodyH + space2 : 0) + actionsH;
    float y = b.bottom() - pad - h;
    const float x = b.x + pad;
    if (!s.eyebrow.empty()) {
        std::string up = s.eyebrow;
        std::transform(up.begin(), up.end(), up.begin(), [](unsigned char ch) { return char(std::toupper(ch)); });
        text(ui, up, x, y + lineHeight(ui, type::labelSmall) * 0.8f, type::labelSmall.bold(700), fade(kWhite, 0.8f));
        y += eyebrowH;
    }
    y = block(ui, s.title, x, y, colW, titleF, kWhite, 2) + space2;
    if (!s.meta.empty()) {
        label(ui, s.meta, {x, y, colW, lineHeight(ui, type::labelLarge)}, type::labelLarge, fade(kWhite, 0.85f));
        y += metaH;
    }
    if (bodyH > 0) y = block(ui, s.body, x, y, colW, type::bodyMedium, fade(kWhite, 0.85f), 3) + space2;
    if (!s.actions.empty()) {
        float ax = x;
        y += 6;
        for (size_t i = 0; i < s.actions.size(); ++i) {
            PillSpec p;
            p.text = s.actions[i].label;
            p.icon = s.actions[i].icon;
            p.variant = i == 0 ? PillVariant::Filled : PillVariant::Tonal;
            p.compact = false;
            ax += pillButton(ui, id + "/" + s.actions[i].value, ax, y, p) + space2;
        }
    }
}

// ── Backdrop ────────────────────────────────────────────────────────────────────

void backdrop(Ui &ui, Box b, sk_sp<SkImage> image, float opacity, const std::string &fadeKey) {
    if (b.w <= 0 || b.h <= 0) return;
    const Palette &P = ui.pal();
    const float in = fadeKey.empty() ? (image ? 1.f : 0.f) : ui.ease(fadeKey, image ? 1.f : 0.f, "fade");
    if (image && in > 0.001f) {
        SkPaint p;
        p.setAlphaf(std::clamp(in * opacity, 0.f, 1.f));
        const SkRect src = coverSource(float(image->width()), float(image->height()), b.w, b.h, true);
        ui.canvas()->drawImageRect(image, src, b.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &p,
                                   SkCanvas::kFast_SrcRectConstraint);
    }
    const Rgba body = P.windowBody;
    gradient(ui, b, 0, {0, b.y}, {0, b.bottom()}, {fade(body, 0.1f), fade(body, 0.75f), body}, {0, 0.65f, 1});
}

// ── Rating ──────────────────────────────────────────────────────────────────────

float ratingWidth(float starSize) { return starSize * 5; }

int ratingAt(float x, float starsWidth) {
    if (starsWidth <= 0) return 0;
    const float step = starsWidth / 5;
    const int i = std::clamp(int(x / step), 0, 4);
    const float frac = x / step - float(i);
    return (i + 1) * 2 - (frac < 0.5f ? 1 : 0);
}

void rating(Ui &ui, const std::string &id, Box b, const RatingSpec &s) {
    const Palette &P = ui.pal();
    const float size = b.h;
    const Box stars{b.x, b.y, ratingWidth(size), size};
    int hover = 0;
    if (s.editable) {
        if (ui.hit(id, stars, 0, kClick | kTrack)) hover = ratingAt(ui.pointer().x() - stars.x, stars.w);
    }
    const int shown = hover > 0 ? hover : int(std::lround(std::clamp(s.value, 0.f, 10.f)));
    if (ui.access()) {
        Access a;
        a.role = s.editable ? Role::Slider : Role::Label;
        char stars5[32];
        std::snprintf(stars5, sizeof stars5, "%g of 5 stars", double(std::lround(std::clamp(s.value, 0.f, 10.f))) / 2);
        a.name = s.editable ? "Rating" : stars5;
        if (s.editable) a.range = {0, 5, 0.5f, float(std::lround(std::clamp(s.value, 0.f, 10.f))) / 2};
        ui.describe(id, stars, std::move(a));
    }
    const Rgba lit = s.color ? *s.color : kStar;
    for (int i = 0; i < 5; ++i) {
        const int full = (i + 1) * 2;
        const float cx = stars.x + size * (float(i) + 0.5f), cy = stars.cy();
        if (shown >= full) {
            glyph(ui, "star", cx, cy, size, lit, 1);
        } else if (shown == full - 1) {
            glyph(ui, "star", cx, cy, size, P.colorOnSurfaceVariant, 0);
            glyph(ui, "star_half", cx, cy, size, lit, 1);
        } else {
            glyph(ui, "star", cx, cy, size, P.colorOnSurfaceVariant, 0);
        }
    }
    if (s.showValue && shown > 0) {
        char buf[16];
        std::snprintf(buf, sizeof buf, "%.1f", float(shown) / 2);
        label(ui, buf, {stars.right() + space2, b.y, std::max(0.f, b.right() - stars.right() - space2), b.h}, type::labelLarge,
              P.colorOnSurfaceVariant);
    }
}

// ── ProgressBar ─────────────────────────────────────────────────────────────────

void progressBar(Ui &ui, Box b, const ProgressSpec &s) {
    if (b.w <= 0 || b.h <= 0) return;
    const Palette &P = ui.pal();
    const float v = s.key.empty() ? clamp01(s.value) : ui.ease(s.key, clamp01(s.value), "standard", true);
    const float r = b.h / 2;
    fill(ui, b, r, s.track ? *s.track : P.surfaceContainerHighest);
    if (v > 0) fill(ui, {b.x, b.y, std::max(b.h, b.w * v), b.h}, r, s.color ? *s.color : P.primary);
    if (ui.access() && !s.key.empty()) {
        Access a;
        a.role = Role::Progress;
        a.range = {.to = 100, .value = std::round(clamp01(s.value) * 100)};
        ui.describe(s.key, b, std::move(a));
    }
}

// ── MediaRow ────────────────────────────────────────────────────────────────────

namespace {
float rowTextWidth(float width, const MediaRowSpec &s) {
    const bool hasArt = s.artW > 0 && s.artH > 0;
    return width - 2 * space3 - (hasArt ? s.artW + 14 : 0) - float(s.actions.size()) * (36 + space1) -
           (s.actions.empty() ? 0 : 14);
}
}  // namespace

float mediaRowHeight(Ui &ui, float width, const MediaRowSpec &s) {
    const float tw = rowTextWidth(width, s);
    float th = lineHeight(ui, type::titleSmall) + 2;
    if (!s.meta.empty()) th += lineHeight(ui, type::bodySmall) + 2;
    th += blockHeight(ui, s.body, tw, type::bodySmall, s.bodyLines);
    const bool hasArt = s.artW > 0 && s.artH > 0;
    return std::max(hasArt ? s.artH : 0.f, th) + 20;
}

void mediaRow(Ui &ui, const std::string &id, Box b, const MediaRowSpec &s) {
    const Palette &P = ui.pal();
    const Box cell = b.inset(6, 0);
    Layer layer;
    layer.enabled = !s.dimmed;
    layer.selected = s.selected;
    layer.flags = kClick | kRightClick;
    stateLayer(ui, id, cell, radiusMd, P.colorOnSurface, layer);

    Opacity op(ui, b, s.dimmed ? 0.6f : 1.f);
    float x = b.x + space3;
    const bool hasArt = s.artW > 0 && s.artH > 0;
    const float tw = rowTextWidth(b.w, s);
    float th = lineHeight(ui, type::titleSmall) + 2 + (s.meta.empty() ? 0 : lineHeight(ui, type::bodySmall) + 2) +
               blockHeight(ui, s.body, tw, type::bodySmall, s.bodyLines);
    const float top = b.y + std::max(10.f, (b.h - std::max(hasArt ? s.artH : 0.f, th)) / 2);
    if (hasArt) {
        ArtSpec a;
        a.image = s.image;
        a.placeholder = s.placeholder;
        a.radius = radiusSm;
        a.fadeKey = id + "#in";
        art(ui, {x, top, s.artW, s.artH}, a);
        x += s.artW + 14;
    }
    float y = top;
    label(ui, s.title, {x, y, tw, lineHeight(ui, type::titleSmall)}, type::titleSmall, P.colorOnSurface);
    y += lineHeight(ui, type::titleSmall) + 2;
    if (!s.meta.empty()) {
        label(ui, s.meta, {x, y, tw, lineHeight(ui, type::bodySmall)}, type::bodySmall, P.colorOnSurfaceVariant);
        y += lineHeight(ui, type::bodySmall) + 2;
    }
    block(ui, s.body, x, y, tw, type::bodySmall, P.colorOnSurfaceVariant, s.bodyLines);

    if (!s.dimmed) {
        float ax = b.right() - space3 - 36;
        for (auto it = s.actions.rbegin(); it != s.actions.rend(); ++it) {
            IconButtonSpec ib;
            ib.icon = it->icon;
            ib.size = 36;
            ib.radius = ui.shapeRadius(36);
            ib.variant = it->filled ? Variant::Filled : Variant::Standard;
            ib.tip = it->tip;
            iconButton(ui, id + "/" + it->value, ax, b.cy() - 18, ib);
            ax -= 36 + space1;
        }
    }
}

// ── Disclosure ──────────────────────────────────────────────────────────────────

void disclosure(Ui &ui, const std::string &id, Box b, const DisclosureSpec &s) {
    const Palette &P = ui.pal();
    const float radius = s.radius >= 0 ? s.radius : std::max(0.f, ui.windowRadius() - 4);
    Layer layer;
    stateLayer(ui, id, b, radius, P.colorOnSurface, layer);
    const float turn = ui.ease(id + "#turn", s.expanded ? 180.f : 0.f, "standard");
    glyph(ui, "expand_more", b.x + space3 + 12, b.cy(), 24, P.colorOnSurfaceVariant, 0, 400, turn);
    if (ui.access()) {
        Access a;
        a.role = Role::Button;
        a.name = s.title;
        a.states = kAccExpandable | accIf(s.expanded, kAccExpanded);
        ui.describe(id, b, std::move(a));
    }
    const float x = b.x + space3 + 24 + space3;
    float right = b.right() - space3;
    for (auto it = s.actions.rbegin(); it != s.actions.rend(); ++it) {
        IconButtonSpec ib;
        ib.icon = it->icon;
        ib.size = 36;
        ib.radius = ui.shapeRadius(36);
        ib.variant = it->filled ? Variant::Filled : Variant::Standard;
        ib.tip = it->tip;
        right -= 36;
        iconButton(ui, id + "/" + it->value, right, b.cy() - 18, ib);
        right -= space1;
    }
    const float tw = std::max(0.f, right - space2 - x);
    const float l1 = lineHeight(ui, type::titleMedium), l2 = s.subtitle.empty() ? 0 : lineHeight(ui, type::bodySmall);
    const float pg = s.progress >= 0 ? 4 + space2 : 0;
    const float top = b.y + (b.h - l1 - l2 - pg) / 2;
    label(ui, s.title, {x, top, tw, l1}, type::titleMedium, P.colorOnSurface);
    if (l2 > 0) label(ui, s.subtitle, {x, top + l1, tw, l2}, type::bodySmall, P.colorOnSurfaceVariant);
    if (s.progress >= 0) progressBar(ui, {x, top + l1 + l2 + space2, std::min(tw, 240.f), 4}, {s.progress, {}, {}, id + "#prog"});
}

// ── PageState ───────────────────────────────────────────────────────────────────

float pageStateHeight(Ui &ui, float width, const PageStateSpec &s) {
    if (s.loading) return 10;
    const float w = std::min(width, 420.f);
    float h = 48;
    if (!s.title.empty()) h += space3 + lineHeight(ui, type::titleMedium);
    if (!s.message.empty()) h += space3 + blockHeight(ui, s.message, w, type::bodyMedium, 6);
    if (!s.action.empty()) h += space3 + 4 + 40;
    return h;
}

void pageState(Ui &ui, const std::string &id, Box b, const PageStateSpec &s) {
    const Palette &P = ui.pal();
    if (s.loading) {
        // Three dots breathing in turn.
        ui.wakeIn(kSlowFrameMs);
        const float cycle = 1240;
        for (int i = 0; i < 3; ++i) {
            const float t = std::fmod(float(ui.now()) - float(i) * 160, cycle) / cycle;
            const float o = 0.25f + 0.75f * float(std::pow(std::sin(std::clamp(t / 0.62f, 0.f, 1.f) * M_PI), 2));
            circle(ui, b.cx() + float(i - 1) * 18, b.cy(), 5, fade(P.primary, o));
        }
        return;
    }
    const float w = std::min(b.w, 420.f);
    const float x = b.cx() - w / 2;
    float y = b.cy() - pageStateHeight(ui, b.w, s) / 2;
    glyph(ui, s.icon, b.cx(), y + 24, 48, fade(P.colorOnSurfaceVariant, 0.7f));
    y += 48;
    if (!s.title.empty()) {
        y += space3;
        label(ui, s.title, {x, y, w, lineHeight(ui, type::titleMedium)}, type::titleMedium, P.colorOnSurface, Align::Center);
        y += lineHeight(ui, type::titleMedium);
    }
    if (!s.message.empty()) y = block(ui, s.message, x, y + space3, w, type::bodyMedium, P.colorOnSurfaceVariant, 6, Align::Center);
    if (!s.action.empty()) {
        PillSpec p;
        p.text = s.action;
        p.variant = PillVariant::Tonal;
        p.compact = false;
        const float pw = pillWidth(ui, p);
        pillButton(ui, id + "/action", b.cx() - pw / 2, y + space3 + 4, p);
    }
}

// ── Skeleton ────────────────────────────────────────────────────────────────────

void skeleton(Ui &ui, Box b, float radius) {
    if (b.w <= 0 || b.h <= 0) return;
    const Palette &P = ui.pal();
    fill(ui, b, radius, fade(P.surfaceContainerHighest, 0.8f));
    ui.wake();
    // A soft band of light crossing it every 1.4 s.
    const float t = float(ui.now() % 1400) / 1400.f;
    const float band = std::max(80.f, b.w * 0.4f);
    const float cx = b.x - band + (b.w + 2 * band) * t;
    const Rgba hi = fade(P.colorOnSurface, P.dark ? 0.06f : 0.10f);
    ui.canvas()->save();
    ui.canvas()->clipRRect(rr(b, radius), true);
    gradient(ui, {cx - band / 2, b.y, band, b.h}, 0, {cx - band / 2, 0}, {cx + band / 2, 0}, {transparent(), hi, transparent()},
             {0, 0.5f, 1});
    ui.canvas()->restore();
}

// ── Card ────────────────────────────────────────────────────────────────────────

void card(Ui &ui, Box b, float radius) {
    const Palette &P = ui.pal();
    const float r = radius >= 0 ? radius : std::max(0.f, ui.windowRadius() - 4);
    fill(ui, b, r, P.windowCard);
    if (!P.dark) stroke(ui, b, r, 1, P.outlineVariant);
}

}  // namespace stillwater::ui::kit
