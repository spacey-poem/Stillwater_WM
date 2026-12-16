#include "ui/app_icons.hpp"
#include "util/icons.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkBlendMode.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkStream.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkImageFilters.h"
#include "modules/svg/include/SkSVGDOM.h"
#include "modules/svg/include/SkSVGRenderContext.h"
#include "modules/svg/include/SkSVGSVG.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

namespace {
const SkSamplingOptions kSampling(SkFilterMode::kLinear, SkMipmapMode::kLinear);
constexpr const char *kFallback = "application-x-executable";
constexpr float kPi = 3.14159265f;

bool endsWith(const std::string &s, const char *suffix) {
    const size_t n = std::char_traits<char>::length(suffix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower(static_cast<unsigned char>(s[s.size() - n + i])) != suffix[i]) return false;
    return true;
}
int bucket(float devicePx) {
    int b = 32;
    while (b < 512 && float(b) < devicePx) b *= 2;
    return b;
}
}  // namespace

struct AppIcons::Entry {
    sk_sp<SkSVGDOM> svg;
    sk_sp<SkImage> bitmap;                  // the core's raster (PNG, or an SVG Skia can't read)
    std::map<int, sk_sp<SkImage>> rasters;  // the SVG at each size bucket
    bool none = false;                      // no file: the fallback is drawn
    uint64_t epoch = 0;                     // iface::iconEpoch() when it was looked up
    std::string path;                       // the file it was loaded from
};

AppIcons::AppIcons(const Host &host, IconPath path) : host_(host), path_(std::move(path)) {}
AppIcons::~AppIcons() = default;

AppIcons::Entry *AppIcons::load(const std::string &key) {
    auto it = entries_.find(key);
    // Looked up again once the epoch moved (util/icons.hpp: another account's agent answered, or an
    // install changed the entries or icons): a miss may have a file now, a hit another file.
    std::string path;
    bool looked = false;
    if (it != entries_.end() && it->second->epoch != iface::iconEpoch()) {
        path = path_ ? path_(it->first) : std::string();
        looked = true;
        if (path == it->second->path) {
            it->second->epoch = iface::iconEpoch();
        } else {
            entries_.erase(it);
            it = entries_.end();
        }
    }
    if (it != entries_.end()) return it->second.get();
    if (budget_ <= 0) return nullptr;
    --budget_;
    auto ep = std::make_unique<Entry>();
    Entry &e = *ep;
    e.epoch = iface::iconEpoch();
    if (!looked) path = path_ ? path_(key) : std::string();
    e.path = path;
    if (path.empty()) {
        e.none = true;
    } else {
        if (endsWith(path, ".svg")) {
            if (sk_sp<SkData> data = SkData::MakeFromFileName(path.c_str())) {
                SkMemoryStream stream(std::move(data));
                e.svg = SkSVGDOM::Builder().make(stream);
            }
        }
        if (!e.svg) {
            constexpr int kPx = 128;
            SkBitmap bm;
            bm.allocPixels(SkImageInfo::Make(kPx, kPx, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
            if (host_.iconRgba(path, kPx, static_cast<uint8_t *>(bm.getPixels()))) {
                bm.setImmutable();
                e.bitmap = bm.asImage();
            }
        }
        e.none = !e.svg && !e.bitmap;
    }
    if (e.none && !reported_.count(key)) {
        reported_.insert(key);
        host_.debug("icons: no icon for " + key);
    }
    return entries_.emplace(key, std::move(ep)).first->second.get();
}

// The SVG drawn into a px x px picture, its own size (width/height, else its viewBox) fitted in.
sk_sp<SkImage> AppIcons::raster(Entry &e, int px) {
    if (!e.svg) return e.bitmap;
    auto it = e.rasters.find(px);
    if (it != e.rasters.end()) return it->second;
    SkBitmap bm;
    bm.allocPixels(SkImageInfo::MakeN32Premul(px, px));
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas c(bm);
    const SkSize box = SkSize::Make(float(px), float(px));
    SkSize own = box;
    if (SkSVGSVG *root = e.svg->getRoot()) {
        own = root->intrinsicSize(SkSVGLengthContext(box));
        if (own.isEmpty()) own = box;
    }
    const float s = std::min(float(px) / own.width(), float(px) / own.height());
    c.translate((float(px) - own.width() * s) / 2, (float(px) - own.height() * s) / 2);
    c.scale(s, s);
    e.svg->setContainerSize(own);
    e.svg->render(&c);
    bm.setImmutable();
    sk_sp<SkImage> img = bm.asImage();
    e.rasters[px] = img;
    return img;
}

sk_sp<SkImage> AppIcons::image(const std::string &key, int px) {
    Entry *e = load(key);
    if (!e) return nullptr;
    if (e->none) return key == kFallback ? nullptr : image(kFallback, px);
    return raster(*e, bucket(float(px)));
}

bool AppIcons::draw(kit::Ui &ui, const std::string &key, const SkRect &r, const Fx &fx) {
    if (r.width() <= 0.5f || fx.opacity <= 0.002f) return true;
    Entry *e = load(key);
    if (!e) {
        ui.wake();
        return false;
    }
    if (e->none && key != kFallback) return draw(ui, kFallback, r, fx);
    SkCanvas *c = ui.canvas();
    const float devicePx = r.width() * std::max(1.f, c->getTotalMatrix().getScaleX());
    const sk_sp<SkImage> img = e->none ? nullptr : raster(*e, bucket(devicePx));
    if (!img) {
        // Nothing at all: a soft square where the icon goes.
        SkPaint p;
        p.setAntiAlias(true);
        p.setColor4f({0.5f, 0.5f, 0.5f, 0.18f * fx.opacity});
        const float in = r.width() * 0.15f;
        c->drawRoundRect(r.makeInset(in, in), r.width() * 0.2f, r.width() * 0.2f, p);
        return true;
    }
    const sk_sp<SkImageFilter> blur = fx.blur > 0.05f ? SkImageFilters::Blur(fx.blur, fx.blur, nullptr) : nullptr;
    // The shadow, cast down from the light above; a lifted icon's falls further and softer.
    if (fx.shadow > 0.002f) {
        const float dy = 1.5f + 2.5f * fx.lift, sigma = 2.2f + 2.f * fx.lift + fx.blur;
        const float a = fx.shadow * (1 - 0.35f * fx.lift);
        SkPaint sp;
        sp.setImageFilter(SkImageFilters::DropShadowOnly(0, dy, sigma, sigma, SkColorSetARGB(uint8_t(std::clamp(a, 0.f, 1.f) * 255), 0, 0, 0), nullptr));
        sp.setAlphaf(fx.opacity);
        c->drawImageRect(img, r, kSampling, &sp);
    }
    const bool sheen = fx.sheen >= 0 && fx.sheen <= 1;
    SkPaint p;
    p.setAlphaf(fx.opacity);
    p.setImageFilter(blur);
    if (!sheen) {
        c->drawImageRect(img, r, kSampling, &p);
        return true;
    }
    // A sheen: a soft diagonal band of light across the icon's own pixels (srcATop keeps it
    // inside them), drawn in a layer with the icon.
    const SkRect bounds = r.makeOutset(fx.blur * 3 + 1, fx.blur * 3 + 1);
    c->saveLayer(&bounds, &p);
    c->drawImageRect(img, r, kSampling, nullptr);
    const float w = r.width(), x = r.left() - w + fx.sheen * 3 * w;
    const SkPoint pts[2] = {{x, r.top()}, {x + w, r.bottom()}};
    const float strength = 0.55f * std::sin(fx.sheen * kPi);
    const SkColor4f cols[3] = {{1, 1, 1, 0}, {1, 1, 1, strength}, {1, 1, 1, 0}};
    const float pos[3] = {0, 0.5f, 1};
    SkPaint band;
    band.setBlendMode(SkBlendMode::kSrcATop);
    band.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, pos, SkTileMode::kClamp), {})));
    c->drawRect(r, band);
    c->restore();
    return true;
}

