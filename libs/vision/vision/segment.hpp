#pragma once
// Flat-region segmentation: a UI is mostly areas of one colour bounded by
// edges (borders, the start of text). Scroll capture uses it to grow a
// container over its plain margins up to its border; the UI map will build
// on the same regions.

#include "vision/image.hpp"

#include <vector>

namespace sw::vision {

// Every pixel of row y between x0 and x1 (exclusive) within `tol` of the first.
bool rowFlat(ImageView img, int y, int x0, int x1, int tol = 6);
// Every pixel of column x between y0 and y1 within `tol` of the first.
bool colFlat(ImageView img, int x, int y0, int y1, int tol = 6);

// Runs of at least `minHeight` flat rows inside `band`, as rects.
std::vector<Rect> flatBands(ImageView img, Rect band, int minHeight = 4, int tol = 6);

// `r` grown over the flat rows and columns of `img` beside it, as long as
// each is the same colour as the one before it (a margin, not a border),
// staying inside `limit`.
Rect snapToEdges(ImageView img, Rect r, Rect limit, int tol = 6);

// Bounding boxes of the 8-connected groups of set cells in a gw x gh grid,
// in cells. Cells up to `gap` apart count as touching.
std::vector<Rect> cellGroups(const std::vector<uint8_t> &cells, int gw, int gh, int gap = 0);

}  // namespace sw::vision
