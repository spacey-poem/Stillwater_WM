// Dwindle tiling (the original's layout/dwindle.hpp): a binary tree per
// workspace, at most four windows in practice.
//  - Split directions come from depth, not from the box: even depths split
//    along the primary axis (side by side on a landscape output, stacked on
//    a portrait one), odd depths along the other. A split marked
//    alongPrimary goes along the primary axis whatever its depth (a half
//    divided into two columns).
//  - A new window splits the shallowest tile, the later one on a tie
//    (addWindow): 1 → halves, 2 → the second half splits, 3 → the 2x2 grid.
//  - A drop goes into a slot (insertAt): a primary half, and within it a
//    secondary piece, adapting a slot that doesn't fit the tree.
//  - A window taken out remembers its path (remove with a RestorePath), and
//    restoreWindow() puts it back in that exact tile if the tree hasn't
//    changed since (generation()).
//  - The dividers are dragged by hand (handles(), dragHandle(): the
//    original's split resize handles): the root's, and the one inside each
//    half, so up to 4 windows. A 2x2's root divider splits into two
//    segments past the snap distance, which turns the grid round
//    (transpose()). Any window in or out resets the splits (resetSplits()).
//  - The monitor's grid (DwindleGrid: how many 640x480 logical cells fit
//    along each axis, roles/capacity.cpp) shapes new windows: the primary
//    axis fills first (a new column beside the others on a landscape
//    monitor), then the column with the fewest rows gains one. A split
//    made that way keeps its axis whatever its depth (alongPrimary /
//    alongSecondary). Even splits are balanced by the tiles along each
//    axis, so three columns are thirds. Trees deeper than two levels get a
//    divider handle per split (Kind::Node).

#pragma once

#include "stillwater/plugin.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <istream>
#include <memory>
#include <ostream>
#include <sstream>
#include <utility>
#include <vector>

namespace stillwater::iface {

// The cells a monitor holds: along the primary axis (columns on a
// landscape monitor), along the other, and the narrowest a drag squeezes a
// tile (logical px, x and y).
struct DwindleGrid {
    int primary = 2, secondary = 2;
    int minW = 160, minH = 160;
    bool operator==(const DwindleGrid &o) const {
        return primary == o.primary && secondary == o.secondary && minW == o.minW && minH == o.minH;
    }
    bool operator!=(const DwindleGrid &o) const { return !(*this == o); }
};

// Where a window lands in a workspace, in orientation-neutral terms (the
// original's DwindleSlot). "Primary" is the first split's axis.
struct DwindleSlot {
    bool firstHalf = true;      // left (landscape) / top (portrait) half
    bool split = false;         // that half splits: the window takes a quarter
    bool firstSub = false;      // which piece of that split: top (landscape) / left (portrait)
    bool alongPrimary = false;  // the half splits along the primary axis instead (columns on landscape)
    bool whole = false;         // the window will be alone there (display only)
};

// Windows per primary half, as the tree would stand with one window taken
// out (the original's DwindleShape).
struct DwindleShape {
    int total = 0, first = 0, second = 0;
};

// A draggable divider between tiles (the original's SplitHandle).
struct SplitHandle {
    enum class Kind {
        Root,         // the root divider end to end (2-3 windows, or a 2x2's stretch between its junctions)
        RootSegment,  // one side of a 2x2's root divider beyond the junctions: dragged past the snap, the line splits
        Child,        // the divider inside half `index`
        Center,       // where a 2x2's lines cross at one point: moves the cross both ways
        Node,         // a deeper tree's split number `index` (preorder over splits)
    };
    Kind kind = Kind::Root;
    int index = 0;
    ms_rect hit{};    // what grabs it: the gap itself, never window pixels
    ms_rect pill{};   // the visible pill in the gap
    bool movesX = true;  // dragging moves along x (a vertical line); Center moves both
    // Lit together when one of them is hovered or dragged (Root and Center
    // are one each; a Child or a RootSegment by index too).
    bool same(Kind k, int i) const { return kind == k && (k == Kind::Root || k == Kind::Center || index == i); }
};

// Where a window sat in the tree before it left (the original's
// DwindleRestorePoint): root to its leaf, false = a, true = b. Removal
// replaces the leaf's parent with the sibling, so all but the last step
// walk to that sibling on the tree as it stands afterwards, and the last
// says which side of it the window goes back on.
struct DwindlePath {
    std::vector<bool> path;
    bool alongPrimary = false;    // the removed parent split's
    bool alongSecondary = false;  // ditto
};

class Dwindle {
public:
    bool contains(uint64_t id) const { return root_ && root_->contains(id); }
    bool empty() const { return !root_; }
    size_t count() const { return root_ ? root_->count() : 0; }
    // Bumped by every change: equal values, the same arrangement.
    uint64_t generation() const { return generation_; }

