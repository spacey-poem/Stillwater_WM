#include "util/material_palette.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace stillwater::palette {

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Dgb { double r, g, b; };
struct Lab { double L, a, b; };
struct Lch { double L, C, h; };

double toLinear(double c) {
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double toGamma(double c) {
    return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
}

Dgb linearFromRgb(Rgb c) {
    return {toLinear(c.r / 255.0), toLinear(c.g / 255.0), toLinear(c.b / 255.0)};
}

Lab oklabFromLinear(Dgb c) {
    const double l = std::cbrt(0.4122214708 * c.r + 0.5363325363 * c.g + 0.0514459929 * c.b);
    const double m = std::cbrt(0.2119034982 * c.r + 0.6806995451 * c.g + 0.1073969566 * c.b);
    const double s = std::cbrt(0.0883024619 * c.r + 0.2817188376 * c.g + 0.6299787005 * c.b);
    return {
        0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
        1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
        0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s,
    };
}

Dgb linearFromOklab(Lab c) {
    double l = c.L + 0.3963377774 * c.a + 0.2158037573 * c.b;
    double m = c.L - 0.1055613458 * c.a - 0.0638541728 * c.b;
    double s = c.L - 0.0894841775 * c.a - 1.2914855480 * c.b;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    return {
        4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
        -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
        -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s,
    };
}

bool inGamut(Dgb c) {
    constexpr double e = 1e-5;
    return c.r >= -e && c.r <= 1 + e && c.g >= -e && c.g <= 1 + e && c.b >= -e && c.b <= 1 + e;
}

double luminance(Dgb c) { return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b; }

double yFromLstar(double lstar) {
    const double f = (lstar + 16.0) / 116.0;
    return lstar > 8.0 ? f * f * f : lstar / 903.2962962;
}

Lab lch(double L, double C, double hueDeg) {
    const double h = hueDeg * kPi / 180.0;
    return {L, C * std::cos(h), C * std::sin(h)};
}

Dgb clampedAt(double L, double chroma, double hueDeg) {
    const Dgb full = linearFromOklab(lch(L, chroma, hueDeg));
    if (inGamut(full)) return full;
    double lo = 0.0, hi = chroma;
    for (int i = 0; i < 18; ++i) {
        const double mid = (lo + hi) / 2.0;
        if (inGamut(linearFromOklab(lch(L, mid, hueDeg)))) lo = mid;
        else hi = mid;
    }
    return linearFromOklab(lch(L, lo, hueDeg));
}

Rgb rgbFromLinear(Dgb c) {
    auto ch = [](double v) -> uint8_t {
        const double g = std::clamp(toGamma(std::clamp(v, 0.0, 1.0)), 0.0, 1.0);
        return uint8_t(std::clamp(int(std::lround(g * 255.0)), 0, 255));
    };
    return {ch(c.r), ch(c.g), ch(c.b)};
}

Lch lchFromRgb(Rgb c) {
    const Lab lab = oklabFromLinear(linearFromRgb(c));
    double h = std::atan2(lab.b, lab.a) * 180.0 / kPi;
    if (h < 0) h += 360.0;
    return {lab.L, std::hypot(lab.a, lab.b), h};
}

double wrapHue(double h) {
    h = std::fmod(h, 360.0);
    return h < 0 ? h + 360.0 : h;
}

constexpr double kPrimaryChroma = 0.13;
constexpr double kSecondaryChroma = 0.042;
constexpr double kTertiaryChroma = 0.065;
constexpr double kNeutralChroma = 0.008;
constexpr double kNeutralVariantChroma = 0.022;
constexpr double kErrorHue = 28.0;
constexpr double kErrorChroma = 0.19;

struct Pal { double hue, chroma; };

void palettesForStyle(double h, const Style &style, Pal &pp, Pal &sp, Pal &tp, Pal &np, Pal &nvp) {
    const double sweep = std::clamp(style.sweepDeg, 0, 90);
    const double spread = std::max(sweep, 20.0);
    pp = {h, kPrimaryChroma};
    sp = {h, kSecondaryChroma};
    tp = {wrapHue(h + 60.0), kTertiaryChroma};
    np = {h, kNeutralChroma};
    nvp = {h, kNeutralVariantChroma};
    switch (style.variant) {
    case Variant::TonalSpot:
        break;
    case Variant::Vibrant:
        pp = {h, 0.17};
        sp = {wrapHue(h - spread), 0.075};
        tp = {wrapHue(h + spread), 0.095};
        np = {h, 0.010};
        nvp = {h, 0.024};
        break;
    case Variant::Expressive:
        pp = {wrapHue(h + 240.0), 0.12};
        sp = {wrapHue(h + 240.0 - spread), 0.065};
        tp = {wrapHue(h + 240.0 + spread), 0.11};
        np = {wrapHue(h + 15.0), 0.012};
        nvp = {wrapHue(h + 15.0), 0.026};
        break;
    case Variant::Rainbow:
        pp = {h, 0.15};
        sp = {h, 0.02};
        tp = {wrapHue(h + spread), 0.09};
        np = {h, 0.0};
        nvp = {h, 0.0};
        break;
    case Variant::FruitSalad:
        pp = {wrapHue(h - 50.0), 0.14};
        sp = {wrapHue(h - 50.0 - spread), 0.07};
        tp = {wrapHue(h - 50.0 + spread), 0.09};
        break;
    }
}

}  // namespace

