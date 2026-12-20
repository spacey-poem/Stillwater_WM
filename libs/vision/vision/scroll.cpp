#include "vision/scroll.hpp"

#include "vision/frame.hpp"
#include "vision/segment.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

namespace sw::vision {

namespace {
// Rows (or columns) each step keeps of the last.
constexpr int kOverlap = 64;
// Fewer matched rows than this and a shift isn't believed.
constexpr int kMinRows = 8;
constexpr int kScrollbarPx = 16;  // left out of registration at each side of a wide area
// Cells of the change grid (px).
constexpr int kCell = 8;
// Column strips a row is matched in.
constexpr int kStrips = 4;
}  // namespace

Shift registerVertical(ImageView a, ImageView b, Rect band, int maxShift, int expect, const std::vector<Rect> &mask) {
    Shift s;
    band = band.intersect(a.rect()).intersect(b.rect());
    // Not the area's sides: an overlay scrollbar shows there while it scrolls, in the same place in
    // every picture (it would match at any shift and spoil the true one).
    if (band.w >= 200) band.x += kScrollbarPx, band.w -= 2 * kScrollbarPx;
    const int h = band.h;
    if (h <= 0) return s;
    // Each row as kStrips column strips: a row matches another when at most
    // one strip differs (a caret, a spinner, a video beside the text) and a
    // strip with detail is among those that agree.
    const int strips = band.w >= 64 ? kStrips : 1;
    int allowed = strips > 1 ? 1 : 0;  // strips that may differ (the sticky bands; the search tries 0 first)
    std::vector<std::vector<uint64_t>> ha(static_cast<size_t>(strips)), hb(static_cast<size_t>(strips));
    std::vector<std::vector<uint8_t>> detail(static_cast<size_t>(strips));
    for (int k = 0; k < strips; ++k) {
        const int x0 = band.x + band.w * k / strips, x1 = band.x + band.w * (k + 1) / strips;
        const Rect sb{x0, band.y, x1 - x0, h};
        ha[size_t(k)] = rowHashes(a, sb, mask);
        hb[size_t(k)] = rowHashes(b, sb, mask);
        detail[size_t(k)].resize(size_t(h));
        // Detail that tells rows apart: not flat, and not the same as the rows above and below
        // (a scrollbar, a border, a vertical rule looks the same at any shift).
        const std::vector<uint64_t> &hk = hb[size_t(k)];
        for (int y = 0; y < h; ++y) {
            const bool alone = (y > 0 && hk[size_t(y - 1)] != hk[size_t(y)]) || (y + 1 < h && hk[size_t(y + 1)] != hk[size_t(y)]);
            detail[size_t(k)][size_t(y)] = alone && !rowFlat(b, band.y + y, x0, x1);
        }
    }
    // b's row yb shows a's row ya? 0 no, 1 yes, 2 alike but only flat agrees.
    auto match = [&](int yb, int ya) {
        int differ = 0;
        bool detailed = false;
        for (int k = 0; k < strips; ++k) {
            if (hb[size_t(k)][size_t(yb)] != ha[size_t(k)][size_t(ya)]) {
                if (++differ > allowed) return 0;
            } else if (detail[size_t(k)][size_t(yb)]) {
                detailed = true;
            }
        }
        return detailed ? 1 : 2;
    };
    int top = 0;
    while (top < h && match(top, top)) ++top;
    if (top == h) {
        s.same = true;
        s.confidence = 1;
        s.top = h;
        return s;
    }
    int bottom = 0;
    while (bottom < h - top && match(h - 1 - bottom, h - 1 - bottom)) ++bottom;
    // The moving part's detailed rows (in b).
    std::vector<uint8_t> rowDetail(static_cast<size_t>(h));
    for (int y = top; y < h - bottom; ++y)
        for (int k = 0; k < strips; ++k) rowDetail[size_t(y)] |= detail[size_t(k)][size_t(y)];
    maxShift = std::min(maxShift, h - bottom - top - 1);
    struct Best {
        int dy = 0, matched = -1, compared = 0, anyMatched = 0, anyCompared = 0;
    };
    auto search = [&](double minConf) {
        Best r;
        double bestScore = -1;
        for (int dy = 1; dy <= maxShift; ++dy) {
            int matched = 0, compared = 0;
            for (int y = top; y + dy < h - bottom; ++y) {
                if (!rowDetail[size_t(y)]) continue;
                // Alike only where it's plain (its detail under a live strip): says nothing.
                const int m = match(y, y + dy);
                if (m == 2) continue;
                ++compared;
                matched += m == 1;
            }
            // By matched rows weighted by how many of the compared matched: a long page of alike lines
            // (a list, a log) matches many rows at a wrong shift, but only some of them; a big step
            // leaves few rows to compare, all alike.
            const double score = compared ? double(matched) * matched / compared * matched / compared : 0;
            const bool better = matched >= kMinRows && matched >= minConf * compared &&
                                (score > bestScore + 1e-9 ||
                                 (score > bestScore - 1e-9 && expect > 0 && std::abs(dy - expect) < std::abs(r.dy - expect)));
            if (better) r.dy = dy, r.matched = matched, r.compared = compared, bestScore = score;
            if (r.matched < 0 && matched > r.anyMatched) r.anyMatched = matched, r.anyCompared = compared;
        }
        return r;
    };
    // Every strip alike first, and nearly every row: lines that differ only in one strip (a list's
    // numbers, beside a scrollbar) are told apart. Else a strip may differ (a caret or a spinner
    // beside the text, in what's left of a big step).
    const int tolerant = allowed;
    allowed = 0;
    Best best = search(0.9);
    if (best.matched < kMinRows && tolerant > 0) {
        allowed = tolerant;
        best = search(0);
    }
    s.top = top;
    s.bottom = bottom;
    if (best.matched < kMinRows) {
        s.compared = best.anyCompared;
        s.matched = best.anyMatched;
        return s;  // dy 0, not same: lost
    }
    s.dy = best.dy;
    s.matched = best.matched;
    s.compared = best.compared;
    s.confidence = best.compared ? double(best.matched) / best.compared : 0;
    return s;
}

Image transposed(ImageView v, Rect r) {
    r = r.intersect(v.rect());
    Image out(r.h, r.w);
    for (int y = 0; y < r.h; ++y) {
        const uint8_t *src = v.at(r.x, r.y + y);
        for (int x = 0; x < r.w; ++x) std::memcpy(out.row(x) + size_t(y) * 4, src + size_t(x) * 4, 4);
    }
    return out;
}

Shift registerHorizontal(ImageView a, ImageView b, Rect band, int maxShift, int expect, const std::vector<Rect> &mask) {
    band = band.intersect(a.rect()).intersect(b.rect());
    if (band.empty()) return {};
    const Image ta = transposed(a, band), tb = transposed(b, band);
    std::vector<Rect> m;
    for (const Rect &r : mask)
        if (const Rect q = r.intersect(band); !q.empty()) m.push_back({q.y - band.y, q.x - band.x, q.h, q.w});
    return registerVertical(ta.view(), tb.view(), {0, 0, band.h, band.w}, maxShift, expect, m);
}

std::optional<Container> findContainerH(ImageView a, ImageView b, int x, int y, std::string *why) {
    if (a.w != b.w || a.h != b.h || a.w <= 0) {
        if (why) *why = "the window changed size";
        return std::nullopt;
    }
    const Image ta = transposed(a, a.rect()), tb = transposed(b, b.rect());
    auto c = findContainer(ta.view(), tb.view(), y, x, why);
    if (!c) return c;
    c->rect = transposed(c->rect);
    for (Rect &l : c->live) l = transposed(l);
    return c;
}

bool popupBoxes(std::vector<uint8_t> &cell, int gw, int gh, int cellPx, int w, int h, int maxW, int maxH, std::vector<Rect> &out) {
    // Pop-ups are few: many boxes is a page that changed (or a wrong shift), not something over it.
    constexpr int kMaxBoxes = 4;
    out.clear();
    std::vector<int> stack;
    for (int i = 0; i < gw * gh; ++i) {
        if (cell[size_t(i)] != 1) continue;
        int cx0 = gw, cy0 = gh, cx1 = -1, cy1 = -1;
        stack.assign(1, i);
        cell[size_t(i)] = 2;
        while (!stack.empty()) {
            const int k = stack.back();
            stack.pop_back();
            const int cx = k % gw, cy = k / gw;
            cx0 = std::min(cx0, cx), cx1 = std::max(cx1, cx), cy0 = std::min(cy0, cy), cy1 = std::max(cy1, cy);
            for (int ny = cy - 1; ny <= cy + 1; ++ny)
                for (int nx = cx - 1; nx <= cx + 1; ++nx) {
                    if (nx < 0 || ny < 0 || nx >= gw || ny >= gh) continue;
                    uint8_t &n = cell[size_t(ny) * size_t(gw) + size_t(nx)];
                    if (n == 1) n = 2, stack.push_back(ny * gw + nx);
                }
        }
        const int bx = std::max(0, cx0 * cellPx - 2), bx1 = std::min(w, (cx1 + 1) * cellPx + 2);
        const int by = std::max(0, cy0 * cellPx - 2), by1 = std::min(h, (cy1 + 1) * cellPx + 2);
        if ((bx1 - bx) * 10 > maxW * 6 || (by1 - by) * 2 > maxH) return out.clear(), false;  // too big for a pop-up
        out.push_back({bx, by, bx1 - bx, by1 - by});
        if (int(out.size()) > kMaxBoxes) return out.clear(), false;
    }
    return true;
}

std::optional<Container> findContainer(ImageView a, ImageView b, int x, int y, std::string *why) {
    auto fail = [&](const char *m) -> std::optional<Container> {
        if (why) *why = m;
        return std::nullopt;
    };
    if (a.w != b.w || a.h != b.h || a.w <= 0) return fail("the window changed size");
    const int gw = (a.w + kCell - 1) / kCell, gh = (a.h + kCell - 1) / kCell;
    std::vector<uint8_t> changed(size_t(gw) * size_t(gh));
    for (int py = 0; py < a.h; ++py) {
        const uint8_t *ra = a.row(py), *rb = b.row(py);
        for (int px = 0; px < a.w; ++px)
            if (!alike(ra + px * 4, rb + px * 4, 8)) changed[size_t(py / kCell) * size_t(gw) + size_t(px / kCell)] = 1;
    }
    // The group of changed cells at (or nearest) the point; text leaves gaps.
    const std::vector<Rect> groups = cellGroups(changed, gw, gh, 3);
    const int cx = x / kCell, cy = y / kCell;
    const Rect *pick = nullptr;
    int pickDist = 1 << 30;
    for (const Rect &g : groups) {
        const int dx = cx < g.x ? g.x - cx : cx >= g.right() ? cx - g.right() + 1 : 0;
        const int dyc = cy < g.y ? g.y - cy : cy >= g.bottom() ? cy - g.bottom() + 1 : 0;
        const int d = std::max(dx, dyc);
        if (d < pickDist) pickDist = d, pick = &g;
    }
    if (!pick || pickDist > 4) return fail("nothing under the point moved");
    Rect r{pick->x * kCell, pick->y * kCell, pick->w * kCell, pick->h * kCell};
    r = r.intersect(a.rect());
    // To the pixel: the cells reach into what stayed (a header's rows).
    auto rowChanged = [&](int py) {
        for (int px = r.x; px < r.right(); ++px)
            if (!alike(a.at(px, py), b.at(px, py), 8)) return true;
        return false;
    };
    auto colChanged = [&](int px) {
        for (int py = r.y; py < r.bottom(); ++py)
            if (!alike(a.at(px, py), b.at(px, py), 8)) return true;
        return false;
    };
    while (r.h > 0 && !rowChanged(r.y)) ++r.y, --r.h;
    while (r.h > 0 && !rowChanged(r.bottom() - 1)) --r.h;
    while (r.w > 0 && !colChanged(r.x)) ++r.x, --r.w;
    while (r.w > 0 && !colChanged(r.right() - 1)) --r.w;
    if (r.h < 2 * kMinRows) return fail("too little moved under the point");
    Shift s = registerVertical(a, b, r, r.h - kMinRows);
    if (s.dy <= 0 || s.confidence < 0.6) return fail("it changed but didn't scroll");

    // Columns beside it that didn't change but moved with it all the same: the same text in every
    // row ("Line 1", "Line 2": "Line" didn't change). A column with detail whose rows are a's rows
    // dy below joins; flat ones are left to the snap to the border.
    // Flat gaps between words (up to kGap, of the area's own background) are crossed when such a
    // column lies past them; a gap of another colour is a border (a sidebar beyond it).
    uint32_t bg = 0;
    {
        std::vector<std::pair<uint32_t, int>> seen;
        for (int py = r.y; py < r.bottom(); py += 3)
            for (int px = r.x; px < r.right(); px += 3) {
                const uint8_t *q = b.at(px, py);
                const uint32_t k = uint32_t(q[0] >> 3) << 10 | uint32_t(q[1] >> 3) << 5 | uint32_t(q[2] >> 3);
                auto it = std::find_if(seen.begin(), seen.end(), [&](const auto &e) { return e.first == k; });
                if (it == seen.end()) {
                    if (seen.size() < 4096) seen.push_back({k, 1});
                } else {
                    ++it->second;
                }
            }
        int most = 0;
        for (const auto &[k, n] : seen)
            if (n > most) most = n, bg = k;
    }
    auto isBg = [&](const uint8_t *q) {
        const uint8_t want[3] = {uint8_t((bg >> 10 & 31) << 3 | 4), uint8_t((bg >> 5 & 31) << 3 | 4), uint8_t((bg & 31) << 3 | 4)};
        return alike(q, want, 8);
    };
    auto movesWith = [&](int px) {  // 0 no, 1 yes, 2 a flat gap of the background
        if (colFlat(b, px, r.y, r.bottom())) return isBg(b.at(px, r.y + r.h / 2)) ? 2 : 0;
        int n = 0, ok = 0;
        for (int py = r.y + s.top; py + s.dy < r.bottom() - s.bottom; ++py, ++n) ok += alike(b.at(px, py), a.at(px, py + s.dy), 8);
        return n > 0 && ok * 10 >= n * 9 ? 1 : 0;
    };
    constexpr int kGap = 32;
    for (int px = r.x - 1, flat = 0; px >= 0 && flat <= kGap; --px) {
        const int m = movesWith(px);
        if (m == 0) break;
        if (m == 2) ++flat;
        else flat = 0, r.w += r.x - px, r.x = px;
    }
    for (int px = r.right(), flat = 0; px < a.w && flat <= kGap; ++px) {
        const int m = movesWith(px);
        if (m == 0) break;
        if (m == 2) ++flat;
        else flat = 0, r.w = px + 1 - r.x;
    }

    // Columns (16 px strips) that changed but didn't move by dy: live, not
    // the container's (trimmed off when at its sides).
    constexpr int kStrip = 16;
    const int strips = (r.w + kStrip - 1) / kStrip;
    std::vector<uint8_t> moves(static_cast<size_t>(strips));
    for (int i = 0; i < strips; ++i) {
        const Rect band{r.x + i * kStrip, r.y, std::min(kStrip, r.right() - (r.x + i * kStrip)), r.h};
        const std::vector<uint64_t> ha = rowHashes(a, band), hb = rowHashes(b, band);
        int matched = 0, compared = 0, differ = 0;
        for (int yy = 0; yy + s.dy < band.h; ++yy) {
            differ += ha[size_t(yy)] != hb[size_t(yy)];
            if (rowFlat(b, band.y + yy, band.x, band.right())) continue;
            ++compared;
            matched += hb[size_t(yy)] == ha[size_t(yy + s.dy)];
        }
        // Unchanged strips (flat, or a still margin) are fine; changed ones must move.
        moves[size_t(i)] = differ == 0 || compared == 0 || matched * 2 >= compared;
    }
    int first = 0, last = strips - 1;
    while (first < last && !moves[size_t(first)]) ++first;
    while (last > first && !moves[size_t(last)]) --last;
    const int x0 = r.x + first * kStrip, x1 = std::min(r.right(), r.x + (last + 1) * kStrip);
    r = {x0, r.y, x1 - x0, r.h};
    r = snapToEdges(a, r, a.rect());
    s = registerVertical(a, b, r, r.h - kMinRows, s.dy);
    if (s.dy <= 0 || s.confidence < 0.6) return fail("it changed but didn't scroll");

    Container c;
    c.rect = r;
    c.dy = s.dy;
    c.top = s.top;
    c.bottom = s.bottom;
    c.confidence = s.confidence;
    // Live: cells of the container that changed and aren't a's cells moved up by dy.
    const int lw = (r.w + kCell - 1) / kCell, lh = (r.h + kCell - 1) / kCell;
    std::vector<uint8_t> live(size_t(lw) * size_t(lh));
    for (int py = r.y + s.top; py < r.bottom() - s.bottom; ++py) {
        const int src = py + s.dy;
        for (int px = r.x; px < r.right(); ++px) {
            if (alike(a.at(px, py), b.at(px, py), 8)) continue;
            if (src < r.bottom() - s.bottom && alike(a.at(px, src), b.at(px, py), 8)) continue;
            if (src >= r.bottom() - s.bottom) continue;  // newly shown: nothing to compare with
            live[size_t((py - r.y) / kCell) * size_t(lw) + size_t((px - r.x) / kCell)] = 1;
        }
    }
    for (const Rect &g : cellGroups(live, lw, lh, 1)) {
        // A few stray cells (antialiasing at a fractional scale) aren't live content.
        if (g.w * g.h < 2) continue;
        c.live.push_back(Rect{r.x + g.x * kCell, r.y + g.y * kCell, g.w * kCell, g.h * kCell}.intersect(r));
    }
    return c;
}

void Stitcher::begin(ImageView first, Rect rect, int bottom, int cap) {
    rect_ = rect.intersect(first.rect());
    bottom_ = std::clamp(bottom, 0, std::max(rect_.h - 1, 0));
    cap_ = std::max(cap, 1);
    capped_ = false;
    rows_.clear();
    rows_.reserve(size_t(cap_ + rect_.h) * rowBytes());  // view() stays valid (untouched pages cost nothing)
    append(first, 0, rect_.h - bottom_);
}

bool Stitcher::add(ImageView frame, int dy) {
    const int end = rect_.h - bottom_;
    dy = std::clamp(dy, 0, end);
    append(frame, end - dy, end);
    return !capped_;
}

int Stitcher::repair(ImageView f, int dy, int top) {
    const int end = rect_.h - bottom_, H = height();
    dy = std::clamp(dy, 0, end);
    top = std::clamp(top, 0, end);
    if (f.w < rect_.right() || f.h < rect_.bottom() || end - dy <= top || H == 0) return 0;
    // Differences on a grid of kCell px cells, over the rows seen again: frame row y is kept row H - end + y + dy.
    constexpr int kCell = 8, kDiff = 60;
    const int y0 = std::max(top, end - dy - H), y1 = end - dy;
    if (y1 <= y0) return 0;
    const int gw = (rect_.w + kCell - 1) / kCell, gh = (y1 - y0 + kCell - 1) / kCell;
    std::vector<uint8_t> cell(size_t(gw) * size_t(gh), 0);
    int count = 0;
    for (int y = y0; y < y1; ++y) {
        const uint8_t *a = f.at(rect_.x, rect_.y + y);
        const uint8_t *b = rows_.data() + size_t(H - end + y + dy) * rowBytes();
        for (int x = 0; x < rect_.w; ++x) {
            const uint8_t *p = a + x * 4, *q = b + x * 4;
            if (std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]) <= kDiff) continue;
            uint8_t &c = cell[size_t((y - y0) / kCell) * size_t(gw) + size_t(x / kCell)];
            count += !c;
            c = 1;
        }
    }
    if (count == 0 || count * 4 > gw * gh) return 0;  // nothing, or the page changed
    std::vector<Rect> boxes;
    if (!popupBoxes(cell, gw, gh, kCell, rect_.w, y1 - y0, rect_.w, end - top, boxes)) return 0;
    for (const Rect &b : boxes)
        for (int y = y0 + b.y; y < y0 + b.bottom(); ++y)
            std::memcpy(rows_.data() + size_t(H - end + y + dy) * rowBytes() + size_t(b.x) * 4, f.at(rect_.x + b.x, rect_.y + y), size_t(b.w) * 4);
    return int(boxes.size());
}

