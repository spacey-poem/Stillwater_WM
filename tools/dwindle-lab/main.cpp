// stillwater-dwindle-lab: the session's tiling (plugin/stillwater/roles/lanes.hpp, the very file) on
// a scale model of any screen, to try changes to it first, and to see layouts on hardware that isn't
// here: portrait, ultrawide, odd sizes and scales.
//
// Left, the screen. Drag a divider; drag a tile onto another's middle (they swap), its edge (beside
// it: a column of its own, or in that column) or the screen's edge (along all of it); right-click
// closes one. The window carried becomes its symbolic; outlines travel to the layout the drop would
// leave (drag_motion.hpp, as the session's); Esc puts it back. Under it every arrangement these
// windows fit in (click one), and the workspaces: click to look, drag a tile onto one ("+": a new
// one). Right, the screen, the rules, and the same windows
// on the usual screens. "Compare fills": the three fill orders side by side, 2 windows and up.
// It starts from the running session's screen, bar and limits (--no-live: from the defaults).
//
// Keys: A / Space a new window, X / Backspace remove
// the newest, E the next arrangement, = even dividers, F the fill, V compare the fills, M the tile
// under the pointer's own smallest size (none, 800x600, 1100x700), [ ] move that tile to the
// workspace before / after, Tab the next workspace, C clear, O place them all again in order, R turn
// the screen, K keep the arrangement when the screen changes, B the bar's edge, arrows the size
// (40 px), S slow motion, PgUp / PgDn the scale, 1-9 that many on one workspace, Q quit.
//
// Without a window: --text prints the tiles, --shot FILE.png saves the picture.
#include "drag_motion.hpp"
#include "model.hpp"

#include "xdg-shell-client-protocol.h"

#include <linux/input-event-codes.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypeface.h"
#include "include/encode/SkPngEncoder.h"
#include "include/ports/SkFontMgr_fontconfig.h"
#include "include/ports/SkFontScanner_FreeType.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <sstream>
#include <string>

using namespace dwindlelab;

namespace {

constexpr float kPanel = 372, kPad = 16;
constexpr SkColor kBg = 0xff16181d, kPanelBg = 0xff1e2128, kField = 0xff2b2f39, kText = 0xffe6e8ee, kDim = 0xff9aa1b0,
                  kAccent = 0xff8cb8ff, kWarn = 0xffffb74d, kDesk = 0xff0c0d10, kBarFill = 0xff3a404d;

std::string sizeText(Size s) { return std::to_string(s.w) + " x " + std::to_string(s.h); }
const char *const kFills[] = {"Comfortable", "Halves first", "Most columns"};

struct Slider {
    const char *name;
    double min, max, step;
    std::function<double(const Screen &)> get;
    std::function<void(Screen &, double)> set;
    std::function<std::string(const Screen &)> text;
};

const std::vector<Slider> &sliders() {
    static const std::vector<Slider> s = {
        {"Width", 640, 7680, 10, [](auto &s) { return double(s.w); }, [](auto &s, double v) { s.w = int(v); },
         [](auto &s) { return std::to_string(s.w) + " px"; }},
        {"Height", 480, 5120, 10, [](auto &s) { return double(s.h); }, [](auto &s, double v) { s.h = int(v); },
         [](auto &s) { return std::to_string(s.h) + " px"; }},
        {"Scale", 1, 3, 0.05, [](auto &s) { return s.scale; }, [](auto &s, double v) { s.scale = v; },
         [](auto &s) { return std::to_string(int(std::lround(s.scale * 100))) + "%"; }},
        {"Bar size", 0, 120, 1, [](auto &s) { return double(s.bar); }, [](auto &s, double v) { s.bar = int(v); },
         [](auto &s) { return s.edge == Edge::None ? std::string("no bar") : std::to_string(s.bar) + " px"; }},
        {"Window limit", 0, 16, 1, [](auto &s) { return double(s.chosen); }, [](auto &s, double v) { s.chosen = int(v); },
         [](auto &s) { return s.chosen ? std::to_string(s.space().limit()) + " of " + std::to_string(s.space().capacity()) : "Auto, " + std::to_string(s.space().capacity()); }},
        {"Smallest", 300, 900, 2, [](auto &s) { return double(s.least); }, [](auto &s, double v) { s.least = int(v); },
         [](auto &s) { return sizeText(s.space().rules.least); }},
        {"Comfortable", 500, 1500, 10, [](auto &s) { return double(s.comfortable); }, [](auto &s, double v) { s.comfortable = int(v); },
         [](auto &s) { return sizeText(s.space().rules.comfortable); }},
    };
    return s;
}

struct App {
    Lab lab;
    int w = 1280, h = 800, buf = 1;
    bool running = true, dirty = true, configured = false, framePending = false;
    double px = -1, py = -1;

    // What the last picture put where.
    struct Hit {
        SkRect r;
        std::function<void()> click;
    };
    std::vector<Hit> hits;
    SkRect track[12]{};
    bool compare = false;
    std::vector<SkRect> minis;  // the workspaces, and "+"
    SkRect view{};    // the screen's picture
    double k = 1;     // window px per logical px

    enum { Idle, Divider, Tile, Slide } mode = Idle;
    Handle grabbed;
    uint64_t carried = 0;
    int sliding = -1;
    double pressX = 0, pressY = 0;
    bool moved = false;

    // What moves (drag_motion.hpp). The tiles are the workspace in view's, in logical px.
    using Clock = std::chrono::steady_clock;
    Outlines outlines;
    Symbolic symbolic;
    std::map<uint64_t, BoxSpring> tiles;
    size_t tilesOf = 0;
    ms_rect tilesArea{};
    Clock::time_point last{};
    bool moving = false, gliding = false, slow = false;  // anything; the tiles

    sk_sp<SkTypeface> face;

    double lx() const { return (px - view.x()) / k; }
    bool carrying() const { return mode == Tile && moved; }
    double ly() const { return (py - view.y()) / k; }

