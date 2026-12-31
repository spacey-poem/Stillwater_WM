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
    // The keyboard's (keyboard.cpp).
    case Glyph::Backspace:
        poly(cr, {{8, 5}, {21.5, 5}, {21.5, 19}, {8, 19}, {2.5, 12}}, true);
        poly(cr, {{11.5, 9}, {17.5, 15}});
        poly(cr, {{17.5, 9}, {11.5, 15}});
        break;
    case Glyph::Tab:
        poly(cr, {{3, 12}, {17, 12}});
        poly(cr, {{12, 7}, {17, 12}, {12, 17}});
        poly(cr, {{21, 6}, {21, 18}});
        break;
    case Glyph::Enter:
        poly(cr, {{20, 6}, {20, 13}, {4, 13}});
        poly(cr, {{9, 8}, {4, 13}, {9, 18}});
        break;
    case Glyph::Caps:
        poly(cr, {{6, 13}, {12, 7}, {18, 13}});
        poly(cr, {{6, 18}, {18, 18}});
        break;
    case Glyph::Shift:
        poly(cr, {{12, 3.5}, {20.5, 12.5}, {16, 12.5}, {16, 20}, {8, 20}, {8, 12.5}, {3.5, 12.5}}, true);
        break;
    case Glyph::Up: poly(cr, {{6, 15}, {12, 9}, {18, 15}}); break;
    case Glyph::Down: poly(cr, {{6, 9}, {12, 15}, {18, 9}}); break;
    case Glyph::Left: poly(cr, {{15, 6}, {9, 12}, {15, 18}}); break;
    case Glyph::Right: poly(cr, {{9, 6}, {15, 12}, {9, 18}}); break;
    case Glyph::HideKeys:
        roundRect(cr, 2.5, 3, 19, 11.5, 2);
        poly(cr, {{7, 10.8}, {17, 10.8}});
        for (double x : {6.5, 10.2, 13.8, 17.5}) poly(cr, {{x, 7}, {x + 0.01, 7}});
        poly(cr, {{9, 18}, {12, 21}, {15, 18}});
        break;
    }
    cairo_stroke(cr);
    cairo_restore(cr);
}

}  // namespace lock
