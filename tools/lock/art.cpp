#include "art.hpp"

#include "ui/bar_theme.hpp"
#include "ui/kit/palette.hpp"
#include "ui/motion.hpp"

#include <cstdlib>
#include <cstring>
#include <pango/pangocairo.h>
#include <thread>

namespace lock {

namespace {

Palette gPalette;

float smoothstep(float e0, float e1, float x) {
    float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
Rgb rgb(stillwater::ui::Rgba c) { return {c.r * 255.0f, c.g * 255.0f, c.b * 255.0f}; }

// Dither for the gradient, which bands in 8 bits across a dark, nearly flat range.
float hashNoise(uint32_t x, uint32_t y) {
    uint32_t h = x * 374761393u + y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xffffu) / 65536.0f;
}

// Premultiplied ARGB32 (cairo's, little-endian BGRA bytes).
void putPremul(uint8_t *p, Rgb c, float a) {
    a = clamp01(a);
    p[0] = static_cast<uint8_t>(std::clamp(c.b * a + 0.5f, 0.0f, 255.0f));
    p[1] = static_cast<uint8_t>(std::clamp(c.g * a + 0.5f, 0.0f, 255.0f));
    p[2] = static_cast<uint8_t>(std::clamp(c.r * a + 0.5f, 0.0f, 255.0f));
    p[3] = static_cast<uint8_t>(a * 255.0f + 0.5f);
}

// A w×h image whose pixels `fill` writes (x, y, pixel).
template <typename F>
cairo_surface_t *image(int w, int h, F fill) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::max(1, w), std::max(1, h));
    cairo_surface_flush(s);
    uint8_t *data = cairo_image_surface_get_data(s);
    const int stride = cairo_image_surface_get_stride(s);
    auto rows = [&](int from, int to) {
        for (int y = from; y < to; ++y)
            for (int x = 0; x < w; ++x) fill(x, y, data + static_cast<size_t>(y) * stride + x * 4);
    };
    // A screenful takes a while on one core, and the lock must cover the screen soon.
    const int n = w * h > 400000 ? std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 8) : 1;
    std::vector<std::thread> others;
    for (int i = 1; i < n; ++i) others.emplace_back(rows, static_cast<int>(int64_t(h) * i / n), static_cast<int>(int64_t(h) * (i + 1) / n));
    rows(0, h / n);
    for (auto &t : others) t.join();
    cairo_surface_mark_dirty(s);
    return s;
}

}  // namespace

const Palette &palette() { return gPalette; }

void loadTheme() {
    namespace ui = stillwater::ui;
    ui::Theme t;
    if (!ui::loadTheme(t)) t.dark = true;  // no theme yet: the splash's dark look
    const ui::kit::Palette k = ui::kit::Palette::from(t);
    Palette p;
    p.dark = k.dark;
    p.base = rgb(k.surfaceDim);
    p.sweep[0] = rgb(k.brandVividStart);
    p.sweep[1] = rgb(k.brandVividMid);
    p.sweep[2] = rgb(k.brandVividEnd);
    p.flashKey = rgb(k.primary);
    p.flashCaps = rgb(k.warningOrange);
    p.flashBackspace = rgb(k.tertiary);
    p.wrong[0] = rgb(k.errorColor);
    p.wrong[1] = mix(rgb(k.errorColor), rgb(k.errorContainer), 0.4f);
    p.text = rgb(k.colorOnSurface);
    p.textDim = rgb(k.colorOnSurfaceVariant);
    p.field = rgb(k.dark ? k.surfaceContainerHigh : k.surfaceContainerLowest);
    p.fieldAlpha = k.dark ? 0.72f : 0.78f;
    p.fieldEdge = rgb(k.outlineVariant);
    p.focus = rgb(k.primary);
    p.error = rgb(k.errorColor);
    p.font = t.font.empty() ? "Sans Serif" : t.font;
    const ui::Motion &m = t.curve("emphasized");
    p.curve = m.firmCurve.empty() ? m.curve : m.firmCurve;
    p.duration = std::clamp(float(m.firmCurve.empty() ? m.duration : m.firmDuration) / 1000.0f, 0.3f, 0.9f);
    // MYSHELL_LOCK_SLOW=N: the transitions N times slower (headless checks
    // of mid-animation frames).
    if (const char *slow = std::getenv("MYSHELL_LOCK_SLOW"); slow && std::atof(slow) > 1.0) p.duration *= static_cast<float>(std::atof(slow));
    gPalette = std::move(p);
}

int64_t themeStamp() { return stillwater::ui::themeStamp(); }
void setDarkOverride(int dark) { stillwater::ui::setDarkOverride(dark); }

float ease(float x) {
    x = clamp01(x);
    return gPalette.curve.empty() ? easeOutCubic(x) : clamp01(stillwater::ui::bezierSpline(gPalette.curve, x));
}

