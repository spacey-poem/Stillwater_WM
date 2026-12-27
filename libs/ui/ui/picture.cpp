#include "ui/picture.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkStream.h"
#include "modules/svg/include/SkSVGDOM.h"
#include "modules/svg/include/SkSVGRenderContext.h"
#include "modules/svg/include/SkSVGSVG.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace stillwater::ui::picture {

namespace {
constexpr float kUnsaid = 256.f;  // an SVG that doesn't say how large it is
constexpr int kSide = 16384;
Decoder decoder;  // set before any thread asks

// SVG: the text starts with '<' (after a BOM or spaces).
bool isSvg(const uint8_t *p, size_t n) {
    size_t i = n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF ? 3 : 0;
    while (i < n && (p[i] == ' ' || p[i] == '\n' || p[i] == '\r' || p[i] == '\t')) ++i;
    return i < n && p[i] == '<';
}

sk_sp<SkImage> svg(sk_sp<SkData> data, Want want) {
    SkMemoryStream stream(std::move(data));
    sk_sp<SkSVGDOM> dom = SkSVGDOM::Builder().make(stream);
    if (!dom) return nullptr;
    const float side = want.square > 0 ? float(want.square) : kUnsaid;
    SkSize own = SkSize::Make(side, side);
    if (SkSVGSVG *root = dom->getRoot())
        if (const SkSize s = root->intrinsicSize(SkSVGLengthContext(own)); !s.isEmpty()) own = s;
    const float large = std::max(own.width(), own.height());
    const float k = want.square > 0 ? side / large : std::min(1.f, float(want.most > 0 ? want.most : kSide) / large);
    const int w = want.square > 0 ? want.square : std::max(1, int(std::ceil(own.width() * k)));
    const int h = want.square > 0 ? want.square : std::max(1, int(std::ceil(own.height() * k)));
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::MakeN32Premul(w, h))) return nullptr;
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas c(bm);
    if (want.square > 0) c.translate((side - own.width() * k) / 2, (side - own.height() * k) / 2);
    c.scale(k, k);
    dom->setContainerSize(own);
    dom->render(&c);
    bm.setImmutable();
    return bm.asImage();
}

sk_sp<SkImage> here(sk_sp<SkData> data, Want want) {
    if (!data || data->empty()) return nullptr;
    if (isSvg(data->bytes(), data->size())) return svg(std::move(data), want);
    return SkImages::DeferredFromEncodedData(std::move(data));
}
}  // namespace

void setDecoder(Decoder d) { decoder = std::move(d); }

sk_sp<SkImage> ofFile(const std::string &path, Want want) {
    if (path.empty()) return nullptr;
    return decoder ? decoder(path, nullptr, 0, want) : here(SkData::MakeFromFileName(path.c_str()), want);
}

sk_sp<SkImage> ofBytes(const void *data, size_t size, Want want) {
    if (!data || !size) return nullptr;
    return decoder ? decoder({}, data, size, want) : here(SkData::MakeWithCopy(data, size), want);
}

sk_sp<SkImage> ownSvg(const std::string &s, int square) { return s.empty() ? nullptr : svg(SkData::MakeWithCopy(s.data(), s.size()), {.square = square}); }

}  // namespace stillwater::ui::picture