    // Plain placement for a new window: the shallowest tile splits, the
    // later one on a tie.
    void addWindow(uint64_t id) {
        if (contains(id)) return;
        resetSplits();
        ++generation_;
        if (!root_) {
            root_ = Node::leaf(id);
            return;
        }
        if (!gridAdd(id)) {
            std::unique_ptr<Node> *best = &root_;
            int bestDepth = -1;
            shallowest(root_, 0, best, bestDepth);
            *best = Node::split(std::move(*best), Node::leaf(id));
        }
        rebalance();
    }

    // The monitor's cells (roles/capacity.cpp keeps it current).
    void setGrid(const DwindleGrid &g) { grid_ = g; }
    const DwindleGrid &grid() const { return grid_; }

    // A drop into a slot. Adapts a slot that doesn't fit rather than
    // refusing: a whole half on a tree already split gets split, a half
    // already split hands over to the other one if that's a single tile.
    void insertAt(uint64_t id, DwindleSlot slot) {
        if (contains(id)) return;
        // Past a 2x2, or deeper than one: the grid's next tile (slots only
        // name a 2x2's pieces).
        if (count() >= 4 || deep()) {
            addWindow(id);
            return;
        }
        resetSplits();
        ++generation_;
        auto incoming = Node::leaf(id);
        if (!root_) {
            root_ = std::move(incoming);
            return;
        }
        if (root_->isLeaf()) {
            root_ = slot.firstHalf ? Node::split(std::move(incoming), std::move(root_)) : Node::split(std::move(root_), std::move(incoming));
            rebalance();
            return;
        }
        std::unique_ptr<Node> *half = slot.firstHalf ? &root_->a : &root_->b;
        std::unique_ptr<Node> *other = slot.firstHalf ? &root_->b : &root_->a;
        if (!(*half)->isLeaf() && (*other)->isLeaf()) half = other;
        auto s = slot.firstSub ? Node::split(std::move(incoming), std::move(*half)) : Node::split(std::move(*half), std::move(incoming));
        s->alongPrimary = slot.alongPrimary;
        *half = std::move(s);
        rebalance();
    }

    // `at`, if given, receives where the window was (empty path: it was
    // the only one).
    void remove(uint64_t id, DwindlePath *at = nullptr) {
        if (!contains(id)) return;
        // Before the removal: undoing a turned 2x2 needs all four.
        resetSplits();
        ++generation_;
        if (at) {
            at->path.clear();
            at->alongPrimary = at->alongSecondary = false;
            const Node *parent = nullptr, *n = root_.get();
            while (!n->isLeaf()) {
                parent = n;
                const bool right = !n->a->contains(id);
                at->path.push_back(right);
                n = right ? n->b.get() : n->a.get();
            }
            if (parent) at->alongPrimary = parent->alongPrimary, at->alongSecondary = parent->alongSecondary;
        }
        root_ = Node::remove(std::move(root_), id);
        rebalance();
    }

    // remove(id, &at) undone: the node at the path's parent position splits
    // back into the sibling and the window. Only means what it says on the
    // tree exactly as remove() left it (see generation()); false,
    // untouched, if the path doesn't fit.
    bool restoreWindow(uint64_t id, const DwindlePath &at) {
        if (at.path.empty() || !root_ || contains(id)) return false;
        std::unique_ptr<Node> *n = &root_;
        for (size_t i = 0; i + 1 < at.path.size(); ++i) {
            if ((*n)->isLeaf()) return false;
            n = at.path[i] ? &(*n)->b : &(*n)->a;
        }
        resetSplits();
        ++generation_;
        auto s = at.path.back() ? Node::split(std::move(*n), Node::leaf(id)) : Node::split(Node::leaf(id), std::move(*n));
        s->alongPrimary = at.alongPrimary;
        s->alongSecondary = at.alongSecondary;
        *n = std::move(s);
        rebalance();
        return true;
    }

    // The two trade tiles; the tree's shape stays as it is.
    void swap(uint64_t a, uint64_t b) {
        if (a == b || !contains(a) || !contains(b)) return;
        ++generation_;
        root_->swap(a, b);
    }

    std::vector<uint64_t> windows() const {
        std::vector<uint64_t> out;
        if (root_) root_->leaves(out);
        return out;
    }

