// The coastline wallpaper's geometry: the shore as a 90-degree random walk on a cell grid, the
// sand and the water's depth bands as dilations of it, a road that keeps inland of the shore,
// two buildings beside the road with short drives, lamps along it and clustered trees. All of
// it is deterministic for a seed and a size.
#include "wallpaper/coast.hpp"
#include "wallpaper/camera.hpp"

#include <algorithm>
#include <cmath>

namespace sw::wallpaper {
namespace {

// splitmix64: small, fast and the same on every machine.
struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    float uni() { return float(next() >> 40) / float(1ull << 24); }             // [0, 1)
    float range(float a, float b) { return a + (b - a) * uni(); }
    int irange(int a, int b) { return a + int(next() % uint64_t(b - a + 1)); }  // [a, b]
    bool chance(float p) { return uni() < p; }
};

Grid makeGrid(int cols, int rows) {
    Grid g;
    g.cols = cols;
    g.rows = rows;
    g.v.assign(size_t(cols) * rows, 0);
    return g;
}

// Rectangular dilation: a cell is set when any cell within rx columns and ry rows is.
// A rectangle keeps every edge at 90 degrees.
Grid dilate(const Grid &g, int rx, int ry) {
    Grid h = makeGrid(g.cols, g.rows);
    Grid out = makeGrid(g.cols, g.rows);
    for (int y = 0; y < g.rows; ++y)
        for (int x = 0; x < g.cols; ++x) {
            bool on = false;
            for (int k = -rx; k <= rx && !on; ++k) on = g.at(x + k, y);
            h.set(x, y, on);
        }
    for (int y = 0; y < g.rows; ++y)
        for (int x = 0; x < g.cols; ++x) {
            bool on = false;
            for (int k = -ry; k <= ry && !on; ++k) on = h.at(x, y + k);
            out.set(x, y, on);
        }
    return out;
}

// Erosion; cells past the grid's edge count as set, so shapes running off the grid stay open.
Grid erode(const Grid &g, int rx, int ry) {
    Grid out = makeGrid(g.cols, g.rows);
    auto atOpen = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= g.cols || y >= g.rows) return true;
        return g.at(x, y);
    };
    for (int y = 0; y < g.rows; ++y)
        for (int x = 0; x < g.cols; ++x) {
            bool on = true;
            for (int dy = -ry; dy <= ry && on; ++dy)
                for (int dx = -rx; dx <= rx && on; ++dx) on = atOpen(x + dx, y + dy);
            out.set(x, y, on);
        }
    return out;
}

// Drops single-cell notches and spikes a dilation by rows and columns can leave, which would
// round into pinched blobs.
void tidy(Grid &g) {
    for (int pass = 0; pass < 2; ++pass)
        for (int y = 0; y < g.rows; ++y)
            for (int x = 0; x < g.cols; ++x) {
                const int n = g.at(x - 1, y) + g.at(x + 1, y) + g.at(x, y - 1) + g.at(x, y + 1);
                if (!g.at(x, y) && n >= 3) g.set(x, y, true);
                else if (g.at(x, y) && n <= 1) g.set(x, y, false);
            }
}

// Inside a convex polygon (either winding).
bool inside(const std::vector<std::pair<float, float>> &poly, float x, float y) {
    int pos = 0, neg = 0;
    for (size_t i = 0; i < poly.size(); ++i) {
        const auto [ax, ay] = poly[i];
        const auto [bx, by] = poly[(i + 1) % poly.size()];
        const float c = (bx - ax) * (y - ay) - (by - ay) * (x - ax);
        (c >= 0 ? pos : neg)++;
    }
    return pos == 0 || neg == 0;
}

}  // namespace