    // ---------- drawing ----------
    SkRect toView(const ms_rect &r) const {
        return SkRect::MakeXYWH(float(view.x() + r.x * k), float(view.y() + r.y * k), float(r.w * k), float(r.h * k));
    }
    float corner() const { return float(std::max(3.0, 16 * k)); }  // a window's 16 px
    static SkPaint fill(SkColor c) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setColor(c);
        return p;
    }
    static SkPaint line(SkColor c, float w) {
        SkPaint p = fill(c);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(w);
        return p;
    }
    float measure(const std::string &s, float size) const { return SkFont(face, size).measureText(s.data(), s.size(), SkTextEncoding::kUTF8); }
    // align: 0 left, 1 centre, 2 right of x; y is the baseline.
    void text(SkCanvas *c, const std::string &s, float x, float y, float size, SkColor col, int align = 0) const {
        SkFont f(face, size);
        f.setSubpixel(true);
        f.setEdging(SkFont::Edging::kAntiAlias);
        c->drawSimpleText(s.data(), s.size(), SkTextEncoding::kUTF8, x - measure(s, size) * align / 2.f, y, f, fill(col));
    }
    static SkColor tileColor(uint64_t id) {
        const float hsv[3] = {std::fmod(210.f + float(id - 1) * 137.5f, 360.f), 0.42f, 0.62f};
        return SkHSVToColor(hsv);
    }

    void button(SkCanvas *c, SkRect r, const std::string &label, bool on, std::function<void()> click) {
        const bool hover = r.contains(float(px), float(py));
        c->drawRoundRect(r, 8, 8, fill(on ? kAccent : hover ? 0xff3a404d : kField));
        text(c, label, r.centerX(), r.centerY() + 4.5f, 13, on ? kDesk : kText, 1);
        hits.push_back({r, std::move(click)});
    }

    // One step of everything that moves; true while something does.
    bool animate(float dt) {
        const Space sp = lab.screen.space();
        const ms_rect a = sp.area;
        // Another workspace or screen, a divider: at once. Else each window goes to its new tile.
        const bool jump = tilesOf != lab.active || a.x != tilesArea.x || a.y != tilesArea.y || a.w != tilesArea.w || a.h != tilesArea.h || mode == Divider;
        tilesOf = lab.active, tilesArea = a;
        std::map<uint64_t, BoxSpring> next;
        bool m = false;
        for (auto &[id, r] : lab.now().layout(sp)) {
            auto it = tiles.find(id);
            BoxSpring b = it != tiles.end() ? it->second : BoxSpring{};
            if (jump || it == tiles.end() || symbolic.id() == id) b.reset(r);
            b.to(r);
            m |= b.tick(dt);
            next.emplace(id, b);
        }
        tiles = std::move(next);
        gliding = m;
        m |= outlines.tick(dt);
        m |= symbolic.tick(dt);
        return m;
    }

    void drawScreen(SkCanvas *c) {
        const Screen &s = lab.screen;
        const Space sp = s.space();
        char b[240];
        std::snprintf(b, sizeof b, "%d x %d at %d%%", s.w, s.h, int(std::lround(s.scale * 100)));
        text(c, b, kPad, 28, 18, kText);
        std::snprintf(b, sizeof b, "%d x %d logical, room for %d x %d tiles of at least %s", s.lw(), s.lh(), sp.pieces(sp.area.w, sp.rules.least.w),
                      sp.pieces(sp.area.h, sp.rules.least.h), sizeText(sp.rules.least).c_str());
        text(c, b, kPad, 47, 13, kDim);
        if (compare) return drawCompare(c);
        const float top = 58, foot = 208, availW = std::max(80.f, w - kPanel - 2 * kPad), availH = std::max(80.f, h - top - foot);
        k = std::min(availW / s.lw(), availH / s.lh());
        view = SkRect::MakeXYWH(kPad + float(availW - s.lw() * k) / 2, top + float(availH - s.lh() * k) / 2, float(s.lw() * k), float(s.lh() * k));

        c->drawRect(view, fill(kDesk));
        c->drawRect(view.makeOutset(1, 1), line(0xff4a5160, 2));
        if (s.edge != Edge::None && s.bar > 0) {
            ms_rect bar{0, 0, s.lw(), s.lh()};
            if (s.edge == Edge::Top || s.edge == Edge::Bottom) bar.h = s.bar;
            else bar.w = s.bar;
            if (s.edge == Edge::Bottom) bar.y = s.lh() - s.bar;
            if (s.edge == Edge::Right) bar.x = s.lw() - s.bar;
            c->drawRect(toView(bar), fill(kBarFill));
        }

        for (auto &[id, spring] : tiles) {
            if (id == symbolic.id()) continue;  // carried, or still landing: the symbolic is it
            const Box r = spring.now();
            const SkRect v = SkRect::MakeXYWH(float(view.x() + r.x * k), float(view.y() + r.y * k), float(r.w * k), float(r.h * k));
            c->drawRoundRect(v, corner(), corner(), fill(tileColor(id)));
            c->save();
            c->clipRect(v);
            const float big = std::clamp(std::min(v.width(), v.height()) * 0.28f, 11.f, 44.f);
            const std::string size = sizeText({int(std::lround(r.w)), int(std::lround(r.h))});
            const bool two = v.height() > big + 26 && measure(size, 12) + 8 < v.width();
            text(c, std::to_string(id), v.centerX(), v.centerY() + (two ? 0 : big * 0.35f), big, SK_ColorWHITE, 1);
            if (two) text(c, size, v.centerX(), v.centerY() + 18, 12, 0xe6ffffff, 1);
            if (auto o = s.own.find(id); o != s.own.end() && v.height() > big + 46) text(c, "needs " + sizeText(o->second), v.centerX(), v.centerY() + 34, 12, kText, 1);
            c->restore();
        }

        if (!carrying()) {
            const auto hs = gliding ? std::vector<Handle>{} : lab.now().handles(sp);  // where the tiles come to rest
            const Handle *lit = nullptr;
            for (auto &h : hs)
                if (mode == Divider ? h.same(grabbed) : mode == Idle && onHandle(h)) lit = lit && lit->kind == Handle::Cross ? lit : &h;
            for (auto &h : hs) {
                SkRect p = toView(h.pill);
                p.outset(std::max(0.f, 3 - p.width()) / 2, std::max(0.f, 3 - p.height()) / 2);
                c->drawRoundRect(p, 2, 2, fill(lit && h.same(*lit) ? kAccent : 0x90ffffff));
            }
        }

        drawArrangements(c);
        drawWorkspaces(c);
        text(c, "Lanes " + lab.now().text(sp), kPad, float(h) - 10, 12, kDim);
    }

