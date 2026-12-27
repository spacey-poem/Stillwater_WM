#include "shell_ui/bar/tray_icon.hpp"

#include "ui/kit/icon.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorType.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <unordered_map>

namespace stillwater::ui {

namespace {

sk_sp<SkImage> pixmapToImage(const svc::SniPixmap &pm) {
    if (!pm.valid()) return nullptr;
    SkBitmap bm;
    const SkImageInfo info = SkImageInfo::Make(pm.width, pm.height, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
    if (!bm.tryAllocPixels(info)) return nullptr;

    const uint8_t *src = pm.argb.data();
    for (int y = 0; y < pm.height; ++y) {
        uint8_t *dst = static_cast<uint8_t *>(bm.getAddr(0, y));
        for (int x = 0; x < pm.width; ++x) {
            const uint8_t a = src[0];
            const uint8_t r = src[1];
            const uint8_t g = src[2];
            const uint8_t b = src[3];
            src += 4;
            // Premultiply for kBGRA_8888_SkColorType (bytes in memory: B, G, R, A).
            dst[0] = uint8_t((uint16_t(b) * a + 127) / 255);
            dst[1] = uint8_t((uint16_t(g) * a + 127) / 255);
            dst[2] = uint8_t((uint16_t(r) * a + 127) / 255);
            dst[3] = a;
            dst += 4;
        }
    }
    bm.setImmutable();
    return bm.asImage();
}

std::string findInThemePath(const std::string &themePath, const std::string &name) {
    if (themePath.empty() || name.empty()) return {};
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_directory(themePath, ec)) return {};
    for (const char *ext : {".svg", ".png"}) {
        fs::path direct = fs::path(themePath) / (name + ext);
        if (fs::is_regular_file(direct, ec)) return direct.string();
    }
    for (const auto &entry : fs::recursive_directory_iterator(themePath, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::string stem = entry.path().stem().string();
        const std::string ext = entry.path().extension().string();
        if (stem == name && (ext == ".svg" || ext == ".png")) return entry.path().string();
    }
    return {};
}

const SkSamplingOptions kSmooth(SkFilterMode::kLinear, SkMipmapMode::kLinear);

// WCAG's relative luminance and contrast.
float luminance(float r, float g, float b) {
    auto lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    return 0.2126f * lin(r) + 0.7152f * lin(g) + 0.0722f * lin(b);
}
float luminance(Rgba c) { return luminance(c.r, c.g, c.b); }
float contrast(float a, float b) { return (std::max(a, b) + 0.05f) / (std::min(a, b) + 0.05f); }

// A bar's ground: glass over any wallpaper, so not one colour. [1] a dark one.
constexpr float kGround[2] = {0.80f, 0.03f};
constexpr float kMeanContrast = 1.7f;   // below: the icon as a whole is lost on its ground
constexpr float kPixelContrast = 2.0f;  // a pixel that stands out
constexpr float kEnough = 0.25f;        // of the icon standing out: it can be seen after all

struct Look {
    float mean = 0;          // luminance, each pixel by its opacity
    float seen[2] = {0, 0};  // how much of it stands out on kGround[i]
    SkRect ink = SkRect::MakeEmpty();  // where it isn't transparent, in the icon's pixels
};

Look lookAt(const SkImage &img) {
    Look l;
    // Small enough to be quick, whatever the program sent; drawn, as a PNG isn't decoded until then.
    const float s = std::min(1.f, 64.f / float(std::max(img.width(), img.height())));
    const int w = std::max(1, int(std::lround(img.width() * s))), h = std::max(1, int(std::lround(img.height() * s)));
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::Make(w, h, kBGRA_8888_SkColorType, kPremul_SkAlphaType))) return l;
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas(bm).drawImageRect(&img, SkRect::MakeWH(float(w), float(h)), kSmooth);
    double all = 0, sum = 0, seen[2] = {0, 0};
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint8_t *p = static_cast<const uint8_t *>(bm.getAddr(x, y));
            if (p[3] < 16) continue;
            const float a = p[3] / 255.f;
            const float lum = luminance(std::min(1.f, p[2] / 255.f / a), std::min(1.f, p[1] / 255.f / a), std::min(1.f, p[0] / 255.f / a));
            all += a, sum += a * lum;
            for (int g : {0, 1})
                if (contrast(lum, kGround[g]) >= kPixelContrast) seen[g] += a;
            x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
        }
    if (all <= 0) return l;
    l.mean = float(sum / all);
    for (int g : {0, 1}) l.seen[g] = float(seen[g] / all);
    const float kx = float(img.width()) / float(w), ky = float(img.height()) / float(h);
    l.ink = SkRect::MakeLTRB(x0 * kx, y0 * ky, (x1 + 1) * kx, (y1 + 1) * ky);
    return l;
}

// The theme's colour that stands out on such a ground: the primary of the scheme for it (tone 40 on light, 80
// on dark). A theme whose primary doesn't show the icon either: near black or white.
Rgba plateColor(const Theme &theme, bool darkGround, float iconLum) {
    Rgba c = theme.role(theme.dark == darkGround ? "primary" : "inversePrimary", darkGround ? Rgba{0.82f, 0.84f, 0.88f, 1} : Rgba{0.20f, 0.22f, 0.26f, 1});
    if (theme.maps) {
        const auto &scheme = theme.maps->schemes[darkGround ? 1 : 0];
        if (theme.dark != darkGround)
            if (auto it = scheme.find("primary"); it != scheme.end()) c = it->second;
    }
    c.a = 1;
    if (contrast(luminance(c), iconLum) < 3.f) c = darkGround ? Rgba{0.90f, 0.90f, 0.92f, 1} : Rgba{0.16f, 0.17f, 0.19f, 1};
    return c;
}

