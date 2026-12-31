#include "parts/icon_pack.hpp"

#include "plugins/package.hpp"
#include "ui/picture.hpp"
#include "util/json.hpp"
#include "util/pe_icon.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace stillwater::iface {

namespace {
constexpr size_t kMostText = 512 * 1024, kMostNames = 8000;
constexpr int kSide = 256;    // a tile's px
constexpr int kLook = 64;     // what a picture is looked at in
constexpr const char *kMade = "1";  // how tiles are made: another number makes them all again

std::string lowered(std::string s) {
    for (char &c : s) c = c >= 'A' && c <= 'Z' ? char(c + 32) : c;
    return s;
}

// What an icon shows, looked at in a small square: where, how much of it, how light.
struct Seen {
    SkRect box = SkRect::MakeEmpty();  // 0..1
    float covers = 0;                  // of the box: how much is opaque
    float light = 0;                   // the opaque part's mean luminance
};
Seen look(const sk_sp<SkImage> &img) {
    Seen s;
    SkBitmap bm;
    if (!img || !bm.tryAllocPixels(SkImageInfo::MakeN32Premul(kLook, kLook))) return s;
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas c(bm);
    const float k = float(kLook) / float(std::max({img->width(), img->height(), 1}));
    const SkRect to = SkRect::MakeXYWH((kLook - float(img->width()) * k) / 2, (kLook - float(img->height()) * k) / 2, float(img->width()) * k, float(img->height()) * k);
    c.drawImageRect(img, to, SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
    int x0 = kLook, y0 = kLook, x1 = 0, y1 = 0, full = 0;
    double sum = 0, weight = 0;
    for (int y = 0; y < kLook; ++y)
        for (int x = 0; x < kLook; ++x) {
            const SkColor p = bm.getColor(x, y);
            const float a = float(SkColorGetA(p)) / 255;
            if (a < 0.1f) continue;
            sum += a * (0.2126 * SkColorGetR(p) + 0.7152 * SkColorGetG(p) + 0.0722 * SkColorGetB(p)) / 255, weight += a;
            if (a < 0.35f) continue;  // (a shadow isn't the icon)
            x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x + 1), y1 = std::max(y1, y + 1);
            full += a > 0.9f;
        }
    if (x1 <= x0 || y1 <= y0) return s;
    s.box = SkRect::MakeLTRB(float(x0), float(y0), float(x1), float(y1));
    s.covers = float(full) / (s.box.width() * s.box.height());
    s.box = SkRect::MakeLTRB(s.box.fLeft / kLook, s.box.fTop / kLook, s.box.fRight / kLook, s.box.fBottom / kLook);
    s.light = weight > 0 ? float(sum / weight) : 0;
    return s;
}

bool colour(const json::Value &o, const char *key, uint32_t &out) {
    const json::Value *v = o.get(key);
    if (!v) return true;
    if (v->kind != json::Value::String || v->s.size() != 7 || v->s[0] != '#' || v->s.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) return false;
    out = 0xff000000u | uint32_t(std::strtoul(v->s.c_str() + 1, nullptr, 16));
    return true;
}
}  // namespace

std::shared_ptr<IconPack> IconPack::load(const std::string &packageDir, const std::string &file, const std::string &cache, std::string &why) {
    std::string text;
    const std::string path = plugins::iconFile(packageDir, file);
    if (path.empty() || !plugins::readFile(path, text, kMostText)) return why = file + " isn't in the package, or is too large", nullptr;
    const json::Value v = json::parse(text);
    const json::Value *icons = v.get("icons");
    if (v.num("format") != 1 || !icons || !icons->isObject()) return why = file + " has no \"format\": 1 and \"icons\": {...}", nullptr;
    auto p = std::make_shared<IconPack>();
    const std::string folder = file.substr(0, file.rfind('/') + 1);
    for (const auto &[picture, names] : icons->o) {
        if (!names.isArray()) continue;
        const std::string at = plugins::iconFile(packageDir, folder + picture);
        if (at.empty()) continue;  // (its apps have their own)
        for (const json::Value &n : names.a)
            if (n.kind == json::Value::String && !n.s.empty() && n.s.size() <= 200 && p->names_.size() < kMostNames) p->names_.emplace(lowered(n.s), at);
    }
    if (const json::Value *t = v.get("tile"); t && t->isObject()) {
        Tile x;
        x.corner = std::clamp(float(t->num("corner", x.corner)), 0.f, 0.5f);
        x.margin = std::clamp(float(t->num("margin", x.margin)), 0.f, 0.2f);
        x.icon = std::clamp(float(t->num("icon", x.icon)), 0.3f, 1.f);
        if (!colour(*t, "light", x.light) || !colour(*t, "dark", x.dark)) return why = file + ": a tile's colours are \"#rrggbb\"", nullptr;
        char b[120];
        std::snprintf(b, sizeof b, "%s %g %g %g %08x %08x", kMade, x.corner, x.margin, x.icon, x.light, x.dark);
        p->tile_ = x, p->look_ = b, p->cache_ = cache;
    }
    return p;
}

