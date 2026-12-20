// util/tile_capacity.hpp and the dwindle tree it shapes
// (plugin/stillwater/roles/dwindle.hpp): capacities, columns first, rows
// after, balanced splits, the stash, handles for deep trees.
#include "util/tile_capacity.hpp"
#include "dwindle.hpp"

#include <cstdio>
#include <sstream>

using namespace stillwater;
using iface::Dwindle;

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

static Dwindle tree(int prim, int sec, int n) {
    Dwindle d;
    d.setGrid({prim, sec, tiles::kFloorW, tiles::kFloorH});
    for (int i = 1; i <= n; ++i) d.addWindow(i);
    return d;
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

    const ms_rect area{0, 0, 1910, 1020};
    // 3x2, landscape: three columns of a third, then rows.
    {
        auto d = tree(3, 2, 3);
        auto r = d.layout(area, 10, true);
        CHECK(r.size() == 3);
        for (auto &[id, b] : r) CHECK(b.h == 1020 && std::abs(b.w - 630) <= 4);
        d.addWindow(4);
        d.addWindow(5);
        d.addWindow(6);
        r = d.layout(area, 10, true);
        CHECK(r.size() == 6);
        for (auto &[id, b] : r) CHECK(std::abs(b.w - 630) <= 4 && b.h == 505);
        // Deep: one handle per split, each drags.
        auto hs = d.handles(area, 10, true);
        CHECK(hs.size() == 5);
        for (auto &h : hs) CHECK(h.kind == iface::SplitHandle::Kind::Node);
        d.dragHandle(hs[0].kind, hs[0].index, area, 10, true, 0, 500);
        r = d.layout(area, 10, true);
        CHECK(r[0].second.w >= tiles::kFloorW);
        // The stash keeps each split's axis.
        std::stringstream ss;
        d.save(ss);
        Dwindle e;
        CHECK(e.load(ss));
        auto le = e.layout(area, 10, true), ld = d.layout(area, 10, true);
        CHECK(le.size() == ld.size());
        for (size_t i = 0; i < le.size() && i < ld.size(); ++i)
            CHECK(le[i].first == ld[i].first && le[i].second.x == ld[i].second.x && le[i].second.y == ld[i].second.y &&
                  le[i].second.w == ld[i].second.w && le[i].second.h == ld[i].second.h);
        // Out and in again: still a 3x2 by rows.
        d.remove(2);
        d.addWindow(2);
        r = d.layout(area, 10, true);
        for (auto &[id, b] : r) CHECK(b.h == 505);
    }
    // 2x2: as dwindle always went (halves, then the second half, then the first).
    {
        auto d = tree(2, 2, 3);
        auto r = d.layout(area, 10, true);
        CHECK(r[0].second.h == 1020 && r[1].second.h == 505 && r[2].second.h == 505);
        std::stringstream ss;
        d.save(ss);
        CHECK(ss.str().find('Q') == std::string::npos && ss.str().find('P') == std::string::npos);
        d.addWindow(4);
        CHECK(d.handles(area, 10, true).size() >= 3);  // the 2x2's own handles
        CHECK(d.handles(area, 10, true)[0].kind != iface::SplitHandle::Kind::Node);
    }
    // Old stashes ("S" by depth) still load.
    {
        std::stringstream ss(" G 3 S 0.5 L 1 S 0.5 L 2 L 3");
        Dwindle d;
        CHECK(d.load(ss));
        CHECK(d.layout(area, 10, true).size() == 3);
    }
    // Portrait 1x3: stacked.
    {
        const ms_rect tall{0, 0, 1070, 1910};
        auto d = tree(3, 1, 3);
        for (auto &[id, b] : d.layout(tall, 10, false)) CHECK(b.w == 1070 && std::abs(b.h - 630) <= 4);
    }
    if (failures) std::fprintf(stderr, "%d failures\n", failures);
    else std::puts("tile_capacity: ok");
    return failures ? 1 : 0;
}