bool parseHex(const std::string &hex, Rgb &out) {
    std::string s = hex;
    if (!s.empty() && s[0] == '#') s.erase(0, 1);
    unsigned v = 0;
    if (s.size() == 6) {
        for (char c : s) {
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        }
        v = static_cast<unsigned>(std::strtoul(s.c_str(), nullptr, 16));
    } else if (s.size() == 8) {
        for (char c : s) {
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        }
        v = static_cast<unsigned>(std::strtoul(s.c_str(), nullptr, 16)) & 0xffffffu;
    } else {
        return false;
    }
    out = {uint8_t((v >> 16) & 0xff), uint8_t((v >> 8) & 0xff), uint8_t(v & 0xff)};
    return true;
}

std::string toHex(Rgb c) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "#%02X%02X%02X", c.r, c.g, c.b);
    return buf;
}

Hsv rgbToHsv(Rgb rgb) {
    const float r = rgb.r / 255.f, g = rgb.g / 255.f, b = rgb.b / 255.f;
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    float h = 0.f;
    if (d > 1e-6f) {
        if (mx == r) h = 60.f * std::fmod((g - b) / d + (g < b ? 6.f : 0.f), 6.f);
        else if (mx == g) h = 60.f * ((b - r) / d + 2.f);
        else h = 60.f * ((r - g) / d + 4.f);
    }
    const float s = mx > 1e-6f ? d / mx : 0.f;
    return {std::fmod(h + 360.f, 360.f), s, mx};
}

Rgb hsvToRgb(Hsv hsv) {
    const float h = std::fmod(std::fmod(hsv.h, 360.f) + 360.f, 360.f);
    const float s = std::clamp(hsv.s, 0.f, 1.f);
    const float v = std::clamp(hsv.v, 0.f, 1.f);
    const float c = v * s;
    const float x = c * (1.f - std::fabs(std::fmod(h / 60.f, 2.f) - 1.f));
    const float m = v - c;
    float r = 0, g = 0, b = 0;
    if (h < 60) r = c, g = x;
    else if (h < 120) r = x, g = c;
    else if (h < 180) g = c, b = x;
    else if (h < 240) g = x, b = c;
    else if (h < 300) r = x, b = c;
    else r = c, b = x;
    return {
        uint8_t(std::clamp(int(std::lround((r + m) * 255.f)), 0, 255)),
        uint8_t(std::clamp(int(std::lround((g + m) * 255.f)), 0, 255)),
        uint8_t(std::clamp(int(std::lround((b + m) * 255.f)), 0, 255)),
    };
}

Rgb tone(double hueDeg, double chroma, double t) {
    if (t <= 0.0) return {0, 0, 0};
    if (t >= 100.0) return {255, 255, 255};
    const double targetY = yFromLstar(t);
    double lo = 0.0, hi = 1.0;
    Dgb best{};
    for (int i = 0; i < 22; ++i) {
        const double mid = (lo + hi) / 2.0;
        best = clampedAt(mid, chroma, hueDeg);
        if (luminance(best) < targetY) lo = mid;
        else hi = mid;
    }
    return rgbFromLinear(best);
}

