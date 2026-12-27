// lanes.hpp: the fills, the arrangements, drops, and the rule that no tile is ever below its
// smallest size, whatever is done in whatever order.
#include "drag_motion.hpp"
#include "lanes.hpp"

#include <cstdio>
#include <random>

using namespace stillwater::tiling;

static int failures = 0;
#define CHECK(c) \
    do { \
        if (!(c)) std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c), ++failures; \
    } while (0)

static Space screen(int w, int h, Fill f = Fill::Comfortable) {
    Space s;
    s.area = {5, 5, w - 10, h - 70};
    s.rules.fill = f;
    return s;
}
static std::string filled(const Space &s, int n) {
    Lanes l;
    for (int i = 1; i <= n; ++i) l.place(uint64_t(i), s);
    return l.text(s);
}
static void eq(const std::string &got, const char *want, int line) {
    if (got != want) std::fprintf(stderr, "line %d: got %s, want %s\n", line, got.c_str(), want), ++failures;
}
#define EQ(a, b) eq(a, b, __LINE__)

// The tiles cover the area but for the gaps, don't overlap, and none is too small.
static bool sound(const Lanes &l, const Space &s) {
    const auto r = l.layout(s);
    for (size_t i = 0; i < r.size(); ++i) {
        const ms_rect &a = r[i].second;
        const Size m = s.least(r[i].first);
        if (r.size() > 1 && (a.w < m.w || a.h < m.h)) return false;
        if (a.x < s.area.x || a.y < s.area.y || a.x + a.w > s.area.x + s.area.w || a.y + a.h > s.area.y + s.area.h) return false;
        for (size_t j = i + 1; j < r.size(); ++j) {
            const ms_rect &b = r[j].second;
            if (a.x < b.x + b.w + s.gap && b.x < a.x + a.w + s.gap && a.y < b.y + b.h + s.gap && b.y < a.y + a.h + s.gap) return false;
        }
    }
    long area = 0;  // each tile with its gap to the right and below fills the area plus one gap
    for (auto &[id, b] : r) area += long(b.w + s.gap) * (b.h + s.gap);
    return r.empty() || area == long(s.area.w + s.gap) * (s.area.h + s.gap);
}