void Stitcher::finish(ImageView last) {
    const bool was = capped_;
    capped_ = false;  // the footer always goes on
    const int keep = cap_;
    cap_ = height() + bottom_;
    append(last, rect_.h - bottom_, rect_.h);
    cap_ = keep;
    capped_ = was;
}

void Stitcher::append(ImageView f, int y0, int y1) {
    if (f.w < rect_.right() || f.h < rect_.bottom()) return;
    for (int y = y0; y < y1; ++y) {
        if (height() >= cap_) {
            capped_ = true;
            return;
        }
        const uint8_t *src = f.at(rect_.x, rect_.y + y);
        rows_.insert(rows_.end(), src, src + rowBytes());
    }
}

Image Stitcher::take() {
    Image out;
    out.w = rect_.w;
    out.h = height();
    out.px = std::move(rows_);
    rows_.clear();
    return out;
}

void Canvas::grow(int w, int h, bool ranked) {
    if (w <= cw_ && h <= ch_) return;
    const int nw = w > cw_ ? std::max(w, cw_ + cw_ / 2) : cw_, nh = h > ch_ ? std::max(h, ch_ + ch_ / 2) : ch_;
    std::vector<uint8_t> px(size_t(nw) * size_t(nh) * 4), set;
    std::vector<int32_t> rank;
    if (ranked) rank.assign(size_t(nw) * size_t(nh), kFirst);
    else set.assign(size_t(nw) * size_t(nh), 0);
    for (int y = 0; y < h_; ++y) {
        std::memcpy(px.data() + size_t(y) * size_t(nw) * 4, px_.data() + size_t(y) * size_t(cw_) * 4, size_t(w_) * 4);
        if (ranked) std::memcpy(rank.data() + size_t(y) * size_t(nw), rank_.data() + size_t(y) * size_t(cw_), size_t(w_) * 4);
        else std::memcpy(set.data() + size_t(y) * size_t(nw), set_.data() + size_t(y) * size_t(cw_), size_t(w_));
    }
    px_ = std::move(px), set_ = std::move(set), rank_ = std::move(rank), cw_ = nw, ch_ = nh;
}