    // How many splits deep the window's tile is (windows at one depth share
    // a size); -1 if it isn't here.
    int depthOf(uint64_t id) const { return root_ ? root_->depthOf(id, 0) : -1; }

    // Which primary half the window is alone in: 0 the first, 1 the second;
    // -1 when it isn't alone in one.
    int halfOf(uint64_t id) const {
        if (!root_ || root_->isLeaf()) return -1;
        if (root_->a->isLeaf() && root_->a->id == id) return 0;
        if (root_->b->isLeaf() && root_->b->id == id) return 1;
        return -1;
    }

    // Windows per primary half with `exclude` (a carried window) taken out.
    DwindleShape shape(uint64_t exclude = 0) const {
        if (!root_) return {};
        if (transposed_) {
            // Always a full 2x2: counted by the halves it has once turned
            // back (what a removal does first), as the original.
            const Node *P = root_->a.get(), *Q = root_->b.get();
            auto has = [&](const Node *n) { return exclude && n->contains(exclude); };
            const int first = 2 - ((has(P->a.get()) || has(Q->a.get())) ? 1 : 0);
            const int second = 2 - ((has(P->b.get()) || has(Q->b.get())) ? 1 : 0);
            return {first + second, first, second};
        }
        return shapeOf(root_.get(), exclude);
    }

    // The window alone in a primary half once `exclude` has left; 0 if that
    // half holds more than one, or there are no halves.
    uint64_t halfWindow(bool firstHalf, uint64_t exclude = 0) const {
        if (transposed_) {
            // As it will stand: a removal turns the grid back first.
            Dwindle d = clone();
            d.resetSplits();
            return d.halfWindow(firstHalf, exclude);
        }
        const Node *top = effective(root_.get(), exclude);
        if (!top || top->isLeaf()) return 0;
        const Node *half = effective(firstHalf ? top->a.get() : top->b.get(), exclude);
        return half && half->isLeaf() ? half->id : 0;
    }

    // For the stash: "G gen" first, then "L id" for a tile, "S ratio <a> <b>"
    // for a split, "P ratio <a> <b>" for one along the primary axis, "Q
    // ratio <a> <b>" for one along the secondary.
    void save(std::ostream &o) const {
        if (!root_) return;
        o << " G " << generation_;
        if (transposed_) o << " T";
        root_->save(o);
    }
    bool load(std::istream &in) {
        // "G" and "T" are optional (a stash from before them).
        transposed_ = false;
        for (;;) {
            const auto start = in.tellg();
            char kind = 0;
            if (in >> kind && kind == 'G') {
                in >> generation_;
            } else if (kind == 'T') {
                transposed_ = true;
            } else {
                in.clear();
                in.seekg(start);
                break;
            }
        }
        root_ = Node::load(in);
        return root_ != nullptr;
    }

    // A copy (to try a change out: what a drop would do).
    Dwindle clone() const {
        std::stringstream ss;
        save(ss);
        Dwindle d;
        d.load(ss);
        d.grid_ = grid_;
        return d;
    }

    // Every tile's box in `area`. landscape: the primary axis is side by side.
    std::vector<std::pair<uint64_t, ms_rect>> layout(ms_rect area, int gap, bool landscape) const {
        std::vector<std::pair<uint64_t, ms_rect>> out;
        if (root_) root_->layout(area, gap, landscape, transposed_, 0, out);
        return out;
    }

    // Snap distance between two segments dragged close together, the
    // stretch around a junction that counts as its middle (the original's;
    // the thinnest a drag squeezes a tile is the grid's minW/minH).
    static constexpr int kSnapPx = 24;
    static constexpr int kJunctionReachPx = 36;

    // Even splits and the grid the usual way round again. A custom split
    // only means something for the windows it was made with: every change
    // of count resets (add, insert, remove, restore do it themselves).
    void resetSplits() {
        if (transposed_) transpose();
        rebalance();
    }

