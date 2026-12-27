// A picture's file to an image: the one way into Skia's decoders for what comes from outside (an icon, a cover, a thumbnail, what
// was copied). A program that shows prompts doesn't decode in itself: the interface layer hands files to stillwater-pictures
// (setDecoder; plugin/stillwater/glue/picture_program.cpp). The apps have no such thing: Skia, here.
#pragma once

#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"

#include <cstddef>
#include <functional>
#include <string>

namespace stillwater::ui::picture {

struct Want {
    int square = 0;  // an SVG: drawn into a square of this many px, fitted in its middle; 0: its own size
    int most = 0;    // the longest side a decoder in another process gives (it makes a larger one smaller); 0: as it is
    bool needed = false;  // worth a wait of up to 2.5 s where frames are drawn (else 1.5 s)
};

// Null: no picture. May be decoded only as it is drawn (without a decoder of one's own). On any thread.
sk_sp<SkImage> ofFile(const std::string &path, Want want = {});
sk_sp<SkImage> ofBytes(const void *data, size_t size, Want want = {});

// What decodes from now on: `path`'s file, or, with none, the bytes. Null: Skia again. It must not be in use any more by then.
using Decoder = std::function<sk_sp<SkImage>(const std::string &path, const void *data, size_t size, Want want)>;
void setDecoder(Decoder d);

// Our own drawing (a built-in icon), always here.
sk_sp<SkImage> ownSvg(const std::string &svg, int square);

}  // namespace stillwater::ui::picture
