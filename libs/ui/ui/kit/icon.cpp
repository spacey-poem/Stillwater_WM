#include "ui/kit/icon.hpp"
#include "ui/kit/paint.hpp"
#include "ui/picture.hpp"
#include "ui/skia_gpu.hpp"
#include "util/icon_theme_spec.hpp"
#include "util/icons.hpp"

#include <include/core/SkBitmap.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkColorFilter.h>
#include <include/core/SkFont.h>
#include <include/core/SkImage.h>
#include <include/core/SkPaint.h>
#include <include/core/SkRRect.h>
#include <include/core/SkRect.h>
#include <include/core/SkSamplingOptions.h>
#include <include/effects/SkGradient.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace stillwater::ui::kit {

namespace fs = std::filesystem;

namespace {

bool fileExists(const std::string &p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

}  // namespace

std::string iconPath(const std::string &name) {
    if (name.empty()) return "";
    if (name[0] == '/') return fileExists(name) ? name : "";

    static std::mutex mu;
    static std::unordered_map<std::string, std::string> cache;
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = cache.find(name);
        if (it != cache.end()) return it->second;
    }

    std::string result;
    for (const char *ctx : {"Places", "MimeTypes", "Devices", "Applications"}) {
        result = stillwater::iface::themeIconPath(name, ctx);
        if (!result.empty()) break;
    }

    {
        std::lock_guard<std::mutex> lock(mu);
        cache[name] = result;
    }
    return result;
}

bool blankIcon(const sk_sp<SkImage> &img) {
    SkBitmap bm;
    if (!img || !bm.tryAllocPixels(SkImageInfo::MakeN32Premul(32, 32))) return !img;
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas(bm).drawImageRect(img, SkRect::MakeWH(32, 32), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x)
            if (SkColorGetA(bm.getColor(x, y)) > 12) return false;
    return true;
}

sk_sp<SkImage> iconImage(const std::string &name, int targetSize) {
    if (name.empty()) return nullptr;
    const int px = targetSize > 0 ? targetSize : 64;
    const std::string key = name + "@" + std::to_string(px);

    static std::mutex mu;
    static std::unordered_map<std::string, sk_sp<SkImage>> cache;
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }

    sk_sp<SkImage> img;
    if (const std::string svg = stillwater::icons::bundledSvg(name); !svg.empty())
        img = picture::ownSvg(svg, px);
    else
        img = picture::ofFile(iconPath(name), {.square = px, .most = std::max(512, px * 2)});
    if (img && blankIcon(img)) img = nullptr;

    {
        std::lock_guard<std::mutex> lock(mu);
        cache[key] = img;
    }
    return img;
}

sk_sp<SkImage> letterIcon(Gpu &gpu, const std::string &appId, int px) {
    px = std::clamp(px, 16, 512);
    static std::mutex mu;
    static std::unordered_map<std::string, sk_sp<SkImage>> made;
    const std::lock_guard<std::mutex> lock(mu);
    if (made.size() > 500) made.clear();
    sk_sp<SkImage> &kept = made[appId + "@" + std::to_string(px)];
    if (kept) return kept;
    std::string id = appId;
    if (id.size() > 8 && id.ends_with(".desktop")) id.resize(id.size() - 8);
    const size_t dot = id.rfind('.');
    size_t at = dot == std::string::npos || dot + 1 >= id.size() ? 0 : dot + 1;
    while (at < id.size() && static_cast<unsigned char>(id[at]) < 0x80 && !std::isalnum(static_cast<unsigned char>(id[at]))) ++at;
    std::string letter;
    if (at < id.size()) {
        letter = id[at];
        if (static_cast<unsigned char>(id[at]) >= 0x80)
            while (++at < id.size() && (static_cast<unsigned char>(id[at]) & 0xC0) == 0x80) letter += id[at];
        else letter[0] = char(std::toupper(static_cast<unsigned char>(letter[0])));
    }
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::MakeN32Premul(px, px))) return nullptr;
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas c(bm);
    static constexpr uint32_t tones[] = {0xff4a78c8, 0xff3f8f7a, 0xff9a62b8, 0xffc0653f, 0xff5c7a94, 0xffb35273, 0xff6f8a3c, 0xff7a6bd0};
    uint32_t h = 2166136261u;
    for (const unsigned char ch : id) h = (h ^ ch) * 16777619u;
    SkPaint p;
    p.setAntiAlias(true), p.setColor(tones[h % std::size(tones)]);
    const float s = float(px), in = s * .06f;
    const SkRect r = SkRect::MakeLTRB(in, in, s - in, s - in);
    c.drawRoundRect(r, r.width() * .225f, r.width() * .225f, p);
    if (!letter.empty()) {
        SkFont font(gpu.ui(600), s * .5f);
        font.setSubpixel(true);
        SkRect b;
        font.measureText(letter.data(), letter.size(), SkTextEncoding::kUTF8, &b);
        p.setColor(SK_ColorWHITE);
        c.drawSimpleText(letter.data(), letter.size(), SkTextEncoding::kUTF8, s / 2 - b.centerX(), s / 2 - b.centerY(), font, p);
    }
    bm.setImmutable();
    return kept = bm.asImage();
}