bool Canvas::covered(int x, int y) const {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return false;
    const size_t i = size_t(y) * size_t(cw_) + size_t(x);
    return rank_.empty() ? set_[i] != 0 : rank_[i] != kFirst;
}

void Canvas::put(ImageView f, Rect src, int x, int y, int rank) {
    src = src.intersect(f.rect());
    if (src.empty() || x < 0 || y < 0) return;
    const bool ranked = rank != kFirst;
    if (cw_ == 0) w_ = h_ = 0;
    grow(x + src.w, y + src.h, ranked || !rank_.empty());
    for (int r = 0; r < src.h; ++r) {
        const uint8_t *from = f.at(src.x, src.y + r);
        uint8_t *to = at(x, y + r);
        const size_t i0 = size_t(y + r) * size_t(cw_) + size_t(x);
        if (rank_.empty()) {
            uint8_t *mask = set_.data() + i0;
            for (int c = 0; c < src.w; ++c)
                if (!mask[c]) mask[c] = 1, std::memcpy(to + size_t(c) * 4, from + size_t(c) * 4, 4);
        } else {
            int32_t *k = rank_.data() + i0;
            for (int c = 0; c < src.w; ++c)
                if (k[c] == kFirst || (ranked && rank >= k[c])) k[c] = ranked ? rank : kFirst + 1, std::memcpy(to + size_t(c) * 4, from + size_t(c) * 4, 4);
        }
    }
    w_ = std::max(w_, x + src.w), h_ = std::max(h_, y + src.h);
}