int main() {
    const Space fhd = screen(1920, 1080), wide = screen(3440, 1440), tall = screen(1080, 1920);
    // Full HD, up to six: halves, quarters, then the third column.
    EQ(filled(fhd, 2), "|1|2|");
    EQ(filled(fhd, 3), "|1|2,3|");
    EQ(filled(fhd, 4), "|1,4|2,3|");
    EQ(filled(fhd, 5), "|1,4|2,3|5|");
    EQ(filled(fhd, 6), "|1,4|2,3|5,6|");
    EQ(filled(fhd, 7), "|1,4|2,3|5,6|");  // full
    EQ(filled(screen(1920, 1080, Fill::Most), 4), "|1|2|3,4|");
    EQ(filled(wide, 5), "|1|2|3|4,5|");
    EQ(filled(tall, 3), "=1=2=3=");
    EQ(filled(wide, 8), "|1,8|2,7|3,6|4,5|");
    EQ(filled(wide, 9), "|1,8|2,7|3,6|4,5|9|");  // a fifth column before a third, low row
    EQ(filled(screen(1920, 1080, Fill::Halves), 5), "|1,4|2,3|5|");
    for (Fill f : {Fill::Comfortable, Fill::Halves, Fill::Most})  // every fill reaches the limit
        for (auto &z : {fhd, wide, tall}) {
            Space s = z;
            s.rules.fill = f;
            Lanes l;
            for (int i = 1; i <= 20; ++i) l.place(uint64_t(i), s);
            CHECK(l.count() == s.limit());
        }
    // Equal columns are equal to the pixel.
    {
        Lanes l;
        for (int i = 1; i <= 4; ++i) l.place(uint64_t(i), wide);
        int lo = 1 << 20, hi = 0;
        for (auto &[id, r] : l.layout(wide)) lo = std::min(lo, r.w), hi = std::max(hi, r.w);
        CHECK(hi - lo <= 1);
    }
    // A half and two quarters into thirds: by a drop on a column's edge, and among the arrangements.
    {
        Lanes l;
        for (int i = 1; i <= 3; ++i) l.place(uint64_t(i), fhd);
        const auto d = l.dropAt(3, fhd, 1900 - 40, 200);  // the right edge of 2
        CHECK(d.ok);
        if (d.ok) EQ(d.to[0].text(fhd), "|1|2|3|");
        bool thirds = false;
        for (auto &a : l.arrangements(fhd)) thirds |= a.text(fhd) == "|1|2|3|";
        CHECK(thirds);
        // And back: 3 under 2.
        const auto b = d.to[0].dropAt(3, fhd, 960, 880);
        CHECK(b.ok);
        if (b.ok) EQ(b.to[0].text(fhd), "|1|2,3|");
        // A fourth column has no room.
        Lanes q = d.to[0];
        const auto no = q.dropAt(9, fhd, 660, 400);
        CHECK(!no.ok);
        // A lane along the bottom.
        const auto e = d.to[0].dropAt(3, fhd, 900, fhd.area.y + fhd.area.h - 5);
        CHECK(e.ok);
        if (e.ok) EQ(e.to[0].text(fhd), "=1,2=3=");
    }
    // Left with one lane of two, they stand side by side.
    {
        Lanes l;
        for (int i = 1; i <= 3; ++i) l.place(uint64_t(i), fhd);
        l.remove(1, fhd);
        EQ(l.text(fhd), "|2|3|");
    }
    // A window that needs 1000 px gets them, and what no longer fits beside it isn't placed.
    {
        Space s = fhd;
        s.own[1] = {1000, 700};
        Lanes l;
        CHECK(l.place(1, s) && l.place(2, s) && l.place(3, s));
        EQ(l.text(s), "|1|2,3|");
        CHECK(l.layout(s)[0].second.w == 1000);
        CHECK(!l.place(4, s));
    }
    // A smaller screen: another arrangement first, then fewer windows.
    {
        Lanes l;
        for (int i = 1; i <= 4; ++i) l.place(uint64_t(i), wide);
        EQ(l.text(wide), "|1|2|3|4|");
        CHECK(l.refit(fhd).empty());
        CHECK(l.fits(fhd) && l.count() == 4);
        CHECK(l.refit(screen(1366, 768)).size() == 2 && l.count() == 2);
    }

    // The outlines of a half and two quarters going to thirds: every tile changes, each outline
    // starts on its window's tile and ends on the new one; a new target bends it, it isn't restarted.
    {
        Lanes l;
        for (int i = 1; i <= 3; ++i) l.place(uint64_t(i), fhd);
        const auto before = l.layout(fhd), after = l.dropAt(3, fhd, 1860, 200).to[0].layout(fhd);
        const auto want = outlined(before, after, 3);
        CHECK(want.size() == 3);
        CHECK(outlined(before, before, 3).size() == 1);
        Outlines o;
        o.show(0, want, before, {});
        for (size_t i = 0; i < 3; ++i) CHECK(o.all()[i].box.now().x == float(before[i].second.x) && o.all()[i].opacity.value == 0);
        for (int i = 0; i < 6; ++i) o.tick(0.016f);
        const Box mid = o.all()[0].box.now();
        CHECK(mid.w < 950 && mid.w > 630);
        o.show(0, outlined(before, before, 3), before, {});  // back: 1 and 2 fade, 3 turns round
        CHECK(o.all().size() == 3 && o.all()[0].box.now().w == mid.w);
        int n = 0;
        while (o.tick(0.016f) && n < 200) ++n;
        CHECK(n < 90 && o.all().size() == 1 && o.all()[0].box.now().y == float(before[2].second.y));
        // Carried to the left tile and dropped: over, and grown into it.
        Symbolic c;
        c.pick(3, Box(before[2].second), 128, 1400, 800);
        for (int i = 0; i < 60; ++i) c.tick(0.016f);
        CHECK(std::abs(c.box().w - 128) < 1 && std::abs(c.box().cx() - 1400) < 1);
        c.move(1000, 300);
        c.land(Box(before[0].second), true);
        for (n = 0; c.phase() != Symbolic::None && n < 200; ++n) c.tick(0.016f);
        CHECK(n < 90);
    }

    // Anything, in any order.
    std::mt19937 rng(7);
    auto pick = [&](int n) { return int(rng() % unsigned(n)); };
    const int sizes[][2] = {{1920, 1080}, {3440, 1440}, {1080, 1920}, {1440, 2560}, {5120, 1440}, {1366, 768}, {2560, 1440}, {1900, 1960}};
    long steps = 0;
    for (int round = 0; round < 3000 && !failures; ++round) {
        Space s = screen(sizes[round % 8][0], sizes[round % 8][1], Fill(round % 3));
        Lanes l;
        uint64_t next = 1;
        for (int step = 0; step < 60 && !failures; ++step, ++steps) {
            const auto ids = l.windows();
            const uint64_t some = ids.empty() ? 0 : ids[size_t(pick(int(ids.size())))];
            const double x = s.area.x + pick(s.area.w), y = s.area.y + pick(s.area.h);
            const int before = l.count(), what = pick(8);
            int change = 0;
            if (what <= 1) {
                if (pick(6) == 0) s.own[next] = {500 + pick(700), 400 + pick(400)};
                change = l.place(next++, s) ? 1 : 0;
            } else if (what == 2 && some) {
                l.remove(some, s), change = -1;
            } else if (what == 3 || (what == 4 && some)) {
                const auto d = l.dropAt(what == 3 ? next++ : some, s, x, y);
                if (d.ok) l = d.to[0], change = what == 3;
            } else if (what == 5) {
                l.cycle(s);
            } else if (what == 6) {
                const auto h = l.handles(s);
                if (!h.empty()) {
                    Handle g = h[size_t(pick(int(h.size())))];
                    for (int k = 0; k < 4; ++k) g = l.drag(g, s, s.area.x + pick(s.area.w), s.area.y + pick(s.area.h));
                }
            } else if (what == 7 && pick(4) == 0) {
                const auto &n = sizes[pick(8)];
                s.area = screen(n[0], n[1]).area;
                change = -int(l.refit(s).size());
            }
            CHECK(l.count() == before + change);
            CHECK(l.count() <= std::max(1, s.limit()));
            CHECK(sound(l, s));
            if (failures) std::fprintf(stderr, "round %d step %d action %d: %s\n", round, step, what, l.text(s).c_str());
        }
    }
    std::printf("%s, %ld random steps\n", failures ? "FAILED" : "ok", steps);
    return failures ? 1 : 0;
}
