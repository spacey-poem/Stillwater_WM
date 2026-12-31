#include "keyboard.hpp"

#include "glyphs.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace lock {

using stillwater::ui::osk::Keys;

namespace {
constexpr float kPad = 8, kGap = 4;
constexpr uint32_t kBackspace = 14, kEnter = 28, kCaps = 58;
// The number pad, three units wide.
struct PadKey { const char *is, *say; float x, y, w; };
constexpr PadKey kPadKeys[] = {
    {"1", "1", 0, 0, 1}, {"2", "2", 1, 0, 1}, {"3", "3", 2, 0, 1}, {"4", "4", 0, 1, 1}, {"5", "5", 1, 1, 1}, {"6", "6", 2, 1, 1},
    {"7", "7", 0, 2, 1}, {"8", "8", 1, 2, 1}, {"9", "9", 2, 2, 1}, {"backspace", "Backspace", 0, 3, 1}, {"0", "0", 1, 3, 1}, {"enter", "Enter", 2, 3, 1},
    {"Password", "Use the password", 0, 4, 2}, {"hide", "Hide keyboard", 2, 4, 1},
};
constexpr float kPadW = 3, kPadH = 5;

uint64_t nowMs() { return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }

bool iconOf(const std::string &name, Glyph &g) {
    static const std::map<std::string, Glyph> all{
        {"backspace", Glyph::Backspace}, {"keyboard_tab", Glyph::Tab}, {"keyboard_return", Glyph::Enter}, {"enter", Glyph::Enter}, {"keyboard_capslock", Glyph::Caps},
        {"shift", Glyph::Shift}, {"keyboard_arrow_up", Glyph::Up}, {"keyboard_arrow_down", Glyph::Down}, {"keyboard_arrow_left", Glyph::Left},
        {"keyboard_arrow_right", Glyph::Right}, {"keyboard_hide", Glyph::HideKeys}, {"hide", Glyph::HideKeys}};
    const auto it = all.find(name);
    if (it != all.end()) g = it->second;
    return it != all.end();
}
}  // namespace

Keyboard::Edge Keyboard::edge(const Look &l) { return l.h >= l.w ? (l.top ? Edge::Top : Edge::Bottom) : l.left ? Edge::Left : Edge::Right; }

// As deep as the desktop's (on_screen_keyboard.cpp); the pad as thumbs want it.
int Keyboard::depth(const Look &l) {
    const float shorter = float(std::min(l.w, l.h)), longer = float(std::max(l.w, l.h));
    float d;
    if (l.pad) d = level(edge(l)) ? kPadH * 64 + 2 * kPad : 3 * 100 + 2 * kPad;
    else d = std::clamp((shorter - 2 * kPad) / Keys::kUnits * 0.96f, 40.f, 66.f) * Keys::kRows + 2 * kPad;
    return int(std::ceil(std::min(d, longer * 0.4f) / 4)) * 4;
}

Keyboard::Area Keyboard::area() const {
    const int d = depth(look_);
    switch (edge(look_)) {
    case Edge::Bottom: return {0, look_.h - d, look_.w, d};
    case Edge::Top: return {0, 0, look_.w, d};
    case Edge::Right: return {look_.w - d, 0, d, look_.h};
    case Edge::Left: return {0, 0, d, look_.h};
    }
    return {};
}

Keyboard::Area Keyboard::left(const Look &l) {
    const int d = depth(l);
    switch (edge(l)) {
    case Edge::Bottom: return {0, 0, l.w, l.h - d};
    case Edge::Top: return {0, d, l.w, l.h - d};
    case Edge::Right: return {0, 0, l.w - d, l.h};
    case Edge::Left: return {d, 0, l.w - d, l.h};
    }
    return {};
}

void Keyboard::set(const Look &l) {
    if (l == look_) return;
    const bool other = l.pad != look_.pad || l.left != look_.left || l.top != look_.top || l.w != look_.w || l.h != look_.h || l.speaks != look_.speaks;
    if (other) off();
    look_ = l;
}

void Keyboard::themed() {
    for (auto &[k, t] : texts_) cairo_surface_destroy(t.img);
    texts_.clear();
}

int Keyboard::count() const { return look_.pad ? int(std::size(kPadKeys)) : int(keys_.all().size()); }