FolderLook folderLook(const std::string &name) {
    FolderLook l;
    const size_t a = name.find('#');
    if (a == std::string::npos) { l.base = name; return l; }
    l.base = name.substr(0, a);
    const size_t b = name.find('#', a + 1);
    l.color = name.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
    if (b != std::string::npos) l.symbol = name.substr(b + 1);
    return l;
}

std::string folderIconName(const std::string &base, const std::string &color, const std::string &symbol) {
    if (color.empty() && symbol.empty()) return base;
    return base + "#" + color + "#" + symbol;
}

const std::vector<FolderColor> &folderColors() {
    // Finder's tag colours, a touch softer so the folder's shading still reads
    static const std::vector<FolderColor> k = {
        {"red",    "Red",    Rgba{1.00f, 0.33f, 0.31f, 1}},
        {"orange", "Orange", Rgba{1.00f, 0.62f, 0.18f, 1}},
        {"yellow", "Yellow", Rgba{1.00f, 0.83f, 0.20f, 1}},
        {"green",  "Green",  Rgba{0.30f, 0.80f, 0.40f, 1}},
        {"blue",   "Blue",   Rgba{0.22f, 0.56f, 1.00f, 1}},
        {"purple", "Purple", Rgba{0.70f, 0.42f, 0.95f, 1}},
        {"gray",   "Gray",   Rgba{0.62f, 0.62f, 0.66f, 1}},
    };
    return k;
}

std::optional<Rgba> folderColor(const std::string &id) {
    if (id.empty()) return std::nullopt;
    for (const auto &c : folderColors())
        if (id == c.id) return c.rgb;
    return std::nullopt;
}

const std::vector<FolderSymbol> &folderSymbols() {
    static const std::vector<FolderSymbol> k = {
        // what the special folders wear (icon_theme_spec's folderIconStyles)
        {"description", "Documents"}, {"download", "Downloads"}, {"image", "Pictures"},
        {"music_note", "Music"}, {"movie", "Videos"}, {"desktop_windows", "Desktop"},
        {"home", "Home"}, {"folder_shared", "Shared"}, {"file_copy", "Templates"},
        {"code", "Code"}, {"sports_esports", "Games"}, {"menu_book", "Books"},
        {"lock", "Locked"}, {"cloud", "Cloud"}, {"backup", "Backup"},
        {"schedule", "Recent"}, {"star", "Favourites"},
        // and a few more
        {"favorite", "Loved"}, {"work", "Work"}, {"school", "School"},
        {"photo_camera", "Photos"}, {"terminal", "Scripts"}, {"science", "Research"},
        {"flag", "Flagged"}, {"bolt", "Important"}, {"inventory_2", "Archive"},
    };
    return k;
}

sk_sp<SkColorFilter> folderTint(Rgba c) {
    // Each channel: the colour times the icon's luminance (gained so the folder's light front
    // lands on the colour itself), plus a little lift so the dark back stays coloured
    constexpr float g = 1.45f, lift = 0.05f;
    const float lr = 0.2126f * g, lg = 0.7152f * g, lb = 0.0722f * g;
    const float m[20] = {
        c.r * lr, c.r * lg, c.r * lb, 0, lift,
        c.g * lr, c.g * lg, c.g * lb, 0, lift,
        c.b * lr, c.b * lg, c.b * lb, 0, lift,
        0, 0, 0, 1, 0,
    };
    return SkColorFilters::Matrix(m);
}

Rgba folderSymbolColor(const std::optional<Rgba> &c) {
    if (!c) return folderOverlayColor();
    return fade(mix(*c, Rgba{0.05f, 0.05f, 0.08f, 1.f}, 0.62f), 0.85f);
}