    // The draggable dividers laid out in `area` (as layout() gets it).
    std::vector<SplitHandle> handles(ms_rect area, int gap, bool landscape) const {
        std::vector<SplitHandle> out;
        const Node *R = root_.get();
        if (!R || R->isLeaf()) return out;
        if (deep()) {
            int index = 0;
            nodeHandles(R, area, gap, landscape, 0, index, out);
            return out;
        }
        const int g = gap;
        // u: the axis the root divides, v: the other one.
        const bool uIsX = landscape != transposed_;
        const int U0 = uIsX ? area.x : area.y, Usz = uIsX ? area.w : area.h;
        const int V0 = uIsX ? area.y : area.x, Vsz = uIsX ? area.h : area.w;
        const int V1 = V0 + Vsz;
        const int ru = U0 + cut(Usz, g, R->ratio);
        auto rect = [&](int u0, int u1, int v0, int v1) {
            return uIsX ? ms_rect{u0, v0, u1 - u0, v1 - v0} : ms_rect{v0, u0, v1 - v0, u1 - u0};
        };
        // A pill along the root line, centred on [a, b] of it.
        auto pillAlongV = [&](int a, int b) {
            const int len = std::min(48, (b - a) / 2), mid = (a + b) / 2;
            return rect(ru + g / 2 - 2, ru + g / 2 + 2, mid - len / 2, mid + len / 2);
        };

        struct ChildLine { const Node *s; int u0, u1, cv; };
        ChildLine c[2] = {{R->a->isLeaf() ? nullptr : R->a.get(), U0, ru, 0},
                          {R->b->isLeaf() ? nullptr : R->b.get(), ru + g, U0 + Usz, 0}};
        bool columns = false;
        for (int i = 0; i < 2; ++i) {
            if (!c[i].s) continue;
            SplitHandle h;
            h.kind = SplitHandle::Kind::Child;
            h.index = i;
            if (c[i].s->alongPrimary) {
                // A half split into columns: its divider runs beside the
                // root's, the half's whole length.
                columns = true;
                const int cu = c[i].u0 + cut(c[i].u1 - c[i].u0, g, c[i].s->ratio);
                h.movesX = uIsX;
                h.hit = rect(cu, cu + g, V0, V1);
                const int len = std::min(48, Vsz / 2), mid = (V0 + V1) / 2;
                h.pill = rect(cu + g / 2 - 2, cu + g / 2 + 2, mid - len / 2, mid + len / 2);
                out.push_back(h);
                continue;
            }
            c[i].cv = V0 + cut(Vsz, g, c[i].s->ratio);
            h.movesX = !uIsX;
            h.hit = rect(c[i].u0, c[i].u1, c[i].cv, c[i].cv + g);
            const int len = std::min(48, (c[i].u1 - c[i].u0) / 2), mid = (c[i].u0 + c[i].u1) / 2;
            h.pill = rect(mid - len / 2, mid + len / 2, c[i].cv + g / 2 - 2, c[i].cv + g / 2 + 2);
            out.push_back(h);
        }

        if (!c[0].s || !c[1].s || columns) {
            // 2 or 3 windows, or halves that make no grid: the root divider
            // is one handle, end to end.
            SplitHandle h;
            h.kind = SplitHandle::Kind::Root;
            h.movesX = uIsX;
            h.hit = rect(ru, ru + g, V0, V1);
            h.pill = pillAlongV(V0, V1);
            out.push_back(h);
            return out;
        }

        // 2x2: the root divider is a segment either side of where the child
        // lines meet it, and the stretch around those junctions.
        const int j0 = std::max(V0, std::min(c[0].cv, c[1].cv) - kJunctionReachPx);
        const int j1 = std::min(V1, std::max(c[0].cv, c[1].cv) + g + kJunctionReachPx);
        const bool aligned = std::abs(c[0].cv - c[1].cv) <= 1;
        for (int i = 0; i < 2; ++i) {
            const int a = i == 0 ? V0 : j1, b = i == 0 ? j0 : V1;
            if (b - a < 8) continue;
            SplitHandle h;
            h.kind = SplitHandle::Kind::RootSegment;
            h.index = i;
            h.movesX = uIsX;
            h.hit = rect(ru, ru + g, a, b);
            h.pill = pillAlongV(a, b);
            out.push_back(h);
        }
        SplitHandle m;
        m.kind = aligned ? SplitHandle::Kind::Center : SplitHandle::Kind::Root;
        m.movesX = uIsX;
        m.hit = rect(ru, ru + g, j0, j1);
        if (aligned) {
            // The crossing itself: a small square rather than a pill.
            const int cu = ru + g / 2, cv = c[0].cv + g / 2;
            m.pill = rect(cu - 6, cu + 6, cv - 6, cv + 6);
        } else {
            m.pill = pillAlongV(std::min(c[0].cv, c[1].cv) + g, std::max(c[0].cv, c[1].cv));
        }
        out.push_back(m);
        return out;
    }

