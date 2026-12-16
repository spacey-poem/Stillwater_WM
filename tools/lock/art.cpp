#include "art.hpp"

#include "ui/bar_theme.hpp"
#include "ui/kit/palette.hpp"
#include "ui/motion.hpp"

#include <cstdlib>
#include <cstring>
#include <pango/pangocairo.h>

namespace lock {

namespace {

Palette gPalette;

constexpr float kRingGlow = 14.0f;
constexpr float kDotCoreRadius = 3.2f;
constexpr float kDotGlowRadius = 6.0f;
constexpr float kArcStroke = 5.0f;
constexpr float kArcGlow = 9.0f;
constexpr float kTrailSpacing = 0.17f;
constexpr float kOrbitPeriod = 1.7f;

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

float angleDelta(float a, float b) {
    float d = std::fmod(a - b, kTau);
    if (d > kTau * 0.5f) d -= kTau;
    if (d < -kTau * 0.5f) d += kTau;
    return d;
}

// A w×h image whose pixels `fill` writes (x, y, pixel).
template <typename F>
cairo_surface_t *image(int w, int h, F fill) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, std::max(1, w), std::max(1, h));
    cairo_surface_flush(s);
    uint8_t *data = cairo_image_surface_get_data(s);
    const int stride = cairo_image_surface_get_stride(s);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) fill(x, y, data + static_cast<size_t>(y) * stride + x * 4);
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
    p.dotHalo = rgb(k.primary);
    p.dotCore = mix(rgb(k.primary), rgb(k.colorOnSurface), 0.45f);
    p.flashKey = rgb(k.primary);
    p.flashCaps = rgb(k.warningOrange);
    p.flashBackspace = rgb(k.tertiary);
    p.wrong[0] = rgb(k.errorColor);
    p.wrong[1] = mix(rgb(k.errorColor), rgb(k.errorContainer), 0.4f);
    p.strength = k.dark ? 0.32f : 0.26f;
    p.shade = k.dark ? 0.45f : 0.10f;
    p.vignette = k.dark ? 0.28f : 0.10f;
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

// The diagonal gradient through tints of the ring's sweep, the bottom
// settling darker, with the display frame's inset shadow (as the splash).
cairo_surface_t *renderBackground(int w, int h) {
    const Palette &p = gPalette;
    const Rgb stops[3] = {mix(p.base, p.sweep[0], p.strength), mix(p.base, p.sweep[1], p.strength * 0.8f),
                          mix(p.base, p.sweep[2], p.strength * 0.6f)};
    const float len = std::sqrt(float(w) * w + float(h) * h);
    const float ux = w / len, uy = h / len;
    const float reach = float(std::min(w, h)) * 0.02f;
    const float cornerR = reach * 3.0f;
    const float topStretch = 1.5f;
    const float dark = p.vignette;
    auto shadowLight = [&](int x, int y) {
        float dx = std::min(x + 0.5f, w - x - 0.5f);
        float dy = std::min((y + 0.5f) / topStretch, h - y - 0.5f);
        float d;
        if (dx < cornerR && dy < cornerR) d = std::max(0.0f, cornerR - std::hypot(cornerR - dx, cornerR - dy));
        else d = std::min(dx, dy);
        float q = d / reach;
        return q > 2.5f ? 1.0f : 1.0f - dark * std::exp(-q * q);
    };
    return image(w, h, [&](int x, int y, uint8_t *px) {
        const float shade = 1.0f - p.shade * smoothstep(0.0f, 1.0f, float(y) / h);
        float t = smoothstep(0.0f, 1.0f, (x * ux + y * uy) / len);
        Rgb c = t < 0.5f ? mix(stops[0], stops[1], t * 2.0f) : mix(stops[1], stops[2], (t - 0.5f) * 2.0f);
        float n = hashNoise(x, y) - 0.5f;
        const float k = shade * shadowLight(x, y);
        putPremul(px, {c.r * k + n, c.g * k + n, c.b * k + n}, 1.0f);
    });
}

cairo_surface_t *renderRing(int size, float scale, RingStyle style) {
    const bool wrong = style == RingStyle::Wrong;
    const float c = size * 0.5f;
    const float r = kRingRadius * scale;
    const float halfStroke = kRingStroke * scale * (wrong ? 0.8f : 0.5f);
    const float glow = kRingGlow * scale * (wrong ? 1.6f : 1.0f);
    const float haloStrength = wrong ? 0.55f : 0.28f;
    return image(size, size, [&](int x, int y, uint8_t *px) {
        float dx = x + 0.5f - c, dy = y + 0.5f - c;
        float d = std::sqrt(dx * dx + dy * dy);
        float off = std::fabs(d - r);
        float stroke = clamp01(halfStroke - off + 0.5f);
        float halo = std::exp(-(off * off) / (glow * glow)) * haloStrength;
        float a = std::max(stroke * (wrong ? 0.95f : 0.85f), halo);
        float u = (std::atan2(dx, -dy) + kTau * 0.5f) / kTau;
        float s = 1.0f - std::fabs(2.0f * u - 1.0f);
        const Palette &p = gPalette;
        Rgb col = wrong ? mix(p.wrong[0], p.wrong[1], s)
                        : (s < 0.5f ? mix(p.sweep[0], p.sweep[1], s * 2.0f) : mix(p.sweep[1], p.sweep[2], (s - 0.5f) * 2.0f));
        putPremul(px, col, a);
    });
}