void Keyboard::box(int i, float &x, float &y, float &w, float &h) const {
    const Area a = area();
    const bool turned = !look_.pad && !level(edge(look_));
    const float W = float(turned ? a.h : a.w), H = float(turned ? a.w : a.h);
    if (look_.pad) {
        const PadKey &k = kPadKeys[i];
        const float ux = std::min((W - 2 * kPad) / kPadW, 124.f), uy = std::min((H - 2 * kPad) / kPadH, 84.f);
        const float x0 = (W - ux * kPadW) / 2, y0 = (H - uy * kPadH) / 2;
        x = x0 + k.x * ux + kGap / 2, y = y0 + k.y * uy + kGap / 2, w = k.w * ux - kGap, h = uy - kGap;
        return;
    }
    const auto &k = keys_.all()[size_t(i)];
    const float ux = (W - 2 * kPad) / Keys::kUnits, uy = (H - 2 * kPad) / Keys::kRows;
    x = kPad + k.x * ux + kGap / 2, y = kPad + k.y * uy + kGap / 2, w = k.w * ux - kGap, h = uy - kGap;
}

int Keyboard::at(float sx, float sy, bool nearest) const {
    const Area a = area();
    const Edge e = look_.pad ? Edge::Bottom : edge(look_);
    const float px = sx - float(a.x), py = sy - float(a.y);
    const float u = level(e) ? px : e == Edge::Right ? float(a.h) - py : py, v = level(e) ? py : e == Edge::Right ? px : float(a.w) - px;
    int best = -1;
    float least = nearest ? 1e9f : 6.f;  // (between two keys it is still on one)
    for (int i = 0; i < count(); ++i) {
        float x, y, w, h;
        box(i, x, y, w, h);
        const float d = std::hypot(std::max({x - u, u - x - w, 0.f}), std::max({y - v, v - y - h, 0.f}));
        if (d < least) best = i, least = d;
    }
    // Far from any of the pad's: nothing was meant.
    return best >= 0 && look_.pad && least > 24 ? -1 : best;
}

std::string Keyboard::name(int i) const {
    if (!look_.pad) return keys_.name(size_t(i), !look_.shows);
    return !look_.shows && kPadKeys[i].is[1] == 0 ? "Key" : kPadKeys[i].say;
}

void Keyboard::press(int id, int i) {
    if (!look_.pad)
        for (const auto &o : keys_.press(uint32_t(id), i, nowMs())) hooks_.key(o.code, o.down);
    // The pad's type as they are touched, what goes somewhere once it is let go.
    else if (kPadKeys[i].is[1] == 0) hooks_.digit(kPadKeys[i].is[0]);
    else if (std::string(kPadKeys[i].is) == "backspace") hooks_.key(kBackspace, true), hooks_.key(kBackspace, false);
}

void Keyboard::lift(int id, int i, bool cancelled) {
    if (!look_.pad) {
        bool hide = false;
        for (const auto &o : keys_.release(uint32_t(id), nowMs(), cancelled, &hide)) hooks_.key(o.code, o.down);
        if (hide) hooks_.hide();
        return;
    }
    if (cancelled) return;
    const std::string is = kPadKeys[i].is;
    if (is == "enter") hooks_.key(kEnter, true), hooks_.key(kEnter, false);
    else if (is == "hide") hooks_.hide();
    else if (is == "Password") hooks_.password();
}

void Keyboard::finger(int id, Phase phase, float x, float y) {
    const auto it = fingers_.find(id);
    if (phase == Down) {
        const int i = at(x, y, true);
        fingers_[id] = i;
        if (i < 0) return;
        if (look_.speaks) hooks_.say(name(i));
        else press(id, i);
        return;
    }
    if (it == fingers_.end()) return;
    if (phase == Moved) {
        if (!look_.speaks) return;  // (a key is the one the finger came down on)
        if (const int i = at(x, y, false); i != it->second && (it->second = i) >= 0) hooks_.say(name(i));
        return;
    }
    const int i = it->second;
    fingers_.erase(it);
    if (i < 0) return;
    if (!look_.speaks) return lift(id, i, phase == Cancel);
    if (phase == Cancel) return;
    const bool mod = !look_.pad && keys_.modifies(size_t(i)) && keys_.all()[size_t(i)].code != kCaps;
    press(id, i);
    lift(id, i, false);
    if (mod) hooks_.say(keys_.name(size_t(i), false) + (keys_.mod(size_t(i)) == Keys::Mod::Off ? ", off" : ""));
}

void Keyboard::off() {
    fingers_.clear();
    for (const auto &o : keys_.reset()) hooks_.key(o.code, o.down);
}