void Mosaic::begin(ImageView first, Rect area, Bands bands, int maxW, int maxH) {
    area_ = area.intersect(first.rect());
    b_.left = std::clamp(bands.left, 0, std::max(area_.w - 1, 0));
    b_.right = std::clamp(bands.right, 0, std::max(area_.w - b_.left - 1, 0));
    b_.top = std::clamp(bands.top, 0, std::max(area_.h - 1, 0));
    b_.bottom = std::clamp(bands.bottom, 0, std::max(area_.h - b_.top - 1, 0));
    body_r_ = {area_.x + b_.left, area_.y + b_.top, area_.w - b_.left - b_.right, area_.h - b_.top - b_.bottom};
    maxW_ = std::max(maxW, 1), maxH_ = std::max(maxH, 1);
    body_ = top_ = bottom_ = left_ = right_ = tl_ = tr_ = bl_ = br_ = Canvas();
    if (!body_r_.empty()) std::memcpy(bg_, first.at(body_r_.x, body_r_.y), 4);
    bg_[3] = 255;
    add(first, 0, 0);
}

bool Mosaic::add(ImageView f, int ox, int oy) {
    if (f.w < area_.right() || f.h < area_.bottom() || body_r_.empty()) return false;
    ox = std::max(ox, 0), oy = std::max(oy, 0);
    const Rect &r = body_r_;
    // What fits under the cap.
    const int w = std::min(r.w, maxW_ - ox), h = std::min(r.h, maxH_ - oy);
    if (w <= 0 || h <= 0) return false;
    const int L = b_.left, R = b_.right, T = b_.top, B = b_.bottom;
    body_.put(f, {r.x, r.y, w, h}, ox, oy);
    // Each band from the picture nearest its edge (ranks: the topmost for the header, and so on).
    if (T) top_.put(f, {r.x, area_.y, w, T}, ox, 0, -oy);
    if (B) bottom_.put(f, {r.x, r.bottom(), w, B}, ox, 0, oy);
    if (L) left_.put(f, {area_.x, r.y, L, h}, 0, oy, -ox);
    if (R) right_.put(f, {r.right(), r.y, R, h}, 0, oy, ox);
    if (L && T) tl_.put(f, {area_.x, area_.y, L, T}, 0, 0, -ox - oy);
    if (R && T) tr_.put(f, {r.right(), area_.y, R, T}, 0, 0, ox - oy);
    if (L && B) bl_.put(f, {area_.x, r.bottom(), L, B}, 0, 0, oy - ox);
    if (R && B) br_.put(f, {r.right(), r.bottom(), R, B}, 0, 0, ox + oy);
    return w == r.w && h == r.h;
}