    void drawArrangements(SkCanvas *c) {
        const Space sp = lab.screen.space();
        const auto all = lab.now().count() > 1 ? lab.now().arrangements(sp) : std::vector<Lanes>{};
        const float y = float(h) - 202, room = w - kPanel - 2 * kPad;
        if (all.empty()) return;
        text(c, "Ways these " + std::to_string(lab.now().count()) + " fit (E: the next)", kPad, y + 10, 12, kDim);
        const float H = 60, W = std::min(H * float(lab.screen.lw()) / float(lab.screen.lh()), (room - 8 * float(all.size() - 1)) / float(all.size()));
        for (size_t i = 0; i < all.size(); ++i) {
            const SkRect r = SkRect::MakeXYWH(kPad + float(i) * (W + 8), y + 18, W, H);
            const SkRect at = drawSmall(c, lab.screen, all[i], r);
            if (all[i].sameShape(lab.now(), sp)) c->drawRect(at.makeOutset(2, 2), line(kAccent, 2));
            else if (r.contains(float(px), float(py))) c->drawRect(at.makeOutset(2, 2), line(0x90ffffff, 2));
            hits.push_back({r, [this, l = all[i]] { lab.now() = l; }});
        }
    }

    // The fills, a row each, 2 windows and up on this screen; a click takes that fill and number.
    void drawCompare(SkCanvas *c) {
        const Space sp = lab.screen.space();
        const int most = std::min(sp.capacity(), 9), cols = most - 1;
        if (cols < 1) return text(c, "Only one window fits this screen.", kPad, 90, 14, kDim);
        const float room = w - kPanel - 2 * kPad, W = (room - 10 * float(cols - 1)) / float(cols), H = (h - 84.f) / 3;
        for (int f = 0; f < 3; ++f) {
            const float y = 66 + float(f) * (H + 4);
            text(c, kFills[f], kPad, y + 14, 14, Fill(f) == lab.screen.fill ? kAccent : kText);
            for (int n = 2; n <= most; ++n) {
                Screen s = lab.screen;
                s.fill = Fill(f), s.chosen = 0, s.own.clear();
                std::vector<uint64_t> ids;
                for (int i = 1; i <= n; ++i) ids.push_back(uint64_t(i));
                const Lanes l = s.filled(ids);
                const SkRect r = SkRect::MakeXYWH(kPad + float(n - 2) * (W + 10), y + 22, W, H - 44);
                const SkRect at = drawSmall(c, s, l, r);
                if (r.contains(float(px), float(py))) c->drawRect(at.makeOutset(2, 2), line(0x90ffffff, 2));
                Size low{1 << 20, 1 << 20};
                for (auto &[id, b] : l.layout(s.space())) low = {std::min(low.w, b.w), std::min(low.h, b.h)};
                text(c, W < 84 ? std::to_string(low.w) : sizeText(low), at.centerX(), at.bottom() + 15, 11, kDim, 1);
                hits.push_back({r, [this, f, n] {
                    compare = false;
                    lab.screen.fill = Fill(f);
                    if (lab.screen.chosen && lab.screen.chosen < n) lab.screen.chosen = 0;
                    lab.fill(n);
                }});
            }
        }
        text(c, "Under each: the narrowest and the lowest of its tiles", kPad, float(h) - 6, 12, kDim);
    }

    // The tiles of `t` in small, in `r`; what of the picture's place it takes.
    SkRect drawSmall(SkCanvas *c, const Screen &s, const Lanes &t, SkRect r) const {
        const double q = std::min(r.width() / s.lw(), r.height() / s.lh());
        const SkRect at = SkRect::MakeXYWH(r.centerX() - float(s.lw() * q) / 2, r.centerY() - float(s.lh() * q) / 2, float(s.lw() * q), float(s.lh() * q));
        c->drawRect(at, fill(kDesk));
        for (auto &[id, b] : t.layout(s.space())) {
            const SkRect v = SkRect::MakeXYWH(at.x() + float(b.x * q), at.y() + float(b.y * q), float(b.w * q), float(b.h * q));
            c->drawRect(v, fill(tileColor(id)));
        }
        return at;
    }
    void drawWorkspaces(SkCanvas *c) {
        const float H = 64, y = float(h) - 96, room = w - kPanel - 2 * kPad;
        const size_t n = lab.ws.size() + 1;
        const float W = std::min(H * float(lab.screen.lw()) / float(lab.screen.lh()), (room - 8 * float(n - 1)) / float(n));
        const Target d = carrying() ? target() : Target{};  // by where they were drawn last
        minis.clear();
        for (size_t i = 0; i < n; ++i) {
            const SkRect r = SkRect::MakeXYWH(kPad + float(i) * (W + 8), y, W, H);
            minis.push_back(r);
            if (i == lab.ws.size()) {
                c->drawRoundRect(r, 4, 4, fill(d.to == i && d.drop.ok ? kAccent : kField));
                text(c, "+", r.centerX(), r.centerY() + 6, 18, kDim, 1);
                continue;
            }
            const SkRect at = drawSmall(c, lab.screen, lab.ws[i], r);
            if (i == lab.active) c->drawRect(at.makeOutset(2, 2), line(kAccent, 2));
            hits.push_back({r, [this, i] { lab.active = i; }});
        }
    }