    // Moves the handle (kind, index) to follow the pointer at (x, y), in the
    // area and orientation handles() used. Returns its kind from here on: a
    // RootSegment dragged far enough to split its line becomes the Child it
    // turned into, and the caller goes on dragging that.
    SplitHandle::Kind dragHandle(SplitHandle::Kind kind, int index, ms_rect area, int gap, bool landscape, double x, double y) {
        Node *R = root_.get();
        if (!R || R->isLeaf()) return kind;
        if (kind == SplitHandle::Kind::Node) {
            int i = 0;
            if (dragNode(R, area, gap, landscape, 0, index, i, x, y)) ++generation_;
            return kind;
        }
        const int g = gap;
        const bool uIsX = landscape != transposed_;
        const int U0 = uIsX ? area.x : area.y, Usz = uIsX ? area.w : area.h;
        const int V0 = uIsX ? area.y : area.x, Vsz = uIsX ? area.h : area.w;
        const double cu = uIsX ? x : y, cv = uIsX ? y : x;
        if (Usz <= g || Vsz <= g) return kind;
        ++generation_;

        auto ratioAt = [&](double c, int o, int sz, bool alongU) {
            const int least = alongU == uIsX ? grid_.minW : grid_.minH;
            const double lim = std::min(0.45, static_cast<double>(least) / (sz - g));
            return static_cast<float>(std::clamp((c - o - g / 2.0) / (sz - g), lim, 1.0 - lim));
        };
        const float snapU = static_cast<float>(kSnapPx) / (Usz - g);
        const float snapV = static_cast<float>(kSnapPx) / (Vsz - g);
        Node *c[2] = {R->a->isLeaf() ? nullptr : R->a.get(), R->b->isLeaf() ? nullptr : R->b.get()};

        switch (kind) {
        case SplitHandle::Kind::Root:
            R->ratio = ratioAt(cu, U0, Usz, true);
            return kind;

        case SplitHandle::Kind::Center: {
            R->ratio = ratioAt(cu, U0, Usz, true);
            const float rv = ratioAt(cv, V0, Vsz, false);
            for (Node *ch : c)
                if (ch) ch->ratio = rv;
            return kind;
        }

        case SplitHandle::Kind::Child: {
            Node *self = c[index & 1], *other = c[(index & 1) ^ 1];
            if (!self) return kind;
            if (self->alongPrimary) {
                // Columns: along u, within this half alone.
                const int ru = U0 + cut(Usz, g, R->ratio);
                const int u0 = (index & 1) ? ru + g : U0, u1 = (index & 1) ? U0 + Usz : ru;
                if (u1 - u0 > g) self->ratio = ratioAt(cu, u0, u1 - u0, true);
                return kind;
            }
            if (other && other->alongPrimary) other = nullptr;
            float rv = ratioAt(cv, V0, Vsz, false);
            // Close to its partner across the root line: snaps back into line.
            if (other && std::fabs(rv - other->ratio) < snapV) rv = other->ratio;
            self->ratio = rv;
            return kind;
        }

        case SplitHandle::Kind::RootSegment: {
            const float r = ratioAt(cu, U0, Usz, true);
            // Within snap of where the line is: it stays one line.
            if (std::fabs(r - R->ratio) < snapU) return kind;
            if (!c[0] || !c[1]) {
                R->ratio = r;
                return SplitHandle::Kind::Root;
            }
            // Splitting this line in two means the lines crossing it become
            // one straight line (only one direction of a 2x2 splits at a
            // time): straightened at their average, then the grid turned
            // round so this line's segments are the ones that move apart.
            const float straightened = (c[0]->ratio + c[1]->ratio) / 2.f;
            c[0]->ratio = c[1]->ratio = straightened;
            transpose();
            // The root is now the straightened line, and segment `index` the
            // divider inside half `index`, along the same axis in the same
            // area, so r carries straight over.
            Node *nc = (index & 1) ? R->b.get() : R->a.get();
            if (!nc->isLeaf()) nc->ratio = r;
            return SplitHandle::Kind::Child;
        }
        case SplitHandle::Kind::Node:
            break;  // handled above
        }
        return kind;
    }

private:
    // The first piece of a split of `len` (gap taken out): the one rounding
    // layout() and handles() share, so a handle sits exactly in the gap.
    static int32_t cut(int len, int gap, float ratio) { return static_cast<int32_t>(std::lround((len - gap) * ratio)); }

    struct Node {
        uint64_t id = 0;  // a leaf's window; 0 for a split
        float ratio = 0.5f;
        bool alongPrimary = false;    // made along the primary axis whatever its depth
        bool alongSecondary = false;  // made along the secondary axis whatever its depth
        std::unique_ptr<Node> a, b;

