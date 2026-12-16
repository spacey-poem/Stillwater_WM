// Drawing helpers shared by the plugin's Skia surfaces (the bar, the popouts).
#pragma once

#include "ui/bar_theme.hpp"

#include "include/core/SkColor.h"
#include "include/core/SkFont.h"
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class SkTypeface;

namespace stillwater::ui {

inline SkColor4f sk(Rgba c) { return {c.r, c.g, c.b, c.a}; }
// Text elided to `maxW` with an ellipsis (Text.ElideRight).
std::string elide(const SkFont &f, const std::string &s, float maxW);
std::string elide(const std::function<float(const std::string &)> &widthFn, const std::string &s, float maxW);
// A file:// PNG/JPEG/WebP, decoded and cover-cropped to `side` px square; null if it isn't one.
sk_sp<SkImage> loadArt(const std::string &url, int side = 96);

// A label for a SNAPSHOT node (host.nodePixels): `text` centred on a pill filled `fill`, in
// `face` at `fontPx` logical px, coloured `ink`. The pill is `h` logical px tall and as wide as
// the text needs (never narrower than tall); `lw` / `lh` say its logical size, `pw` / `ph` its
// pixels' (logical times `scale`). RGBA, premultiplied, row 0 the top. Empty if it can't draw.
std::vector<uint8_t> labelPixels(sk_sp<SkTypeface> face, const std::string &text, float fontPx, float h, Rgba ink, Rgba fill,
                                 float scale, float &lw, float &lh, int &pw, int &ph);

}  // namespace stillwater::ui