    // The drop under the pointer: on this workspace, on one of the small ones, or on "+".
    struct Target {
        size_t to = size_t(-1);
        Lanes::Drop drop{};
    };
    Target target() const {
        const Screen &s = lab.screen;
        for (size_t i = 0; i < minis.size(); ++i) {
            const SkRect &r = minis[i];
            if (!r.contains(float(px), float(py))) continue;
            if (i == lab.active) return {i, {false, "stays", {}}};
            if (i == lab.ws.size()) return {i, {true, "new workspace", {}}};
            const double q = std::min(r.width() / s.lw(), r.height() / s.lh());
            return {i, lab.ws[i].dropAt(carried, s.space(), (px - r.centerX()) / q + s.lw() / 2.0, (py - r.centerY()) / q + s.lh() / 2.0)};
        }
        return {lab.active, lab.now().dropAt(carried, s.space(), lx(), ly())};
    }
    // Workspace `i`'s logical px in the window: the big picture's for the one in view, else its small one's.
    struct Place {
        double x, y, q;
        Box in(const Box &b) const { return {float(x + b.x * q), float(y + b.y * q), float(b.w * q), float(b.h * q)}; }
        Box out(const Box &b) const { return {float((b.x - x) / q), float((b.y - y) / q), float(b.w / q), float(b.h / q)}; }
    };
    Place place(size_t i) const {
        if (i == lab.active || i >= minis.size()) return {view.x(), view.y(), k};
        const SkRect &r = minis[i];
        const double q = std::min(r.width() / lab.screen.lw(), r.height() / lab.screen.lh());
        return {r.centerX() - lab.screen.lw() * q / 2, r.centerY() - lab.screen.lh() * q / 2, q};
    }
    // The outlines for what a drop here would do (dragTarget): nowhere, the carried window's own tile.
    void retarget() {
        const Space sp = lab.screen.space();
        const Target d = target();
        symbolic.move(float(px), float(py));
        const size_t to = d.drop.ok ? d.to : lab.active;
        if (to >= lab.ws.size()) return outlines.hide();  // "+" lights up itself
        const Rects before = lab.ws[to].layout(sp);
        outlines.show(to, outlined(before, d.drop.ok ? d.drop.to[0].layout(sp) : before, carried), before, place(to).out(symbolic.box()));
    }
    void drawMotion(SkCanvas *c) {
        for (const auto &l : outlines.all()) {
            const Place p = place(l.space);
            const Box b = p.in(l.box.now());
            const bool own = l.id == (symbolic.id() ? symbolic.id() : carried);
            const float ring = std::max(own ? 2.f : 1.5f, float((own ? 3 : 2) * p.q)), rad = float(std::max(2.0, 16 * p.q));
            const SkRect v = SkRect::MakeXYWH(b.x, b.y, b.w, b.h).makeInset(ring / 2, ring / 2);
            SkPaint halo = line(SK_ColorBLACK, ring + 2), tint = line(kAccent, ring), body = fill(kAccent);
            halo.setAlphaf(0.25f * l.opacity.value), tint.setAlphaf((own ? 1.f : 0.6f) * l.opacity.value), body.setAlphaf(0.16f * l.opacity.value);
            if (own) c->drawRoundRect(v, rad, rad, body);
            c->drawRoundRect(v, rad, rad, halo);
            c->drawRoundRect(v, rad, rad, tint);
        }
        if (symbolic.phase() == Symbolic::None) return;
        const Box b = symbolic.box();
        const SkRect v = SkRect::MakeXYWH(b.x, b.y, b.w, b.h);
        const float rad = corner(), icon = std::min(b.w, b.h) * 0.5f;
        c->drawRoundRect(v.makeOffset(0, 3).makeOutset(2, 2), rad + 2, rad + 2, fill(0x50000000));
        c->drawRoundRect(v, rad, rad, fill(0xff2b2f39));
        SkPaint picture = fill(tileColor(symbolic.id()));
        picture.setAlphaf(symbolic.pictureAlpha());
        c->drawRoundRect(v, rad, rad, picture);
        SkPaint badge = fill(tileColor(symbolic.id()));
        badge.setAlphaf(symbolic.iconAlpha());
        c->drawRoundRect(SkRect::MakeXYWH(b.cx() - icon / 2, b.cy() - icon / 2, icon, icon), icon / 4, icon / 4, badge);
        const float big = std::clamp(icon * 0.62f, 9.f, 44.f);
        text(c, std::to_string(symbolic.id()), b.cx(), b.cy() + big * 0.35f, big, SK_ColorWHITE, 1);
        if (symbolic.phase() != Symbolic::Carry || !carrying()) return;
        const Target d = target();  // the lab's own note
        const float W = measure(d.drop.what, 12) + 18, y = b.cy() + std::min(b.h / 2, 60.f) + 8;
        const SkRect note = SkRect::MakeXYWH(std::clamp(b.cx() - W / 2, 4.f, std::max(4.f, float(w) - W - 4)), std::min(y, float(h) - 26), W, 22);
        c->drawRoundRect(note, 11, 11, fill(d.drop.ok ? 0xf0202532 : 0xf08a3b3b));
        text(c, d.drop.what, note.centerX(), note.centerY() + 4.5f, 12, kText, 1);
    }

    void drawPanel(SkCanvas *c) {
        const float x = w - kPanel + kPad, W = kPanel - 2 * kPad;
        c->drawRect(SkRect::MakeLTRB(w - kPanel, 0, w, h), fill(kPanelBg));
        float y = 12;
        const float half = (W - 8) / 2, third = (W - 16) / 3;

        button(c, SkRect::MakeXYWH(x, y, half, 32), "New window", false, [this] { lab.open(); });
        button(c, SkRect::MakeXYWH(x + half + 8, y, half, 32), "Remove newest", false, [this] { lab.removeNewest(); });
        y += 40;
        button(c, SkRect::MakeXYWH(x, y, third, 28), "Turn screen", false, [this] { turn(); });
        button(c, SkRect::MakeXYWH(x + third + 8, y, third, 28), "Clear", false, [this] { lab.clear(); });
        button(c, SkRect::MakeXYWH(x + 2 * (third + 8), y, third, 28), "Compare fills", compare, [this] { compare = !compare; });
        y += 36;
        text(c, "New windows fill", x, y + 10, 12, kDim);
        y += 17;
        for (int i = 0; i < 3; ++i)
            button(c, SkRect::MakeXYWH(x + float(i) * (third + 8), y, third, 28), kFills[i], int(lab.screen.fill) == i, [this, i] { setFill(Fill(i)); });
        y += 36;
        text(c, "When the screen changes", x, y + 10, 12, kDim);
        y += 17;
        button(c, SkRect::MakeXYWH(x, y, half, 28), "Place all again", !lab.keep, [this] { lab.keep = false; lab.reopen(); });
        button(c, SkRect::MakeXYWH(x + half + 8, y, half, 28), "Keep the arrangement", lab.keep, [this] { lab.keep = true; });
        y += 36;

        const auto &ss = sliders();
        for (size_t i = 0; i < ss.size(); ++i) {
            text(c, ss[i].name, x, y + 14, 13, kText);
            text(c, ss[i].text(lab.screen), x + W, y + 14, 13, kDim, 2);
            const SkRect t = SkRect::MakeXYWH(x + 90, y + 7, W - 90 - 88, 6);
            track[i] = t;
            const float at = t.x() + t.width() * float(std::clamp((ss[i].get(lab.screen) - ss[i].min) / (ss[i].max - ss[i].min), 0.0, 1.0));
            c->drawRoundRect(t, 3, 3, fill(kField));
            c->drawRoundRect(SkRect::MakeLTRB(t.x(), t.y(), at, t.bottom()), 3, 3, fill(kAccent));
            c->drawCircle(at, t.centerY(), 7, fill(sliding == int(i) ? SK_ColorWHITE : kAccent));
            y += 22;
        }
        y += 4;
        static const char *edges[] = {"No bar", "Bottom", "Top", "Left", "Right"};
        const float fifth = (W - 16) / 5;
        for (int i = 0; i < 5; ++i)
            button(c, SkRect::MakeXYWH(x + i * (fifth + 4), y, fifth, 26), edges[i], int(lab.screen.edge) == i, [this, i] {
                lab.screen.edge = Edge(i);
                lab.changed();
            });
        y += 34;

        text(c, "This workspace's " + std::to_string(lab.now().count()) + ", placed on each screen", x, y + 10, 12, kDim);
        y += 20;
        constexpr int cols = 3, rows = (int(std::size(kPresets)) + cols - 1) / cols;
        const float ch = std::clamp((h - y - 10 - 8 * (rows - 1)) / rows, 50.f, 120.f);
        for (size_t i = 0; i < std::size(kPresets); ++i)
            drawPreset(c, kPresets[i], SkRect::MakeXYWH(x + float(i % cols) * (third + 8), y + float(i / cols) * (ch + 8), third, ch));
    }