int Mosaic::repair(ImageView f, int ox, int oy) {
    const Rect &r = body_r_;
    if (f.w < area_.right() || f.h < area_.bottom() || r.empty()) return 0;
    ox = std::max(ox, 0), oy = std::max(oy, 0);
    constexpr int kDiff = 60;
    const int gw = (r.w + kCell - 1) / kCell, gh = (r.h + kCell - 1) / kCell;
    std::vector<uint8_t> cell(size_t(gw) * size_t(gh), 0), seen(size_t(gw) * size_t(gh), 0);
    int count = 0, cells = 0;
    for (int y = 0; y < r.h; ++y) {
        const uint8_t *a = f.at(r.x, r.y + y);
        for (int x = 0; x < r.w; ++x) {
            if (!body_.covered(ox + x, oy + y)) continue;
            const size_t ci = size_t(y / kCell) * size_t(gw) + size_t(x / kCell);
            cells += !seen[ci];
            seen[ci] = 1;
            const uint8_t *p = a + x * 4, *q = body_.at(ox + x, oy + y);
            if (std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]) <= kDiff) continue;
            count += !cell[ci];
            cell[ci] = 1;
        }
    }
    if (count == 0 || count * 4 > cells) return 0;  // nothing, or the page changed
    std::vector<Rect> boxes;
    if (!popupBoxes(cell, gw, gh, kCell, r.w, r.h, r.w, r.h, boxes)) return 0;
    for (const Rect &b : boxes)
        for (int y = b.y; y < b.bottom(); ++y)
            for (int x = b.x; x < b.right(); ++x)
                if (body_.covered(ox + x, oy + y)) std::memcpy(body_.at(ox + x, oy + y), f.at(r.x + x, r.y + y), 4);
    return int(boxes.size());
}

