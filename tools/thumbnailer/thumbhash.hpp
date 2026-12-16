// ThumbHash (Evan Wallace, https://evanw.github.io/thumbhash/): a ~25-byte summary of an image that
// decodes into a blurred 32 px stand-in for it, aspect ratio and alpha included: what a folder paints
// while the real thumbnails are still on their way. A port of the MyShell repo's core/thumbhash.cpp
// (itself kept close to the reference thumbhash.js), on plain RGBA buffers.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace thumbhash {

// RGBA, 8 bits a channel, not premultiplied, rows packed (w * 4 bytes).
struct Rgba {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    bool empty() const { return w <= 0 || h <= 0 || px.size() < size_t(w) * size_t(h) * 4; }
};

// The image must fit 100x100 (the format's limit): scale it down first.
std::string encode(const Rgba &image);
// A ~32 px image; empty for a bad hash.
Rgba decode(const std::string &hash);

}  // namespace thumbhash
