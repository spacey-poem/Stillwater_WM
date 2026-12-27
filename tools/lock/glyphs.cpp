#include "glyphs.hpp"

#include <initializer_list>
#include <utility>

namespace lock {

namespace {
void roundRect(cairo_t *cr, float x, float y, float w, float h, float r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -kTau / 4, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, kTau / 4);
    cairo_arc(cr, x + r, y + h - r, r, kTau / 4, kTau / 2);
    cairo_arc(cr, x + r, y + r, r, kTau / 2, kTau * 0.75);
    cairo_close_path(cr);
}

void poly(cairo_t *cr, std::initializer_list<std::pair<double, double>> pts, bool close = false) {
    bool first = true;
    for (auto [x, y] : pts) {
        if (first) cairo_move_to(cr, x, y);
        else cairo_line_to(cr, x, y);
        first = false;
    }
    if (close) cairo_close_path(cr);
}
void arc(cairo_t *cr, double x, double y, double r, double from, double to) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x, y, r, from, to);
}
}  // namespace

void glyph(cairo_t *cr, Glyph what, float cx, float cy, float size, Rgb c, float a) {
    cairo_save(cr);
    cairo_translate(cr, cx - size * 0.5f, cy - size * 0.5f);
    cairo_scale(cr, size / 24.0, size / 24.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_width(cr, 1.9);
    setSource(cr, c, a);
    cairo_new_path(cr);
    bool fill = false;
    switch (what) {
    case Glyph::Power:
        arc(cr, 12, 13, 7.5, -kTau / 4 + 0.75, -kTau / 4 - 0.75 + kTau);
        poly(cr, {{12, 3.5}, {12, 11.5}});
        break;
    case Glyph::Sleep:  // a crescent: the outer disc's far side, back along the bite's
        cairo_arc(cr, 11.5, 12.5, 8, 0.35, kTau * 0.75 - 0.10);
        cairo_curve_to(cr, 7.5, 9.5, 12.5, 17.5, 19.0, 15.2);
        cairo_close_path(cr);
        break;
    case Glyph::ScreenOff:
        roundRect(cr, 3, 4.5, 18, 12, 2);
        poly(cr, {{9, 20}, {15, 20}});
        poly(cr, {{4, 2.5}, {20, 19}});
        break;
    case Glyph::Restart:
        arc(cr, 12, 12.5, 7.5, 0, kTau - 0.75);
        poly(cr, {{18.2, 3.2}, {18.2, 7.4}, {14.0, 7.4}});
        break;
    case Glyph::Eye:
    case Glyph::EyeOff:
        cairo_move_to(cr, 2.5, 12);
        cairo_curve_to(cr, 6, 3.7, 18, 3.7, 21.5, 12);
        cairo_curve_to(cr, 18, 20.3, 6, 20.3, 2.5, 12);
        cairo_close_path(cr);
        arc(cr, 12, 12, 3, 0, kTau);
        if (what == Glyph::EyeOff) poly(cr, {{4.5, 4.5}, {19.5, 19.5}});
        break;
    case Glyph::Previous:
        poly(cr, {{18, 6.5}, {18, 17.5}, {9.5, 12}}, true);
        poly(cr, {{6, 6.5}, {6, 17.5}});
        break;
    case Glyph::Next:
        poly(cr, {{6, 6.5}, {6, 17.5}, {14.5, 12}}, true);
        poly(cr, {{18, 6.5}, {18, 17.5}});
        break;
    case Glyph::Play:
        poly(cr, {{8.5, 6}, {8.5, 18}, {18, 12}}, true);
        fill = true;
        break;
    case Glyph::Pause:
        cairo_set_line_width(cr, 2.6);
        poly(cr, {{9, 7}, {9, 17}});
        poly(cr, {{15, 7}, {15, 17}});
        break;
    case Glyph::Up: poly(cr, {{6, 14.5}, {12, 8.5}, {18, 14.5}}); break;
    case Glyph::Down: poly(cr, {{6, 9.5}, {12, 15.5}, {18, 9.5}}); break;
    case Glyph::People:
        cairo_arc(cr, 9, 8.5, 3.5, 0, 2 * M_PI);
        cairo_new_sub_path(cr);
        cairo_move_to(cr, 2.5, 19.5);
        cairo_curve_to(cr, 2.5, 12.8, 15.5, 12.8, 15.5, 19.5);
        cairo_move_to(cr, 15.2, 5.4);
        cairo_curve_to(cr, 19.4, 5.6, 19.4, 11.4, 15.2, 11.6);
        cairo_move_to(cr, 17.6, 14.3);
        cairo_curve_to(cr, 20.2, 15, 21.5, 16.8, 21.5, 19.5);
        break;
    case Glyph::Cup:
        poly(cr, {{4.5, 9}, {16.5, 9}, {16.5, 14}});
        cairo_curve_to(cr, 16.5, 20.5, 4.5, 20.5, 4.5, 14);
        cairo_close_path(cr);
        cairo_move_to(cr, 16.5, 10.5);
        cairo_curve_to(cr, 21.5, 10, 21.5, 16, 16.2, 15.6);
        poly(cr, {{8.5, 3}, {8.5, 5.5}});
        poly(cr, {{12.5, 3}, {12.5, 5.5}});
        break;
    }
    if (fill) cairo_fill_preserve(cr);
    cairo_stroke(cr);
    cairo_restore(cr);
}

// A battery 22x11 at (x, y): its outline, the charge, a bolt while charging.
void batteryGlyph(cairo_t *cr, float x, float y, const lockstatus::Status &st, const Palette &p, float a) {
    cairo_save(cr);
    const float w = 22, h = 11;
    cairo_set_line_width(cr, 1.4);
    setSource(cr, p.text, a * 0.9f);
    roundRect(cr, x + 0.7f, y + 0.7f, w - 1.4f, h - 1.4f, 2.5f);
    cairo_stroke(cr);
    cairo_rectangle(cr, x + w + 1, y + 3.5f, 1.8f, h - 7);
    cairo_fill(cr);
    const float f = std::clamp(st.percent / 100.0f, 0.0f, 1.0f);
    const Rgb fill = st.charging ? p.focus : st.percent <= 15 ? p.error : p.text;
    setSource(cr, fill, a);
    roundRect(cr, x + 2.5f, y + 2.5f, std::max(1.5f, (w - 5) * f), h - 5, 1.2f);
    cairo_fill(cr);
    if (st.charging) {  // a bolt over the charge, cut out in the background's tone
        cairo_move_to(cr, x + 12.5f, y + 1.0f);
        cairo_line_to(cr, x + 8.0f, y + 6.2f);
        cairo_line_to(cr, x + 11.0f, y + 6.2f);
        cairo_line_to(cr, x + 9.5f, y + 10.0f);
        cairo_line_to(cr, x + 14.0f, y + 4.8f);
        cairo_line_to(cr, x + 11.0f, y + 4.8f);
        cairo_close_path(cr);
        setSource(cr, p.base, a);
        cairo_fill_preserve(cr);
        setSource(cr, p.text, a);
        cairo_set_line_width(cr, 0.8);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

// Wi-Fi: three arcs and a dot, 18 wide, bottom at y + 14; wired: a plug; offline: the
// arcs dim and struck through.
void networkGlyph(cairo_t *cr, float x, float y, lockstatus::Status::Net net, const Palette &p, float a) {
    cairo_save(cr);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    if (net == lockstatus::Status::Wired) {
        setSource(cr, p.text, a);
        cairo_set_line_width(cr, 1.6);
        roundRect(cr, x + 3, y + 1, 12, 8, 1.5f);  // the plug's body
        cairo_stroke(cr);
        cairo_move_to(cr, x + 7, y + 4); cairo_line_to(cr, x + 7, y + 6);
        cairo_move_to(cr, x + 11, y + 4); cairo_line_to(cr, x + 11, y + 6);
        cairo_move_to(cr, x + 9, y + 9); cairo_line_to(cr, x + 9, y + 14);  // the cable
        cairo_stroke(cr);
    } else {
        const float cx = x + 9, cy = y + 13;
        const float alpha = net == lockstatus::Status::Wifi ? a : a * 0.45f;
        setSource(cr, p.text, alpha);
        cairo_set_line_width(cr, 1.7);
        for (float r : {4.5f, 8.5f, 12.5f}) {
            cairo_new_path(cr);
            cairo_arc(cr, cx, cy, r, -kTau / 4 - 0.75f, -kTau / 4 + 0.75f);
            cairo_stroke(cr);
        }
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, 1.4, 0, kTau);
        cairo_fill(cr);
        if (net == lockstatus::Status::None) {
            setSource(cr, p.text, a);
            cairo_move_to(cr, x + 1, y + 1);
            cairo_line_to(cr, x + 17, y + 14);
            cairo_stroke(cr);
        }
    }
    cairo_restore(cr);
}

}  // namespace lock