    void drawPreset(SkCanvas *c, const Preset &p, SkRect r) {
        Screen s = lab.screen;  // this bar and limit, that size
        s.w = p.w, s.h = p.h, s.scale = p.scale;
        const bool on = s.w == lab.screen.w && s.h == lab.screen.h && s.scale == lab.screen.scale;
        c->drawRoundRect(r, 8, 8, fill(r.contains(float(px), float(py)) ? 0xff3a404d : kField));
        if (on) c->drawRoundRect(r.makeInset(1, 1), 7, 7, line(kAccent, 2));
        std::vector<uint64_t> over;
        const Lanes t = s.filled(lab.ordered(lab.now()), &over);
        text(c, p.name, r.x() + 7, r.bottom() - 7, 10.5f, kText);
        drawSmall(c, s, t, SkRect::MakeLTRB(r.x() + 7, r.y() + 6, r.right() - 7, r.bottom() - 20));
        if (!over.empty()) text(c, "+" + std::to_string(over.size()), r.right() - 7, r.bottom() - 7, 11, kWarn, 2);
        hits.push_back({r, [this, p] {
            lab.screen.w = p.w, lab.screen.h = p.h, lab.screen.scale = p.scale;
            lab.changed();
        }});
    }

    void draw(SkCanvas *c) {
        hits.clear();
        c->clear(kBg);
        drawScreen(c);
        drawPanel(c);
        if (!compare) drawMotion(c);  // over the panel too
    }

    // ---------- acting ----------
    void setFill(Fill f) {
        lab.screen.fill = f;
        lab.reopen();
    }
    void turn() {
        std::swap(lab.screen.w, lab.screen.h);
        lab.changed();
    }
    bool onHandle(const Handle &h) const {
        // At least 8 window px to grab, however small the model.
        return toView(h.hit).makeOutset(float(std::max(0.0, 8 - h.hit.w * k) / 2), float(std::max(0.0, 8 - h.hit.h * k) / 2)).contains(float(px), float(py));
    }
    void slide() {
        const Slider &s = sliders()[size_t(sliding)];
        const SkRect t = track[sliding];
        const double f = std::clamp((px - t.x()) / t.width(), 0.0, 1.0);
        const double v = std::clamp(std::round((s.min + f * (s.max - s.min)) / s.step) * s.step, s.min, s.max);
        if (std::abs(v - s.get(lab.screen)) < 1e-9) return;
        s.set(lab.screen, v);
        lab.changed();
    }
    void motion() {
        dirty = true;
        if (!moved && mode == Tile && std::hypot(px - pressX, py - pressY) > 5) {  // picked up
            moved = true;
            for (auto &[id, r] : lab.now().layout(lab.screen.space()))
                if (id == carried) symbolic.pick(id, place(lab.active).in(r), float(std::max(44.0, 128 * k)), float(pressX), float(pressY));
        }
        if (carrying()) retarget();
        if (mode == Slide) slide();
        if (mode == Divider)
            grabbed = lab.now().drag(grabbed, lab.screen.space(), lx(), ly());
    }
    void press(uint32_t button) {
        dirty = true;
        if (mode != Idle) return;
        pressX = px, pressY = py, moved = false;
        symbolic.drop();  // one still landing is there
        if (button == BTN_RIGHT && !compare) {
            if (const uint64_t id = lab.windowAt(lx(), ly())) lab.remove(id);
            return;
        }
        if (button != BTN_LEFT) return;
        for (size_t i = 0; i < sliders().size(); ++i)
            if (track[i].makeOutset(8, 9).contains(float(px), float(py))) {
                mode = Slide, sliding = int(i);
                slide();
                return;
            }
        for (auto &h : hits)
            if (h.r.contains(float(px), float(py))) {
                auto click = h.click;
                click();
                return;
            }
        if (compare) return;
        const auto hs = lab.now().handles(lab.screen.space());
        for (const bool cross : {true, false})  // a crossing before the lines it's on
            for (auto &h : hs)
                if ((h.kind == Handle::Cross) == cross && onHandle(h)) {
                    mode = Divider, grabbed = h;
                    return;
                }
        if ((carried = lab.windowAt(lx(), ly()))) mode = Tile;
    }
    void release(uint32_t button) {
        if (button != BTN_LEFT) return;
        dirty = true;
        if (carrying()) {
            const Target d = target();
            const size_t count = lab.ws.size();
            const Place small = place(d.to);
            if (d.drop.ok && d.to == lab.active) lab.now() = d.drop.to[0], lab.settle();
            else if (d.drop.ok) lab.move(carried, d.to, d.drop.to.empty() ? nullptr : &d.drop.to[0]);
            putDown(d.drop.ok && d.to != lab.active && d.to <= count ? &small : nullptr, d.to < count ? d.drop : Lanes::Drop{});
        }
        mode = Idle, carried = 0, sliding = -1;
    }
    // The symbolic lands: in its tile here, else in its tile on the small workspace (or on "+").
    void putDown(const Place *small, const Lanes::Drop &d) {
        outlines.drop();
        const Space sp = lab.screen.space();
        if (small && !lab.now().contains(carried)) {
            Box to{float(minis.back().x()), float(minis.back().y()), minis.back().width(), minis.back().height()};
            for (auto &l : d.to)
                for (auto &[id, r] : l.layout(sp))
                    if (id == carried) to = small->in(r);
            return symbolic.land(to, false);
        }
        for (auto &[id, r] : lab.now().layout(sp))
            if (id == carried) return symbolic.land(Place{view.x(), view.y(), k}.in(r), true);
        symbolic.drop();
    }
    void step(int slider, double by) {
        const Slider &s = sliders()[size_t(slider)];
        s.set(lab.screen, std::clamp(s.get(lab.screen) + by, s.min, s.max));
        lab.changed();
    }
    void key(xkb_keysym_t sym) {
        if (sym == XKB_KEY_Escape && carrying()) {
            putDown(nullptr, {});
            mode = Idle, carried = 0, dirty = true;
        }
        if (sym == XKB_KEY_s) slow = !slow;
        if (mode != Idle) return;  // not under a drag
        dirty = true;
        if (sym >= XKB_KEY_1 && sym <= XKB_KEY_9) {
            lab.fill(int(sym - XKB_KEY_0));
            return;
        }
        switch (sym) {
        case XKB_KEY_a: case XKB_KEY_space: lab.open(); break;
        case XKB_KEY_Tab: lab.active = (lab.active + 1) % lab.ws.size(); break;
        case XKB_KEY_bracketleft: case XKB_KEY_bracketright: {
            const uint64_t id = lab.windowAt(lx(), ly());
            const bool back = sym == XKB_KEY_bracketleft;
            if (id && !(back && lab.active == 0)) lab.move(id, back ? lab.active - 1 : lab.active + 1);
            break;
        }
        case XKB_KEY_x: case XKB_KEY_BackSpace: lab.removeNewest(); break;
        case XKB_KEY_c: lab.clear(); break;
        case XKB_KEY_o: lab.reopen(); break;
        case XKB_KEY_r: turn(); break;
        case XKB_KEY_k: if ((lab.keep = !lab.keep) == false) lab.reopen(); break;
        case XKB_KEY_b: lab.screen.edge = Edge((int(lab.screen.edge) + 1) % 5); lab.changed(); break;
        case XKB_KEY_Left: step(0, -40); break;
        case XKB_KEY_Right: step(0, 40); break;
        case XKB_KEY_Down: step(1, -40); break;
        case XKB_KEY_Up: step(1, 40); break;
        case XKB_KEY_Page_Down: step(2, -0.25); break;
        case XKB_KEY_Page_Up: step(2, 0.25); break;
        case XKB_KEY_e: lab.now().cycle(lab.screen.space()); break;
        case XKB_KEY_equal: lab.now().even(); break;
        case XKB_KEY_f: setFill(Fill((int(lab.screen.fill) + 1) % 3)); break;
        case XKB_KEY_v: compare = !compare; break;
        case XKB_KEY_m: if (const uint64_t id = compare ? 0 : lab.windowAt(lx(), ly())) lab.nextOwn(id); break;
        case XKB_KEY_q: running = false; break;
        default: break;
        }
    }