std::string IconPack::listed(const std::string &name) {
    const auto it = names_.find(lowered(name));
    if (name.empty() || it == names_.end()) return {};
    {
        const std::lock_guard lock(mu_);
        if (const auto g = good_.find(it->second); g != good_.end()) return g->second ? it->second : std::string();
    }
    const bool good = look(ui::picture::ofFile(it->second, {.square = kLook, .most = kLook})).covers > 0.02f;
    const std::lock_guard lock(mu_);
    return (good_[it->second] = good) ? it->second : std::string();
}

std::string IconPack::pathFor(const std::string &appId, const std::string &iconName, const std::string &own) {
    std::string id = appId;
    if (id.size() > 8 && id.ends_with(".desktop")) id.resize(id.size() - 8);
    if (std::string p = listed(id); !p.empty()) return p;
    // A snap's window is "<name>_<app>".
    if (const size_t u = id.find('_'); u != std::string::npos)
        if (std::string p = listed(id.substr(u + 1)); !p.empty()) return p;
    std::string icon = iconName.substr(iconName.rfind('/') + 1);
    for (const char *end : {".svg", ".png", ".xpm"})
        if (icon.size() > 4 && icon.ends_with(end)) icon.resize(icon.size() - 4);
    if (std::string p = listed(icon); !p.empty()) return p;
    return own.empty() || !tile_ ? std::string() : tiled(own);
}

std::string IconPack::tiled(const std::string &own) const {
    struct stat st{};
    if (cache_.empty() || ::stat(own.c_str(), &st) != 0) return {};
    const std::string what = look_ + '\n' + own + '\n' + std::to_string(st.st_mtim.tv_sec) + '.' + std::to_string(st.st_mtim.tv_nsec) + '\n' + std::to_string(st.st_size);
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : what) h = (h ^ c) * 1099511628211ull;
    char name[32];
    std::snprintf(name, sizeof name, "/%016llx.png", static_cast<unsigned long long>(h));
    const std::string file = cache_ + name;
    static std::mutex making;  // one at a time: two threads may ask for the same
    const std::lock_guard lock(making);
    if (::access(file.c_str(), R_OK) == 0) return file;

    const sk_sp<SkImage> img = ui::picture::ofFile(own, {.square = kSide, .most = kSide * 2});
    const Seen s = look(img);
    if (s.covers <= 0.02f) return {};
    const Tile &t = *tile_;
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::Make(kSide, kSide, kRGBA_8888_SkColorType, kPremul_SkAlphaType))) return {};
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas c(bm);
    const float in = kSide * t.margin, side = kSide - 2 * in;
    const SkRect tile = SkRect::MakeXYWH(in, in, side, side);
    const SkRRect round = SkRRect::MakeRectXY(tile, side * t.corner, side * t.corner);
    // Where its picture is in the image (look() had it fitted into a square).
    const float w = float(img->width()), hh = float(img->height()), m = std::max(w, hh);
    SkRect from = SkRect::MakeLTRB(s.box.fLeft * m - (m - w) / 2, s.box.fTop * m - (m - hh) / 2, s.box.fRight * m - (m - w) / 2, s.box.fBottom * m - (m - hh) / 2);
    if (!from.intersect(SkRect::MakeWH(w, hh))) return {};
    const float aspect = std::min(from.width(), from.height()) / std::max(from.width(), from.height());
    const SkSamplingOptions smooth(SkCubicResampler::Mitchell());
    SkPaint paint;
    paint.setAntiAlias(true);
    c.save();
    c.clipRRect(round, true);
    if (aspect > 0.94f && s.covers > 0.93f) {  // a tile already (rounded corners take 5% of it at most): in this one's shape
        c.drawImageRect(img, from, tile.makeOutset(1, 1), smooth, &paint, SkCanvas::kStrict_SrcRectConstraint);
    } else {
        paint.setColor(s.light > 0.8f ? t.dark : t.light);
        c.drawRect(tile, paint);
        paint.setColor(SK_ColorBLACK);
        const float k = side * t.icon / std::max(from.width(), from.height());
        const float iw = from.width() * k, ih = from.height() * k;
        c.drawImageRect(img, from, SkRect::MakeXYWH((kSide - iw) / 2, (kSide - ih) / 2, iw, ih), smooth, &paint, SkCanvas::kStrict_SrcRectConstraint);
    }
    c.restore();
    paint.setColor(0x1f000000), paint.setStyle(SkPaint::kStroke_Style), paint.setStrokeWidth(kSide / 128.f);
    c.drawRRect(round, paint);

    std::vector<uint8_t> px(size_t(kSide) * kSide * 4);
    if (!bm.readPixels(SkImageInfo::Make(kSide, kSide, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType), px.data(), kSide * 4, 0, 0)) return {};
    std::error_code ec;
    std::filesystem::create_directories(cache_, ec);
    const std::vector<uint8_t> png = pe::encodePng(px.data(), kSide, kSide);
    return !png.empty() && pe::writeFile(file, png) ? file : std::string();
}

}  // namespace stillwater::iface