        // Splits along the primary axis at this depth.
        bool primaryAt(int depth, bool transposed) const {
            if (alongPrimary) return true;
            if (alongSecondary) return false;
            return (depth % 2 == 0) != transposed;
        }
        // Tiles side by side along an axis (primary: true): how many a
        // line across that axis meets at most.
        int span(int depth, bool transposed, bool primary) const {
            if (isLeaf()) return 1;
            const int sa = a->span(depth + 1, transposed, primary), sb = b->span(depth + 1, transposed, primary);
            return primaryAt(depth, transposed) == primary ? sa + sb : std::max(sa, sb);
        }
        // Even splits: each piece by the tiles along its axis.
        void balance(int depth, bool transposed) {
            if (isLeaf()) return;
            const bool p = primaryAt(depth, transposed);
            const int sa = a->span(depth + 1, transposed, p), sb = b->span(depth + 1, transposed, p);
            ratio = static_cast<float>(sa) / static_cast<float>(sa + sb);
            a->balance(depth + 1, transposed);
            b->balance(depth + 1, transposed);
        }
        // Moved from depth `from` to `to`: each split keeps the axis it had.
        void reseat(int from, int to) {
            if (isLeaf()) return;
            const bool p = primaryAt(from, false);
            const bool parity = to % 2 == 0;
            alongPrimary = p && !parity;
            alongSecondary = !p && parity;
            a->reseat(from + 1, to + 1);
            b->reseat(from + 1, to + 1);
        }

        static std::unique_ptr<Node> leaf(uint64_t id) {
            auto n = std::make_unique<Node>();
            n->id = id;
            return n;
        }
        static std::unique_ptr<Node> split(std::unique_ptr<Node> a, std::unique_ptr<Node> b) {
            auto n = std::make_unique<Node>();
            n->a = std::move(a);
            n->b = std::move(b);
            return n;
        }
        bool isLeaf() const { return !a; }
        void resetRatios() {
            if (isLeaf()) return;
            ratio = 0.5f;
            a->resetRatios();
            b->resetRatios();
        }
        bool contains(uint64_t w) const { return isLeaf() ? id == w : a->contains(w) || b->contains(w); }
        size_t count() const { return isLeaf() ? 1 : a->count() + b->count(); }
        int depthOf(uint64_t w, int d) const {
            if (isLeaf()) return id == w ? d : -1;
            const int l = a->depthOf(w, d + 1);
            return l >= 0 ? l : b->depthOf(w, d + 1);
        }
        void leaves(std::vector<uint64_t> &out) const {
            if (isLeaf()) {
                out.push_back(id);
                return;
            }
            a->leaves(out);
            b->leaves(out);
        }

        void save(std::ostream &o) const {
            if (isLeaf()) {
                o << " L " << id;
                return;
            }
            o << (alongPrimary ? " P " : alongSecondary ? " Q " : " S ") << ratio;
            a->save(o);
            b->save(o);
        }
        static std::unique_ptr<Node> load(std::istream &in) {
            char kind = 0;
            if (!(in >> kind)) return nullptr;
            auto n = std::make_unique<Node>();
            if (kind == 'L') return (in >> n->id) && n->id ? std::move(n) : nullptr;
            if ((kind != 'S' && kind != 'P' && kind != 'Q') || !(in >> n->ratio)) return nullptr;
            n->alongPrimary = kind == 'P';
            n->alongSecondary = kind == 'Q';
            n->a = load(in);
            n->b = n->a ? load(in) : nullptr;
            return n->b ? std::move(n) : nullptr;
        }

        // What replaces `n` once `w` is gone (null: nothing left).
        static std::unique_ptr<Node> remove(std::unique_ptr<Node> n, uint64_t w) {
            if (n->isLeaf()) return n->id == w ? nullptr : std::move(n);
            n->a = remove(std::move(n->a), w);
            n->b = remove(std::move(n->b), w);
            if (n->a && n->b) return n;
            return n->a ? std::move(n->a) : std::move(n->b);
        }

        void swap(uint64_t x, uint64_t y) {
            if (isLeaf()) {
                if (id == x) id = y;
                else if (id == y) id = x;
                return;
            }
            a->swap(x, y);
            b->swap(x, y);
        }