    // ---------- Wayland ----------
    wl_display *dpy = nullptr;
    wl_compositor *comp = nullptr;
    wl_shm *shm = nullptr;
    xdg_wm_base *wm = nullptr;
    wl_seat *seat = nullptr;
    wl_pointer *ptr = nullptr;
    wl_keyboard *kbd = nullptr;
    wl_surface *surf = nullptr;
    xkb_context *xkb = nullptr;
    xkb_keymap *keymap = nullptr;
    xkb_state *xstate = nullptr;
    struct Buffer {
        wl_buffer *wl = nullptr;
        void *map = nullptr;
        size_t size = 0;
        int w = 0, h = 0;
        bool busy = false;
    } buffers[2];

    Buffer *buffer(int bw, int bh);
    void present();
};

const wl_buffer_listener kBuffer = {[](void *d, wl_buffer *) { static_cast<App::Buffer *>(d)->busy = false; }};

App::Buffer *App::buffer(int bw, int bh) {
    for (Buffer &b : buffers) {
        if (b.busy) continue;
        if (b.wl && b.w == bw && b.h == bh) return &b;
        if (b.wl) wl_buffer_destroy(b.wl), munmap(b.map, b.size);
        b = Buffer{};
        const size_t size = size_t(bw) * size_t(bh) * 4;
        const int fd = memfd_create("dwindle-lab", MFD_CLOEXEC);
        if (fd < 0) return nullptr;
        void *map = ftruncate(fd, off_t(size)) == 0 ? mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        if (map != MAP_FAILED) {
            wl_shm_pool *pool = wl_shm_create_pool(shm, fd, int(size));
            b.wl = wl_shm_pool_create_buffer(pool, 0, bw, bh, bw * 4, WL_SHM_FORMAT_XRGB8888);
            wl_shm_pool_destroy(pool);
            wl_buffer_add_listener(b.wl, &kBuffer, &b);
            b.map = map, b.size = size, b.w = bw, b.h = bh;
        }
        close(fd);
        return b.wl ? &b : nullptr;
    }
    return nullptr;
}

const wl_callback_listener kFrame = {[](void *d, wl_callback *cb, uint32_t) {
    wl_callback_destroy(cb);
    static_cast<App *>(d)->framePending = false;
}};

void App::present() {
    Buffer *b = buffer(w * buf, h * buf);
    if (!b) return;  // both with the compositor: again after a release
    auto s = SkSurfaces::WrapPixels(SkImageInfo::MakeN32Premul(b->w, b->h), b->map, size_t(b->w) * 4);
    s->getCanvas()->scale(float(buf), float(buf));
    const auto t = Clock::now();
    const float dt = moving ? std::min(0.05f, std::chrono::duration<float>(t - last).count()) : 0.016f;  // woken: one frame's step
    last = t;
    moving = animate(slow ? dt / 5 : dt);
    draw(s->getCanvas());
    if (std::getenv("DWINDLE_LAB_TIMES")) std::fprintf(stderr, "frame %.1f ms\n", std::chrono::duration<double, std::milli>(Clock::now() - t).count());
    wl_surface_set_buffer_scale(surf, buf);
    wl_surface_attach(surf, b->wl, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, b->w, b->h);
    wl_callback_add_listener(wl_surface_frame(surf), &kFrame, this);
    wl_surface_commit(surf);
    b->busy = framePending = true;
    dirty = moving;
}

