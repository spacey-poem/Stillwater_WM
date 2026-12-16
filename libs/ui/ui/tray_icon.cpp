#include "ui/tray_icon.hpp"

#include "ui/kit/icon.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkColorType.h"
#include "include/core/SkImageInfo.h"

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

}  // namespace

sk_sp<SkImage> trayIconImage(const std::string &iconName,
                             const std::string &themePath,
                             const svc::SniPixmap *pixmap,
                             int targetPx) {
    static std::mutex mu;
    static std::unordered_map<const svc::SniPixmap *, sk_sp<SkImage>> pixCache;
    static std::unordered_map<std::string, sk_sp<SkImage>> themeCache;

    if (pixmap && pixmap->valid()) {
        std::lock_guard<std::mutex> lk(mu);
        auto it = pixCache.find(pixmap);
        if (it != pixCache.end()) return it->second;
        sk_sp<SkImage> img = pixmapToImage(*pixmap);
        if (pixCache.size() > 128) pixCache.clear();
        pixCache[pixmap] = img;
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