namespace {
// The horizon in a w×h picture.
struct Horizon {
    float cx, cy, top, r;
    Horizon(int w, int h) : cx(w * 0.5f), cy(0), top(h * kHorizonY), r(w * kHorizonR) { cy = top + r; }
    // How far above the edge (below it: negative).
    float above(float x, float y) const { return std::hypot(x - cx, y - cy) - r; }
    float yAt(float x) const { return cy - std::sqrt(std::max(0.0f, r * r - (x - cx) * (x - cx))); }
};
Rgb along(const Rgb c[3], float u) { return u < 0.5f ? mix(c[0], c[1], u * 2.0f) : mix(c[1], c[2], u * 2.0f - 1.0f); }
}  // namespace

cairo_surface_t *renderBackground(int w, int h, bool wrong) {
    const Palette &p = gPalette;
    const Horizon hz(w, h);
    const Rgb sweep[3] = {wrong ? p.wrong[0] : p.sweep[0], wrong ? p.wrong[1] : p.sweep[1], wrong ? p.wrong[0] : p.sweep[2]};
    const Rgb white{255, 255, 255};
    const Rgb core = p.dark ? mix(sweep[1], white, wrong ? 0.35f : 0.9f) : sweep[1];
    const Rgb ground = p.dark ? mix(p.base, {0, 0, 0}, 0.6f) : mix(p.base, white, 0.35f);
    const float k = 1.0f / h, line = std::max(1.5f, h * 0.0026f);
    const float glowNear = p.dark ? 0.50f : 0.42f, glowFar = p.dark ? 0.40f : 0.34f;
    return image(w, h, [&](int xi, int yi, uint8_t *px) {
        const float x = xi + 0.5f, y = yi + 0.5f, u = x / w;
        const float d = hz.above(x, y), q = d * k;
        const Rgb col = along(sweep, u);
        Rgb c;
        if (d > 0) {
            // The dawn: tight along the edge and wide over it, and the sun's own halo.
            c = mix(p.base, col, glowNear * std::exp(-q * 26.0f) + glowFar * std::exp(-q * 6.0f));
            const float s = std::hypot(x - hz.cx, y - hz.top) * k;
            c = mix(c, sweep[1], 0.55f * std::exp(-s * 7.0f));
            c = mix(c, core, 0.85f * std::exp(-(s * s) / (0.022f * 0.022f)));
        } else {
            c = mix(ground, p.base, smoothstep(0.0f, 0.42f, -q));
            c = mix(c, col, (p.dark ? 0.30f : 0.26f) * std::exp(q * 16.0f));
        }
        // The edge itself, brightest at the sun and gone at the sides.
        const float side = std::fabs(u - 0.5f) * 2.0f;
        const float a = clamp01(line * 0.5f - std::fabs(d) + 0.5f) * (1.0f - 0.75f * smoothstep(0.55f, 1.0f, side));
        c = mix(c, mix(col, core, std::exp(-side * side * 9.0f)), a);
        const float n = hashNoise(xi, yi) - 0.5f;
        putPremul(px, {c.r + n, c.g + n, c.b + n}, 1.0f);
    });
}

Piece renderFlash(int w, int h, float at, Rgb color) {
    const Horizon hz(w, h);
    const float x0 = at * w, y0 = hz.yAt(x0), half = w * 0.13f;
    const float glow = h * 0.030f, up = h * 0.13f, stroke = std::max(2.0f, h * 0.0042f);
    const float lowest = std::max(hz.yAt(x0 - half), hz.yAt(x0 + half));
    Piece f;
    f.x = std::clamp(static_cast<int>(x0 - half), 0, w - 1);
    f.y = std::clamp(static_cast<int>(std::min({y0, hz.yAt(x0 - half), hz.yAt(x0 + half)}) - up), 0, h - 1);
    f.w = std::clamp(static_cast<int>(std::ceil(x0 + half)), f.x + 1, w) - f.x;
    f.h = std::clamp(static_cast<int>(std::ceil(lowest + 3.0f * glow)), f.y + 1, h) - f.y;
    const Rgb core = mix(color, {255, 255, 255}, gPalette.dark ? 0.55f : 0.0f);
    f.image = image(f.w, f.h, [&](int xi, int yi, uint8_t *px) {
        const float x = f.x + xi + 0.5f, y = f.y + yi + 0.5f, d = hz.above(x, y);
        const float t = std::fabs(x - x0) / half, taper = (1.0f - smoothstep(0.0f, 1.0f, t));
        const float line = clamp01(stroke * 0.5f - std::fabs(d) + 0.5f) * (1.0f - smoothstep(0.5f, 1.0f, t));
        const float near = std::exp(-(d * d) / (glow * glow)) * 0.6f;
        const float over = d > 0 ? 0.35f * (1.0f - smoothstep(0.0f, up, d)) * taper : 0.0f;
        const float halo = 1.0f - (1.0f - near) * (1.0f - over);
        putPremul(px, mix(color, core, line), std::max(line, halo * taper));
    });
    return f;
}