sk_sp<SkImage> onPlate(const SkImage &icon, const SkRect &ink, Rgba color, int px) {
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::Make(px, px, kBGRA_8888_SkColorType, kPremul_SkAlphaType))) return nullptr;
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas c(bm);
    const float side = float(px);
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor4f({color.r, color.g, color.b, color.a});
    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeWH(side, side), side * 0.28f, side * 0.28f), p);
    // The icon's own margin goes: the plate is its margin now.
    const float s = side * 0.70f / std::max(ink.width(), ink.height());
    const float w = ink.width() * s, h = ink.height() * s;
    c.drawImageRect(&icon, ink, SkRect::MakeXYWH((side - w) / 2, (side - h) / 2, w, h), kSmooth, nullptr, SkCanvas::kFast_SrcRectConstraint);
    bm.setImmutable();
    return bm.asImage();
}

}  // namespace

uint64_t trayPixelsKey(const svc::SniPixmap &pm) {
    uint64_t h = 0xcbf29ce484222325ull ^ (uint64_t(uint32_t(pm.width)) << 32 | uint32_t(pm.height));
    const uint8_t *p = pm.argb.data();
    size_t n = pm.argb.size();
    auto mix = [&](uint64_t v) { h = (h ^ v) * 0x9e3779b97f4a7c15ull, h ^= h >> 32; };
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        mix(v);
    }
    for (; n > 0; ++p, --n) mix(*p);
    return h;
}

bool darkBehind(Rgba ink) { return luminance(ink) > 0.3f; }

sk_sp<SkImage> trayIconFitted(const sk_sp<SkImage> &icon, const Theme &theme, bool darkGround, int targetPx) {
    if (!icon || icon->width() <= 0 || icon->height() <= 0) return icon;
    static std::mutex mu;
    static std::unordered_map<uint32_t, Look> looks;  // by SkImage::uniqueID(), never used twice
    static std::unordered_map<std::string, sk_sp<SkImage>> plates;
    std::lock_guard<std::mutex> lk(mu);
    auto it = looks.find(icon->uniqueID());
    if (it == looks.end()) {
        if (looks.size() > 256) looks.clear();
        it = looks.emplace(icon->uniqueID(), lookAt(*icon)).first;
    }
    const Look &l = it->second;
    if (l.ink.isEmpty() || contrast(l.mean, kGround[darkGround]) >= kMeanContrast || l.seen[darkGround] >= kEnough) return icon;
    const Rgba color = plateColor(theme, darkGround, l.mean);
    const int px = std::clamp(targetPx, 16, 512);
    const std::string key = std::to_string(icon->uniqueID()) + "|" + std::to_string(SkColor4f{color.r, color.g, color.b, color.a}.toSkColor()) + "|" + std::to_string(px);
    if (auto had = plates.find(key); had != plates.end()) return had->second;
    sk_sp<SkImage> img = onPlate(*icon, l.ink, color, px);
    if (!img) return icon;
    if (plates.size() > 128) plates.clear();
    return plates[key] = img;
}

bool drawTrayIcon(SkCanvas *c, const std::string &iconName, const std::string &themePath, const svc::SniPixmap *pixmap,
                  const Theme &theme, bool darkGround, float cx, float cy, float px, float platePx, float opacity) {
    const sk_sp<SkImage> icon = trayIconImage(iconName, themePath, pixmap, int(px * 2));
    if (!icon) return false;
    const sk_sp<SkImage> img = trayIconFitted(icon, theme, darkGround, int(std::lround(platePx * 2)));
    const float s = img == icon ? px : platePx;
    SkPaint paint;
    paint.setAlphaf(std::clamp(opacity, 0.f, 1.f));
    c->drawImageRect(img, SkRect::MakeXYWH(cx - s / 2, cy - s / 2, s, s), kSmooth, &paint);
    return true;
}

sk_sp<SkImage> trayIconImage(const std::string &iconName,
                             const std::string &themePath,
                             const svc::SniPixmap *pixmap,
                             int targetPx) {
    static std::mutex mu;
    static std::unordered_map<uint64_t, sk_sp<SkImage>> pixCache;  // by the pixels: a new copy comes with every model
    static std::unordered_map<std::string, sk_sp<SkImage>> themeCache;

    if (pixmap && pixmap->valid()) {
        const uint64_t key = trayPixelsKey(*pixmap);
        std::lock_guard<std::mutex> lk(mu);
        auto it = pixCache.find(key);
        if (it != pixCache.end()) return it->second;
        sk_sp<SkImage> img = pixmapToImage(*pixmap);
        if (pixCache.size() > 128) pixCache.clear();
        pixCache[key] = img;
        return img;
    }

    if (iconName.empty()) return nullptr;
    if (!themePath.empty()) {
        const std::string key = themePath + "|" + iconName + "|" + std::to_string(targetPx);
        {
            std::lock_guard<std::mutex> lk(mu);
            auto it = themeCache.find(key);
            if (it != themeCache.end()) return it->second;
        }
        const std::string found = findInThemePath(themePath, iconName);
        if (!found.empty()) {
            sk_sp<SkImage> img = kit::iconImage(found, targetPx);
            std::lock_guard<std::mutex> lk(mu);
            if (themeCache.size() > 128) themeCache.clear();
            themeCache[key] = img;
            return img;
        }
    }
    return kit::iconImage(iconName, targetPx);
}

}  // namespace stillwater::ui
