// Lanes: how a workspace tiles its windows. No dependency but ms_rect: tools/dwindle-lab plays with
// this very file on a scale model of any screen (its lanes_test is the model's test), and the
// interface layer holds one per workspace and extra monitor (roles/tile_tree.hpp).
//
// A workspace is a row of lanes, each a stack of tiles: columns on a landscape screen, rows on a
// portrait one (`flipped`: the other way round, by hand). Everything a 2x2 tree could show is in
// it, and any arrangement is one step from any other: a tile moves between lanes or into a lane of
// its own.
//
// Sizes are enforced in one place. Every tile has a smallest size (Rules, or its window's own if
// larger: Space::own); fits() says whether an arrangement can honour them all, and nothing that
// doesn't fit is ever made: place(), dropAt(), arrangements() and refit() all ask it, and a divider
// stops at it. layout() hands out the room by weight, never below a smallest size.
//
// Where a new window goes (place): a lane of its own, or under the tiles of the shortest lane:
//   Comfortable  whichever leaves the smallest tile closest to the comfortable size, a lane on a tie
//                (Full HD: halves, quarters, then the third column; an ultrawide: four columns first)
//   Halves       two lanes, stacked full, then the lanes left
//   Most         as many lanes as fit, then stacked (what the dwindle tree before this did)
// The session uses Comfortable.
#pragma once

#include "stillwater/plugin.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <istream>
#include <map>
#include <ostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace stillwater::tiling {

struct Size {
    int w = 0, h = 0;
};
enum class Fill { Comfortable, Halves, Most };
enum class Side { Left, Right, Top, Bottom };

struct Rules {
    Size least{566, 422};      // no tile is smaller (tile_capacity.hpp's 576x432 cell, less the gap)
    Size comfortable{800, 600};
    Fill fill = Fill::Comfortable;
    int limit = 16;            // windows on a workspace
};

struct Space {
    ms_rect area{};
    int gap = 10;
    Rules rules;
    std::map<uint64_t, Size> own;  // windows' own smallest sizes, where they have one

    bool landscape() const { return area.w >= area.h; }
    Size least(uint64_t id) const {
        Size s = rules.least;
        if (auto it = own.find(id); it != own.end()) s = {std::max(s.w, it->second.w), std::max(s.h, it->second.h)};
        return {std::min(s.w, std::max(1, area.w)), std::min(s.h, std::max(1, area.h))};  // never more than there is
    }
    // Pieces of at least `each` px in `total`.
    int pieces(int total, int each) const { return std::max(1, (total + gap) / std::max(1, each + gap)); }
    int most = 16;  // tiles at all
    int capacity() const { return std::min(most, pieces(area.w, rules.least.w) * pieces(area.h, rules.least.h)); }
    int limit() const { return std::clamp(rules.limit, 1, capacity()); }
};

struct Handle {
    enum Kind {
        Line,     // between lanes `lane` and `lane` + 1, end to end
        Tile,     // between tiles `tile` and `tile` + 1 of lane `lane`
        Cross,    // where those two meet on lined-up tiles: moves both ways
        Segment,  // the part of a line beside tile `tile`, in a full grid: pulled away it turns the
                  // grid round, so each row (column) gets a divider of its own
    };
    Kind kind = Line;
    int lane = 0, tile = 0;
    ms_rect hit{}, pill{};
    bool movesX = true;  // Cross: both
    bool same(const Handle &o) const { return kind == o.kind && lane == o.lane && tile == o.tile; }
};

using Box4 = std::array<int, 4>;

class Lanes {
public:
    struct Tile {
        uint64_t id = 0;
        double weight = 1;
        bool operator==(const Tile &) const = default;
    };
    struct Lane {
        std::vector<Tile> tiles;
        double weight = 1;
        bool operator==(const Lane &) const = default;
    };
    bool operator==(const Lanes &) const = default;
    static constexpr int kSnapPx = 24, kJunctionPx = 36;