Piece renderSunGlow(int w, int h) {
    const Horizon hz(w, h);
    const float reach = h * 0.34f;
    Piece f;
    f.x = std::max(0, static_cast<int>(hz.cx - reach));
    f.y = std::max(0, static_cast<int>(hz.top - reach));
    f.w = std::min(w, static_cast<int>(hz.cx + reach)) - f.x;
    f.h = std::min(h, static_cast<int>(hz.top + reach * 0.4f)) - f.y;
    const Rgb mid = gPalette.sweep[1], core = gPalette.dark ? mix(mid, {255, 255, 255}, 0.6f) : mid;
    f.image = image(f.w, f.h, [&](int xi, int yi, uint8_t *px) {
        const float x = f.x + xi + 0.5f, y = f.y + yi + 0.5f;
        const float s = clamp01(std::hypot(x - hz.cx, y - hz.top) / reach);
        const float out = clamp01(hz.above(x, y) + 0.5f);
        const float a = (1.0f - s) * (1.0f - s) * (1.0f - s) * 0.85f * out;
        const float n = (hashNoise(xi, yi) - 0.5f) / 255.0f;
        putPremul(px, mix(mid, core, (1.0f - s) * (1.0f - s)), a > 0 ? a + n : 0.0f);
    });
    return f;
}

cairo_surface_t *renderText(const std::string &text, float scale, float px, int weight, Rgb color, int *logicalW, int *logicalH, float maxW) {
    cairo_surface_t *probe = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *pcr = cairo_create(probe);
    PangoLayout *layout = pango_cairo_create_layout(pcr);
    PangoFontDescription *font = pango_font_description_from_string(gPalette.font.c_str());
    pango_font_description_set_absolute_size(font, px * scale * PANGO_SCALE);
    pango_font_description_set_weight(font, static_cast<PangoWeight>(weight));
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, text.c_str(), -1);
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    if (maxW > 0) {
        pango_layout_set_width(layout, static_cast<int>(maxW * scale * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    cairo_destroy(pcr);
    cairo_surface_destroy(probe);
    const int w = std::max(1, tw), h = std::max(1, th);
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(s);
    setSource(cr, color, 1.0f);
    pango_cairo_update_layout(cr, layout);
    pango_cairo_show_layout(cr, layout);
    cairo_destroy(cr);
    g_object_unref(layout);
    pango_font_description_free(font);
    *logicalW = std::max(1, static_cast<int>(std::lround(w / scale)));
    *logicalH = std::max(1, static_cast<int>(std::lround(h / scale)));
    return s;
}

void drawSecret(cairo_t *cr, const std::string &text, float left, float right, float cx, float cy, float px, Rgb color, float alpha) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *font = pango_font_description_from_string(gPalette.font.c_str());
    pango_font_description_set_absolute_size(font, px * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    pango_layout_set_text(layout, text.c_str(), static_cast<int>(text.size()));
    int w = 0, h = 0;
    pango_layout_get_pixel_size(layout, &w, &h);
    float x = std::min(cx - w * 0.5f, right - w);
    if (w <= right - left) x = std::max(x, left);
    cairo_save(cr);
    cairo_rectangle(cr, left, cy - h, right - left, h * 2);
    cairo_clip(cr);
    cairo_move_to(cr, x, cy - h * 0.5f);
    setSource(cr, color, alpha);
    pango_cairo_show_layout(cr, layout);
    cairo_restore(cr);
    g_object_unref(layout);
    pango_font_description_free(font);
}

void roundedRect(cairo_t *cr, double x, double y, double w, double h, double r) {
    r = std::clamp(r, 0.0, std::min(w, h) * 0.5);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -kTau * 0.25, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, kTau * 0.25);
    cairo_arc(cr, x + r, y + h - r, r, kTau * 0.25, kTau * 0.5);
    cairo_arc(cr, x + r, y + r, r, kTau * 0.5, kTau * 0.75);
    cairo_close_path(cr);
}

bool holePath(cairo_t *cr, float w, float h, float e) {
    if (e <= 0.0f) return false;
    e = std::min(e, 1.0f);
    // The circle reaches the corners at e = 1; each half-extent stops at
    // its edge, and the corners straighten as e grows (round for longer
    // than they square up: 1 - e^2).
    const float radius = e * 0.5f * std::hypot(w, h);
    const float hx = std::min(radius, w * 0.5f), hy = std::min(radius, h * 0.5f);
    const float corner = std::min(hx, hy) * (1.0f - e * e);
    cairo_new_path(cr);
    roundedRect(cr, w * 0.5f - hx, h * 0.5f - hy, 2.0f * hx, 2.0f * hy, corner);
    return true;
}

}  // namespace lock