App &app(void *d) { return *static_cast<App *>(d); }

const xdg_wm_base_listener kWm = {[](void *, xdg_wm_base *wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }};
const xdg_surface_listener kXs = {[](void *d, xdg_surface *xs, uint32_t serial) {
    xdg_surface_ack_configure(xs, serial);
    app(d).configured = app(d).dirty = true;
}};
const xdg_toplevel_listener kTop = {
    [](void *d, xdg_toplevel *, int32_t w, int32_t h, wl_array *) {
        if (w > 0) app(d).w = w;
        if (h > 0) app(d).h = h;
    },
    [](void *d, xdg_toplevel *) { app(d).running = false; }, nullptr, nullptr};

const wl_keyboard_listener kKb = {
    [](void *d, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
        App &a = app(d);
        void *map = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 ? mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
        close(fd);
        if (map == MAP_FAILED) return;
        xkb_keymap *km = xkb_keymap_new_from_string(a.xkb, static_cast<const char *>(map), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
        munmap(map, size);
        if (!km) return;
        xkb_state_unref(a.xstate);
        xkb_keymap_unref(a.keymap);
        a.keymap = km;
        a.xstate = xkb_state_new(km);
    },
    [](void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {},
    [](void *, wl_keyboard *, uint32_t, wl_surface *) {},
    [](void *d, wl_keyboard *, uint32_t, uint32_t, uint32_t k, uint32_t state) {
        App &a = app(d);
        if (a.xstate && state == WL_KEYBOARD_KEY_STATE_PRESSED) a.key(xkb_state_key_get_one_sym(a.xstate, k + 8));
    },
    [](void *d, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
        if (app(d).xstate) xkb_state_update_mask(app(d).xstate, dep, lat, lock, 0, 0, group);
    },
    nullptr};  // no repeat_info: the seat is bound at version 1

void pointerTo(App &a, wl_fixed_t x, wl_fixed_t y) {
    a.px = wl_fixed_to_double(x), a.py = wl_fixed_to_double(y);
    a.motion();
}
const wl_pointer_listener kPt = {
    [](void *d, wl_pointer *, uint32_t, wl_surface *, wl_fixed_t x, wl_fixed_t y) { pointerTo(app(d), x, y); },
    [](void *d, wl_pointer *, uint32_t, wl_surface *) {
        app(d).px = app(d).py = -1;
        app(d).dirty = true;
    },
    [](void *d, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) { pointerTo(app(d), x, y); },
    [](void *d, wl_pointer *, uint32_t, uint32_t, uint32_t button, uint32_t state) {
        if (state == WL_POINTER_BUTTON_STATE_PRESSED) app(d).press(button);
        else app(d).release(button);
    },
    [](void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t) {},
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

const wl_seat_listener kSeat = {[](void *d, wl_seat *seat, uint32_t caps) {
    App &a = app(d);
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !a.kbd) wl_keyboard_add_listener(a.kbd = wl_seat_get_keyboard(seat), &kKb, &a);
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !a.ptr) wl_pointer_add_listener(a.ptr = wl_seat_get_pointer(seat), &kPt, &a);
}, nullptr};

const wl_output_listener kOutput = {
    [](void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *, int32_t) {},
    [](void *, wl_output *, uint32_t, int32_t, int32_t, int32_t) {},
    [](void *, wl_output *) {},
    [](void *d, wl_output *, int32_t scale) {  // the sharpest monitor's: drawn once, scaled down elsewhere
        app(d).buf = std::max(app(d).buf, scale);
        app(d).dirty = true;
    },
    nullptr, nullptr};

const wl_registry_listener kReg = {
    [](void *d, wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
        App &a = app(d);
        auto is = [&](const wl_interface &i) { return !std::strcmp(iface, i.name); };
        if (is(wl_compositor_interface)) a.comp = static_cast<wl_compositor *>(wl_registry_bind(reg, name, &wl_compositor_interface, std::min(version, 4u)));
        else if (is(wl_shm_interface)) a.shm = static_cast<wl_shm *>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
        else if (is(xdg_wm_base_interface)) {
            a.wm = static_cast<xdg_wm_base *>(wl_registry_bind(reg, name, &xdg_wm_base_interface, 1));
            xdg_wm_base_add_listener(a.wm, &kWm, &a);
        } else if (is(wl_seat_interface) && !a.seat) {
            a.seat = static_cast<wl_seat *>(wl_registry_bind(reg, name, &wl_seat_interface, 1));
            wl_seat_add_listener(a.seat, &kSeat, &a);
        } else if (is(wl_output_interface) && version >= 2) {
            wl_output_add_listener(static_cast<wl_output *>(wl_registry_bind(reg, name, &wl_output_interface, 2)), &kOutput, &a);
        }
    },
    [](void *, wl_registry *, uint32_t) {}};

int runWindow(App &a) {
    a.dpy = wl_display_connect(nullptr);
    if (!a.dpy) {
        std::fprintf(stderr, "no Wayland display (--text and --shot need none)\n");
        return 1;
    }
    a.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    wl_registry_add_listener(wl_display_get_registry(a.dpy), &kReg, &a);
    wl_display_roundtrip(a.dpy);
    wl_display_roundtrip(a.dpy);  // the outputs' scales
    if (!a.comp || !a.shm || !a.wm) {
        std::fprintf(stderr, "the compositor lacks wl_compositor, wl_shm or xdg_wm_base\n");
        return 1;
    }
    a.surf = wl_compositor_create_surface(a.comp);
    xdg_surface *xs = xdg_wm_base_get_xdg_surface(a.wm, a.surf);
    xdg_surface_add_listener(xs, &kXs, &a);
    xdg_toplevel *top = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(top, &kTop, &a);
    xdg_toplevel_set_app_id(top, "stillwater-dwindle-lab");
    xdg_toplevel_set_title(top, "Dwindle lab");
    xdg_toplevel_set_min_size(top, 800, 700);
    wl_surface_commit(a.surf);
    while (a.running && wl_display_dispatch(a.dpy) >= 0)
        if (a.configured && a.dirty && !a.framePending) a.present();
    wl_display_disconnect(a.dpy);
    return 0;
}

void printText(const Lab &lab) {
    const Screen &s = lab.screen;
    const Space sp = s.space();
    std::printf("screen %dx%d@%g area %dx%d limit %d of %d fill %s\n", s.w, s.h, s.scale, sp.area.w, sp.area.h, sp.limit(), sp.capacity(),
                kFills[int(s.fill)]);
    for (size_t i = 0; i < lab.ws.size(); ++i) {
        std::printf("workspace %zu: %s\n", i + 1, lab.ws[i].text(sp).c_str());
        for (auto &[id, r] : lab.ws[i].layout(sp)) std::printf("%5llu  %5d,%-5d %5dx%d\n", static_cast<unsigned long long>(id), r.x, r.y, r.w, r.h);
    }
    std::printf("arrangements:");
    for (auto &l : lab.now().arrangements(sp)) std::printf(" %s", l.text(sp).c_str());
    std::printf("\n");
}

// The running session's main screen, bar room and limits (read only: `msg plugin outputs|tiles|settings`).
// Nothing changes where there's no session.
void readLive(Screen &s) {
    auto ask = [](const char *what) {
        std::string out;
        if (FILE *p = popen((std::string("timeout 2 stillwater-core msg plugin ") + what + " 2>/dev/null").c_str(), "r")) {
            char b[4096];
            for (size_t n; (n = fread(b, 1, sizeof b, p)) > 0;) out.append(b, n);
            pclose(p);
        }
        return out;
    };
    auto from = [](const std::string &t, const char *key) {
        const size_t at = t.find(key);
        return at == std::string::npos ? std::string() : t.substr(at);
    };
    const std::string outputs = ask("outputs"), tilesNow = ask("tiles"), settings = ask("settings");
    int lw = 0, lh = 0, aw = 0, ah = 0, limit = 0;
    double scale = 0;
    if (std::sscanf(from(outputs, "main ").c_str(), "main %*d %*s %*d,%*d %dx%d @%lf", &lw, &lh, &scale) != 3 || lw < 100 || lh < 100 || scale < 0.5 || scale > 8) return;
    s.w = int(std::lround(lw * scale)), s.h = int(std::lround(lh * scale)), s.scale = scale;
    if (std::sscanf(from(tilesNow, "area ").c_str(), "area %dx%d", &aw, &ah) == 2) {
        const int dx = lw - 2 * kMargin - aw, dy = lh - 2 * kMargin - ah;
        const bool top = from(settings, "shell_layout ").rfind("shell_layout topbar", 0) == 0;
        s.edge = dx > 0 ? Edge::Right : dy > 0 ? (top ? Edge::Top : Edge::Bottom) : Edge::None;
        if (dx > 0 || dy > 0) s.bar = std::max(dx, dy);
    }
    if (std::sscanf(from(settings, "max_windows ").c_str(), "max_windows %d", &limit) == 1)
        s.chosen = limit < s.space().capacity() ? limit : 0;
}

}  // namespace

