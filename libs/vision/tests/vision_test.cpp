// vision: scroll capture's measuring on made-up windows: a sidebar that
// stays, a panel that scrolls with a sticky header and footer, light and
// dark, a short last step, a blinking box, a page with nothing on it.

#include "vision/frame.hpp"
#include "vision/scroll.hpp"
#include "vision/segment.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

using namespace sw::vision;

static int failures = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            ++failures;                                                       \
        }                                                                     \
    } while (0)
#define CHECK_EQ(a, b)                                                                                  \
    do {                                                                                                \
        const long long _a = (long long)(a), _b = (long long)(b);                                       \
        if (_a != _b) {                                                                                 \
            std::fprintf(stderr, "%s:%d: %s == %s: %lld vs %lld\n", __FILE__, __LINE__, #a, #b, _a, _b); \
            ++failures;                                                                                 \
        }                                                                                               \
    } while (0)

namespace {

void fill(Image &img, Rect r, uint8_t v0, uint8_t v1, uint8_t v2) {
    r = r.intersect({0, 0, img.w, img.h});
    for (int y = r.y; y < r.bottom(); ++y)
        for (int x = r.x; x < r.right(); ++x) {
            uint8_t *p = img.row(y) + x * 4;
            p[0] = v0, p[1] = v1, p[2] = v2, p[3] = 255;
        }
}

// A long page: lines of "text" (random dark/light blocks) with gaps, on bg.
Image page(int w, int h, bool dark, unsigned seed) {
    Image p(w, h);
    const uint8_t bg = dark ? 24 : 245, ink = dark ? 220 : 30;
    fill(p, {0, 0, w, h}, bg, bg, bg);
    std::mt19937 rng(seed);
    for (int y = 6; y + 12 < h; y += 22) {
        int x = 12 + int(rng() % 10);
        while (x + 40 < w - 12) {
            const int word = 10 + int(rng() % 40);
            for (int yy = 0; yy < 12; ++yy)
                for (int xx = 0; xx < word; ++xx)
                    if ((rng() & 3) != 0) {
                        uint8_t *q = p.row(y + yy) + (x + xx) * 4;
                        const uint8_t v = uint8_t(ink + int(rng() % 20) - 10);
                        q[0] = v, q[1] = uint8_t(v / 2 + 40), q[2] = v;
                    }
            x += word + 8;
        }
    }
    return p;
}

struct Window {
    int w = 400, h = 300;
    Rect panel{100, 20, 300, 280};  // right of a 100 px sidebar, under a 20 px title bar
    int header = 24, footer = 16;   // the panel's sticky ones
    bool dark = false;
    Image content;                  // what scrolls (panel.w x anything)
    int offset = 0;                 // scroll position
    int maxOffset() const { return content.h - (panel.h - header - footer); }
    Image render(int blink = 0) const {
        Image img(w, h);
        const uint8_t bg = dark ? 40 : 230;
        fill(img, {0, 0, w, h}, bg, bg, bg);
        fill(img, {0, 0, w, 20}, 90, 90, 140);                  // title bar
        for (int y = 30; y < 280; y += 30) fill(img, {10, y, 70, 10}, 120, 60, 60);  // sidebar items
        fill(img, {panel.x, panel.y, panel.w, header}, 60, 140, 60);                 // sticky header
        fill(img, {panel.x + 8, panel.y + 6, 80, 10}, 250, 250, 250);
        const int body = panel.h - header - footer;
        for (int y = 0; y < body; ++y)
            std::memcpy(img.row(panel.y + header + y) + panel.x * 4, content.view().row(offset + y), size_t(panel.w) * 4);
        fill(img, {panel.x, panel.bottom() - footer, panel.w, footer}, 140, 60, 140);  // sticky footer
        fill(img, {panel.x + 200, panel.bottom() - footer + 4, 60, 8}, 250, 250, 250);
        if (blink) fill(img, {panel.x + 260, panel.y + header + 40, 24, 24}, uint8_t(blink * 50), 0, 200);
        return img;
    }
};

// The panel's whole content as it should come out: the sticky header and
// footer never move, so the area is the part between them.
Image expected(const Window &w) { return w.content; }

Rect bodyOf(const Window &w) { return {w.panel.x, w.panel.y + w.header, w.panel.w, w.panel.h - w.header - w.footer}; }

void testRegister(bool dark) {
    Window w;
    w.dark = dark;
    w.content = page(w.panel.w, 2000, dark, 7);
    const Image a = w.render();
    w.offset = 137;
    const Image b = w.render();
    const Shift s = registerVertical(a.view(), b.view(), w.panel, w.panel.h - 8);
    CHECK_EQ(s.dy, 137);
    // Plain rows next to them count too (they didn't change either).
    CHECK(s.top >= w.header && s.top <= w.header + 8);
    CHECK(s.bottom >= w.footer && s.bottom <= w.footer + 8);
    CHECK(s.confidence > 0.95);
    const Shift same = registerVertical(b.view(), b.view(), w.panel, 200);
    CHECK(same.same);
    CHECK_EQ(same.dy, 0);
}

// Every line starts with the same label ("Line 1:", "Line 2:"), and the probe moves whole lines:
// the label's columns don't change, yet they are the area's (Chrome's list cut them off).
void testSameLabels(bool dark) {
    Window w;
    w.dark = dark;
    w.content = page(w.panel.w, 1500, dark, 5);
    const uint8_t bg = dark ? 24 : 245, ink = dark ? 220 : 30;
    fill(w.content, {0, 0, 44, w.content.h}, bg, bg, bg);
    for (int y = 6; y + 12 < w.content.h; y += 22) {
        fill(w.content, {4, y, 14, 12}, ink, ink, ink);   // "Line"
        fill(w.content, {24, y + 2, 8, 8}, ink, ink, ink);
    }
    w.offset = 44;
    const Image a = w.render();
    w.offset = 44 + 5 * 22;  // five whole lines
    const Image b = w.render();
    std::string why;
    auto c = findContainer(a.view(), b.view(), 250, 150, &why);
    CHECK(c.has_value());
    if (!c) return;
    CHECK_EQ(c->dy, 110);
    const Rect body = bodyOf(w);
    CHECK_EQ(c->rect.x, body.x);
    CHECK_EQ(c->rect.right(), body.right());
}

// A long page of alike lines, a big step: few rows overlap, all of them alike; a wrong shift
// matches more rows but a smaller share of them.
void testBigStep(bool dark) {
    Window w;
    w.dark = dark;
    w.content = page(w.panel.w, 1500, dark, 9);
    for (int y = 6; y + 12 < w.content.h; y += 22) fill(w.content, {4, y, 200, 12}, dark ? 220 : 30, 40, 40);  // the same text
    const Image a = w.render();
    const int body = w.panel.h - w.header - w.footer;
    w.offset = body - 24;
    const Image b = w.render();
    const Shift s = registerVertical(a.view(), b.view(), w.panel, body, body - 24);
    CHECK_EQ(s.dy, body - 24);
}

// Lines alike but for a number (a list of links), and a scrollbar shown at the right while it
// scrolls: the scrollbar's rows look the same at any shift and mustn't make a small one match.
void testScrollbar(bool dark) {
    Window w;
    w.dark = dark;
    // One line of text (noise words) repeated, only its number differing.
    const Image line = page(w.panel.w, 26, dark, 5);
    w.content = Image(w.panel.w, 1612);
    const uint8_t fg = dark ? 220 : 20;
    for (int i = 0; i * 26 < w.content.h; ++i) {
        for (int y = 0; y < 26 && i * 26 + y < w.content.h; ++y) std::memcpy(w.content.row(i * 26 + y), line.view().row(y), size_t(line.w) * 4);
        for (int d = 0; d < 4; ++d)
            if ((i >> d) & 1) fill(w.content, {250 + d * 8, i * 26 + 8 + (d % 2) * 3, 6, 9}, fg, fg, 200);
    }
    auto shot = [&] {
        Image img = w.render();
        fill(img, {w.panel.right() - 8, w.panel.y + w.header, 6, 120}, 128, 128, 128);  // the scrollbar
        return img;
    };
    const Image a = shot();
    const int body = w.panel.h - w.header - w.footer;
    w.offset = body - 40;
    const Image b = shot();
    const Shift s = registerVertical(a.view(), b.view(), bodyOf(w), body, body - 40);
    CHECK_EQ(s.dy, body - 40);
}

// A pop-up (a link's status bubble) in one step's picture, at the area's bottom: the next step
// shows those rows again without it, and the tall picture has none of it.
void testPopup(bool dark) {
    Window w;
    w.dark = dark;
    w.content = page(w.panel.w, 900, dark, 31);
    const Rect body = bodyOf(w);
    Image prev = w.render();
    Stitcher st;
    st.begin(prev.view(), body, 0, 1 << 20);
    const int step = body.h - 64;
    int mended = 0;
    for (int i = 1; w.offset < w.maxOffset(); ++i) {
        const int was = w.offset;
        w.offset = std::min(w.offset + step, w.maxOffset());
        Image cur = w.render();
        if (i == 1) fill(cur, {body.x + 4, body.bottom() - 22, 140, 18}, 60, 60, 64);  // the bubble
        const Shift s = registerVertical(prev.view(), cur.view(), body, body.h, step);
        CHECK_EQ(s.dy, w.offset - was);
        mended += st.repair(cur.view(), s.dy, 0);
        st.add(cur.view(), s.dy);
        prev = std::move(cur);
    }
    CHECK_EQ(mended, 1);
    const Image got = st.take();
    const Image want = expected(w);
    CHECK_EQ(got.h, want.h);
    if (got.h == want.h && got.w == want.w) {
        int bad = 0;
        for (int y = 0; y < got.h; ++y)
            if (std::memcmp(got.view().row(y), want.view().row(y), size_t(got.w) * 4) != 0) ++bad;
        CHECK_EQ(bad, 0);
    }
}

void testFindContainer(bool dark) {
    Window w;
    w.dark = dark;
    w.content = page(w.panel.w, 1500, dark, 11);
    w.offset = 50;
    const Image a = w.render();
    w.offset = 50 + 112;
    const Image b = w.render(2);  // the box blinks too
    std::string why;
    auto c = findContainer(a.view(), b.view(), 250, 150, &why);
    CHECK(c.has_value());
    if (!c) {
        std::fprintf(stderr, "  why: %s\n", why.c_str());
        return;
    }
    CHECK_EQ(c->dy, 112);
    // Between the sticky bars, its margins included (snapped).
    const Rect body = bodyOf(w);
    CHECK_EQ(c->rect.x, body.x);
    CHECK_EQ(c->rect.y, body.y);
    CHECK_EQ(c->rect.right(), body.right());
    CHECK_EQ(c->rect.bottom(), body.bottom());
    // The blinking box is live and nothing else is.
    bool found = false;
    for (const Rect &l : c->live) {
        if (l.intersect({w.panel.x + 260, w.panel.y + w.header + 40, 24, 24}).w > 0) found = true;
        CHECK(l.w * l.h <= 48 * 48);
    }
    CHECK(found);

    // The sidebar doesn't scroll.
    auto none = findContainer(a.view(), a.view(), 40, 100, &why);
    CHECK(!none.has_value());
}

void testFlatPage() {
    Window w;
    w.content = Image(w.panel.w, 1500);
    fill(w.content, {0, 0, w.panel.w, 1500}, 245, 245, 245);
    const Image a = w.render();
    w.offset = 100;
    const Image b = w.render();
    auto c = findContainer(a.view(), b.view(), 250, 150);
    CHECK(!c.has_value());
}

// The whole loop as the glue runs it: steps of a fixed size until two steps
// don't move, the last step short.
void testStitch(bool dark, int contentH, int cap) {
    Window w;
    w.dark = dark;
    w.content = page(w.panel.w, contentH, dark, 23);
    const Image a = w.render();
    w.offset = 90;
    const Image b = w.render();
    auto c = findContainer(a.view(), b.view(), 250, 150);
    CHECK(c.has_value());
    if (!c) return;
    w.offset = 0;
    Image prev = w.render();
    Stitcher st;
    st.begin(prev.view(), c->rect, c->bottom, cap);
    const int body = c->rect.h - c->top - c->bottom;
    const int step = body - 48;
    int still = 0, steps = 0;
    while (still < 2 && steps < 200) {
        ++steps;
        w.offset = std::min(w.offset + step, w.maxOffset());
        const Image cur = w.render(steps % 3);  // the box blinks between frames
        const Shift s = registerVertical(prev.view(), cur.view(), c->rect, body, step, c->live);
        if (s.same) {
            ++still;
            continue;
        }
        still = 0;
        if (s.confidence <= 0.8) {
            std::fprintf(stderr, "  step %d: dy %d conf %.2f (%d/%d) top %d bottom %d\n", steps, s.dy, s.confidence, s.matched, s.compared, s.top, s.bottom);
            CHECK(s.confidence > 0.8);
            break;
        }
        if (!st.add(cur.view(), s.dy)) {
            prev = cur;
            break;
        }
        prev = cur;
    }
    st.finish(prev.view());
    const Image got = st.take();
    if (cap >= 100000) {
        // Blink-free expected image: compare outside the box's columns.
        const Image want = expected(w);
        CHECK_EQ(got.w, want.w);
        CHECK_EQ(got.h, want.h);
        if (got.w == want.w && got.h == want.h) {
            int bad = 0;
            for (int y = 0; y < got.h; ++y)
                for (int x = 0; x < 150; ++x)  // left of the blinking box
                    if (std::memcmp(got.view().at(x, y), want.view().at(x, y), 4) != 0) ++bad;
            CHECK_EQ(bad, 0);
        }
    } else {
        CHECK(st.capped());
        CHECK_EQ(got.h, cap + c->bottom);  // the footer always goes on
    }
}

void testSnap() {
    Image img(100, 50);
    fill(img, {0, 0, 100, 50}, 200, 200, 200);
    fill(img, {20, 0, 1, 50}, 0, 0, 0);  // a border at x 20
    fill(img, {50, 10, 10, 10}, 10, 10, 10);
    const Rect r = snapToEdges(img.view(), {45, 5, 20, 20}, img.view().rect());
    CHECK_EQ(r.x, 21);
    CHECK_EQ(r.right(), 100);
}

}  // namespace

// A window whose panel scrolls both ways: a 40 px column at its left that moves down only (a frozen
// first column), a 24 px header that moves sideways only, a plain footer that stays.
struct Window2D {
    int w = 420, h = 320;
    Rect panel{100, 20, 300, 280};
    int left = 40, header = 24, footer = 16;
    bool dark = false;
    Image content, side, head;  // content: W x H; side: left x H; head: W x header
    int ox = 0, oy = 0;
    int bodyW() const { return panel.w - left; }
    int bodyH() const { return panel.h - header - footer; }
    int maxX() const { return content.w - bodyW(); }
    int maxY() const { return content.h - bodyH(); }
    void scroll(int dx, int dy) {
        ox = std::clamp(ox + dx, 0, maxX());
        oy = std::clamp(oy + dy, 0, maxY());
    }
    // The whole of the panel as it should come out.
    Image full() const {
        Image img(left + content.w, header + content.h + footer);
        const uint8_t bg = dark ? 40 : 230;
        fill(img, {0, 0, img.w, img.h}, bg, bg, bg);
        fill(img, {0, 0, left, header}, 200, 120, 40);
        for (int y = 0; y < header; ++y) std::memcpy(img.row(y) + left * 4, head.view().row(y), size_t(content.w) * 4);
        for (int y = 0; y < content.h; ++y) {
            std::memcpy(img.row(header + y), side.view().row(y), size_t(left) * 4);
            std::memcpy(img.row(header + y) + left * 4, content.view().row(y), size_t(content.w) * 4);
        }
        fill(img, {0, header + content.h, img.w, footer}, 140, 60, 140);
        return img;
    }
    Image render() const {
        Image img(w, h);
        const uint8_t bg = dark ? 40 : 230;
        fill(img, {0, 0, w, h}, bg, bg, bg);
        fill(img, {0, 0, w, 20}, 90, 90, 140);
        for (int y = 30; y < 280; y += 30) fill(img, {10, y, 70, 10}, 120, 60, 60);
        const Rect &p = panel;
        fill(img, {p.x, p.y, left, header}, 200, 120, 40);
        for (int y = 0; y < header; ++y) std::memcpy(img.row(p.y + y) + (p.x + left) * 4, head.view().at(ox, y), size_t(bodyW()) * 4);
        for (int y = 0; y < bodyH(); ++y) {
            std::memcpy(img.row(p.y + header + y) + p.x * 4, side.view().row(oy + y), size_t(left) * 4);
            std::memcpy(img.row(p.y + header + y) + (p.x + left) * 4, content.view().at(ox, oy + y), size_t(bodyW()) * 4);
        }
        fill(img, {p.x, p.bottom() - footer, p.w, footer}, 140, 60, 140);
        return img;
    }
};

// Both probes, the area from the two, then the serpentine to the end: the picture is the panel's
// whole, pixel for pixel (`vertical` false: a panel as tall as its view, sideways only).
void testScan2D(bool dark, int contentW, int contentH) {
    Window2D w;
    w.dark = dark;
    w.content = page(contentW, contentH, dark, 11);
    w.side = page(w.left, contentH, dark, 12);
    w.head = page(contentW, w.header, !dark, 13);
    const bool vertical = contentH > w.bodyH();
    // Sideways probe first.
    const Image a = w.render();
    w.scroll(37, 0);
    const Image b = w.render();
    w.scroll(-37, 0);
    std::string why;
    auto hc = findContainerH(a.view(), b.view(), 250, 150, &why);
    CHECK(hc.has_value());
    if (!hc) return std::fprintf(stderr, "  findContainerH: %s\n", why.c_str()), void();
    CHECK_EQ(hc->dy, 37);
    CHECK_EQ(hc->rect.right(), w.panel.right());
    CHECK(hc->rect.x + hc->top >= w.panel.x + w.left && hc->rect.x + hc->top <= w.panel.x + w.left + 16);
    Rect area = hc->rect;
    Mosaic::Bands bands;
    bands.left = hc->top, bands.right = hc->bottom;
    if (vertical) {
        const Image c = w.render();
        w.scroll(0, 53);
        const Image d = w.render();
        w.scroll(0, -53);
        auto vc = findContainer(c.view(), d.view(), 250, 150, &why);
        CHECK(vc.has_value());
        if (!vc) return std::fprintf(stderr, "  findContainer: %s\n", why.c_str()), void();
        CHECK_EQ(vc->dy, 53);
        CHECK(combineAreas(*vc, *hc, area, bands));
    } else {
        // Sideways only: the header and footer are the probe's rows above and below the area.
        bands.top = 0, bands.bottom = 0;
    }
    Scan scan;
    scan.begin(w.render().view(), area, bands, vertical, 100000, 100000);
    Scan::Result r = Scan::Result::More;
    for (int i = 0; i < 400 && r == Scan::Result::More; ++i) {
        const Scan::Move m = scan.next();
        w.scroll(m.dx, m.dy);
        r = scan.feed(w.render().view());
        if (r == Scan::Result::Lost)
            std::fprintf(stderr, "  lost at %d,%d (move %d,%d): dy %d conf %.2f\n", scan.x(), scan.y(), m.dx, m.dy, scan.last().dy, scan.last().confidence);
    }
    CHECK(r == Scan::Result::End);
    const Image out = scan.mosaic().take();
    const Image full = w.full();
    // The panel's part the area covers, all of its content.
    const int x0 = area.x - w.panel.x, y0 = area.y - w.panel.y;
    const int ww = full.w - x0 - (w.panel.right() - area.right()), wh = full.h - y0 - (w.panel.bottom() - area.bottom());
    CHECK_EQ(out.w, ww);
    CHECK_EQ(out.h, wh);
    if (out.w != ww || out.h != wh) return;
    int bad = 0;
    for (int y = 0; y < out.h; ++y)
        bad += std::memcmp(out.view().row(y), full.view().at(x0, y0 + y), size_t(out.w) * 4) != 0;
    CHECK_EQ(bad, 0);
    if (vertical) CHECK(scan.columns() >= 3);
    if (std::getenv("VISION_VERBOSE")) std::fprintf(stderr, "  2d %s %dx%d: area %d,%d %dx%d bands t%d b%d l%d r%d, %d columns %d pictures, out %dx%d\n", dark ? "dark" : "light", contentW, contentH, area.x, area.y, area.w, area.h, bands.top, bands.bottom, bands.left, bands.right, scan.columns(), scan.pictures(), out.w, out.h);
}

// Measures sideways as down: a page turned on its side.
void testRegisterH(bool dark) {
    Window w;
    w.dark = dark;
    w.content = page(w.panel.w, 2000, dark, 7);
    w.offset = 0;
    const Image a0 = w.render();
    w.offset = 90;
    const Image b0 = w.render();
    const Image a = transposed(a0.view(), a0.view().rect()), b = transposed(b0.view(), b0.view().rect());
    const Shift s = registerHorizontal(a.view(), b.view(), transposed(w.panel), w.panel.h - 8);
    CHECK_EQ(s.dy, 90);
}

int main() {
    for (bool dark : {false, true}) {
        testRegister(dark);
        testFindContainer(dark);
        testSameLabels(dark);
        testBigStep(dark);
        testPopup(dark);
        testScrollbar(dark);
        testStitch(dark, 1000, 1 << 20);
        testStitch(dark, 1234, 1 << 20);  // a last step that doesn't go the whole way
        testStitch(dark, 3000, 700);      // the cap
    }
    for (bool dark : {false, true}) {
        testRegisterH(dark);
        testScan2D(dark, 900, 700);   // three or four columns, each down or up
        testScan2D(dark, 1000, 240);  // sideways only
    }
    testFlatPage();
    testSnap();
    if (failures) {
        std::fprintf(stderr, "vision_test: %d failed\n", failures);
        return 1;
    }
    std::puts("vision_test: ok");
    return 0;
}
