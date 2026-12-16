#include "ui/draw_util.hpp"

#include "include/codec/SkCodec.h"
#include "include/codec/SkJpegDecoder.h"
#include "include/codec/SkPngDecoder.h"
#include "include/codec/SkWebpDecoder.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkTypeface.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace stillwater::ui {

// Text elided to `maxW` with an ellipsis (Text.ElideRight), whole UTF-8
// characters at a time.
std::string elide(const std::function<float(const std::string &)> &width, const std::string &s, float maxW) {
    if (s.empty() || width(s) <= maxW) return s;
    std::vector<size_t> starts;  // starts[k]: the bytes of the first k characters
    for (size_t i = 0; i < s.size(); ++i)
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) starts.push_back(i);
    size_t lo = 0, hi = starts.size() - 1;  // characters kept
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) / 2;
        if (width(s.substr(0, starts[mid]) + "\u2026") <= maxW) lo = mid;
        else hi = mid - 1;
    }
    return s.substr(0, starts[lo]) + "\u2026";
}

std::string elide(const SkFont &f, const std::string &s, float maxW) {
    return elide([&](const std::string &t) { return f.measureText(t.data(), t.size(), SkTextEncoding::kUTF8); }, s, maxW);
}

// file:// art, decoded and cropped to a square of `kSide` px once (Mu.Art's cover fill).
sk_sp<SkImage> loadArt(const std::string &url, int kSide) {
    if (url.rfind("file://", 0) != 0) return nullptr;
    std::string path;
    for (size_t i = 7; i < url.size(); ++i) {  // %XX escapes
        if (url[i] == '%' && i + 2 < url.size()) {
            path += char(std::strtol(url.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            path += url[i];
        }
    }
    sk_sp<SkData> data = SkData::MakeFromFileName(path.c_str());
    if (!data || data->size() < 8) return nullptr;
    SkCodec::Result r;
    std::unique_ptr<SkCodec> codec;
    if (SkPngDecoder::IsPng(data->data(), data->size())) codec = SkPngDecoder::Decode(data, &r);
    else if (SkJpegDecoder::IsJpeg(data->data(), data->size())) codec = SkJpegDecoder::Decode(data, &r);
    else if (SkWebpDecoder::IsWebp(data->data(), data->size())) codec = SkWebpDecoder::Decode(data, &r);
    if (!codec) return nullptr;
    auto [image, result] = codec->getImage();
    if (!image) return nullptr;
    sk_sp<SkSurface> surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(kSide, kSide));
    if (!surf) return nullptr;
    const float side = float(std::min(image->width(), image->height()));
    const SkRect src = SkRect::MakeXYWH((image->width() - side) / 2, (image->height() - side) / 2, side, side);
    surf->getCanvas()->drawImageRect(image, src, SkRect::MakeWH(kSide, kSide), SkSamplingOptions(SkCubicResampler::Mitchell()),
                                     nullptr, SkCanvas::kFast_SrcRectConstraint);
    return surf->makeImageSnapshot();
}

std::vector<uint8_t> labelPixels(sk_sp<SkTypeface> face, const std::string &text, float fontPx, float h, Rgba ink, Rgba fill,
                                 float scale, float &lw, float &lh, int &pw, int &ph) {
    lw = lh = 0.f;
    pw = ph = 0;
    if (!face || text.empty() || fontPx <= 0.f || h <= 0.f || scale <= 0.f) return {};
    SkFont font(face, fontPx);
    font.setEdging(SkFont::Edging::kAntiAlias);
    font.setSubpixel(true);
    const float advance = font.measureText(text.data(), text.size(), SkTextEncoding::kUTF8);
    lh = h;
    lw = std::max(h, std::ceil(advance + fontPx * 1.2f));
    pw = std::clamp(static_cast<int>(std::lround(lw * scale)), 1, 4096);
    ph = std::clamp(static_cast<int>(std::lround(lh * scale)), 1, 4096);
    sk_sp<SkSurface> surf = SkSurfaces::Raster(SkImageInfo::Make(pw, ph, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
    if (!surf) return {};
    SkCanvas *c = surf->getCanvas();
    c->clear(SK_ColorTRANSPARENT);
    c->scale(static_cast<float>(pw) / lw, static_cast<float>(ph) / lh);
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor4f(sk(fill));
    c->drawRRect(SkRRect::MakeRectXY(SkRect::MakeWH(lw, lh), lh / 2, lh / 2), p);
    SkFontMetrics fm;
    font.getMetrics(&fm);
    // The cap height centred (a baseline that sits digits in the middle of the pill).
    const float cap = fm.fCapHeight > 0 ? fm.fCapHeight : -fm.fAscent * 0.7f;
    p.setColor4f(sk(ink));
    c->drawSimpleText(text.data(), text.size(), SkTextEncoding::kUTF8, (lw - advance) / 2, (lh + cap) / 2, font, p);
    std::vector<uint8_t> px(static_cast<size_t>(pw) * ph * 4);
    if (!surf->readPixels(SkImageInfo::Make(pw, ph, kRGBA_8888_SkColorType, kPremul_SkAlphaType), px.data(), static_cast<size_t>(pw) * 4, 0, 0))
        return {};
    return px;
}

}  // namespace stillwater::ui