SchemeMap generateScheme(const std::string &seedHex, bool dark, const Style &style) {
    Rgb seedRgb{0x67, 0x50, 0xA4};
    if (!parseHex(seedHex, seedRgb)) seedRgb = {0x67, 0x50, 0xA4};
    const Lch s = lchFromRgb(seedRgb);
    Pal pp{}, sp{}, tp{}, np{}, nvp{};
    palettesForStyle(s.h, style, pp, sp, tp, np, nvp);

    auto P = [&](double t) { return toHex(tone(pp.hue, pp.chroma, t)); };
    auto S = [&](double t) { return toHex(tone(sp.hue, sp.chroma, t)); };
    auto T = [&](double t) { return toHex(tone(tp.hue, tp.chroma, t)); };
    auto E = [&](double t) { return toHex(tone(kErrorHue, kErrorChroma, t)); };
    auto N = [&](double t) { return toHex(tone(np.hue, np.chroma, t)); };
    auto NV = [&](double t) { return toHex(tone(nvp.hue, nvp.chroma, t)); };
    auto d = [dark](double dt, double lt) { return dark ? dt : lt; };

    SchemeMap m;
    m["primary"] = P(d(80, 40));
    m["colorOnPrimary"] = P(d(20, 100));
    m["primaryContainer"] = P(d(30, 90));
    m["colorOnPrimaryContainer"] = P(d(90, 10));
    m["inversePrimary"] = P(d(40, 80));

    m["secondary"] = S(d(80, 40));
    m["colorOnSecondary"] = S(d(20, 100));
    m["secondaryContainer"] = S(d(30, 90));
    m["colorOnSecondaryContainer"] = S(d(90, 10));

    m["tertiary"] = T(d(80, 40));
    m["colorOnTertiary"] = T(d(20, 100));
    m["tertiaryContainer"] = T(d(30, 90));
    m["colorOnTertiaryContainer"] = T(d(90, 10));

    m["errorColor"] = E(d(80, 40));
    m["colorOnError"] = E(d(20, 100));
    m["errorContainer"] = E(d(30, 90));
    m["colorOnErrorContainer"] = E(d(90, 10));

    m["background"] = N(d(10, 87));
    m["colorOnBackground"] = N(d(90, 10));
    m["surface"] = N(d(10, 87));
    m["surfaceDim"] = N(d(6, 87));
    m["surfaceBright"] = N(d(24, 98));
    m["surfaceVariant"] = NV(d(30, 90));
    m["colorOnSurface"] = N(d(90, 10));
    m["colorOnSurfaceVariant"] = NV(d(80, 30));
    m["surfaceContainerLowest"] = N(d(4, 100));
    m["surfaceContainerLow"] = N(d(10, 96));
    m["surfaceContainer"] = N(d(12, 94));
    m["surfaceContainerHigh"] = N(d(17, 92));
    m["surfaceContainerHighest"] = N(d(22, 90));
    m["inverseSurface"] = N(d(90, 20));
    m["inverseOnSurface"] = N(d(20, 95));
    m["outline"] = NV(d(60, 50));
    m["outlineVariant"] = NV(d(30, 80));

    const bool multicolor = style.variant != Variant::TonalSpot && style.variant != Variant::Rainbow;
    const double sweep = std::clamp(style.sweepDeg, 0, 90);
    const double hm = pp.hue;
    const double hs = multicolor ? sp.hue : wrapHue(hm - sweep);
    const double he = multicolor ? tp.hue : wrapHue(hm + sweep);
    const double toneSpread = 30.0 * std::clamp(style.contrastPct, 0, 100) / 100.0;
    const double bc = dark ? 0.09 : 0.07;
    const double base = d(30, 87);
    m["brandStart"] = toHex(tone(hs, bc, std::max(d(15, 75), base - toneSpread / 2.0)));
    m["brandMid"] = toHex(tone(hm, bc, base));
    m["brandEnd"] = toHex(tone(he, bc, std::min(d(42, 99), base + toneSpread / 2.0)));
    const double vivid = d(68, 55);
    m["brandVividStart"] = toHex(tone(hs, 0.15, vivid - toneSpread / 2.0));
    m["brandVividMid"] = toHex(tone(hm, 0.15, vivid));
    m["brandVividEnd"] = toHex(tone(he, 0.15, vivid + toneSpread / 2.0));

    const double baseChroma = style.variant == Variant::Rainbow ? 0.004 : (dark ? 0.025 : 0.012);
    m["splashBase"] = toHex(tone(hm, baseChroma, d(6, 97)));
    m["splashDotHalo"] = toHex(tone(hm, 0.10, d(78, 50)));
    m["splashDotCore"] = toHex(tone(hm, 0.02, d(95, 25)));
    m["splashFlashKey"] = toHex(tone(he, 0.11, d(82, 55)));
    m["splashFlashCaps"] = toHex(tone(95, 0.11, d(90, 68)));
    m["splashFlashBackspace"] = toHex(tone(55, 0.12, d(80, 62)));
    m["splashWrong"] = toHex(tone(10, 0.15, d(70, 50)));
    m["splashWrongAlt"] = toHex(tone(20, 0.10, d(76, 56)));
    return m;
}