        void layout(ms_rect r, int gap, bool landscape, bool transposed, int depth, std::vector<std::pair<uint64_t, ms_rect>> &out) const {
            if (isLeaf()) {
                out.emplace_back(id, r);
                return;
            }
            // Side by side when this split goes along the primary axis on a
            // landscape output, or along the secondary one on a portrait. A
            // turned 2x2 (transposed) splits the other way at each depth.
            const bool primary = primaryAt(depth, transposed);
            const bool sideBySide = primary == landscape;
            ms_rect ra = r, rb = r;
            if (sideBySide) {
                ra.w = cut(r.w, gap, ratio);
                rb.x = r.x + ra.w + gap;
                rb.w = r.w - ra.w - gap;
            } else {
                ra.h = cut(r.h, gap, ratio);
                rb.y = r.y + ra.h + gap;
                rb.h = r.h - ra.h - gap;
            }
            a->layout(ra, gap, landscape, transposed, depth + 1, out);
            b->layout(rb, gap, landscape, transposed, depth + 1, out);
        }
    };

    void rebalance() {
        if (root_) root_->balance(0, transposed_);
    }

    // A split two or more levels down: the 2x2 handles don't reach it.
    bool deep() const {
        const Node *R = root_.get();
        if (!R || R->isLeaf()) return false;
        for (const Node *h : {R->a.get(), R->b.get()})
            if (!h->isLeaf() && (!h->a->isLeaf() || !h->b->isLeaf())) return true;
        return false;
    }

    // The grid's next tile (addWindow): a column while there are fewer
    // than the grid's, beside the last single-tile column (else the last);
    // then a row in the column with the fewest, the later on a tie. False:
    // the grid is full, the caller splits the shallowest tile.
    bool gridAdd(uint64_t id) {
        struct Col { std::unique_ptr<Node> *n; int depth; };
        std::vector<Col> cols;
        // Down through the primary-axis splits: what they divide are the columns.
        auto walk = [&](auto &&self, std::unique_ptr<Node> &n, int depth) -> void {
            if (!n->isLeaf() && n->primaryAt(depth, false)) {
                self(self, n->a, depth + 1);
                self(self, n->b, depth + 1);
            } else {
                cols.push_back({&n, depth});
            }
        };
        walk(walk, root_, 0);
        if (cols.empty()) return false;
        auto wrap = [&](const Col &c, bool primary) {
            (*c.n)->reseat(c.depth, c.depth + 1);
            auto s = Node::split(std::move(*c.n), Node::leaf(id));
            const bool parity = c.depth % 2 == 0;
            s->alongPrimary = primary && !parity;
            s->alongSecondary = !primary && parity;
            *c.n = std::move(s);
        };
        if (static_cast<int>(cols.size()) < std::max(1, grid_.primary)) {
            const Col *pick = &cols.back();
            for (auto it = cols.rbegin(); it != cols.rend(); ++it)
                if ((*it->n)->isLeaf()) {
                    pick = &*it;
                    break;
                }
            wrap(*pick, true);
            return true;
        }
        const Col *pick = nullptr;
        int fewest = 0;
        for (const Col &c : cols) {
            const int rows = (*c.n)->span(c.depth, false, false);
            if (rows >= std::max(1, grid_.secondary)) continue;
            if (!pick || rows <= fewest) pick = &c, fewest = rows;
        }
        if (!pick) return false;
        wrap(*pick, false);
        return true;
    }

    // Kind::Node handles: one per split, in the gap between its pieces.
    static void nodeHandles(const Node *n, ms_rect r, int gap, bool landscape, int depth, int &index, std::vector<SplitHandle> &out) {
        if (n->isLeaf()) return;
        const bool sideBySide = n->primaryAt(depth, false) == landscape;
        ms_rect ra = r, rb = r;
        SplitHandle h;
        h.kind = SplitHandle::Kind::Node;
        h.index = index++;
        h.movesX = sideBySide;
        if (sideBySide) {
            ra.w = cut(r.w, gap, n->ratio);
            rb.x = r.x + ra.w + gap;
            rb.w = r.w - ra.w - gap;
            h.hit = {r.x + ra.w, r.y, gap, r.h};
            const int len = std::min(48, r.h / 2);
            h.pill = {r.x + ra.w + gap / 2 - 2, r.y + (r.h - len) / 2, 4, len};
        } else {
            ra.h = cut(r.h, gap, n->ratio);
            rb.y = r.y + ra.h + gap;
            rb.h = r.h - ra.h - gap;
            h.hit = {r.x, r.y + ra.h, r.w, gap};
            const int len = std::min(48, r.w / 2);
            h.pill = {r.x + (r.w - len) / 2, r.y + ra.h + gap / 2 - 2, len, 4};
        }
        out.push_back(h);
        nodeHandles(n->a.get(), ra, gap, landscape, depth + 1, index, out);
        nodeHandles(n->b.get(), rb, gap, landscape, depth + 1, index, out);
    }

