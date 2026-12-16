// The colour palette, without the shell: what telemetry-service's AppearanceManager did with
// its seed (writeAppTheme, pushDecorationPalette, pushSplashPalette, writeImePopupTheme).
//
// The inputs are TelemetryService.conf's [Theme] keys (seedColor, seedFromWallpaper,
// paletteVariant, gradientSweepDeg, gradientContrastPct, colorOverrides; written by the Settings
// app, the palette's settings and the old shell alike) and the wallpaper in effect (the dark one
// in dark mode, when set). From them, util/material_palette.cpp (the shell's generator, shared
// with the Settings app) makes both schemes, and:
//   - ~/.config/myshell/app_theme.json gets `schemes`, the active `scheme`, `isDarkMode`,
//     `frameFocusedColor` (its primary) and `wallpaperSeedColor`; every other key is left as
//     it is, and the file is written only when one of these changed. A file that isn't there
//     yet is made. The plugin's Skia UI (ui/bar_theme.cpp), the SDK apps and settingsd read it.
//   - the decoration palette (window islands: surface, colorOnSurface) and the splash palette
//     (the overview's backdrop) go to the core as the shell's settings-v1 requests did;
//   - ~/.config/myshell/ime_popup.conf, for myshell-autocorrect's popout.
// Run with appearanceApply: at load, when the conf changes, on a light/dark flip. The shell is
// told (EVENT:SHELL_FLAG skia_theme 1) so it leaves all of this alone.
#include "interface.hpp"
#include "util/account.hpp"
#include "util/config.hpp"
#include "util/json.hpp"
#include "util/material_palette.hpp"
#include "util/qsettings_ini.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "include/codec/SkCodec.h"
#include "include/codec/SkJpegDecoder.h"
#include "include/codec/SkPngDecoder.h"
#include "include/codec/SkWebpDecoder.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace stillwater::iface {

