#include "vision/frame.hpp"

#include <cmath>

namespace sw::vision {

std::vector<uint64_t> rowHashes(ImageView img, Rect band) { return rowHashes(img, band, {}); }

std::vector<uint64_t> rowHashes(ImageView img, Rect band, const std::vector<Rect> &mask) {
    band = band.intersect(img.rect());
    std::vector<uint64_t> out(size_t(std::max(band.h, 0)));
    for (int y = 0; y < band.h; ++y) {
        const uint8_t *p = img.at(band.x, band.y + y);
        uint64_t h = 1469598103934665603ull;  // FNV-1a
        // Columns of this row inside the mask.
        std::vector<std::pair<int, int>> skip;
        for (const Rect &m : mask)
            if (band.y + y >= m.y && band.y + y < m.bottom()) skip.push_back({m.x - band.x, m.right() - band.x});
        for (int x = 0; x < band.w; ++x, p += 4) {
            bool masked = false;
            for (auto [s0, s1] : skip) masked |= x >= s0 && x < s1;
            if (masked) continue;
            const uint32_t v = (uint32_t(p[0] >> 1) << 16) | (uint32_t(p[1] >> 1) << 8) | uint32_t(p[2] >> 1);
            h = (h ^ v) * 1099511628211ull;
        }
        out[size_t(y)] = h;
    }
    return out;
}

std::vector<uint8_t> luma(ImageView img, Rect band) {
    band = band.intersect(img.rect());
    std::vector<uint8_t> out(size_t(std::max(band.w, 0)) * size_t(std::max(band.h, 0)));
    for (int y = 0; y < band.h; ++y) {
        const uint8_t *p = img.at(band.x, band.y + y);
        uint8_t *o = out.data() + size_t(y) * size_t(band.w);
        for (int x = 0; x < band.w; ++x, p += 4) o[x] = uint8_t((77 * p[0] + 150 * p[1] + 29 * p[2]) >> 8);
    }
    return out;
}

std::vector<uint8_t> edges(ImageView img, Rect band) {
    band = band.intersect(img.rect());
    const int w = band.w, h = band.h;
    const std::vector<uint8_t> g = luma(img, band);
    std::vector<uint8_t> out(g.size());
    for (int y = 1; y + 1 < h; ++y) {
        for (int x = 1; x + 1 < w; ++x) {
            auto at = [&](int dx, int dy) { return int(g[size_t(y + dy) * size_t(w) + size_t(x + dx)]); };
            const int gx = -at(-1, -1) - 2 * at(-1, 0) - at(-1, 1) + at(1, -1) + 2 * at(1, 0) + at(1, 1);
            const int gy = -at(-1, -1) - 2 * at(0, -1) - at(1, -1) + at(-1, 1) + 2 * at(0, 1) + at(1, 1);
            // |g| max is 4*255*sqrt(2): /4 keeps a hard edge near 255.
            const int m = int(std::lround(std::sqrt(double(gx * gx + gy * gy)) / 4.0));
            out[size_t(y) * size_t(w) + size_t(x)] = uint8_t(std::min(m, 255));
        }
    }
    return out;
}

}  // namespace sw::vision
