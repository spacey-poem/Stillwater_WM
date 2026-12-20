#pragma once
// Plain RGBA pictures and rectangles for the vision code (scroll capture, and
// later the UI map). No toolkit: rows top first, 4 bytes a pixel.

#include <algorithm>
#include <cstdint>
#include <vector>

namespace sw::vision {

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool empty() const { return w <= 0 || h <= 0; }
    int right() const { return x + w; }
    int bottom() const { return y + h; }
    bool contains(int px, int py) const { return px >= x && py >= y && px < right() && py < bottom(); }
    Rect intersect(const Rect &o) const {
        const int x0 = std::max(x, o.x), y0 = std::max(y, o.y);
        const int x1 = std::min(right(), o.right()), y1 = std::min(bottom(), o.bottom());
        return x1 > x0 && y1 > y0 ? Rect{x0, y0, x1 - x0, y1 - y0} : Rect{};
    }
    Rect unite(const Rect &o) const {
        if (empty()) return o;
        if (o.empty()) return *this;
        const int x0 = std::min(x, o.x), y0 = std::min(y, o.y);
        return {x0, y0, std::max(right(), o.right()) - x0, std::max(bottom(), o.bottom()) - y0};
    }
    bool operator==(const Rect &o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
};

// Borrowed pixels.
struct ImageView {
    const uint8_t *px = nullptr;
    int w = 0, h = 0, stride = 0;
    const uint8_t *row(int y) const { return px + size_t(y) * size_t(stride); }
    const uint8_t *at(int x, int y) const { return row(y) + size_t(x) * 4; }
    Rect rect() const { return {0, 0, w, h}; }
};

// Owned pixels (stride w*4).
struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    Image() = default;
    Image(int width, int height) : w(width), h(height), px(size_t(width) * size_t(height) * 4) {}
    ImageView view() const { return {px.data(), w, h, w * 4}; }
    uint8_t *row(int y) { return px.data() + size_t(y) * size_t(w) * 4; }
};

}  // namespace sw::vision