namespace {

namespace pal = stillwater::palette;

std::string configHome() {
    return stillwater::account::configHome();
}

std::string themePath() {
    if (const char *p = std::getenv("MYSHELL_APP_THEME"); p && *p) return p;
    return configHome() + "/stillwater/app_theme.json";
}

bool readAll(const std::string &path, std::string &out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool writeAtomic(const std::string &path, const std::string &text) {
    const size_t slash = path.rfind('/');
    if (slash != std::string::npos) ::mkdir(path.substr(0, slash).c_str(), 0755);
    const std::string tmp = path + ".tmp";
    FILE *f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fclose(f) != 0 || !ok) {
        std::remove(tmp.c_str());
        return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

int confInt(const std::string &p, const char *section, const char *key, int fallback, int lo, int hi) {
    const std::string v = qs::textValue(p, section, key);
    if (v.empty()) return fallback;
    char *end = nullptr;
    const long n = std::strtol(v.c_str(), &end, 10);
    return end == v.c_str() ? fallback : int(std::clamp<long>(n, lo, hi));
}

bool confBool(const std::string &p, const char *section, const char *key, bool fallback) {
    const std::string v = lower(qs::textValue(p, section, key));
    return v == "true" || v == "1" ? true : v == "false" || v == "0" ? false : fallback;
}

// A file:// URL as a path (setWallpaper's normalisation).
std::string localPath(std::string p) {
    if (p.rfind("file://", 0) == 0) p = p.substr(7);
    return p;
}

// The shell's cache key for a wallpaper's seed (updateWallpaperSeed): path, size, mtime in ms.
std::string wallKey(const std::string &path) {
    struct stat st{};
    if (path.empty() || ::stat(path.c_str(), &st) != 0) return {};
    char buf[64];
    std::snprintf(buf, sizeof buf, "|%lld|%lld", static_cast<long long>(st.st_size),
                  static_cast<long long>(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000);
    return "v1|" + path + buf;
}

// The wallpaper's seed: decoded small (JPEG decodes straight to 1/8 its size), squeezed to
// 128 px a side as the shell's seedFromImage does. Empty when it can't be read or is grey.
std::string decodeSeed(const std::string &path) {
#ifdef MYSHELL_HAVE_SKIA
    sk_sp<SkData> data = SkData::MakeFromFileName(path.c_str());
    if (!data || data->size() < 8) return {};
    SkCodec::Result r;
    std::unique_ptr<SkCodec> codec;
    if (SkPngDecoder::IsPng(data->data(), data->size())) codec = SkPngDecoder::Decode(data, &r);
    else if (SkJpegDecoder::IsJpeg(data->data(), data->size())) codec = SkJpegDecoder::Decode(data, &r);
    else if (SkWebpDecoder::IsWebp(data->data(), data->size())) codec = SkWebpDecoder::Decode(data, &r);
    if (!codec) return {};
    const SkISize full = codec->dimensions();
    if (full.isEmpty()) return {};
    const float scale = std::min(1.f, 256.f / float(std::max(full.width(), full.height())));
    const SkISize dims = codec->getScaledDimensions(scale);
    SkBitmap src;
    if (!src.tryAllocPixels(SkImageInfo::MakeN32(dims.width(), dims.height(), kUnpremul_SkAlphaType))) return {};
    if (codec->getPixels(src.info(), src.getPixels(), src.rowBytes()) != SkCodec::kSuccess) {
        // A truncated file still gives its decoded rows; anything else is no picture.
        if (codec->getPixels(src.info(), src.getPixels(), src.rowBytes()) != SkCodec::kIncompleteInput) return {};
    }
    constexpr int kSide = 128;
    SkBitmap small;
    if (!small.tryAllocN32Pixels(kSide, kSide)) return {};
    small.eraseColor(SK_ColorTRANSPARENT);
    {
        SkCanvas canvas(small);
        canvas.drawImageRect(src.asImage(), SkRect::MakeWH(kSide, kSide), SkSamplingOptions(SkFilterMode::kNearest), nullptr);
    }
    // N32 is BGRA in memory on little-endian: each pixel reads as 0xAARRGGBB.
    return pal::seedFromPixels(static_cast<const uint32_t *>(small.getPixels()), kSide, kSide, int(small.rowBytesAsPixels()));
#else
    (void)path;
    return {};
#endif
}

uint32_t argbOf(const pal::SchemeMap &m, const char *role) {
    const auto it = m.find(role);
    pal::Rgb c;
    if (it == m.end() || !pal::parseHex(it->second, c)) return 0xFF000000u;
    return 0xFF000000u | uint32_t(c.r) << 16 | uint32_t(c.g) << 8 | uint32_t(c.b);
}

json::Value str(const std::string &s) {
    json::Value v;
    v.kind = json::Value::String;
    v.s = s;
    return v;
}

json::Value schemeJson(const pal::SchemeMap &m) {
    json::Value o;
    o.kind = json::Value::Object;
    // The shell's spelling: #rrggbb.
    for (const auto &[role, hex] : m) o.o.emplace_back(role, str(lower(hex)));
    return o;
}

// Same roles and colours (case aside).
bool sameScheme(const json::Value *have, const pal::SchemeMap &want) {
    if (!have || !have->isObject() || have->o.size() != want.size()) return false;
    for (const auto &[role, hex] : want) {
        const json::Value *v = have->get(role.c_str());
        if (!v || v->kind != json::Value::String || lower(v->s) != lower(hex)) return false;
    }
    return true;
}

// Sets doc[key] = v; true if that changed anything.
bool setKey(json::Value &doc, const char *key, json::Value v) {
    for (auto &[k, cur] : doc.o)
        if (k == key) {
            if (json::dump(cur) == json::dump(v)) return false;
            cur = std::move(v);
            return true;
        }
    doc.o.emplace_back(key, std::move(v));
    return true;
}

int64_t fileStamp(const std::string &path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : -1;
}

}  // namespace

// Each second: another writer (a shell that wrote before it heard skia_theme, an old Settings
// app) changed the file. Ours are put back only where they differ.
void Interface::themeWatch() {
    if (themeFileStamp_ != -2 && fileStamp(themePath()) != themeFileStamp_) themeSync(false);
}

int Interface::accountDarkFlag() {
    std::string text;
    if (!readAll(themePath(), text)) return -1;
    const json::Value doc = json::parse(text);
    const json::Value *v = doc.get("isDarkMode");
    return v && v->kind == json::Value::Bool ? (v->b ? 1 : 0) : -1;
}

void Interface::themeSync(bool force) {
    // Another account's mirror before its files arrive: writing now would send its home an
    // app_theme.json made from defaults, over its own.
    if (ownerUid() != primaryUid() && !agentReady(ownerUid())) return;
    const std::string conf = qs::shellConfPath();
    const int darkFlag = settings_.uiDark;
    const bool dark = darkFlag != 0;

    // The seed: the wallpaper's when asked for and it has a colour, else the one picked.
    std::string seed = qs::textValue(conf, "Theme", "seedColor");
    if (pal::Rgb c; !pal::parseHex(seed, c)) seed = "#6750A4";
    const bool fromWall = confBool(conf, "Theme", "seedFromWallpaper", false);
    std::string wallSeed;
    if (fromWall) {
        std::string wall = localPath(qs::textValue(conf, "Desktop", "wallpaperPath"));
        if (const std::string d = localPath(qs::textValue(conf, "Desktop", "darkWallpaperPath")); dark && !d.empty()) wall = d;
        // Another account's wallpaper is in its home, which this account can't read: its agent's
        // copy (fetched for the desktop; "" while on its way, then this runs again).
        wall = agentWallpaper(ownerUid(), wall);
        const std::string key = wallKey(wall);
        if (key.empty()) {
            themeWallKey_.clear(), themeWallSeed_.clear();
        } else if (key != themeWallKey_) {
            themeWallKey_ = key;
            // The shell's own cache of it, when it saw this very file; else decode.
            themeWallSeed_ = qs::textValue(conf, "Theme", "wallpaperSeedKey") == key ? qs::textValue(conf, "Theme", "wallpaperSeed") : decodeSeed(wall);
            host.debug("theme: wallpaper seed " + (themeWallSeed_.empty() ? std::string("(none)") : themeWallSeed_) + " from " + wall);
        }
        wallSeed = themeWallSeed_;
        if (pal::Rgb c; pal::parseHex(wallSeed, c)) seed = wallSeed;
    }
    pal::Style style;
    style.variant = static_cast<pal::Variant>(confInt(conf, "Theme", "paletteVariant", 0, 0, 4));
    style.sweepDeg = confInt(conf, "Theme", "gradientSweepDeg", 45, 0, 90);
    style.contrastPct = confInt(conf, "Theme", "gradientContrastPct", 35, 0, 100);
    const json::Value overrides = json::parse(qs::textValue(conf, "Theme", "colorOverrides"));

    pal::SchemeMap schemes[2];
    for (int mode = 0; mode < 2; ++mode) {
        schemes[mode] = pal::generateScheme(seed, mode == 1, style);
        // Settings > Color's per-role edits, over what the seed made.
        const json::Value *edits = overrides.isObject() ? overrides.get(mode ? "dark" : "light") : nullptr;
        if (edits && edits->isObject())
            for (const auto &[role, v] : edits->o)
                if (pal::Rgb c; v.kind == json::Value::String && schemes[mode].count(role) && pal::parseHex(v.s, c)) schemes[mode][role] = pal::toHex(c);
    }
    const pal::SchemeMap &active = schemes[dark ? 1 : 0];

    // app_theme.json: only our keys, only when they changed.
    const std::string path = themePath();
    std::string text;
    json::Value doc;
    const bool existed = readAll(path, text);
    if (existed) doc = json::parse(text);
    const bool fresh = !doc.isObject();
    if (fresh) {
        doc = json::Value{};
        doc.kind = json::Value::Object;
        // A first file: the keys its readers need, at the shell's defaults.
        const AppearanceFile f = appearanceRead();
        auto num = [](double n) { json::Value v; v.kind = json::Value::Number; v.n = n; return v; };
        auto boolean = [](bool b) { json::Value v; v.kind = json::Value::Bool; v.b = b; return v; };
        setKey(doc, "version", num(1));
        setKey(doc, "frameRadiusPx", num(f.radiusPx));
        setKey(doc, "blurWindows", boolean(f.blurWindows));
        setKey(doc, "blurPopouts", boolean(f.blurPopouts));
        setKey(doc, "blurDock", boolean(f.blurDock));
        setKey(doc, "blurTonePct", num(f.blurTonePct));
        setKey(doc, "motionStyle", str(f.motionStyle == 1 ? "brisk" : f.motionStyle == 2 ? "bouncy" : "glide"));
    }
    bool dirty = fresh;
    if (darkFlag >= 0) {
        json::Value b;
        b.kind = json::Value::Bool, b.b = dark;
        dirty |= setKey(doc, "isDarkMode", b);
    }
    const json::Value *have = doc.get("schemes");
    if (!have || !sameScheme(have->get("light"), schemes[0]) || !sameScheme(have->get("dark"), schemes[1])) {
        json::Value s;
        s.kind = json::Value::Object;
        s.o.emplace_back("light", schemeJson(schemes[0]));
        s.o.emplace_back("dark", schemeJson(schemes[1]));
        setKey(doc, "schemes", std::move(s));
        dirty = true;
    }
    if (!sameScheme(doc.get("scheme"), active)) dirty |= setKey(doc, "scheme", schemeJson(active));
    // A glass window's edge and settingsd's flip both take the primary.
    if (const auto it = active.find("primary"); it != active.end()) {
        const json::Value *edge = doc.get("frameFocusedColor");
        if (!edge || edge->kind != json::Value::String || lower(edge->s) != lower(it->second)) dirty |= setKey(doc, "frameFocusedColor", str(lower(it->second)));
        // gsettings' accent-color (the portal's accent for GTK/libadwaita apps), nothing else.
        if (scheme_) scheme_->setAccent(lower(it->second));
    }
    if (!wallSeed.empty()) {
        const json::Value *w = doc.get("wallpaperSeedColor");
        if (!w || w->kind != json::Value::String || lower(w->s) != lower(wallSeed)) dirty |= setKey(doc, "wallpaperSeedColor", str(wallSeed));
    }
    if (dirty) {
        if (writeAtomic(path, json::dump(doc) + "\n")) host.info(std::string("theme: ") + (fresh ? "made " : "updated ") + path);
        else host.warn("theme: can't write " + path);
    }
    themeFileStamp_ = fileStamp(path);

    // The core's palettes and the IME popout's colours: when they changed (or a load).
    const std::string font = doc.str("font");
    const uint32_t island = argbOf(active, "surface"), ink = argbOf(active, "colorOnSurface");
    static const char *const kSplashRoles[] = {
        "splashBase", "brandVividStart", "brandVividMid", "brandVividEnd",
        "splashDotHalo", "splashDotCore", "splashFlashKey", "splashFlashCaps",
        "splashFlashBackspace", "splashWrong", "splashWrongAlt",
    };
    uint32_t splash[11];
    for (int i = 0; i < 11; ++i) splash[i] = argbOf(active, kSplashRoles[i]);
    // AppearanceManager::pushSplashPalette's strength and bottom shade.
    const double contrast = style.contrastPct / 100.0;
    const uint32_t strength = dark ? 32 : 30;
    const uint32_t shade = uint32_t(std::lround(100 * (dark ? 0.2 + 0.7 * contrast : 0.03 + 0.2 * contrast)));
    std::string sig = std::to_string(island) + "/" + std::to_string(ink) + "/" + std::to_string(strength) + "/" + std::to_string(shade);
    for (uint32_t c : splash) sig += "/" + std::to_string(c);
    if (force || sig != themePushed_) {
        themePushed_ = sig;
        lookPalettePush(island, ink);
        lookSplashPush(splash, strength, shade);
    }

    static const char *const kImeRoles[] = {
        "surfaceContainerHigh", "colorOnSurface", "colorOnSurfaceVariant", "outlineVariant",
        "primary", "colorOnPrimary", "secondaryContainer", "colorOnSecondaryContainer",
    };
    std::string ime = "# Written by the compositor (plugin ui/theme_sync.cpp) for myshell-autocorrect's popout.\n";
    for (const char *role : kImeRoles) {
        const auto it = active.find(role);
        ime += std::string(role) + "=" + (it == active.end() ? std::string("#000000") : lower(it->second)) + "\n";
    }
    if (!font.empty()) ime += "font=" + font + "\n";
    ime += std::string("dark=") + (dark ? "1" : "0") + "\n";
    ime += "radius=" + std::to_string(appearanceRead().radiusPx) + "\n";
    // myshell-autocorrect runs once for the whole screen, as the compositor's own account: its
    // copy is this process's, whoever is on screen (the account's own is the account's look).
    const std::string imePath = configPath("ime_popup.conf");
    if (std::string cur; !readAll(imePath, cur) || cur != ime) writeAtomic(imePath, ime);
}

}  // namespace stillwater::iface