std::array<std::string, 3> variantHues(const std::string &seedHex, bool dark, const Style &style, Variant variant) {
    Rgb seedRgb{0x67, 0x50, 0xA4};
    if (!parseHex(seedHex, seedRgb)) seedRgb = {0x67, 0x50, 0xA4};
    const Lch s = lchFromRgb(seedRgb);
    Style st = style;
    st.variant = variant;
    Pal pp{}, sp{}, tp{}, np{}, nvp{};
    palettesForStyle(s.h, st, pp, sp, tp, np, nvp);
    const double t = dark ? 80.0 : 40.0;
    return {
        toHex(tone(pp.hue, pp.chroma, t)),
        toHex(tone(sp.hue, sp.chroma, t)),
        toHex(tone(tp.hue, tp.chroma, t)),
    };
}

std::string seedFromPixels(const uint32_t *argb, int w, int h, int stride) {
    if (!argb || w <= 0 || h <= 0) return {};
    // Hue histogram in 10-degree bins, each pixel weighted by its (capped) chroma so a small
    // vivid area can beat a large muddy one, without letting a few neon pixels win outright.
    constexpr int kBins = 36;
    std::array<double, kBins> weight{}, sumA{}, sumB{}, sumC{};
    int counted = 0;
    for (int y = 0; y < h; ++y) {
        const uint32_t *row = argb + size_t(y) * size_t(stride);
        for (int x = 0; x < w; ++x) {
            const uint32_t p = row[x];
            if ((p >> 24) < 250) continue;
            const Rgb c{uint8_t(p >> 16), uint8_t(p >> 8), uint8_t(p)};
            const Lab lab = oklabFromLinear(linearFromRgb(c));
            const double chroma = std::hypot(lab.a, lab.b);
            ++counted;
            // Near-grey, near-black and near-white pixels carry no usable hue.
            if (chroma < 0.03 || lab.L < 0.2 || lab.L > 0.95) continue;
            const double hue = wrapHue(std::atan2(lab.b, lab.a) * 180.0 / kPi);
            const int bin = std::min(kBins - 1, int(hue / (360.0 / kBins)));
            const double wt = std::min(chroma, 0.15);
            weight[bin] += wt;
            sumA[bin] += lab.a / chroma * wt;
            sumB[bin] += lab.b / chroma * wt;
            sumC[bin] += chroma * wt;
        }
    }
    if (counted == 0) return {};
    // The best window of three neighbouring bins, so a hue on a bin edge isn't split in half.
    int best = -1;
    double bestWeight = 0;
    for (int i = 0; i < kBins; ++i) {
        const double wt = weight[(i + kBins - 1) % kBins] + weight[i] + weight[(i + 1) % kBins];
        if (wt > bestWeight) bestWeight = wt, best = i;
    }
    // Under ~1% of the picture colourful: treat it as grey.
    if (best < 0 || bestWeight < counted * 0.01 * 0.05) return {};
    double a = 0, b = 0, cw = 0, wt = 0;
    for (int k = -1; k <= 1; ++k) {
        const int i = (best + k + kBins) % kBins;
        a += sumA[i], b += sumB[i], cw += sumC[i], wt += weight[i];
    }
    const double hue = wrapHue(std::atan2(b, a) * 180.0 / kPi);
    return toHex(tone(hue, std::max(0.06, cw / wt), 45));
}

}  // namespace stillwater::palette