std::string folderOverlayGlyph(const std::string &name) {
    const FolderLook l = folderLook(name);
    if (!l.symbol.empty()) return l.symbol;
    const char *g = stillwater::icons::findFolderOverlayGlyph(l.base);
    return g ? std::string(g) : std::string();
}

Rgba folderOverlayColor() {
    return Rgba{0.18f, 0.24f, 0.27f, 0.85f};
}

namespace {
constexpr Rgba hexRgb(uint32_t rgb) {
    return Rgba{
        float((rgb >> 16) & 0xff) / 255.f,
        float((rgb >> 8) & 0xff) / 255.f,
        float(rgb & 0xff) / 255.f,
        1.f
    };
}
}  // namespace

std::optional<FileOverlaySpec> fileOverlaySpec(const std::string &name) {
    const auto *s = stillwater::icons::findFileIconStyle(name);
    if (!s) return std::nullopt;
    return FileOverlaySpec{s->glyph, hexRgb(s->topRgb), hexRgb(s->bottomRgb)};
}

void icon(Ui &ui, const std::string &fullName, float cx, float cy, float size, float opacity) {
    if (fullName.empty() || size <= 0 || opacity <= 0.001f) return;
    const FolderLook look = folderLook(fullName);
    const std::string &name = look.base;
    const std::optional<Rgba> tint = folderColor(look.color);
    const std::string overlay = folderOverlayGlyph(fullName);
    if (overlay.empty() && !tint) {
        if (auto fspec = fileOverlaySpec(name)) {
            const float cardW = size * 0.6875f;
            const float cardH = size * 0.9375f;
            const float x0 = cx - cardW * 0.5f;
            const float y0 = cy - cardH * 0.5f;
            const float rad = size * 0.12f;
            const float op = std::clamp(opacity, 0.f, 1.f);

            auto toSk4 = [&](Rgba c) { return SkColor4f{c.r, c.g, c.b, c.a * op}; };
            const SkPoint pts[2] = {SkPoint::Make(cx, y0), SkPoint::Make(cx, y0 + cardH)};
            const SkColor4f cols[2] = {toSk4(fspec->topColor), toSk4(fspec->bottomColor)};
            SkPaint p;
            p.setAntiAlias(true);
            p.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, SkTileMode::kClamp), {})));
            ui.canvas()->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x0, y0, cardW, cardH), rad, rad), p);

            const Rgba glyphCol = mix(fspec->bottomColor, Rgba{0.06f, 0.08f, 0.10f, 1.f}, 0.62f);
            glyph(ui, fspec->glyph, cx, cy, size * 0.44f, fade(glyphCol, 0.88f * op), 1.f);
            return;
        }
    }
    const std::string &drawName = overlay.empty() ? name : std::string("folder");
    const int px = int(size * 1.5f);
    // "computer" (the root filesystem's place) is a glyph's name that icon themes know too
    sk_sp<SkImage> img = drawName == "computer" ? nullptr : iconImage(drawName, px > 0 ? px : 64);
    if (img) {
        const float iw = float(img->width());
        const float ih = float(img->height());
        if (iw > 0 && ih > 0) {
            const float s = std::min(size / iw, size / ih);
            const float dw = iw * s;
            const float dh = ih * s;
            const float dx = cx - dw * 0.5f;
            const float dy = cy - dh * 0.5f;

            SkPaint p;
            p.setAlphaf(std::clamp(opacity, 0.f, 1.f));
            if (tint) p.setColorFilter(folderTint(*tint));
            SkSamplingOptions samp(SkFilterMode::kLinear, SkMipmapMode::kLinear);
            ui.canvas()->drawImageRect(img, SkRect::MakeXYWH(dx, dy, dw, dh), samp, &p);
            if (!overlay.empty()) {
                glyph(ui, overlay, cx, cy + size * 0.04f, size * 0.42f,
                      fade(folderSymbolColor(tint), opacity), 1.f);
            }
            return;
        }
    }
    // Fallback: draw glyph with theme primary
    glyph(ui, overlay.empty() ? name : overlay, cx, cy, size * 0.7f, fade(ui.pal().primary, opacity));
}

void icon(Ui &ui, const std::string &name, Box b, float opacity) {
    icon(ui, name, b.cx(), b.cy(), std::min(b.w, b.h), opacity);
}

}  // namespace stillwater::ui::kit