    const std::vector<Lane> &lanes() const { return lanes_; }
    bool flipped() const { return flipped_; }
    bool empty() const { return lanes_.empty(); }
    int count() const {
        int n = 0;
        for (auto &l : lanes_) n += int(l.tiles.size());
        return n;
    }
    bool contains(uint64_t id) const { return at(id).first >= 0; }
    std::vector<uint64_t> windows() const {  // lane by lane
        std::vector<uint64_t> out;
        for (auto &l : lanes_)
            for (auto &t : l.tiles) out.push_back(t.id);
        return out;
    }

    // ---------- sizes ----------
    // Every tile can have its smallest size (one alone always "fits": it has all there is).
    bool fits(const Space &s) const {
        if (count() <= 1) return true;
        int across = -s.gap;
        for (auto &l : lanes_) {
            int along = -s.gap;
            for (auto &t : l.tiles) along += leastAlong(s, t.id) + s.gap;
            if (along > alongLen(s)) return false;
            across += laneLeast(s, l) + s.gap;
        }
        return across <= acrossLen(s);
    }

    std::vector<std::pair<uint64_t, ms_rect>> layout(const Space &s) const {
        std::vector<std::pair<uint64_t, ms_rect>> out;
        const auto L = laneSizes(s);
        int a = 0;
        for (size_t i = 0; i < lanes_.size(); ++i) {
            const auto T = tileSizes(s, i);
            int b = 0;
            for (size_t j = 0; j < T.size(); ++j) {
                out.emplace_back(lanes_[i].tiles[j].id, box(s, a, L[i], b, T[j]));
                b += T[j] + s.gap;
            }
            a += L[i] + s.gap;
        }
        return out;
    }

