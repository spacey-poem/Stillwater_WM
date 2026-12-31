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

Rgb rgb(stillwater::ui::Rgba c) { return {c.r * 255.0f, c.g * 255.0f, c.b * 255.0f}; }

}  // namespace

const Palette &palette() { return gPalette; }

void loadTheme() {
    namespace ui = stillwater::ui;
    ui::Theme t;
    if (!ui::loadTheme(t, false)) t.dark = true;  // no theme yet: the splash's dark look
    const ui::kit::Palette k = ui::kit::Palette::from(t);
    Palette p;
    p.dark = k.dark;
    p.base = rgb(k.surfaceDim);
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
