// The screenshot tool's picture model and its one painter (ui/screenshot.cpp):
// the editor's preview and the saved or copied PNG are drawn by the same
// code, so what is saved is what was on the screen. (The QML tool drew the
// preview with a Canvas and the file with QPainter, two renderers that had
// to agree: ImageEditorView.qml, capture/imageedit.cpp in the MyShell repo.)
//
// Everything is in image pixels: the capture's own, at its scale.
#pragma once

#include "include/core/SkColor.h"
#include "include/core/SkFont.h"
#include "include/core/SkImage.h"
#include "include/core/SkPoint.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"

#include <cstdint>
#include <string>
#include <vector>

class SkCanvas;

namespace stillwater::ui::shot {

enum class Kind { Pen, Highlighter, Rect, Arrow, Text };

struct Annotation {
    Kind kind = Kind::Pen;
    SkColor color = SK_ColorRED;
    float width = 3;              // strokes
    std::vector<SkPoint> pts;     // pen/highlighter: the path; rect/arrow: first and last; text: its top-left
    // Text: bold UI font at `size`, lines split at '\n', a halo under it.
    std::string text;
    float size = 24;
    SkColor halo = SK_ColorBLACK;
    float w = 0, h = 0;           // the text's extent, for hit testing (measure())
};

// Black text gets a light halo, everything else a dark one.
SkColor haloFor(SkColor c);

// The text font of an annotation at its size (bold UI family; `face` from Gpu::ui(700)).
SkFont textFont(const sk_sp<SkTypeface> &face, float size);
// Line i's baseline is top + ascent + i * spacing (the font's own metrics).
struct TextMetrics {
    float ascent = 0, spacing = 0;
};
TextMetrics metrics(const SkFont &f);
void measure(Annotation &a, const sk_sp<SkTypeface> &face);
// The advance of `s` (one line) in that font.
float advance(const SkFont &f, const std::string &s);

void draw(SkCanvas *c, const Annotation &a, const sk_sp<SkTypeface> &face);

// The crop of the capture with the annotations over it, at full resolution (a raster image).
sk_sp<SkImage> flatten(const sk_sp<SkImage> &image, const SkIRect &crop, const std::vector<Annotation> &annotations, const sk_sp<SkTypeface> &face);
// PNG bytes ("" on failure).
std::string encodePng(const sk_sp<SkImage> &image);

// What tesseract reads best (ImageEdit::prepareForOcr): the crop of the raw capture in
// gray, scaled up for small text, inverted when the background is dark; `psm` 7 (a single
// line) for a crop no taller than about two lines of UI text, else 3.
sk_sp<SkImage> prepareForOcr(const sk_sp<SkImage> &image, double imageScale, const SkIRect &crop, int &psm);

}  // namespace stillwater::ui::shot