    // ---------- windows in and out ----------
    // A new window, where the fill says; the others keep their lanes unless only another
    // arrangement has the room. False, unchanged: full.
    bool place(uint64_t id, const Space &s) {
        if (contains(id)) return true;
        const int n = count() + 1;
        if (n > 1 && n > s.limit()) return false;
        if (n == 1) {
            flipped_ = false;
            lanes_ = {{{{id, 1}}, 1}};
            return true;
        }
        const bool x = sideBySide(s);
        const int most = s.pieces(acrossLen(s), x ? s.rules.least.w : s.rules.least.h);
        const int perLane = s.pieces(alongLen(s), x ? s.rules.least.h : s.rules.least.w);
        const int want = std::max(s.rules.fill == Fill::Most ? most : std::min(2, most), (n + perLane - 1) / perLane);
        std::vector<size_t> order(lanes_.size());  // shortest first, the later on a tie
        for (size_t i = 0; i < order.size(); ++i) order[i] = order.size() - 1 - i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return lanes_[a].tiles.size() < lanes_[b].tiles.size(); });
        std::vector<int> tries;  // a lane to stack in, or -1: a new lane
        for (size_t i : order) tries.push_back(int(i));
        tries.insert(int(lanes_.size()) < want ? tries.begin() : tries.end(), -1);
        auto with = [&](int i) {
            Lanes t = *this;
            if (i < 0) t.newLane(t.lanes_.size(), id);
            else t.newTile(size_t(i), t.lanes_[size_t(i)].tiles.size(), id);
            return t;
        };
        if (s.rules.fill == Fill::Comfortable) {
            std::vector<std::pair<int, double>> by;
            std::erase(tries, -1);
            tries.insert(tries.begin(), -1);
            for (int i : tries) by.push_back({i, with(i).evened().comfort(s)});
            std::stable_sort(by.begin(), by.end(), [](auto &a, auto &b) { return a.second > b.second; });
            for (size_t i = 0; i < by.size(); ++i) tries[i] = by[i].first;
        }
        for (int i : tries)
            if (Lanes t = with(i); t.fits(s)) {
                *this = std::move(t);
                return true;
            }
        Lanes t = *this;
        t.newLane(t.lanes_.size(), id);
        const auto all = t.arrangements(s);
        if (all.empty()) return false;
        *this = nearest(all, lanes_.size());
        return true;
    }

    // In whatever room there is: a window that has nowhere else to go (over the limit or the sizes,
    // until refit()).
    void force(uint64_t id, const Space &s) {
        if (contains(id) || place(id, s)) return;
        size_t to = 0;
        for (size_t i = 1; i < lanes_.size(); ++i)
            if (lanes_[i].tiles.size() < lanes_[to].tiles.size()) to = i;
        newTile(to, lanes_[to].tiles.size(), id);
    }

    // Its lane closes up. What's left in a single lane stands side by side again (on a portrait
    // screen: stacked).
    void remove(uint64_t id, const Space &s) {
        take(id);
        if (lanes_.size() != 1 || lanes_[0].tiles.size() < 2) return;
        Lanes t;
        for (auto &w : lanes_[0].tiles) t.lanes_.push_back({{{w.id, 1}}, 1});
        if (t.fits(s)) *this = std::move(t);
    }

    // The screen or the rules changed: the same windows another way if this one no longer fits,
    // then without the newest (the highest id) until one does. Returns those taken out.
    std::vector<uint64_t> refit(const Space &s) {
        std::vector<uint64_t> out;
        while (count() > 1 && (count() > s.limit() || !fits(s))) {
            if (count() <= s.limit())
                if (const auto all = arrangements(s); !all.empty()) {
                    *this = nearest(all, lanes_.size());
                    break;
                }
            const auto w = windows();
            out.push_back(*std::max_element(w.begin(), w.end()));
            remove(out.back(), s);
        }
        return out;
    }

    // ---------- by hand ----------
    struct Drop {
        bool ok = false;
        std::string what;       // what it does, or why it can't
        std::vector<Lanes> to;  // the workspace after it (one, when ok): the preview is the result
    };
    // Window `id`, carried to (x, y): from this workspace, or from another one. A tile's middle: the
    // two trade places (from another workspace: placed as a new window). Its edges: beside it, a
    // lane of its own or in the tile's lane. The screen's edges: a lane along that whole edge.
    Drop dropAt(uint64_t id, const Space &s, double x, double y) const {
        const bool own = contains(id);
        auto refuse = [](std::string why) { return Drop{false, std::move(why), {}}; };
        if (!own && count() + 1 > s.limit() && count() > 0) return refuse("full: " + std::to_string(s.limit()));
        Lanes t = *this;
        t.take(id);
        auto give = [&](const char *what) {
            if (t.fits(s)) return Drop{true, what, {t}};
            return refuse("too small");
        };
        if (t.empty()) {
            if (own) return refuse("stays");
            t.place(id, s);
            return give("whole screen");
        }
        const double ax = (x - s.area.x) / s.area.w, ay = (y - s.area.y) / s.area.h;
        if (ax < 0 || ay < 0 || ax >= 1 || ay >= 1) return refuse("no drop here");
        if (const double e = std::min({ax, 1 - ax, ay, 1 - ay}); e < 0.04) {
            const Side side = nearestSide(ax, ay);
            if (t.edgeLane(id, side, s)) return give("along the edge");
        }
        for (auto &[over, r] : layout(s)) {
            // Half the gap round it is its own: carried across one, the drop goes from tile to tile.
            const double half = s.gap / 2.0, fx = (x - r.x + half) / (r.w + s.gap), fy = (y - r.y + half) / (r.h + s.gap);
            if (fx < 0 || fy < 0 || fx >= 1 || fy >= 1) continue;
            if (over == id) return refuse("stays");
            if (std::min({fx, 1 - fx, fy, 1 - fy}) > 0.28) {
                if (!own) return t.place(id, s) ? give("place here") : refuse("no room");
                t = *this;
                t.swap(id, over);
                return give("swap");
            }
            const Side side = nearestSide(fx, fy);
            const auto [lane, tile] = t.at(over);
            const bool after = side == Side::Right || side == Side::Bottom;
            const bool across = (side == Side::Left || side == Side::Right) == t.sideBySide(s);
            if (across) t.newLane(size_t(lane) + after, id);
            else t.newTile(size_t(lane), size_t(tile) + after, id);
            return give(across ? (t.sideBySide(s) ? "new column" : "new row") : (t.sideBySide(s) ? "in this column" : "in this row"));
        }
        return refuse("no drop here");
    }
    void swap(uint64_t a, uint64_t b) {
        const auto [la, ta] = at(a);
        const auto [lb, tb] = at(b);
        if (la >= 0 && lb >= 0) std::swap(lanes_[size_t(la)].tiles[size_t(ta)].id, lanes_[size_t(lb)].tiles[size_t(tb)].id);
    }

    // The even ways to lay out these windows on this screen, in their order, all of them fitting:
    // every number of lanes, both ways round, what's left over in the last lanes or the first.
    std::vector<Lanes> arrangements(const Space &s) const {
        const auto ids = windows();
        const int n = int(ids.size());
        std::vector<Lanes> out;
        std::vector<std::vector<Box4>> seen;
        for (const bool flip : {false, true})
            for (int c = n; c >= 1; --c)
                for (const bool first : {false, true}) {
                    if (first && n % c == 0) continue;
                    Lanes t;
                    t.flipped_ = flip;
                    int k = 0;
                    for (int i = 0; i < c; ++i) {
                        const int extra = n % c, size = n / c + ((first ? i < extra : i >= c - extra) ? 1 : 0);
                        Lane l;
                        for (int j = 0; j < size; ++j) l.tiles.push_back({ids[size_t(k++)], 1});
                        t.lanes_.push_back(std::move(l));
                    }
                    if (!t.fits(s)) continue;
                    auto shape = t.shape(s);
                    if (std::find(seen.begin(), seen.end(), shape) != seen.end()) continue;
                    seen.push_back(std::move(shape));
                    out.push_back(std::move(t));
                }
        return out;
    }
    // This one with even dividers (to tell which arrangement it is).
    bool sameShape(const Lanes &o, const Space &s) const { return evened().shape(s) == o.evened().shape(s); }
    // The next of arrangements() after this one (one key goes round them all).
    void cycle(const Space &s) {
        const auto all = arrangements(s);
        if (all.empty()) return;
        size_t i = 0;
        while (i < all.size() && !sameShape(all[i], s)) ++i;
        *this = all[i < all.size() ? (i + 1) % all.size() : 0];
    }
    void even() { *this = evened(); }

    // ---------- dividers ----------
    std::vector<Handle> handles(const Space &s) const {
        std::vector<Handle> out, lines;
        const auto L = laneSizes(s);
        const bool x = sideBySide(s), grid = isGrid(s);
        const int g = s.gap;
        auto pill = [&](ms_rect r) {  // in the middle of the gap, 4 px thick, at most 48 long
            const bool tall = r.h > r.w;
            const int len = std::min(48, (tall ? r.h : r.w) / 2);
            return tall ? ms_rect{r.x + r.w / 2 - 2, r.y + (r.h - len) / 2, 4, len} : ms_rect{r.x + (r.w - len) / 2, r.y + r.h / 2 - 2, len, 4};
        };
        int a = 0;
        for (size_t i = 0; i < lanes_.size(); ++i) {
            const auto T = tileSizes(s, i);
            const bool last = i + 1 == lanes_.size();
            const auto N = last ? std::vector<int>{} : tileSizes(s, i + 1);
            const int line = a + L[i];
            int b = 0, from = 0;
            for (size_t j = 0; j < T.size(); ++j) {
                b += T[j];
                const bool end = j + 1 == T.size();
                if (!end) out.push_back({Handle::Tile, int(i), int(j), box(s, a, L[i], b, g), {}, !x});
                if (grid && !last) {
                    const int to = end ? b : b - kJunctionPx;
                    if (to - from > 8) lines.push_back({Handle::Segment, int(i), int(j), box(s, line, g, from, to - from), {}, x});
                    from = b + g + kJunctionPx;
                    if (!end) {
                        Handle c{Handle::Cross, int(i), int(j), box(s, line, g, b - kJunctionPx, g + 2 * kJunctionPx), {}, x};
                        c.pill = box(s, line + g / 2 - 6, 12, b + g / 2 - 6, 12);
                        lines.push_back(c);
                    }
                }
                b += g;
            }
            if (!last && !grid) lines.push_back({Handle::Line, int(i), 0, box(s, line, g, 0, alongLen(s)), {}, x});
            a += L[i] + g;
        }
        out.insert(out.end(), lines.begin(), lines.end());
        for (Handle &h : out)
            if (h.kind != Handle::Cross) h.pill = pill(h.hit);
        return out;
    }
    // The divider follows the pointer, as far as the smallest sizes let it. Returns what it is from
    // here on (a Segment turns into a Tile).
    Handle drag(Handle h, const Space &s, double px, double py) {
        const bool x = sideBySide(s);
        const double p = (x ? px - s.area.x : py - s.area.y) - s.gap / 2.0, q = (x ? py - s.area.y : px - s.area.x) - s.gap / 2.0;
        const size_t i = size_t(h.lane), j = size_t(h.tile);
        if (i >= lanes_.size()) return h;
        if (h.kind == Handle::Line || h.kind == Handle::Cross) dragLine(s, i, p);
        if (h.kind == Handle::Cross)
            for (size_t k = 0; k < lanes_.size(); ++k) dragTile(s, k, j, q);
        if (h.kind == Handle::Tile) {
            double to = q;
            for (const size_t k : {i - 1, i + 1})  // in line with a neighbour's when close
                if (k < lanes_.size())
                    for (int e : ends(tileSizes(s, k), s.gap))
                        if (std::abs(e - q) < kSnapPx) to = e;
            dragTile(s, i, j, to);
        }
        if (h.kind == Handle::Segment) {
            const auto L = laneSizes(s);
            if (std::abs(ends(L, s.gap)[i] - p) < kSnapPx) return h;
            transpose(s);
            h = {Handle::Tile, int(j), int(i), {}, {}, h.movesX};
            dragTile(s, j, i, p);
        }
        return h;
    }

    // "|1|2,3|", "=" for rows; for logs and the stash.
    std::string text(const Space &s) const {
        std::ostringstream o;
        const char bar = sideBySide(s) ? '|' : '=';
        for (auto &l : lanes_) {
            o << bar;
            for (size_t j = 0; j < l.tiles.size(); ++j) o << (j ? "," : "") << l.tiles[j].id;
        }
        o << bar;
        return o.str();
    }

    // For the stash: N flipped lanes, then per lane its weight and tiles (id weight).
    void save(std::ostream &o) const {
        o << " N " << flipped_ << ' ' << lanes_.size();
        for (auto &l : lanes_) {
            o << ' ' << l.weight << ' ' << l.tiles.size();
            for (auto &t : l.tiles) o << ' ' << t.id << ' ' << t.weight;
        }
    }
    bool load(std::istream &in) {  // after the N
        Lanes t;
        size_t n = 0;
        if (!(in >> t.flipped_ >> n) || n > 256) return false;
        for (size_t i = 0; i < n; ++i) {
            Lane l;
            size_t m = 0;
            if (!(in >> l.weight >> m) || m < 1 || m > 256 || !(l.weight > 0)) return false;
            for (size_t j = 0; j < m; ++j) {
                Tile w;
                if (!(in >> w.id >> w.weight) || !(w.weight > 0) || t.contains(w.id)) return false;
                l.tiles.push_back(w);
            }
            t.lanes_.push_back(std::move(l));
        }
        *this = std::move(t);
        return true;
    }
    static Lanes of(std::vector<Lane> lanes, bool flipped) {
        Lanes t;
        t.lanes_ = std::move(lanes), t.flipped_ = flipped && !t.lanes_.empty();
        return t;
    }