namespace icon_fx {

float spawnScale(float p) { return 0.8f + 0.2f * std::clamp(p, 0.f, 1.f); }
float destroyScale(float p) { return 0.85f + 0.15f * std::clamp(p, 0.f, 1.f); }

AppIcons::Fx presence(float p, bool leaving, float shadow) {
    p = std::clamp(p, 0.f, 1.f);
    AppIcons::Fx fx;
    // The fade leads the scale a little going in, trails it going out.
    fx.opacity = leaving ? p * p * (3 - 2 * p) : std::min(1.f, p * 1.4f);
    fx.blur = 4.f * (1 - p);
    fx.shadow = shadow * p;
    return fx;
}

float sheen(float t) {
    if (t <= 0.25f || t >= 1) return -1;
    return (t - 0.25f) / 0.75f;
}

SkPoint arc(SkPoint a, SkPoint b, float t, float bow) {
    const SkPoint d = b - a;
    const float len = d.length();
    SkPoint at = a + SkPoint{d.x() * t, d.y() * t};
    if (len < 1) return at;
    // The normal, turned so a horizontal glide bows up and a vertical one to the left.
    SkPoint n{d.y() / len, -d.x() / len};
    if (n.y() > 0 || (n.y() == 0 && n.x() > 0)) n = {-n.x(), -n.y()};
    const float k = bow * std::min(1.f, len / 60.f) * 4 * t * (1 - t);
    return at + SkPoint{n.x() * k, n.y() * k};
}

float glideScale(float t) { return 1 - 0.1f * std::sin(std::clamp(t, 0.f, 1.f) * kPi); }
float glideLift(float t) { return std::sin(std::clamp(t, 0.f, 1.f) * kPi); }

}  // namespace icon_fx

}  // namespace stillwater::ui