Scene generate(const Params &p) {
    Scene sc;
    sc.gen = p;
    Rng rng(p.seed);

    const float W = float(std::max(p.width, 64)), H = float(std::max(p.height, 64));
    const float c = p.cell > 0 ? p.cell : std::max(12.f, std::min(W, H) / 26.f);
    sc.cell = c;

    // The ground in view: the screen corners cast onto the ground, pushed out by a margin so
    // things standing just off screen (and their shadows) still exist. The camera aims at the
    // world origin, where one world pixel is one screen pixel.
    const detail::View view = detail::makeView(p);
    {
        float mx = 0, my = 0;
        std::vector<std::pair<float, float>> q;
        for (const auto [sx, sy] : {std::pair{0.f, 0.f}, {W, 0.f}, {W, H}, {0.f, H}}) {
            float x = 0, y = 0;
            view.hit(sx, sy, 0.f, x, y);
            q.push_back({x, y});
            mx += x * 0.25f, my += y * 0.25f;
        }
        for (auto &[x, y] : q) {
            const float dx = x - mx, dy = y - my, l = std::max(1.f, std::hypot(dx, dy));
            x += dx / l * c * 5.f, y += dy / l * c * 5.f;
        }
        sc.view = q;
    }
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (const auto [x, y] : sc.view) minX = std::min(minX, x), minY = std::min(minY, y), maxX = std::max(maxX, x), maxY = std::max(maxY, y);
    sc.originX = std::floor(minX / c) * c - c;
    sc.originY = std::floor(minY / c) * c - c;
    const int cols = int(std::ceil((maxX - sc.originX) / c)) + 2;
    const int rows = int(std::ceil((maxY - sc.originY) / c)) + 2;
    auto colOf = [&](float wx) { return std::clamp(int(std::floor((wx - sc.originX) / c)), 0, cols - 1); };
    auto inView = [&](float wx, float wy) { return inside(sc.view, wx, wy); };
    float viewArea = 0;
    for (size_t i = 0; i < sc.view.size(); ++i) {
        const auto [ax, ay] = sc.view[i];
        const auto [bx, by] = sc.view[(i + 1) % sc.view.size()];
        viewArea += (ax * by - bx * ay) * 0.5f;
    }
    const float areaRatio = std::clamp(std::abs(viewArea) / (W * H), 1.f, 4.f);

    // 1. The shore: how many rows of land each column has, walked in 90-degree steps toward a
    // gentle target curve through the view's centre (a diagonal trend and a slow wave), with
    // the odd jetty or inlet.
    std::vector<int> shore(cols);
    {
        const float base = rng.range(-0.08f, 0.06f) * H;
        const float trend = rng.range(-0.2f, 0.2f);
        const float wavePhase = rng.range(0.f, 6.283f), waveAmp = rng.range(0.04f, 0.10f) * H;
        const float wavePeriod = W / rng.range(0.8f, 1.8f);
        auto target = [&](int x) {
            const float wx = sc.originX + (x + 0.5f) * c;
            const float wy = base + trend * wx + waveAmp * std::sin(wavePhase + wx / wavePeriod * 6.283f);
            return (wy - sc.originY) / c;
        };
        const int lo = 2, hi = rows - 3;
        int cur = int(std::lround(target(0)));
        int x = 0;
        while (x < cols) {
            if (rng.chance(0.10f) && x > 2) {  // a jetty out into the water, or an inlet
                const int jut = rng.chance(0.7f) ? rng.irange(2, 3) : -rng.irange(2, 3);
                const int len = rng.irange(2, 3);
                for (int k = 0; k < len && x < cols; ++k) shore[x++] = std::clamp(cur + jut, lo, hi);
                continue;
            }
            const int run = rng.irange(2, 6);
            for (int k = 0; k < run && x < cols; ++k) shore[x++] = cur;
            int step = int(std::lround((target(x) - cur) * 0.6f + rng.range(-1.6f, 1.6f)));
            step = std::clamp(step, -2, 2);
            if (step == 0) step = rng.chance(0.5f) ? 1 : -1;
            cur = std::clamp(cur + step, lo, hi);
        }
    }
    Grid land = makeGrid(cols, rows);
    for (int x = 0; x < cols; ++x)
        for (int y = 0; y < shore[x]; ++y) land.set(x, y, true);

    // 2. The levels. Grass is the land; the sand a 1-cell beach, 2 cells along some stretches.
    sc.grass = land;
    {
        Grid wide = dilate(land, 1, 2);
        Grid narrow = dilate(land, 1, 1);
        Grid stretch = makeGrid(cols, rows);
        for (int x = 0; x < cols;) {
            const int len = rng.irange(3, 9);
            const bool on = rng.chance(0.45f);
            for (int k = 0; k < len && x < cols; ++k, ++x)
                for (int y = 0; y < rows; ++y) stretch.set(x, y, on);
        }
        sc.sand = narrow;
        for (size_t i = 0; i < wide.v.size(); ++i)
            if (wide.v[i] && stretch.v[i]) sc.sand.v[i] = 1;
        tidy(sc.sand);
    }
    // The water's depth bands: each a wider dilation of the last, so they read as contours.
    {
        Grid prev = sc.sand;
        const int bands = 4;
        for (int b = 0; b < bands; ++b) {
            Grid next = dilate(prev, rng.irange(1, 3), b == 0 ? 1 : rng.irange(1, 2));
            tidy(next);
            sc.depth.push_back(next);
            prev = next;
        }
    }

    // 3. The road: a centre line some cells inland of the shore, stepping only at 90 degrees,
    // and never closer than two cells to the beach.
    std::vector<int> roadRow(cols);
    {
        const int inland = rng.irange(3, 4);
        auto limit = [&](int x) {
            int m = rows;
            for (int k = -1; k <= 1; ++k) m = std::min(m, shore[std::clamp(x + k, 0, cols - 1)]);
            return m - 2;
        };
        auto target = [&](int x) {
            int m = rows;
            for (int k = -3; k <= 3; ++k) m = std::min(m, shore[std::clamp(x + k, 0, cols - 1)]);
            return std::max(3, m - inland);
        };
        int cur = target(0), run = 0;
        for (int x = 0; x < cols; ++x) {
            const int lim = std::max(2, limit(x));
            const int t = target(x);
            if (cur > lim) cur = lim, run = 0;
            else if (run >= 4 && std::abs(t - cur) >= 2) cur = std::min(lim, cur + std::clamp(t - cur, -2, 2)), run = 0;
            roadRow[x] = std::max(2, cur);
            ++run;
        }
        sc.road.push_back({-1, roadRow[0]});
        for (int x = 1; x < cols; ++x)
            if (roadRow[x] != roadRow[x - 1]) {
                sc.road.push_back({x, roadRow[x - 1]});
                sc.road.push_back({x, roadRow[x]});
            }
        sc.road.push_back({cols, roadRow[cols - 1]});
    }

    // Cells kept free of trees: the road (with a cell either side, and its vertical jogs),
    // and later the buildings and lamps.
    Grid blocked = makeGrid(cols, rows);
    for (int x = 0; x < cols; ++x)
        for (int dy = -1; dy <= 1; ++dy) blocked.set(x, roadRow[x] + dy, true);
    for (size_t i = 1; i < sc.road.size(); ++i) {
        const auto [ax, ay] = sc.road[i - 1];
        const auto [bx, by] = sc.road[i];
        if (ax != bx) continue;
        for (int y = std::min(ay, by) - 1; y <= std::max(ay, by) + 1; ++y)
            for (int dx = -1; dx <= 1; ++dx) blocked.set(ax + dx, y, true);
    }

    auto cellX = [&](float x) { return sc.originX + x * c; };
    auto cellY = [&](float y) { return sc.originY + y * c; };

    // 4. Two buildings beside the road, inland when there is room, with a drive down to it.
    for (int b = 0; b < 2; ++b) {
        const float u = b == 0 ? rng.range(-0.30f, -0.12f) : rng.range(0.08f, 0.26f);
        int bx = colOf(u * W);
        const int bw = rng.irange(2, 3), bd = 2;
        int rr = roadRow[std::clamp(bx + bw / 2, 0, cols - 1)];
        for (int k = 0; k < bw; ++k) rr = std::min(rr, roadRow[std::clamp(bx + k, 0, cols - 1)]);
        int top;
        bool inlandSide = rr - 2 - bd >= 3;  // keep it off the screen's top edge
        if (inlandSide) top = rr - 2 - bd + 1;
        else {
            int sh = rows;
            for (int k = 0; k < bw; ++k) sh = std::min(sh, shore[std::clamp(bx + k, 0, cols - 1)]);
            top = rr + 2;
            if (top + bd > sh - 1) top = rr - 2 - bd + 1;  // no room either side: inland anyway
            inlandSide = top < rr;
        }
        Building bl;
        bl.x = cellX(float(bx)) + c * 0.1f;
        bl.y = cellY(float(top)) + c * 0.1f;
        bl.w = bw * c - c * 0.2f;
        bl.d = bd * c - c * 0.2f;
        bl.h = c * rng.range(1.5f, 2.4f);
        bl.floors = std::max(2, int(bl.h / (c * 0.5f)));
        bl.lights = rng.next();
        sc.buildings.push_back(bl);
        for (int y = top - 1; y <= top + bd; ++y)
            for (int x = bx - 1; x <= bx + bw; ++x) blocked.set(x, y, true);
        const int dcol = bx + bw / 2;
        if (inlandSide) sc.spurs.push_back({{dcol, top + bd - 1}, {dcol, rr}});
        else sc.spurs.push_back({{dcol, rr}, {dcol, top}});
        for (int y = std::min(top, rr); y <= std::max(top + bd, rr); ++y) blocked.set(dcol, y, true);
    }

    // 5. Lamps along the shore side of the road, evenly spaced, off the jogs and drives.
    {
        const int spacing = rng.irange(4, 5);
        for (int x = 1 + rng.irange(0, spacing - 1); x < cols - 1; x += spacing) {
            if (roadRow[x] != roadRow[x - 1] || roadRow[x] != roadRow[x + 1]) {
                ++x;  // a jog: nudge along
                if (x >= cols - 1 || roadRow[x] != roadRow[x - 1] || roadRow[x] != roadRow[x + 1]) continue;
            }
            bool nearDrive = false;
            for (const auto &s : sc.spurs) nearDrive |= std::abs(s.front().first - x) <= 1;
            if (nearDrive) continue;
            Lamp l;
            l.x = cellX(x + 0.5f);
            l.y = cellY(roadRow[x] + 0.5f) + c * 0.62f;
            if (!inView(l.x, l.y)) continue;
            l.h = c * 0.95f;
            sc.lamps.push_back(l);
            blocked.set(x, roadRow[x] + 1, true);
        }
    }

    // 6. Meadows: a few lighter grass patches, each a union of rectangles, kept inside the grass.
    {
        const Grid inner = erode(sc.grass, 1, 1);
        const int n = int(rng.irange(3, 6) * areaRatio);
        for (int i = 0; i < n; ++i) {
            Grid m = makeGrid(cols, rows);
            int cx = 0, cy = 0;
            for (int tries = 0; tries < 30; ++tries) {  // somewhere on the land in view
                cx = rng.irange(0, cols - 1);
                cy = rng.irange(0, std::max(1, shore[cx] - 2));
                if (inView(cellX(cx + 0.5f), cellY(cy + 0.5f))) break;
            }
            const int parts = rng.irange(2, 4);
            for (int k = 0; k < parts; ++k) {
                const int x0 = cx + rng.irange(-3, 3), y0 = cy + rng.irange(-2, 2);
                const int w = rng.irange(2, 6), h = rng.irange(2, 4);
                for (int y = y0; y < y0 + h; ++y)
                    for (int x = x0; x < x0 + w; ++x) m.set(x, y, true);
            }
            for (size_t j = 0; j < m.v.size(); ++j) m.v[j] = m.v[j] && inner.v[j];
            tidy(m);
            sc.meadows.push_back(m);
        }
    }

    // 7. Trees: clustered groves plus a denser band near the shore, three size classes,
    // never overlapping much.
    {
        struct Cl { float x, y, s; };
        std::vector<Cl> clusters;
        const int nc = int(rng.irange(6, 10) * areaRatio);
        for (int i = 0; i < nc; ++i) {
            float x = 0, y = 0;
            for (int tries = 0; tries < 30; ++tries) {
                x = float(rng.irange(0, cols - 1));
                y = rng.range(0.f, float(shore[int(x)]));
                if (inView(cellX(x + 0.5f), cellY(y + 0.5f))) break;
            }
            clusters.push_back({x, y, rng.range(2.f, 4.5f)});
        }
        // Trees by cell, so the overlap test only looks at neighbours.
        std::vector<std::vector<uint32_t>> bucket(size_t(cols) * rows);
        for (int y = 0; y < rows; ++y)
            for (int x = 0; x < cols; ++x) {
                if (!sc.grass.at(x, y) || blocked.at(x, y)) continue;
                if (!inView(cellX(x + 0.5f), cellY(y + 0.5f))) continue;
                float pr = 0.06f;
                for (const auto &cl : clusters) {
                    const float dx = x - cl.x, dy = y - cl.y;
                    pr += 0.75f * std::exp(-(dx * dx + dy * dy) / (cl.s * cl.s));
                }
                if (shore[x] - y <= 2) pr += 0.25f;
                if (!rng.chance(std::min(pr, 0.85f))) continue;
                const int cls = rng.chance(0.25f) ? 2 : rng.chance(0.5f) ? 1 : 0;
                const float r = c * (cls == 0 ? 0.32f : cls == 1 ? 0.45f : 0.62f) * rng.range(0.9f, 1.1f);
                Tree t;
                t.x = cellX(x + 0.5f) + rng.range(-0.3f, 0.3f) * c;
                t.y = cellY(y + 0.5f) + rng.range(-0.3f, 0.3f) * c;
                t.r = r;
                t.h = r * rng.range(2.2f, 3.0f);
                t.layers = rng.irange(4, 6);
                t.tone = rng.irange(0, 2);
                // The whole crown stands over grass, never over the sand or the water.
                bool clear = true;
                for (const float a : {0.f, 1.5708f, 3.1416f, 4.7124f}) {
                    const float wx = t.x + std::cos(a) * r * 0.85f, wy = t.y + std::sin(a) * r * 0.85f;
                    if (!sc.grass.at(int(std::floor((wx - sc.originX) / c)), int(std::floor((wy - sc.originY) / c)))) {
                        clear = false;
                        break;
                    }
                }
                for (int by = y - 2; by <= y + 2 && clear; ++by)
                    for (int bx = x - 2; bx <= x + 2 && clear; ++bx) {
                        if (bx < 0 || by < 0 || bx >= cols || by >= rows) continue;
                        for (const uint32_t k : bucket[size_t(by) * cols + bx]) {
                            const Tree &o = sc.trees[k];
                            const float dx = o.x - t.x, dy = o.y - t.y;
                            if (dx * dx + dy * dy < (o.r + t.r) * (o.r + t.r) * 0.55f) { clear = false; break; }
                        }
                    }
                if (clear) {
                    bucket[size_t(y) * cols + x].push_back(uint32_t(sc.trees.size()));
                    sc.trees.push_back(t);
                }
            }
    }
    return sc;
}

}  // namespace sw::wallpaper
