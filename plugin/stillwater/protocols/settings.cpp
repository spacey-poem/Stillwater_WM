// zmyshell_settings_v1 (protocols/myshell-settings-v1.xml, the original's
// settings_protocol.cpp): the shell's Settings pages setting how the
// compositor looks. Each request becomes the core's globals (blur, rim and
// bloom, shadow model, motion style) or the plugin's own window policy
// (corner radius, heights, glass window rules: policy/windows.cpp).
//
// The screensaver inhibit (the shell's org.freedesktop.ScreenSaver: apps
// that inhibit over D-Bus, not idle-inhibit-v1) holds the core's idle
// inhibit (host idle_inhibit) while any on-screen account's settings object
// has it set; an object going (the shell crashed) lets it go.
//
// The colour adjustment (Display page: night light, contrast, gamma,
// invert) is a ramp for the display's hardware gamma LUT (host outputGamma,
// display/color_adjust.cpp); the core keeps it across reloads.
//
// Not carried yet (no core support): cursor size for the core's own cursor
// (XCURSOR_SIZE is set for clients started after), the receiver
// darkness of windows under a shadow, the rim's blur boost, the SSD palette.
// Obsolete in the original too: window/layer/popout shadows, the overview's
// look, the shadow renderer, wallpaper/background (the shell draws its
// desktop). The splash palette colours the overview's backdrop gradient.

#include "interface.hpp"
#include "display/color_adjust.hpp"
#include "util/json.hpp"
#include "util/qsettings_ini.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

