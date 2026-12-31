// The tiles of one workspace (or extra monitor): its Lanes (roles/lanes.hpp), the room they are in,
// and what the session needs round them:
//  - generation(): bumped by every change, so a minimized or maximized window goes back into its
//    very tile while nothing there has changed since (remove() with `before`, restore());
//  - take(): a drop, exactly as its outlines showed it (Lanes::dropAt's result), refused if the
//    windows or the room are not what it was worked out for any more;
//  - the stash, the dwindle tree's from before this too (a hot reload over that version).
// The Space (area, limit, smallest sizes) is roles/capacity.cpp's, set through tileTree() / outTree().

#pragma once

#include "lanes.hpp"

#include <iomanip>

namespace stillwater::iface {

using tiling::Lanes;
using TileRects = std::vector<std::pair<uint64_t, ms_rect>>;

class TileTree {
public:
    void setSpace(tiling::Space s) { space_ = std::move(s); }
    // Its windows lie over one another instead (roles/floating.cpp): the lanes only say who is here.
    bool floats() const { return floats_; }
    void setFloats(bool on) { floats_ = on; }
    // Other lanes altogether (a workspace that floated is tiled again).
    void arrange(Lanes as) {
        ++generation_;
        lanes_ = std::move(as);
    }
    const Lanes &lanes() const { return lanes_; }
    bool contains(uint64_t id) const { return lanes_.contains(id); }
    bool empty() const { return lanes_.empty(); }
    int count() const { return lanes_.count(); }
    uint64_t generation() const { return generation_; }
    std::vector<uint64_t> windows() const { return lanes_.windows(); }

    // A new window (or this one, were it not here) would fit, by the limit and every smallest size.
    bool hasRoom(uint64_t id) const {
        Lanes t = lanes_;
        return t.place(id, space_);
    }
    // Always in, somewhere: whether there's room is asked first (hasRoom).
    void addWindow(uint64_t id) {
        if (contains(id)) return;
        ++generation_;
        lanes_.force(id, space_);
    }
    void remove(uint64_t id, std::vector<Lanes> *before = nullptr) {
        if (!contains(id)) return;
        ++generation_;
        if (before) *before = {lanes_};
        lanes_.remove(id, space_);
    }
    // The windows as in `as`, `id` among them.
    bool take(uint64_t id, const Lanes &as) {
        if (!takes(id, as)) return false;
        ++generation_;
        lanes_ = as;
        return true;
    }
    bool takes(uint64_t id, const Lanes &as) const {
        auto mine = windows(), its = as.windows();
        if (!contains(id)) mine.push_back(id);
        std::sort(mine.begin(), mine.end());
        std::sort(its.begin(), its.end());
        return mine == its && as.fits(space_) && (contains(id) || as.count() <= std::max(1, space_.limit()));
    }
    // Over the limit, or too small for what's here: rearranged, else without its newest. Returns those.
    bool fits() const { return count() <= 1 || (count() <= space_.limit() && lanes_.fits(space_)); }
    std::vector<uint64_t> refit() {
        if (fits()) return {};
        ++generation_;
        return lanes_.refit(space_);
    }
    tiling::Handle drag(const tiling::Handle &h, double x, double y) {
        ++generation_;
        return lanes_.drag(h, space_, x, y);
    }

    std::string text() const { return lanes_.text(space_); }
    void save(std::ostream &o) const {
        if (empty()) return;
        o << " G " << generation_ << std::setprecision(12);
        lanes_.save(o);
    }
    bool load(std::istream &in) {
        bool turned = false;
        char kind = 0;
        while (in >> kind) {
            if (kind == 'G') in >> generation_;
            else if (kind == 'T') turned = true;
            else break;
        }
        if (!in) return false;
        if (kind == 'N') return lanes_.load(in) && !empty();
        // The dwindle tree: "L id" a tile, "S|P|Q ratio a b" a split (by its depth, along the
        // primary axis, along the other). Its splits along the primary axis are lanes.
        std::vector<Lanes::Lane> lanes;
        if (!oldNode(in, kind, 0, lanes, 1)) return false;
        lanes_ = Lanes::of(std::move(lanes), turned);
        return true;
    }

private:
    static bool oldNode(std::istream &in, char kind, int depth, std::vector<Lanes::Lane> &out, double weight) {
        if (kind == 'L') {
            uint64_t id = 0;
            if (!(in >> id) || !id) return false;
            out.push_back({{{id, 1}}, weight});
            return true;
        }
        double ratio = 0.5;
        if ((kind != 'S' && kind != 'P' && kind != 'Q') || depth > 16 || !(in >> ratio)) return false;
        ratio = std::clamp(ratio, 0.05, 0.95);
        std::vector<Lanes::Lane> part[2];
        for (int i = 0; i < 2; ++i) {
            char k = 0;
            if (!(in >> k) || !oldNode(in, k, depth + 1, part[i], weight * (i ? 1 - ratio : ratio))) return false;
        }
        if (kind == 'P' || (kind == 'S' && depth % 2 == 0)) {
            for (auto &p : part) out.insert(out.end(), p.begin(), p.end());
            return true;
        }
        Lanes::Lane l{{}, weight};  // stacked: everything in it, one under the other
        for (int i = 0; i < 2; ++i) {
            double n = 0;
            for (auto &p : part[i]) n += double(p.tiles.size());
            for (auto &p : part[i])
                for (auto &t : p.tiles) l.tiles.push_back({t.id, part[i].size() == 1 ? (i ? 1 - ratio : ratio) * t.weight : (i ? 1 - ratio : ratio) / n});
        }
        out.push_back(std::move(l));
        return true;
    }

    Lanes lanes_;
    tiling::Space space_;
    uint64_t generation_ = 0;
    bool floats_ = false;
};

}  // namespace stillwater::iface