Image Mosaic::take() const {
    const int L = b_.left, R = b_.right, T = b_.top, B = b_.bottom;
    const int W = body_.width(), H = body_.height();
    Image out(L + W + R, T + H + B);
    if (out.w <= 0 || out.h <= 0) return {};
    for (int y = 0; y < out.h; ++y)
        for (int x = 0; x < out.w; ++x) std::memcpy(out.row(y) + size_t(x) * 4, bg_, 4);
    auto blit = [&](const Canvas &c, int dx, int dy, int maxW, int maxH) {
        for (int y = 0; y < std::min(c.height(), maxH); ++y)
            for (int x = 0; x < std::min(c.width(), maxW); ++x)
                if (c.covered(x, y)) std::memcpy(out.row(dy + y) + size_t(dx + x) * 4, c.at(x, y), 4);
    };
    blit(tl_, 0, 0, L, T);
    blit(top_, L, 0, W, T);
    blit(tr_, L + W, 0, R, T);
    blit(left_, 0, T, L, H);
    blit(body_, L, T, W, H);
    blit(right_, L + W, T, R, H);
    blit(bl_, 0, T + H, L, B);
    blit(bottom_, L, T + H, W, B);
    blit(br_, L + W, T + H, R, B);
    return out;
}

namespace {
Image copyOf(ImageView v) {
    Image out(v.w, v.h);
    for (int y = 0; y < v.h; ++y) std::memcpy(out.row(y), v.row(y), size_t(v.w) * 4);
    return out;
}
}  // namespace