int main(int argc, char **argv) {
    App a;
    int windows = 2;
    bool textOnly = false, bad = false;
    std::string shot;
    Screen &s = a.lab.screen;
    if (std::none_of(argv + 1, argv + argc, [](const char *o) { return !std::strcmp(o, "--no-live"); })) readLive(s);
    for (int i = 1; i < argc && !bad; ++i) {
        const std::string o = argv[i];
        if (o == "--text") {
            textOnly = true;
            continue;
        }
        if (o == "--no-live") continue;
        if (o == "--compare") {
            a.compare = true;
            continue;
        }
        const char *v = i + 1 < argc ? argv[++i] : nullptr;
        if (!v) bad = true;
        else if (o == "--screen") s.scale = 1, bad = std::sscanf(v, "%dx%d@%lf", &s.w, &s.h, &s.scale) < 2;
        else if (o == "--windows") windows = std::clamp(std::atoi(v), 0, 64);
        else if (o == "--limit") s.chosen = std::clamp(std::atoi(v), 0, 16);
        else if (o == "--fill") {
            static const char *names[] = {"comfortable", "halves", "most"};
            const auto it = std::find_if(std::begin(names), std::end(names), [&](const char *n) { return !std::strcmp(n, v); });
            if (it == std::end(names)) bad = true;
            else s.fill = Fill(it - std::begin(names));
        } else if (o == "--size") bad = std::sscanf(v, "%dx%d", &a.w, &a.h) != 2;
        else if (o == "--shot") shot = v;
        else if (o == "--bar") {
            static const char *names[] = {"none", "bottom", "top", "left", "right"};
            char name[16] = "";
            bad = std::sscanf(v, "%15[a-z]:%d", name, &s.bar) < 1;
            const auto it = std::find_if(std::begin(names), std::end(names), [&](const char *n) { return !std::strcmp(n, name); });
            if (it == std::end(names)) bad = true;
            else s.edge = Edge(it - std::begin(names));
        } else bad = true;
    }
    if (bad || s.w < 100 || s.h < 100 || s.w > 32768 || s.h > 32768 || !(s.scale >= 0.5 && s.scale <= 8) || s.bar < 0 || s.bar > 400 || a.w < 400 || a.h < 300 || a.w > 8192 || a.h > 8192) {
        std::fprintf(stderr, "usage: %s [--screen WxH[@SCALE]] [--windows N] [--bar none|bottom|top|left|right[:PX]] [--limit N (0: Auto)] [--fill comfortable|halves|most] [--compare] [--no-live] [--size WxH] [--text | --shot FILE.png]\n", argv[0]);
        return 2;
    }
    a.lab.fill(windows);
    if (textOnly) {
        printText(a.lab);
        return 0;
    }
    auto fonts = SkFontMgr_New_FontConfig(nullptr, SkFontScanner_Make_FreeType());
    a.face = fonts->matchFamilyStyle("sans-serif", SkFontStyle::Normal());
    if (!a.face) a.face = fonts->legacyMakeTypeface(nullptr, SkFontStyle::Normal());
    if (!shot.empty()) {
        SkBitmap bm;
        bm.allocN32Pixels(a.w, a.h);
        SkCanvas c(bm);
        a.animate(0);
        a.draw(&c);
        SkFILEWStream f(shot.c_str());
        if (f.isValid() && SkPngEncoder::Encode(&f, bm.pixmap(), {})) return 0;
        std::fprintf(stderr, "can't write %s\n", shot.c_str());
        return 1;
    }
    return runWindow(a);
}
