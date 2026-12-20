#pragma once
// What the vision code reads from a picture: row hashes (to match rows
// between two pictures) and an edge map (Sobel on luma: a border or a glyph
// is an edge on a light theme and on a dark one alike).

#include "vision/image.hpp"

#include <cstdint>
#include <vector>

namespace sw::vision {

// One hash per row of `band` (its columns only). Rows with the same pixels
// hash the same; the low bit of each channel is ignored (dithering).
std::vector<uint64_t> rowHashes(ImageView img, Rect band);
// The same, with the pixels inside `mask` (live regions) left out.
std::vector<uint64_t> rowHashes(ImageView img, Rect band, const std::vector<Rect> &mask);

// Luma (BT.601, integer) of `band`, row-major, band.w x band.h.
std::vector<uint8_t> luma(ImageView img, Rect band);

// Sobel gradient magnitude of `band`, scaled to 0..255; the border pixels are 0.
std::vector<uint8_t> edges(ImageView img, Rect band);

// Whether two pixels are alike within `tol` per channel (alpha ignored).
inline bool alike(const uint8_t *a, const uint8_t *b, int tol) {
    for (int c = 0; c < 3; ++c) {
        const int d = int(a[c]) - int(b[c]);
        if (d > tol || d < -tol) return false;
    }
    return true;
}

}  // namespace sw::vision