bool combineAreas(const Container &v, const Container &h, Rect &area, Mosaic::Bands &bands) {
    const Rect both = v.rect.intersect(h.rect);
    const long long inter = (long long)both.w * both.h, small = std::min((long long)v.rect.w * v.rect.h, (long long)h.rect.w * h.rect.h);
    if (both.empty() || inter * 2 < small) return false;
    area = v.rect.unite(h.rect);
    bands.top = std::max(0, v.rect.y + v.top - area.y);
    bands.bottom = std::max(0, area.bottom() - (v.rect.bottom() - v.bottom));
    bands.left = std::max(0, h.rect.x + h.top - area.x);
    bands.right = std::max(0, area.right() - (h.rect.right() - h.bottom));
    return bands.left + bands.right < area.w && bands.top + bands.bottom < area.h;
}

void Scan::begin(ImageView first, Rect area, Mosaic::Bands bands, bool vertical, int maxW, int maxH, std::vector<Rect> live) {
    *this = Scan();
    area_ = area.intersect(first.rect());
    vertical_ = vertical;
    live_ = std::move(live);
    mosaic_.begin(first, area_, bands, maxW, maxH);
    const Rect body = mosaic_.body();
    stepX_ = std::max(body.w - kOverlap, 16);
    stepY_ = std::max(body.h - kOverlap, 16);
    dir_ = vertical ? Dir::Down : Dir::Right;
    prev_ = copyOf(first);
    pictures_ = 1;
}