namespace stillwater::iface {

namespace {
// Requests, in XML order.
enum : uint32_t {
    kSetCursorSize = 0,
    kSetScreensaverInhibited,
    kDestroy,
    kSetWindowFrame,
    kSetWindowShadow,
    kSetDesktopBackground,
    kSetWallpaper,
    kSetLayerShadow,
    kSetShadowRenderer,
    kSetColorAdjustment,
    kSetPaperGrain,
    kSetOverviewStyle,
    kSetOverviewExtras,
    kSetOverviewMotion,
    kSetOverviewDrop,
    kSetOverviewFit,
    kSetSplashPalette,
    kSetBlur,
    kSetBlurTone,
    kResetWindowRules,
    kAddWindowRule,
    kApplyWindowRules,
    kSetMotionStyle,
    kSetWindowRuleEdge,
    kSetPopoutShadows,
    kSetShadowElevation,
    kSetBlurRim,
    kSetWindowRuleAppBlur,
    kSetShadowHeights,
    kSetDecorationPalette,
    kSetEdgeBloom,
    kSetEdgeBloomShadows,
    kSetEdgeBloomBackLight,
    kSetEdgeBloomTransmission,
};

constexpr const char *kStyleNames[] = {"glide", "brisk", "bouncy"};

float pct(uint32_t v, uint32_t lo, uint32_t hi) { return std::clamp(v, lo, hi) / 100.0f; }

// 0xAARRGGBB -> straight RGB.
// 0xAARRGGBB -> straight RGBA.
void argbOf(uint32_t argb, float out[4]) {
    out[0] = ((argb >> 16) & 0xff) / 255.0f;
    out[1] = ((argb >> 8) & 0xff) / 255.0f;
    out[2] = (argb & 0xff) / 255.0f;
    out[3] = ((argb >> 24) & 0xff) / 255.0f;
}

void rgbOf(uint32_t argb, float out[3]) {
    out[0] = ((argb >> 16) & 0xff) / 255.0f;
    out[1] = ((argb >> 8) & 0xff) / 255.0f;
    out[2] = (argb & 0xff) / 255.0f;
}
}  // namespace

bool Interface::settingIsRule(uint32_t opcode) {
    return opcode == kAddWindowRule || opcode == kSetWindowRuleEdge || opcode == kSetWindowRuleAppBlur;
}

bool Interface::settingIsRuleReset(uint32_t opcode) { return opcode == kResetWindowRules; }

bool Interface::settingKept(uint32_t opcode) { return opcode != kDestroy; }

bool Interface::screensaverRequest(ms_handle obj, uint32_t uid, uint32_t opcode, const Args &a) {
    if (opcode != kSetScreensaverInhibited) return false;
    if (a.u(0)) screensaverInhibit_[obj] = uid;
    else screensaverInhibit_.erase(obj);
    updateIdleInhibit();
    return true;
}

// Only the account on screen keeps it awake (and the plugin's own video player while it plays);
// called on any change, an object's end and an account switch.
void Interface::updateIdleInhibit() {
    const uint32_t owner = ownerUid();
    const bool on = videoHoldsScreen() || std::any_of(screensaverInhibit_.begin(), screensaverInhibit_.end(), [&](auto &e) { return e.second == owner; });
    if (on == idleInhibited_) return;
    idleInhibited_ = on;
    host.idleInhibit(on);
    host.info(std::string("screensaver inhibit ") + (on ? "on" : "off"));
}

void Interface::settingsRequest(ms_handle, uint32_t opcode, const Args &a) {
    lookSet_ = true;
    switch (opcode) {
    case kSetCursorSize: {
        const uint32_t sz = std::clamp<uint32_t>(a.u(0), 16, 256);
        setenv("XCURSOR_SIZE", std::to_string(sz).c_str(), 1);
        host.cursorConfig({}, sz);
        return;
    }
    case kSetSplashPalette: {  // colors (11 x 0xAARRGGBB), strength_pct, shade_pct
        // Only the gradient's part: base and the three sweep hues (the
        // overview's backdrop, roles/overview.cpp).
        const std::string_view c = a.array(0);
        if (c.size() != 11 * sizeof(uint32_t)) return;
        uint32_t argb[4];
        std::memcpy(argb, c.data(), sizeof(argb));
        SplashPalette p;
        float *to[4] = {p.base, p.sweep[0], p.sweep[1], p.sweep[2]};
        for (int i = 0; i < 4; ++i) {
            to[i][0] = float((argb[i] >> 16) & 0xff);
            to[i][1] = float((argb[i] >> 8) & 0xff);
            to[i][2] = float(argb[i] & 0xff);
        }
        p.strength = std::min<uint32_t>(a.u(1), 100) / 100.0f;
        p.shade = std::min<uint32_t>(a.u(2), 100) / 100.0f;
        splash_ = p;
        overviewChrome();
        return;
    }
    case kSetWindowFrame:  // border_px, radius_px, focused_argb, unfocused_argb
        look_.windowRadius = static_cast<float>(a.u(1));
        rgbOf(a.u(2), look_.rim.focus_color);
        argbOf(a.u(2), look_.frameFocused);
        argbOf(a.u(3), look_.frameUnfocused);
        pushLook();
        applyWindowLooks();
        return;
    case kSetBlur:  // windows, popouts, dock, radius, passes
        look_.blurWindows = a.u(0) != 0;
        look_.blurPopouts = a.u(1) != 0;
        look_.blurDock = a.u(2) != 0;
        look_.blur.radius = static_cast<float>(std::min<uint32_t>(a.u(3), 20));
        look_.blur.passes = std::clamp<uint32_t>(a.u(4), 1, 6);
        blurFlagsChanged();
        return;
    case kSetBlurTone: {  // brightness, contrast, saturation: 1000 = 1
        auto unit = [](uint32_t v) { return std::min<uint32_t>(v, 2000) / 1000.0f; };
        look_.blur.brightness = unit(a.u(0));
        look_.blur.contrast = unit(a.u(1));
        look_.blur.saturation = unit(a.u(2));
        pushLook();
        return;
    }
    case kResetWindowRules:
        pendingRules_.clear();
        return;
    case kAddWindowRule: {  // app_id, blur, opacity_pct
        std::string id(a.s(0));
        if (id.empty()) return;
        WindowRule &r = pendingRules_[id];
        r.blur = a.u(1) != 0;
        r.opacity = pct(a.u(2), 10, 100);
        return;
    }
    case kSetWindowRuleEdge: {  // app_id, inset_px
        std::string id(a.s(0));
        if (!id.empty()) pendingRules_[id].edgeInset = static_cast<int>(std::min<uint32_t>(a.u(1), 8));
        return;
    }
    case kSetWindowRuleAppBlur: {  // app_id, honor
        std::string id(a.s(0));
        if (!id.empty()) pendingRules_[id].appBlur = a.u(1) != 0;
        return;
    }
    case kApplyWindowRules:
        rules_ = pendingRules_;
        rulesApplied_ = true;
        applyWindowLooks();
        return;
    case kSetMotionStyle:
        look_.motionStyle = 0;  // one motion style, glide: brisk and bouncy are no longer offered
        pushLook();
        return;
    case kSetShadowElevation:  // popout_height_pct, window_receiver_pct
        heights_.popout = std::max(heights_.window, pct(a.u(0), 100, 300));
        look_.heightsSet = true;
        host.shadowHeights(heights_.window, heights_.popout);
        for (auto &[h, l] : world.layers) applyGlass(l);
        applyWindowLooks();
        displayFrame();
        return;
    case kSetShadowHeights:  // window_height_pct, popout_height_pct, window_receiver_pct, ambient_pct
        look_.shadow.ambient = pct(a.u(3), 0, 100);
        setShadowHeights(a.u(0), a.u(1));
        return;
    case kSetDecorationPalette:  // island_argb, text_argb
        argbOf(a.u(0), decoIsland_);
        for (auto &[id, w] : world.windows) applyDecoration(w);
        return;
    case kSetEdgeBloom:  // strength_pct, size_px, tail_pct
        look_.rim.bloom_strength = std::min<uint32_t>(a.u(0), 300) / 100.0f;
        look_.rim.bloom_px = static_cast<float>(std::clamp<uint32_t>(a.u(1), 1, 16));
        look_.rim.bloom_tail = pct(a.u(2), 0, 100);
        pushLook();
        return;
    case kSetColorAdjustment:  // temperature_k, contrast_pct, gamma_pct, invert
        setColorAdjustment(a.u(0), a.u(1), a.u(2), a.u(3) != 0);
        return;
    case kSetPaperGrain:  // strength_pct, grain_px, texture_pct, hide_fullscreen
        // On windows only (the core skips fullscreen and PiP itself, so hide_fullscreen has nothing left to do).
        host.paperGrain(a.u(0), a.u(1), a.u(2));
        return;
    case kSetEdgeBloomBackLight:
        look_.rim.bloom_back = std::min<uint32_t>(a.u(0), 500) / 100.0f;
        pushLook();
        return;
    case kSetEdgeBloomTransmission:
        look_.rim.bloom_reflect = std::min<uint32_t>(a.u(0), 300) / 100.0f;
        look_.rim.bloom_all_sides = a.u(1) != 0 ? 1u : 0u;
        pushLook();
        return;
    default:
        return;  // see the top of the file
    }
}

// Window, popout or dock blur turned on or off (look_): everything that shows it follows.
void Interface::blurFlagsChanged() {
    pushLook();
    applyWindowLooks();
    // ext-background-effect: blur is offered while window blur is on.
    for (auto &[obj, iface] : objects_)
        if (iface == "ext_background_effect_manager_v1") host.send(obj, 0, {arg::u(look_.blurWindows ? 1u : 0u)});
    skiaThemeStamp_ = -1;
    desktopThemeStamp_ = -1;
    skiaBarSync();
    desktopSync();
}

// The display's colour adjustment (night light, contrast, gamma, invert) as the gamma ramp.
void Interface::setColorAdjustment(uint32_t temperatureK, uint32_t contrastPct, uint32_t gammaPct, bool invert) {
    ColorAdjustment adj;
    adj.temperatureK = std::clamp(temperatureK, ColorAdjustment::kMinTemperatureK, ColorAdjustment::kNeutralTemperatureK);
    adj.contrast = pct(contrastPct, 50, 150);
    adj.gamma = pct(gammaPct, 50, 200);
    adj.invert = invert;
    // The core resamples to each CRTC's own LUT size.
    const int outputs = host.outputGamma(colorAdjustmentRamp(adj, 1024));
    host.info("colour adjustment " + std::to_string(adj.temperatureK) + "K contrast " + std::to_string(contrastPct) + "% gamma " +
              std::to_string(gammaPct) + "% invert " + std::to_string(adj.invert) + ": " + std::to_string(outputs) + " output(s)");
}

// The window and popout heights (percent), and everything placed by them.
void Interface::setShadowHeights(uint32_t windowPct, uint32_t popoutPct) {
    heights_.window = pct(windowPct, 10, 100);
    heights_.popout = std::max(heights_.window, pct(popoutPct, 10, 300));
    look_.heightsSet = true;
    pushLook();
    for (auto &[h, l] : world.layers) applyGlass(l);
    applyWindowLooks();
    displayFrame();
}

// Everything the core keeps globally, whole (also after a reload: the
// shell doesn't send its settings again).
void Interface::pushLook() const {
    host.shadowParams(look_.shadow);
    if (look_.heightsSet) host.shadowHeights(heights_.window, heights_.popout);
    host.rimParams(look_.rim);
    host.blurParams(look_.blur);
    if (lensSet_) host.lensParams(lens_);
    host.request(std::string(R"({"type":"set_motion_style","style":")") + kStyleNames[look_.motionStyle] + "\"}");
}

// ---- the look from the files ----------------------------------------------------------------
//
// The plugin owns the compositor's look: TelemetryService.conf's appearance keys (what the
// shell's AppearanceManager and the Settings app write) are read at load, again whenever the
// file changes (polled each second) and on a light/dark flip, and applied through the same
// requests the shell sends (each group only when its values changed). The shell's own pushes
// still land the same way; with the file the truth, they agree. The colours derived from the
// palette (decoration and splash palettes) are ui/theme_sync.cpp's.

namespace {

std::string iniText(const std::string &path, const char *section, const char *key) { return qs::textValue(path, section, key); }

int iniInt(const std::string &path, const char *section, const char *key, int fallback, int lo, int hi) {
    const std::string v = iniText(path, section, key);
    if (v.empty()) return fallback;
    char *end = nullptr;
    const long long n = std::strtoll(v.c_str(), &end, 10);
    if (!end || end == v.c_str()) return fallback;
    return int(std::clamp<long long>(n, lo, hi));
}

uint32_t iniUint(const std::string &path, const char *section, const char *key, uint32_t fallback) {
    const std::string v = iniText(path, section, key);
    if (v.empty()) return fallback;
    char *end = nullptr;
    const unsigned long long n = std::strtoull(v.c_str(), &end, 10);
    return end && end != v.c_str() ? uint32_t(n) : fallback;
}

bool iniBool(const std::string &path, const char *section, const char *key, bool fallback) {
    std::string v = iniText(path, section, key);
    for (char &c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (v == "true" || v == "1") return true;
    if (v == "false" || v == "0") return false;
    return fallback;
}

int64_t mtimeNs(const std::string &path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : -1;
}

ms_arg argU(uint32_t v) {
    ms_arg a{};
    a.type = MS_ARG_UINT;
    a.u = v;
    return a;
}

ms_arg argS(const std::string &v) {
    ms_arg a{};
    a.type = MS_ARG_STRING;
    a.data = v.c_str();
    a.len = v.size();
    return a;
}

// AppearanceManager::blurToneFor: what shows through glass squeezed into the band the theme's
// text reads on, blended from SceneFX's plain glass by tonePct; per mille.
void blurTone(bool dark, int tonePct, uint32_t out[3]) {
    const double lo = dark ? 0.0 : 0.72, hi = dark ? 0.32 : 1.0;
    const double fullContrast = hi - lo, fullBrightness = 1.0 + lo - (1.0 - fullContrast) / 2.0, fullSaturation = 1.6;
    constexpr double kPlainBrightness = 0.9, kPlainContrast = 0.9, kPlainSaturation = 1.1;
    const double t = tonePct / 100.0;
    auto mix = [t](double a, double b) { return a + (b - a) * t; };
    auto perMille = [](double v) { return uint32_t(std::lround(std::clamp(v, 0.0, 2.0) * 1000.0)); };
    out[0] = perMille(mix(kPlainBrightness, fullBrightness));
    out[1] = perMille(mix(kPlainContrast, fullContrast));
    out[2] = perMille(mix(kPlainSaturation, fullSaturation));
}

}  // namespace

// The palettes made from app_theme.json's scheme (ui/theme_sync.cpp), through the requests the
// shell sent.
void Interface::lookPalettePush(uint32_t islandArgb, uint32_t textArgb) {
    const ms_arg v[2] = {argU(islandArgb), argU(textArgb)};
    settingsRequest(0, kSetDecorationPalette, Args{v, 2});
}

void Interface::lookSplashPush(const uint32_t colors[11], uint32_t strengthPct, uint32_t shadePct) {
    ms_arg v[3] = {};
    v[0].type = MS_ARG_ARRAY;
    v[0].data = reinterpret_cast<const char *>(colors);
    v[0].len = 11 * sizeof(uint32_t);
    v[1] = argU(strengthPct);
    v[2] = argU(shadePct);
    settingsRequest(0, kSetSplashPalette, Args{v, 3});
}

// AppearanceManager's constructor's reads (its defaults, its clamps).
AppearanceFile Interface::appearanceRead() const {
    const std::string p = qs::shellConfPath();
    AppearanceFile f;
    f.radiusPx = iniInt(p, "Frame", "radiusPx", 12, 0, 64);
    f.focusedArgb[1] = iniUint(p, "Frame", "focusedArgb", 0xFFD0BCFFu);
    f.unfocusedArgb[1] = iniUint(p, "Frame", "unfocusedArgb", 0xFF49454Fu);
    f.focusedArgb[0] = iniUint(p, "Frame", "focusedArgbLight", 0xFF6750A4u);
    f.unfocusedArgb[0] = iniUint(p, "Frame", "unfocusedArgbLight", 0xFFCAC4D0u);
    f.windowHeightPct = iniInt(p, "Frame", "windowHeightPct", 100, 10, 100);
    f.popoutHeightPct = iniInt(p, "Frame", "popoutHeightPct", 150, 10, 300);
    f.ambientPct = iniInt(p, "Frame", "ambientPct", 40, 0, 100);
    f.receiverPct = iniInt(p, "Frame", "windowReceiverPct", 45, 0, 100);
    const int legacyBloom = iniInt(p, "Frame", "bloomStrengthPct", 25, 0, 300);
    f.bloomStrengthPct[1] = iniInt(p, "Frame", "bloomStrengthDarkPct", legacyBloom, 0, 300);
    f.bloomStrengthPct[0] = iniInt(p, "Frame", "bloomStrengthLightPct", legacyBloom, 0, 300);
    f.bloomBackPct[1] = iniInt(p, "Frame", "bloomBackDarkPct", 100, 0, 500);
    f.bloomBackPct[0] = iniInt(p, "Frame", "bloomBackLightPct", 100, 0, 500);
    f.bloomReflectPct[1] = iniInt(p, "Frame", "bloomReflectDarkPct", 100, 0, 300);
    f.bloomReflectPct[0] = iniInt(p, "Frame", "bloomReflectLightPct", 100, 0, 300);
    f.bloomSizePx = iniInt(p, "Frame", "bloomSizePx", 5, 1, 16);
    f.bloomTailPct = iniInt(p, "Frame", "bloomTailPct", 50, 0, 100);
    f.bloomAllSides = iniBool(p, "Frame", "bloomAllSides", false);
    f.temperatureK = iniInt(p, "Color", "temperatureK", 6500, 1000, 6500);
    f.contrastPct = iniInt(p, "Color", "contrastPct", 100, 50, 150);
    f.gammaPct = iniInt(p, "Color", "gammaPct", 100, 50, 200);
    f.invert = iniBool(p, "Color", "invert", false);
    f.blurWindows = iniBool(p, "Blur", "windows", true);
    f.blurPopouts = iniBool(p, "Blur", "popouts", true);
    f.blurDock = iniBool(p, "Blur", "dock", true);
    f.blurRadius = iniInt(p, "Blur", "radius", 5, 1, 20);
    f.blurPasses = iniInt(p, "Blur", "passes", 2, 1, 6);
    f.blurTonePct = iniInt(p, "Blur", "tonePct", 50, 0, 100);
    f.motionStyle = 0;  // glide, whatever an older [Motion] style says
    f.rulesJson = iniText(p, "WindowRules", "json");
    f.cursorSize = iniInt(p, "Theme", "lastCursorSize", 24, 16, 256);
    f.cursorTheme = iniText(p, "Theme", "lastCursorTheme");
    f.darkCursorTheme = iniText(p, "Theme", "lastDarkCursorTheme");
    f.damageOverlay = iniBool(p, "Blur", "experimentalDamageOverlay", false);
    f.blurBoxesOverlay = iniBool(p, "Blur", "experimentalBlurBoxes", false);
    // The Settings app's ranges (tools/settings/appearance_prefs.cpp, display_prefs.cpp).
    for (const char *k : {"lensBandPx", "lensBendPx", "lensCurveTenths", "lensRgbSplit"})
        if (!iniText(p, "Blur", k).empty()) f.lensInFile = true;
    f.lensBandPx = iniInt(p, "Blur", "lensBandPx", 14, 0, 64);
    f.lensBendPx = iniInt(p, "Blur", "lensBendPx", 10, 0, 40);
    f.lensCurveTenths = iniInt(p, "Blur", "lensCurveTenths", 22, 10, 80);
    f.lensRgbSplit = iniBool(p, "Blur", "lensRgbSplit", false);
    f.grainEnabled = iniBool(p, "PaperGrain", "enabled", false);
    f.grainStrengthPct = iniInt(p, "PaperGrain", "strengthPct", 25, 5, 100);
    f.grainSizePx = iniInt(p, "PaperGrain", "sizePx", 1, 1, 3);
    f.grainTexturePct = iniInt(p, "PaperGrain", "texturePct", 35, 0, 100);
    return f;
}

// `force`: everything (a load); else what changed since the last apply, or depends on the mode.
void Interface::appearanceApply(bool force) {
    const std::string path = qs::shellConfPath();
    const int64_t m = mtimeNs(path);
    const int dark = settings_.uiDark == 0 ? 0 : 1;
    if (!force && m == appearanceMtime_ && dark == appearanceDark_) return;
    if (m < 0 && !force) return;  // no file (yet): the defaults stand as the core has them
    appearanceMtime_ = m;
    osdPrefsLoad();  // [Osd]: the OSD's place and the keys' step curves (policy/keys.cpp)
    const AppearanceFile f = appearanceRead();
    const AppearanceFile o = appearanceLast_;  // a copy: appearanceLast_ takes the new values below
    const bool all = force || !appearanceApplied_, modeFlip = dark != appearanceDark_;
    appearanceDark_ = dark;
    appearanceApplied_ = true;
    appearanceLast_ = f;
    auto req = [this](uint32_t opcode, std::initializer_list<ms_arg> args) {
        const std::vector<ms_arg> v(args);
        settingsRequest(0, opcode, Args{v.data(), uint32_t(v.size())});
    };

    if (all || modeFlip || f.radiusPx != o.radiusPx || f.focusedArgb[dark] != o.focusedArgb[dark] || f.unfocusedArgb[dark] != o.unfocusedArgb[dark])
        req(kSetWindowFrame, {argU(2), argU(uint32_t(f.radiusPx)), argU(f.focusedArgb[dark]), argU(f.unfocusedArgb[dark])});
    if (all || f.windowHeightPct != o.windowHeightPct || f.popoutHeightPct != o.popoutHeightPct || f.receiverPct != o.receiverPct ||
        f.ambientPct != o.ambientPct)
        req(kSetShadowHeights, {argU(uint32_t(f.windowHeightPct)), argU(uint32_t(f.popoutHeightPct)), argU(uint32_t(f.receiverPct)),
                                argU(uint32_t(f.ambientPct))});
    if (all || modeFlip || f.bloomStrengthPct[dark] != o.bloomStrengthPct[dark] || f.bloomSizePx != o.bloomSizePx || f.bloomTailPct != o.bloomTailPct ||
        f.bloomBackPct[dark] != o.bloomBackPct[dark] || f.bloomReflectPct[dark] != o.bloomReflectPct[dark] || f.bloomAllSides != o.bloomAllSides) {
        req(kSetEdgeBloom, {argU(uint32_t(f.bloomStrengthPct[dark])), argU(uint32_t(f.bloomSizePx)), argU(uint32_t(f.bloomTailPct))});
        req(kSetEdgeBloomBackLight, {argU(uint32_t(f.bloomBackPct[dark]))});
        req(kSetEdgeBloomTransmission, {argU(uint32_t(f.bloomReflectPct[dark])), argU(f.bloomAllSides ? 1u : 0u)});
    }
    if (all || f.temperatureK != o.temperatureK || f.contrastPct != o.contrastPct || f.gammaPct != o.gammaPct || f.invert != o.invert)
        req(kSetColorAdjustment, {argU(uint32_t(f.temperatureK)), argU(uint32_t(f.contrastPct)), argU(uint32_t(f.gammaPct)), argU(f.invert ? 1u : 0u)});
    if (all || f.blurWindows != o.blurWindows || f.blurPopouts != o.blurPopouts || f.blurDock != o.blurDock || f.blurRadius != o.blurRadius ||
        f.blurPasses != o.blurPasses)
        req(kSetBlur, {argU(f.blurWindows), argU(f.blurPopouts), argU(f.blurDock), argU(uint32_t(f.blurRadius)), argU(uint32_t(f.blurPasses))});
    if (all || modeFlip || f.blurTonePct != o.blurTonePct) {
        uint32_t t[3];
        blurTone(dark != 0, f.blurTonePct, t);
        req(kSetBlurTone, {argU(t[0]), argU(t[1]), argU(t[2])});
    }
    // The glass lens, as `msg plugin lens` sets it (interface.cpp): kept in lens_ for pushLook and the stash.
    if (f.lensInFile && (all || f.lensBandPx != o.lensBandPx || f.lensBendPx != o.lensBendPx || f.lensCurveTenths != o.lensCurveTenths ||
                         f.lensRgbSplit != o.lensRgbSplit || !o.lensInFile)) {
        lens_ = {float(f.lensBandPx), float(f.lensBendPx), f.lensCurveTenths / 10.0f, f.lensRgbSplit ? 1u : 0u};
        lensSet_ = true;
        host.lensParams(lens_);
    }
    if (all || f.grainEnabled != o.grainEnabled || f.grainStrengthPct != o.grainStrengthPct || f.grainSizePx != o.grainSizePx ||
        f.grainTexturePct != o.grainTexturePct)
        req(kSetPaperGrain, {argU(f.grainEnabled ? uint32_t(f.grainStrengthPct) : 0u), argU(uint32_t(f.grainSizePx)),
                             argU(uint32_t(f.grainTexturePct)), argU(1u)});
    if (all || f.motionStyle != o.motionStyle) req(kSetMotionStyle, {argU(f.motionStyle)});
    if (all || f.cursorSize != o.cursorSize) req(kSetCursorSize, {argU(uint32_t(f.cursorSize))});
    if (all || modeFlip || f.cursorTheme != o.cursorTheme || f.darkCursorTheme != o.darkCursorTheme) {
        const std::string &ct = (dark && !f.darkCursorTheme.empty()) ? f.darkCursorTheme : f.cursorTheme;
        if (!ct.empty()) {
            setenv("XCURSOR_THEME", ct.c_str(), 1);
            host.cursorConfig(ct, 0);
        }
    }
    // Settings > Experiments > Damage overlay: drawn by the core (render/windows_damage.rs).
    if (all || f.damageOverlay != o.damageOverlay)
        host.request(f.damageOverlay ? R"({"type":"debug_overlay","windows_damage":true})" : R"({"type":"debug_overlay","windows_damage":false})");
    // Settings > Experiments > Blur boxes: the regions the core's blurs cache.
    if (all || f.blurBoxesOverlay != o.blurBoxesOverlay)
        host.request(f.blurBoxesOverlay ? R"({"type":"debug_overlay","blur_boxes":true})" : R"({"type":"debug_overlay","blur_boxes":false})");
    if (all || f.rulesJson != o.rulesJson) {
        // The whole list, one batch (reset / add... / apply), as the shell sends it.
        req(kResetWindowRules, {});
        const json::Value rules = json::parse(f.rulesJson);
        if (rules.isArray())
            for (const json::Value &r : rules.a) {
                if (!r.isObject()) continue;
                const std::string app = r.str("appId");
                if (app.empty()) continue;
                const json::Value *blur = r.get("blur"), *appBlur = r.get("appBlur");
                req(kAddWindowRule, {argS(app), argU(blur && blur->b ? 1u : 0u), argU(uint32_t(std::clamp(int(r.num("opacity", 100)), 10, 100)))});
                req(kSetWindowRuleEdge, {argS(app), argU(uint32_t(std::clamp(int(r.num("edge", 0)), 0, 8)))});
                req(kSetWindowRuleAppBlur, {argS(app), argU(!appBlur || appBlur->kind != json::Value::Bool || appBlur->b ? 1u : 0u)});
            }
        req(kApplyWindowRules, {});
    }
    themeSync(all);  // the colour palette from the seed keys (ui/theme_sync.cpp)
    reminderSync();  // the shell's Reminder, kept ringing (ui/reminder_glue.cpp)
}

}  // namespace stillwater::iface
