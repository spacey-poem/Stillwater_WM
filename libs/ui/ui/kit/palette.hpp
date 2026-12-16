// The SDK's Theme (sdk/qml/MyShell/Ui/Theme.qml in the MyShell repo) for the
// plugin's own drawing: every scheme role as a field, with Theme.qml's
// fallbacks, and its fixed tokens (shape, spacing, state layers, the type
// scale). A Palette is made once per theme change (Palette::from); reading
// a field costs nothing, where Theme::role() is a map lookup by name.
#pragma once

#include "ui/bar_theme.hpp"

#include <algorithm>

namespace stillwater::ui::kit {

// name, dark fallback, light fallback (Theme.qml's role() lines).
#define MYSHELL_KIT_ROLES(X) \
    X(background, 0x1C1B1F, 0xDCDCE1) \
    X(colorOnBackground, 0xE6E1E5, 0x1B1B1F) \
    X(surface, 0x1C1B1F, 0xDCDCE1) \
    X(surfaceDim, 0x141218, 0xDED8E1) \
    X(surfaceBright, 0x3B383E, 0xFEF7FF) \
    X(surfaceVariant, 0x49454F, 0xE7E0EC) \
    X(colorOnSurface, 0xE6E1E5, 0x1B1B1F) \
    X(colorOnSurfaceVariant, 0xCAC4D0, 0x46464F) \
    X(surfaceContainerLowest, 0x0F0D13, 0xFFFFFF) \
    X(surfaceContainerLow, 0x1D1B20, 0xF1F0F4) \
    X(surfaceContainer, 0x211F26, 0xEBEAEE) \
    X(surfaceContainerHigh, 0x2B2930, 0xE5E4E9) \
    X(surfaceContainerHighest, 0x36343B, 0xDFDEE3) \
    X(inverseSurface, 0xE6E0E9, 0x322F35) \
    X(inverseOnSurface, 0x322F35, 0xF5EFF7) \
    X(inversePrimary, 0x6750A4, 0xD0BCFF) \
    X(primary, 0xD0BCFF, 0x6750A4) \
    X(colorOnPrimary, 0x381E72, 0xFFFFFF) \
    X(primaryContainer, 0x4F378B, 0xEADDFF) \
    X(colorOnPrimaryContainer, 0xEADDFF, 0x21005D) \
    X(secondary, 0xCCC2DC, 0x625B71) \
    X(colorOnSecondary, 0x332D41, 0xFFFFFF) \
    X(secondaryContainer, 0x4A4458, 0xE8DEF8) \
    X(colorOnSecondaryContainer, 0xE8DEF8, 0x1D192B) \
    X(tertiary, 0xEFB8C8, 0x7D5260) \
    X(colorOnTertiary, 0x492532, 0xFFFFFF) \
    X(tertiaryContainer, 0x633B48, 0xFFD8E4) \
    X(colorOnTertiaryContainer, 0xFFD8E4, 0x31111D) \
    X(errorColor, 0xF2B8B5, 0xB3261E) \
    X(colorOnError, 0x601410, 0xFFFFFF) \
    X(errorContainer, 0x8C1D18, 0xF9DEDC) \
    X(colorOnErrorContainer, 0xF9DEDC, 0x410E0B) \
    X(outline, 0x938F99, 0x79747E) \
    X(outlineVariant, 0x49454F, 0xCAC4D0) \
    X(brandStart, 0x27466E, 0xD3E3FD) \
    X(brandMid, 0x4F378B, 0xEADDFF) \
    X(brandEnd, 0x633B48, 0xFFD8E4) \
    X(brandVividStart, 0x89B4FA, 0x4A6FD0) \
    X(brandVividMid, 0xCBA6F7, 0x8A5CC8) \
    X(brandVividEnd, 0xF5C2E7, 0xB8589A)

struct Palette {
    bool dark = false;
#define X(name, d, l) Rgba name;
    MYSHELL_KIT_ROLES(X)
#undef X
    // Theme.qml's fixed colours.
    Rgba chargingColor, mutedColor, warningOrange, colorOnWarningOrange, privacyAccent, colorOnPrivacyAccent, linkColor;
    Rgba scrim{0, 0, 0, 1};
    // Theme.chartSeries: categorical chart colours, a fixed slot per series (never by size).
    Rgba chartSeries[4];
    // The window parts (Theme.windowBar/Body/Card).
    Rgba windowBar, windowBody, windowCard;

    static Palette from(const Theme &t);
    bool operator==(const Palette &) const = default;
};

// ── Shape ── (M3 corner scale; radiusFull(h) = h / 2)
inline constexpr float radiusXs = 4, radiusSm = 8, radiusMd = 12, radiusLg = 16, radiusXl = 28;
// ── Spacing ── (4 px grid)
inline constexpr float space1 = 4, space2 = 8, space3 = 12, space4 = 16, space5 = 20, space6 = 24, space8 = 32;
// ── State layers ──
inline constexpr float stateHover = 0.08f, stateFocus = 0.10f, statePressed = 0.10f, stateDragged = 0.16f, stateSelected = 0.12f;
inline constexpr float disabledContent = 0.38f, disabledContainer = 0.12f;

// Theme.shapeRadius(h): the window radius, but never past a third of the height.
inline float shapeRadius(float windowRadius, float h) { return std::min(windowRadius, h / 3); }

// ── Type scale ── (Theme.fontDisplaySmall ... fontLabelSmall; pixel sizes, weights)
struct Font {
    float size = 14;
    int weight = 400;
    bool tabular = false;  // font.features: { "tnum": 1 }
    Font bold(int w = 700) const { return {size, w, tabular}; }
    Font tnum() const { return {size, weight, true}; }
    Font px(float s) const { return {s, weight, tabular}; }
};
namespace type {
inline constexpr Font displaySmall{36, 400}, headlineMedium{28, 400}, headlineSmall{24, 400}, titleLarge{22, 400};
inline constexpr Font titleMedium{16, 500}, titleSmall{14, 500};
inline constexpr Font bodyLarge{16, 400}, bodyMedium{14, 400}, bodySmall{12, 400};
inline constexpr Font labelLarge{14, 500}, labelMedium{12, 500}, labelSmall{11, 500};
}  // namespace type

}  // namespace stillwater::ui::kit