Scan::Move Scan::next() const {
    switch (dir_) {
    case Dir::Down: return {0, maxOy_ >= 0 ? std::max(1, std::min(stepY_, maxOy_ - oy_)) : stepY_};
    case Dir::Up: return {0, -std::max(1, std::min(stepY_, oy_))};
    case Dir::Right: break;
    }
    return {stepX_, 0};
}

Scan::Result Scan::turn() {
    if (!vertical_ || lastColumn_) return Result::End;
    dir_ = Dir::Right;
    still_ = 0;
    return Result::More;
}

Scan::Result Scan::feed(ImageView cur) {
    mended_ = 0;
    const Move want = next();
    const Rect body = mosaic_.body();
    Shift s;
    switch (dir_) {
    case Dir::Down: s = registerVertical(prev_.view(), cur, area_, body.h, want.dy, live_); break;
    case Dir::Up: s = registerVertical(cur, prev_.view(), area_, body.h, -want.dy, live_); break;  // it came down: b, a swapped
    case Dir::Right: s = registerHorizontal(prev_.view(), cur, area_, body.w, want.dx, live_); break;
    }
    last_ = s;
    if (s.same) {
        // The end of the way: a column's bottom (twice, as a scroll may come late), the top, the right.
        if (dir_ == Dir::Up) {
            oy_ = 0;
            return turn();
        }
        if (++still_ < 2) return Result::More;
        if (dir_ == Dir::Down) {
            maxOy_ = oy_;
            return turn();
        }
        return Result::End;
    }
    if (s.dy <= 0 || s.confidence < 0.5) return Result::Lost;
    still_ = 0;
    const Dir was = dir_;
    switch (dir_) {
    case Dir::Down: oy_ += s.dy; break;
    case Dir::Up: oy_ = oy_ - s.dy <= 2 ? 0 : oy_ - s.dy; break;  // asked to land on the top: a px off is the measure's
    case Dir::Right:
        ox_ += s.dy;
        ++columns_;
        // Short of the step: the right end is in this column (no further scroll past it: a browser
        // takes a push past the side for "back" or "forward").
        if (s.dy * 2 < want.dx) lastColumn_ = true;
        if (vertical_) dir_ = oy_ > 0 ? Dir::Up : Dir::Down;
        break;
    }
    mended_ = mosaic_.repair(cur, ox_, oy_);
    const bool room = mosaic_.add(cur, ox_, oy_);
    prev_ = copyOf(cur);
    ++pictures_;
    if (!room) return Result::Cap;
    if (was == Dir::Right && !vertical_ && lastColumn_) return Result::End;
    if (was == Dir::Down && maxOy_ >= 0 && oy_ >= maxOy_ - 2) return turn();
    if (was == Dir::Up && oy_ == 0) return turn();
    return Result::More;
}

}  // namespace sw::vision
