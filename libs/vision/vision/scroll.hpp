#pragma once
// Scroll capture's measuring (vertical, horizontal, both): how far a scrolled area moved
// between two pictures, which area under a point scrolls at all, and the
// tall picture made from the steps. The pixels decide; what clients say they
// redrew is only a hint for when to look (the glue).

#include "vision/image.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sw::vision {

struct Shift {
    int dy = 0;            // b's row y shows what a's row y+dy showed (scrolled down by dy)
    int top = 0;           // rows at the top that didn't move (a sticky header)
    int bottom = 0;        // rows at the bottom that didn't move (a sticky footer)
    int matched = 0;       // detailed rows that matched at dy
    int compared = 0;      // detailed rows looked at
    double confidence = 0; // matched / compared
    bool same = false;     // every row of the band is unchanged
};

// How far `band`'s content moved up from `a` to `b`, trying shifts 1..maxShift.
// Flat rows can't tell one shift from another and are left out; at an equal
// score the shift nearest `expect` wins (0: the smallest).
// `mask`: live regions (screen px) left out of both pictures.
Shift registerVertical(ImageView a, ImageView b, Rect band, int maxShift, int expect = 0, const std::vector<Rect> &mask = {});

// The same sideways: b's column x shows what a's column x+dy showed (scrolled right by dy);
// top/bottom are the columns at the left/right that didn't move. (registerVertical on the band
// turned on its side.)
Shift registerHorizontal(ImageView a, ImageView b, Rect band, int maxShift, int expect = 0, const std::vector<Rect> &mask = {});

// `r` of `v` turned on its side: the result's pixel (x, y) is v's (r.x + y, r.y + x).
Image transposed(ImageView v, Rect r);
inline Rect transposed(Rect r) { return {r.y, r.x, r.h, r.w}; }

// The scrolling area found under a point.
struct Container {
    Rect rect;               // in the picture's px
    int dy = 0;              // how far the probe's scroll moved it
    int top = 0, bottom = 0; // its rows that stay put (sticky header and footer)
    double confidence = 0;
    std::vector<Rect> live;  // what changed but didn't move with it (video, spinner, caret)
};

// From the pictures before (a) and after (b) a downward scroll at (x, y):
// the area that moved there. None (and `why`) if nothing under the point moved.
std::optional<Container> findContainer(ImageView a, ImageView b, int x, int y, std::string *why = nullptr);
// The same for a scroll to the right: `dy` is how far it moved sideways, `top`/`bottom` the
// columns at its left/right that stay put.
std::optional<Container> findContainerH(ImageView a, ImageView b, int x, int y, std::string *why = nullptr);

// Pop-up boxes in a grid of changed cells (1 = changed; the grid is used up): each group of touching
// cells as a box in px from the grid's origin, grown by 2 px, within w x h. False (no boxes) when one is
// too big for a pop-up (wider than 60% of maxW, taller than half of maxH) or there are more than 4.
bool popupBoxes(std::vector<uint8_t> &cell, int gw, int gh, int cellPx, int w, int h, int maxW, int maxH, std::vector<Rect> &out);

// The tall picture: the container's rows of the first frame, then each
// step's newly shown rows, then the last frame's footer.
class Stitcher {
public:
    // `bottom`: the container's footer rows (left for finish()). `cap`: the most rows kept.
    void begin(ImageView first, Rect rect, int bottom, int cap);
    // Appends the rows a step of `dy` showed. False once the cap is reached.
    bool add(ImageView frame, int dy);
    // Before add(): the rows `frame` shows again (below the area's `top` sticky rows) compared with
    // what was kept; a small box that differs (a pop-up, a tooltip, a link's status bubble that was
    // there for one picture) is taken from `frame` instead. Nothing when much differs (the page
    // changed: not a pop-up). The boxes mended.
    int repair(ImageView frame, int dy, int top);
    // What is kept so far. Its pixels stay where they are until take() (room for the cap is held).
    ImageView view() const { return {rows_.data(), rect_.w, height(), rect_.w * 4}; }
    // Appends the footer from the last frame.
    void finish(ImageView last);
    int height() const { return rowBytes() ? int(rows_.size() / rowBytes()) : 0; }
    bool capped() const { return capped_; }
    Image take();

private:
    size_t rowBytes() const { return size_t(rect_.w) * 4; }
    void append(ImageView f, int y0, int y1);
    Rect rect_;
    int bottom_ = 0, cap_ = 0;
    bool capped_ = false;
    std::vector<uint8_t> rows_;
};

