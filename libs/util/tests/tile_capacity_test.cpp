// util/tile_capacity.hpp and the tiles it limits (plugin/stillwater/roles/tile_tree.hpp): capacities,
// room, the way back into a tile, drops, the stash and the dwindle tree's before it. The model
// itself: tools/dwindle-lab/lanes_test.cpp (lanes_test here too).
#include "tile_tree.hpp"
#include "util/tile_capacity.hpp"

#include <cstdio>
#include <sstream>

using namespace stillwater;
using iface::TileTree;
using tiling::Lanes;

static int failures = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++failures;                                                  \
        }                                                                \
    } while (0)

static void cap(int w, int h, int cols, int rows) {
    auto c = tiles::capacity(w, h, 10);
    if (c.cols != cols || c.rows != rows) std::fprintf(stderr, "%dx%d: %dx%d, wanted %dx%d\n", w, h, c.cols, c.rows, cols, rows);
    CHECK(c.cols == cols && c.rows == rows);
}
static tiling::Space space(ms_rect area, int chosen = 0) {
    tiling::Space s;
    s.area = area;
    s.rules.least = {tiles::kFitW - s.gap, tiles::kFitH - s.gap};
    s.rules.limit = tiles::limit(tiles::capacity(area.w, area.h, s.gap), chosen);
    return s;
}
static TileTree tree(const tiling::Space &s, int n) {
    TileTree t;
    t.setSpace(s);
    for (int i = 1; i <= n; ++i) t.addWindow(uint64_t(i));
    return t;
}

int main() {
    cap(1910, 1020, 3, 2);   // 1920x1080 @1 with a bar
    cap(1526, 854, 2, 2);    // 1920x1080 @1.25
    cap(1356, 758, 2, 1);    // 1366x768
    cap(2550, 1380, 4, 3);   // 2560x1440 @1
    cap(1216, 790, 2, 1);    // 1280x800 less a dock
    cap(3830, 2150, 4, 4);   // 4K @1: capped at 16
    cap(1070, 1910, 1, 4);   // portrait
    CHECK(tiles::limit(tiles::capacity(1910, 1020, 10), 0) == 6);
    CHECK(tiles::limit(tiles::capacity(1910, 1020, 10), 2) == 2);
    CHECK(tiles::limit(tiles::capacity(1910, 1020, 10), 12) == 6);

    const auto fhd = space({5, 5, 1910, 1020});
    {   // Full HD: halves, quarters, the third column; six, no seventh.
        auto t = tree(fhd, 6);
        CHECK(t.text() == "|1,4|2,3|5,6|");
        CHECK(!t.hasRoom(7) && t.fits());
        CHECK(tree(fhd, 5).hasRoom(6));
        auto four = tree(space({5, 5, 1910, 1020}, 4), 4);
        CHECK(four.count() == 4 && !four.hasRoom(5));
        // A smaller limit: the newest go, and only those.
        t.setSpace(space({5, 5, 1910, 1020}, 4));
        CHECK(!t.fits());
        CHECK((t.refit() == std::vector<uint64_t>{6, 5}) && t.count() == 4 && t.fits());
        // One forced in stays, over the limit.
        four.addWindow(5);
        CHECK(four.contains(5) && !four.fits());
    }
    {   // A window's own smallest size: none beside it that would squeeze it; larger than the screen, alone.
        auto s = fhd;
        s.own[2] = {1400, 600};
        auto t = tree(s, 1);
        CHECK(!t.hasRoom(2) || (t.addWindow(2), t.fits()));
        s.own[2] = {5000, 5000};
        t = tree(s, 0);
        t.addWindow(2);
        CHECK(t.fits() && !t.hasRoom(3));
        // It grows while there: the others make room or go.
        t = tree(fhd, 4);
        s.own[2] = {1000, 422};
        t.setSpace(s);
        t.refit();
        CHECK(t.fits() && t.contains(2));
    }
    {   // Out and back into the very tile, dividers and all; not once anything has changed.
        auto t = tree(fhd, 3);
        t.drag(t.lanes().handles(fhd).back(), 700, 500);
        const auto was = t.lanes();
        std::vector<Lanes> before;
        t.remove(2, &before);
        const uint64_t gen = t.generation();
        t.remove(2);  // not here: nothing changes
        CHECK(t.generation() == gen && before.size() == 1);
        CHECK(t.take(2, before[0]) && t.lanes() == was);
        t.remove(2, &before);
        t.addWindow(9);
        CHECK(!t.take(2, before[0]) && t.count() == 3);
    }
    {   // A drop commits what it showed, in its own workspace and in another.
        auto t = tree(fhd, 3);
        const auto d = t.lanes().dropAt(3, fhd, 1905, 400);
        CHECK(d.ok && t.take(3, d.to[0]) && t.text() == "|1|2|3|");
        const auto e = t.lanes().dropAt(8, fhd, 300, 1000);
        CHECK(e.ok && t.take(8, e.to[0]) && t.contains(8) && t.fits());
    }
    {   // The stash.
        auto t = tree(fhd, 5);
        t.drag(t.lanes().handles(fhd)[0], 400, 400);
        std::stringstream ss;
        t.save(ss);
        TileTree u;
        u.setSpace(fhd);
        CHECK(u.load(ss) && u.generation() == t.generation() && u.windows() == t.windows());
        const auto a = t.lanes().layout(fhd), b = u.lanes().layout(fhd);
        for (size_t i = 0; i < a.size() && i < b.size(); ++i)
            CHECK(std::abs(a[i].second.x - b[i].second.x) <= 1 && std::abs(a[i].second.h - b[i].second.h) <= 1);
        // From the dwindle tree: a 2x2 with its ratios, one turned round, three columns, halves of halves.
        auto old = [&](const char *text) {
            std::stringstream in(text);
            TileTree o;
            o.setSpace(fhd);
            return o.load(in) ? o.text() : std::string("no");
        };
        CHECK(old(" G 3 S 0.5 L 1 S 0.5 L 2 L 3") == "|1|2,3|");
        CHECK(old(" G 9 S 0.6 S 0.4 L 1 L 4 S 0.5 L 2 L 3") == "|1,4|2,3|");
        CHECK(old(" G 9 T S 0.5 S 0.5 L 1 L 2 S 0.5 L 3 L 4") == "=1,2=3,4=");
        CHECK(old(" G 2 S 0.333 L 1 P 0.5 L 2 L 3") == "|1|2|3|");
        CHECK(old(" G 2 S 0.5 L 1 S 0.5 Q 0.5 L 2 L 4 L 3") == "|1|2,4,3|");
        CHECK(old(" G 2 L 7") == "|7|" && old("") == "no" && old(" G 2 S 0.5 L 7") == "no" && old(" N 0 1 1 1 5") == "no");
    }
    if (failures) std::fprintf(stderr, "%d failures\n", failures);
    else std::puts("tile_capacity: ok");
    return failures ? 1 : 0;
}