private:
    bool sideBySide(const Space &s) const { return s.landscape() != flipped_; }
    int acrossLen(const Space &s) const { return sideBySide(s) ? s.area.w : s.area.h; }
    int alongLen(const Space &s) const { return sideBySide(s) ? s.area.h : s.area.w; }
    int leastAlong(const Space &s, uint64_t id) const { return sideBySide(s) ? s.least(id).h : s.least(id).w; }
    int laneLeast(const Space &s, const Lane &l) const {
        int m = 0;
        for (auto &t : l.tiles) m = std::max(m, sideBySide(s) ? s.least(t.id).w : s.least(t.id).h);
        return m;
    }
    ms_rect box(const Space &s, int a, int al, int b, int bl) const {
        return sideBySide(s) ? ms_rect{s.area.x + a, s.area.y + b, al, bl} : ms_rect{s.area.x + b, s.area.y + a, bl, al};
    }

    // `total` shared by weight, none below its least; equal weights differ by a pixel at most.
    static std::vector<int> share(int total, const std::vector<double> &weight, const std::vector<int> &least) {
        const size_t n = weight.size();
        std::vector<int> out(n);
        std::vector<bool> fixed(n);
        double room = total, sum = 0;
        for (double w : weight) sum += w;
        for (bool again = true; again;) {
            again = false;
            for (size_t i = 0; i < n; ++i)
                if (!fixed[i] && room * weight[i] / sum < least[i]) {
                    fixed[i] = again = true;
                    out[i] = least[i];
                    room -= least[i], sum -= weight[i];
                    break;
                }
        }
        int left = total;
        for (size_t i = 0; i < n; ++i) {
            if (!fixed[i]) out[i] = int(std::floor(room * weight[i] / sum + 1e-6));
            left -= out[i];
        }
        for (size_t i = 0; i < n && left > 0; ++i)
            if (!fixed[i]) ++out[i], --left;
        // Every one at its least (only where fits() is false, or exactly full): the last takes the difference.
        if (n) out[n - 1] = std::max(1, out[n - 1] + left);
        return out;
    }
    std::vector<int> laneSizes(const Space &s) const {
        std::vector<double> w;
        std::vector<int> m;
        for (auto &l : lanes_) w.push_back(l.weight), m.push_back(laneLeast(s, l));
        return share(acrossLen(s) - s.gap * (int(lanes_.size()) - 1), w, m);
    }
    std::vector<int> tileSizes(const Space &s, size_t lane) const {
        std::vector<double> w;
        std::vector<int> m;
        for (auto &t : lanes_[lane].tiles) w.push_back(t.weight), m.push_back(leastAlong(s, t.id));
        return share(alongLen(s) - s.gap * (int(w.size()) - 1), w, m);
    }
    static std::vector<int> ends(const std::vector<int> &sizes, int gap) {  // where each but the last ends
        std::vector<int> out;
        int a = 0;
        for (size_t i = 0; i + 1 < sizes.size(); ++i) out.push_back(a += sizes[i]), a += gap;
        return out;
    }

    std::pair<int, int> at(uint64_t id) const {
        for (size_t i = 0; i < lanes_.size(); ++i)
            for (size_t j = 0; j < lanes_[i].tiles.size(); ++j)
                if (lanes_[i].tiles[j].id == id) return {int(i), int(j)};
        return {-1, -1};
    }
    // A newcomer gets an average share: dividers set by hand keep their proportions, even ones stay even.
    template <typename V> static double average(const V &v) {
        double sum = 0;
        for (auto &e : v) sum += e.weight;
        return v.empty() ? 1 : sum / double(v.size());
    }
    void newLane(size_t where, uint64_t id) { lanes_.insert(lanes_.begin() + long(where), Lane{{{id, 1}}, average(lanes_)}); }
    void newTile(size_t lane, size_t where, uint64_t id) {
        auto &t = lanes_[lane].tiles;
        t.insert(t.begin() + long(where), Tile{id, average(t)});
    }
    void take(uint64_t id) {
        const auto [l, t] = at(id);
        if (l < 0) return;
        auto &tiles = lanes_[size_t(l)].tiles;
        tiles.erase(tiles.begin() + t);
        if (tiles.empty()) lanes_.erase(lanes_.begin() + l);
    }
    static Side nearestSide(double fx, double fy) {
        const double m = std::min({fx, 1 - fx, fy, 1 - fy});
        return m == fx ? Side::Left : m == 1 - fx ? Side::Right : m == fy ? Side::Top : Side::Bottom;
    }
    // A lane along the screen's whole `side`. Across the lanes that takes the others side by side in
    // one lane, so each must be alone in its own now.
    bool edgeLane(uint64_t id, Side side, const Space &s) {
        const bool after = side == Side::Right || side == Side::Bottom;
        if ((side == Side::Left || side == Side::Right) != sideBySide(s)) {
            if (lanes_.size() == 1) {
                newTile(0, after ? lanes_[0].tiles.size() : 0, id);
                return true;
            }
            Lane all;
            for (auto &l : lanes_) {
                if (l.tiles.size() != 1) return false;
                all.tiles.push_back({l.tiles[0].id, l.weight});
            }
            lanes_ = {std::move(all)};
            flipped_ = !flipped_;
        }
        newLane(after ? lanes_.size() : 0, id);
        return true;
    }

    // How close the smallest tile is to the comfortable size (1: all of it), to a thousandth.
    double comfort(const Space &s) const {
        double m = 1;
        for (auto &[id, r] : layout(s)) m = std::min({m, double(r.w) / s.rules.comfortable.w, double(r.h) / s.rules.comfortable.h});
        return std::round(m * 1000) / 1000;
    }
    Lanes evened() const {
        Lanes t = *this;
        for (auto &l : t.lanes_) {
            l.weight = 1;
            for (auto &w : l.tiles) w.weight = 1;
        }
        return t;
    }
    // The tiles' boxes, whichever window is in each.
    std::vector<Box4> shape(const Space &s) const {
        std::vector<Box4> out;
        for (auto &[id, r] : layout(s)) out.push_back({r.x, r.y, r.w, r.h});
        std::sort(out.begin(), out.end());
        return out;
    }
    static Lanes nearest(const std::vector<Lanes> &all, size_t lanes) {
        auto far = [&](const Lanes &t) { return (t.flipped_ ? 100 : 0) + std::abs(int(t.lanes_.size()) - int(lanes)); };
        return *std::min_element(all.begin(), all.end(), [&](auto &a, auto &b) { return far(a) < far(b); });
    }

    // Two lanes or more, their tiles all in line.
    bool isGrid(const Space &s) const {
        if (lanes_.size() < 2 || lanes_[0].tiles.size() < 2) return false;
        const auto T = ends(tileSizes(s, 0), s.gap);
        for (size_t i = 1; i < lanes_.size(); ++i) {
            const auto O = ends(tileSizes(s, i), s.gap);
            if (O.size() != T.size()) return false;
            for (size_t j = 0; j < T.size(); ++j)
                if (std::abs(O[j] - T[j]) > 1) return false;
        }
        return true;
    }
    void transpose(const Space &s) {  // a grid: the same picture, its rows the lanes
        const auto L = laneSizes(s), T = tileSizes(s, 0);
        std::vector<Lane> out(T.size());
        for (size_t j = 0; j < T.size(); ++j) {
            out[j].weight = T[j];
            for (size_t i = 0; i < L.size(); ++i) out[j].tiles.push_back({lanes_[i].tiles[j].id, double(L[i])});
        }
        lanes_ = std::move(out);
        flipped_ = !flipped_;
    }
    // Pieces i and i + 1 of `sizes`, the end of i at `to`.
    static bool shift(std::vector<int> &sizes, size_t i, int gap, double to, int leastA, int leastB) {
        if (i + 1 >= sizes.size()) return false;
        int start = 0;
        for (size_t k = 0; k < i; ++k) start += sizes[k] + gap;
        const int both = sizes[i] + sizes[i + 1];
        if (leastA + leastB > both) return false;
        sizes[i] = std::clamp(int(std::lround(to)) - start, leastA, both - leastB);
        sizes[i + 1] = both - sizes[i];
        return true;
    }
    void dragLine(const Space &s, size_t i, double to) {
        auto L = laneSizes(s);
        if (i + 1 >= L.size() || !shift(L, i, s.gap, to, laneLeast(s, lanes_[i]), laneLeast(s, lanes_[i + 1]))) return;
        for (size_t k = 0; k < L.size(); ++k) lanes_[k].weight = L[k];
    }
    void dragTile(const Space &s, size_t lane, size_t j, double to) {
        auto T = tileSizes(s, lane);
        auto &t = lanes_[lane].tiles;
        if (j + 1 >= T.size() || !shift(T, j, s.gap, to, leastAlong(s, t[j].id), leastAlong(s, t[j + 1].id))) return;
        for (size_t k = 0; k < T.size(); ++k) t[k].weight = T[k];
    }

    std::vector<Lane> lanes_;
    bool flipped_ = false;
};

}  // namespace stillwater::tiling