void Keyboard::label(cairo_t *cr, const std::string &text, float cx, float cy, float px, int weight, Rgb c, float a, float widest) {
    double sx = 1, sy = 0;
    cairo_user_to_device_distance(cr, &sx, &sy);
    const float s = float(std::hypot(sx, sy));
    char k[96];
    std::snprintf(k, sizeof k, " %.2f %.1f %d %d,%d,%d", double(s), double(px), weight, int(c.r), int(c.g), int(c.b));
    if (texts_.size() > 400) themed();
    auto it = texts_.find(text + k);
    if (it == texts_.end()) {
        Text t{};
        t.img = renderText(text, s, px, weight, c, &t.w, &t.h);
        it = texts_.emplace(text + k, t).first;
    }
    const Text &t = it->second;
    if (!t.img) return;
    if (float(t.w) > widest && px > 8) return label(cr, text, cx, cy, px - 1, weight, c, a, widest);
    // On whole pixels, whichever way it is turned.
    double x = double(cx) - t.w * 0.5, y = double(cy) - t.h * 0.5;
    cairo_user_to_device(cr, &x, &y);
    x = std::round(x), y = std::round(y);
    cairo_device_to_user(cr, &x, &y);
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, 1.0 / double(s), 1.0 / double(s));
    cairo_set_source_surface(cr, t.img, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint_with_alpha(cr, a);
    cairo_restore(cr);
}

void Keyboard::draw(cairo_t *cr) {
    const Palette &p = palette();
    const Area a = area();
    const Edge e = edge(look_);
    cairo_save(cr);
    cairo_translate(cr, a.x, a.y);
    cairo_rectangle(cr, 0, 0, a.w, a.h);
    setSource(cr, mix(p.base, p.field, 0.35f), 1);
    cairo_fill(cr);
    if (!look_.pad && e == Edge::Right) cairo_translate(cr, 0, a.h), cairo_rotate(cr, -M_PI / 2);
    if (!look_.pad && e == Edge::Left) cairo_translate(cr, a.w, 0), cairo_rotate(cr, M_PI / 2);
    for (int i = 0; i < count(); ++i) {
        float x, y, w, h;
        box(i, x, y, w, h);
        std::string text, icon, corner;
        Keys::Mod mod = Keys::Mod::Off;
        bool types = true;
        if (look_.pad) {
            (std::strlen(kPadKeys[i].is) == 1 || kPadKeys[i].is[0] == 'P' ? text : icon) = kPadKeys[i].is;
            types = std::strlen(kPadKeys[i].is) == 1;
        } else {
            const auto f = keys_.face(size_t(i));
            text = f.text, icon = f.icon, corner = f.corner, mod = keys_.mod(size_t(i));
            types = icon.empty() && (text.size() == 1 || (!text.empty() && static_cast<unsigned char>(text[0]) >= 0x80));
        }
        const bool pressed = look_.shows && std::any_of(fingers_.begin(), fingers_.end(), [&](const auto &f) { return f.second == i; });
        Rgb ground = p.field, ink = types ? p.text : p.textDim;
        float alpha = types ? 1.f : 0.55f;
        if (mod == Keys::Mod::Next) ground = mix(p.field, p.focus, 0.4f), alpha = 1, ink = p.text;
        if (pressed || mod == Keys::Mod::Locked) ground = p.focus, alpha = 1, ink = p.base;
        roundedRect(cr, x, y, w, h, std::min(look_.pad ? 18.f : 8.f, h / 3));
        setSource(cr, ground, alpha);
        cairo_fill(cr);
        const float big = look_.pad ? std::clamp(h * 0.4f, 18.f, 26.f) : std::clamp(std::min(w, h) * 0.42f, 13.f, 22.f);
        Glyph g;
        if (!icon.empty() && iconOf(icon, g)) glyph(cr, g, x + w / 2, y + h / 2, std::min(big + 4, h * 0.6f), ink, 1);
        else if (!text.empty() && text != " ") label(cr, text, x + w / 2, y + h / 2, types ? big : std::clamp(big * 0.72f, 10.f, 15.f), types ? 500 : 600, ink, 1, w - 4);
        if (!corner.empty() && h >= 30) label(cr, corner, x + 5 + big * 0.3f, y + 2 + big * 0.42f, std::max(9.f, big * 0.58f), 500, ink, 0.7f, w - 8);
    }
    cairo_restore(cr);
}

std::string Keyboard::describe() const {
    std::ostringstream o;
    const Area a = area();
    o << (look_.pad ? "pad " : "keys ") << a.x << ',' << a.y << ' ' << a.w << 'x' << a.h;
    for (int i = 0; i < count(); ++i) {
        float x, y, w, h;
        box(i, x, y, w, h);
        float cx = x + w / 2, cy = y + h / 2;
        if (!look_.pad && edge(look_) == Edge::Right) std::swap(cx, cy), cy = float(a.h) - cy;
        else if (!look_.pad && edge(look_) == Edge::Left) std::swap(cx, cy), cx = float(a.w) - cx;
        o << "\nkey " << (look_.pad ? std::string(kPadKeys[i].is) : std::to_string(keys_.all()[size_t(i)].code)) << ' ' << int(cx) + a.x << ' ' << int(cy) + a.y;
    }
    return o.str();
}

}  // namespace lock