// A growing picture. Each pixel is written once (the first picture to show it wins, as the Stitcher
// keeps rows it has), or, given a rank, by the picture that ranks highest there (a tie: the later).
class Canvas {
public:
    static constexpr int kFirst = INT32_MIN;
    // f's `src` at (x, y) of the canvas; grows to fit.
    void put(ImageView f, Rect src, int x, int y, int rank = kFirst);
    int width() const { return w_; }
    int height() const { return h_; }
    bool covered(int x, int y) const;
    uint8_t *at(int x, int y) { return px_.data() + (size_t(y) * size_t(cw_) + size_t(x)) * 4; }
    const uint8_t *at(int x, int y) const { return px_.data() + (size_t(y) * size_t(cw_) + size_t(x)) * 4; }
    // Valid until the next put() that grows it.
    ImageView view() const { return {px_.data(), w_, h_, cw_ * 4}; }

private:
    void grow(int w, int h, bool ranked);
    int w_ = 0, h_ = 0, cw_ = 0, ch_ = 0;  // in use, held
    std::vector<uint8_t> px_, set_;        // set_: first-wins
    std::vector<int32_t> rank_;            // ranked (kFirst: nothing yet)
};

// The 2D picture (an area that scrolls sideways, and maybe down too): each picture's body (the area
// less its sticky bands) where its content sits; the header and footer along the top and bottom (they
// move sideways only), the side columns that stay put (they move down only) at the sides, the corners.
// A band may hold a few of the content's own plain rows next to it (they looked still in the probe):
// so each band pixel is the one of the picture nearest that edge (the header's from the topmost, the
// right side's from the rightmost), which shows them as they are there.
class Mosaic {
public:
    struct Bands {
        int top = 0, bottom = 0, left = 0, right = 0;
    };
    // `maxW`, `maxH`: the body's most px (the cap).
    void begin(ImageView first, Rect area, Bands bands, int maxW, int maxH);
    // A picture whose body shows the content at (ox, oy) (px right and down of the first's). What
    // fits is kept; false when some of it was past the cap.
    bool add(ImageView f, int ox, int oy);
    // Before add(): where f shows again what is kept, small boxes that differ (a pop-up one of them
    // had) are taken from f. As Stitcher::repair; the boxes mended.
    int repair(ImageView f, int ox, int oy);
    // The body so far (valid until the next add()).
    ImageView view() const { return body_.view(); }
    int width() const { return body_.width(); }
    int height() const { return body_.height(); }
    Rect body() const { return body_r_; }
    // The whole picture, bands and all. The canvases stay (a borrowed view() with them) until begin().
    Image take() const;

private:
    Rect area_, body_r_;
    Bands b_;
    int maxW_ = 0, maxH_ = 0;
    uint8_t bg_[4] = {0, 0, 0, 255};
    Canvas body_, top_, bottom_, left_, right_, tl_, tr_, bl_, br_;
};

// One area from the vertical probe's (`v`) and the sideways probe's (`h`) finds: both rectangles, the
// header and footer from v, the still side columns from h. False when they are other areas (a table
// that scrolls sideways inside a page that scrolls down): little of them in common.
bool combineAreas(const Container &v, const Container &h, Rect &area, Mosaic::Bands &bands);

// The 2D capture's walk, a serpentine: down the first column to its end, a step right, up the next
// column to the top, a step right, down... (an area that scrolls only sideways: steps right). It starts
// where the content starts (the glue scrolls left and up first). Each picture is fed after the move
// next() asked for has settled.
class Scan {
public:
    struct Move {
        int dx = 0, dy = 0;  // picture px to scroll by (right, down)
    };
    enum class Result { More, End, Cap, Lost };
    // `area`, `bands` as Mosaic's; `vertical`: it scrolls down too. `live`: masked when measuring.
    void begin(ImageView first, Rect area, Mosaic::Bands bands, bool vertical, int maxW, int maxH, std::vector<Rect> live = {});
    Move next() const;
    Result feed(ImageView cur);
    int x() const { return ox_; }  // where the content is (px right and down of the start)
    int y() const { return oy_; }
    const Shift &last() const { return last_; }  // the last feed's measure (dy: along the move)
    int mended() const { return mended_; }       // pop-up boxes the last feed mended
    int pictures() const { return pictures_; }
    int columns() const { return columns_; }
    Mosaic &mosaic() { return mosaic_; }
    const Mosaic &mosaic() const { return mosaic_; }

private:
    enum class Dir { Down, Up, Right } dir_ = Dir::Right;
    Result turn();  // a column is done
    Rect area_;
    bool vertical_ = false, lastColumn_ = false;
    int ox_ = 0, oy_ = 0, maxOy_ = -1, still_ = 0, stepX_ = 16, stepY_ = 16, mended_ = 0, pictures_ = 0, columns_ = 1;
    Shift last_;
    std::vector<Rect> live_;
    Image prev_;
    Mosaic mosaic_;
};

}  // namespace sw::vision