    // Kind::Node's drag: split `want` follows the pointer within its box.
    bool dragNode(Node *n, ms_rect r, int gap, bool landscape, int depth, int want, int &index, double x, double y) {
        if (n->isLeaf()) return false;
        const bool sideBySide = n->primaryAt(depth, false) == landscape;
        if (index++ == want) {
            const int o = sideBySide ? r.x : r.y, sz = sideBySide ? r.w : r.h;
            if (sz <= gap) return false;
            const double c = sideBySide ? x : y;
            const int least = sideBySide ? grid_.minW : grid_.minH;
            const double lim = std::min(0.45, static_cast<double>(least) / (sz - gap));
            n->ratio = static_cast<float>(std::clamp((c - o - gap / 2.0) / (sz - gap), lim, 1.0 - lim));
            return true;
        }
        ms_rect ra = r, rb = r;
        if (sideBySide) {
            ra.w = cut(r.w, gap, n->ratio);
            rb.x = r.x + ra.w + gap;
            rb.w = r.w - ra.w - gap;
        } else {
            ra.h = cut(r.h, gap, n->ratio);
            rb.y = r.y + ra.h + gap;
            rb.h = r.h - ra.h - gap;
        }
        return dragNode(n->a.get(), ra, gap, landscape, depth + 1, want, index, x, y) ||
               dragNode(n->b.get(), rb, gap, landscape, depth + 1, want, index, x, y);
    }

    static void shallowest(std::unique_ptr<Node> &n, int depth, std::unique_ptr<Node> *&best, int &bestDepth) {
        if (!n->isLeaf()) {
            shallowest(n->a, depth + 1, best, bestDepth);
            shallowest(n->b, depth + 1, best, bestDepth);
        } else if (bestDepth < 0 || depth <= bestDepth) {
            best = &n;
            bestDepth = depth;
        }
    }

    static int countExcluding(const Node *n, uint64_t exclude) {
        if (!n) return 0;
        return static_cast<int>(n->count()) - (exclude && n->contains(exclude) ? 1 : 0);
    }

    // As remove() would collapse the tree: a side emptied by the exclusion
    // hands its place to the other, whose halves become the primary ones.
    static DwindleShape shapeOf(const Node *n, uint64_t exclude) {
        if (n->isLeaf()) {
            const int c = countExcluding(n, exclude);
            return {c, c, 0};
        }
        const int l = countExcluding(n->a.get(), exclude), r = countExcluding(n->b.get(), exclude);
        if (l == 0) return shapeOf(n->b.get(), exclude);
        if (r == 0) return shapeOf(n->a.get(), exclude);
        return {l + r, l, r};
    }

    static const Node *effective(const Node *n, uint64_t exclude) {
        if (!n || countExcluding(n, exclude) == 0) return nullptr;
        if (n->isLeaf()) return n;
        if (countExcluding(n->a.get(), exclude) == 0) return effective(n->b.get(), exclude);
        if (countExcluding(n->b.get(), exclude) == 0) return effective(n->a.get(), exclude);
        return n;
    }

    // Turns a 2x2 the other way round: [(A/C) | (B/D)] <-> [(A|B) / (C|D)],
    // the same four cells split first along the other axis. Swapping the
    // two off-diagonal leaves and flipping transposed_ is the whole of it;
    // the halves' ratios must already agree (their line becomes the root),
    // so the new root takes theirs and they take the old root's. Only a
    // true grid (no half in columns); anything else is left alone.
    void transpose() {
        Node *R = root_.get();
        if (!R || R->isLeaf() || R->a->isLeaf() || R->b->isLeaf()) return;
        Node *P = R->a.get(), *Q = R->b.get();
        if (R->alongPrimary || R->alongSecondary || P->alongPrimary || Q->alongPrimary || P->alongSecondary || Q->alongSecondary) return;
        std::swap(P->b, Q->a);
        const float rootRatio = R->ratio;
        R->ratio = P->ratio;
        P->ratio = Q->ratio = rootRatio;
        transposed_ = !transposed_;
    }

    std::unique_ptr<Node> root_;
    // The 2x2 has been turned so its root divides the secondary axis (only
    // ever on a full 2x2; resetSplits() clears it).
    bool transposed_ = false;
    uint64_t generation_ = 0;
    DwindleGrid grid_;
};

}  // namespace stillwater::iface
