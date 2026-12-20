#include "vision/segment.hpp"

#include "vision/frame.hpp"

namespace sw::vision {

bool rowFlat(ImageView img, int y, int x0, int x1, int tol) {
    if (y < 0 || y >= img.h) return false;
    x0 = std::max(x0, 0);
    x1 = std::min(x1, img.w);
    if (x1 <= x0) return false;
    const uint8_t *first = img.at(x0, y);
    for (int x = x0 + 1; x < x1; ++x)
        if (!alike(first, img.at(x, y), tol)) return false;
    return true;
}

bool colFlat(ImageView img, int x, int y0, int y1, int tol) {
    if (x < 0 || x >= img.w) return false;
    y0 = std::max(y0, 0);
    y1 = std::min(y1, img.h);
    if (y1 <= y0) return false;
    const uint8_t *first = img.at(x, y0);
    for (int y = y0 + 1; y < y1; ++y)
        if (!alike(first, img.at(x, y), tol)) return false;
    return true;
}

std::vector<Rect> flatBands(ImageView img, Rect band, int minHeight, int tol) {
    band = band.intersect(img.rect());
    std::vector<Rect> out;
    int start = -1;
    for (int y = band.y; y <= band.bottom(); ++y) {
        const bool flat = y < band.bottom() && rowFlat(img, y, band.x, band.right(), tol);
        if (flat && start < 0) start = y;
        if (!flat && start >= 0) {
            if (y - start >= minHeight) out.push_back({band.x, start, band.w, y - start});
            start = -1;
        }
    }
    return out;
}

Rect snapToEdges(ImageView img, Rect r, Rect limit, int tol) {
    limit = limit.intersect(img.rect());
    r = r.intersect(limit);
    if (r.empty()) return r;
    // The area's background: the colour of its first flat row (between lines
    // of text), else of its first flat column. None: margins can't be told.
    const uint8_t *bg = nullptr;
    for (int y = r.y; y < r.bottom() && !bg; ++y)
        if (rowFlat(img, y, r.x, r.right(), tol)) bg = img.at(r.x, y);
    for (int x = r.x; x < r.right() && !bg; ++x)
        if (colFlat(img, x, r.y, r.bottom(), tol)) bg = img.at(x, r.y);
    // A flat line joins when it continues the flat line inside it (same
    // colour), or when the line inside has detail and it is the background:
    // a margin. A border (another colour) stops it.
    auto colJoins = [&](int x, int inner) {
        if (!colFlat(img, x, r.y, r.bottom(), tol)) return false;
        if (colFlat(img, inner, r.y, r.bottom(), tol)) return alike(img.at(x, r.y), img.at(inner, r.y), tol);
        return bg && alike(img.at(x, r.y), bg, tol);
    };
    // Columns first (rows then span the final width).
    while (r.x > limit.x && colJoins(r.x - 1, r.x)) --r.x, ++r.w;
    while (r.right() < limit.right() && colJoins(r.right(), r.right() - 1)) ++r.w;
    auto rowJoins = [&](int y, int inner) {
        if (!rowFlat(img, y, r.x, r.right(), tol)) return false;
        if (rowFlat(img, inner, r.x, r.right(), tol)) return alike(img.at(r.x, y), img.at(r.x, inner), tol);
        return bg && alike(img.at(r.x, y), bg, tol);
    };
    while (r.y > limit.y && rowJoins(r.y - 1, r.y)) --r.y, ++r.h;
    while (r.bottom() < limit.bottom() && rowJoins(r.bottom(), r.bottom() - 1)) ++r.h;
    return r;
}

std::vector<Rect> cellGroups(const std::vector<uint8_t> &cells, int gw, int gh, int gap) {
    std::vector<Rect> out;
    std::vector<uint8_t> seen(cells.size());
    std::vector<int> stack;
    for (int i = 0; i < gw * gh; ++i) {
        if (!cells[size_t(i)] || seen[size_t(i)]) continue;
        Rect box{i % gw, i / gw, 1, 1};
        seen[size_t(i)] = 1;
        stack.push_back(i);
        while (!stack.empty()) {
            const int c = stack.back();
            stack.pop_back();
            const int cx = c % gw, cy = c / gw;
            box = box.unite({cx, cy, 1, 1});
            for (int dy = -1 - gap; dy <= 1 + gap; ++dy) {
                for (int dx = -1 - gap; dx <= 1 + gap; ++dx) {
                    const int nx = cx + dx, ny = cy + dy;
                    if (nx < 0 || ny < 0 || nx >= gw || ny >= gh) continue;
                    const size_t n = size_t(ny) * size_t(gw) + size_t(nx);
                    if (cells[n] && !seen[n]) {
                        seen[n] = 1;
                        stack.push_back(int(n));
                    }
                }
            }
        }
        out.push_back(box);
    }
    return out;
}

}  // namespace sw::vision