cairo_surface_t *renderDot(int size, float scale) {
    const float c = size * 0.5f;
    const float rc = kDotCoreRadius * scale, glow = kDotGlowRadius * scale;
    return image(size, size, [&](int x, int y, uint8_t *px) {
        float dx = x + 0.5f - c, dy = y + 0.5f - c;
        float d = std::sqrt(dx * dx + dy * dy);
        float core = clamp01(rc - d + 0.5f);
        float halo = std::exp(-(d * d) / (glow * glow)) * 0.55f;
        putPremul(px, mix(gPalette.dotHalo, gPalette.dotCore, core), std::max(core, halo));
    });
}

Arc renderArc(float scale, float angle, float span, Rgb color) {
    const int box = static_cast<int>(std::ceil(kRingBox * scale));
    const float c = box * 0.5f;
    const float r = kRingRadius * scale;
    const float halfStroke = kArcStroke * scale * 0.5f;
    const float glow = kArcGlow * scale;
    const float pad = halfStroke + 2.5f * glow;
    float minX = box, minY = box, maxX = 0, maxY = 0;
    for (int i = 0; i <= 32; ++i) {
        float a = angle - span * 0.5f + span * i / 32.0f;
        for (float rr : {r - pad, r + pad}) {
            float x = c + rr * std::cos(a), y = c + rr * std::sin(a);
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
            minY = std::min(minY, y);
            maxY = std::max(maxY, y);
        }
    }
    Arc arc;
    arc.x = std::clamp(static_cast<int>(std::floor(minX - pad * 0.5f)), 0, box - 1);
    arc.y = std::clamp(static_cast<int>(std::floor(minY - pad * 0.5f)), 0, box - 1);
    arc.w = std::clamp(static_cast<int>(std::ceil(maxX + pad * 0.5f)), arc.x + 1, box) - arc.x;
    arc.h = std::clamp(static_cast<int>(std::ceil(maxY + pad * 0.5f)), arc.y + 1, box) - arc.y;
    const Rgb core = mix(color, {255, 255, 255}, 0.35f);
    arc.image = image(arc.w, arc.h, [&](int x, int y, uint8_t *px) {
        float dx = arc.x + x + 0.5f - c, dy = arc.y + y + 0.5f - c;
        float d = std::sqrt(dx * dx + dy * dy);
        float along = std::fabs(angleDelta(std::atan2(dy, dx), angle)) / (span * 0.5f);
        float taper = 1.0f - smoothstep(0.55f, 1.0f, along);
        float off = std::fabs(d - r);
        float stroke = clamp01(halfStroke - off + 0.5f);
        float halo = std::exp(-(off * off) / (glow * glow)) * 0.6f;
        putPremul(px, mix(color, core, stroke), std::max(stroke, halo) * taper);
    });
    return arc;
}

cairo_surface_t *renderText(const std::string &text, float scale, float px, int weight, Rgb color, int *logicalW, int *logicalH) {
    cairo_surface_t *probe = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *pcr = cairo_create(probe);
    PangoLayout *layout = pango_cairo_create_layout(pcr);
    PangoFontDescription *font = pango_font_description_from_string(gPalette.font.c_str());
    pango_font_description_set_absolute_size(font, px * scale * PANGO_SCALE);
    pango_font_description_set_weight(font, static_cast<PangoWeight>(weight));
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, text.c_str(), -1);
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

// Faster through the bottom of its orbit, lingering at the top.
void layoutComet(Dot out[kTrail], float time, float cx, float cy, float orbit, float alpha) {
    float phase = time / kOrbitPeriod;
    float head = kTau * phase + 0.35f * std::sin(kTau * phase) - kTau * 0.25f;
    for (int k = 0; k < kTrail; ++k) {
        float a = head - k * kTrailSpacing;
        float f = 1.0f - float(k) / kTrail;
        out[k] = {cx + orbit * std::cos(a), cy + orbit * std::sin(a), kDotBox * (0.45f + 0.55f * f), clamp01(alpha * std::pow(f, 1.6f))};
    }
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
