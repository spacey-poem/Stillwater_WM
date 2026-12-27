#pragma once

#include "services/sni_watcher.hpp"
#include "ui/bar_theme.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"

#include <cstdint>
#include <string>

class SkCanvas;

namespace stillwater::ui {

// Resolves an SNI tray item's icon into a cached SkImage: prefers `pixmap`
// (ARGB32 network byte order) when valid, otherwise searches `themePath` and
// system icon themes via kit::iconImage(`iconName`, `targetPx`).
sk_sp<SkImage> trayIconImage(const std::string &iconName,
                             const std::string &themePath,
                             const svc::SniPixmap *pixmap,
                             int targetPx);

// A pixmap's contents as a number: the same pixels, the same number.
uint64_t trayPixelsKey(const svc::SniPixmap &pixmap);

// Whether what is behind something written in `ink` is dark (light ink stands on dark).
bool darkBehind(Rgba ink);

// A program picks its tray icon's colours without knowing the bar: many are white only (made for GNOME's
// black bar), some black only. This gives `icon` back as it is when it can be seen, else the same icon on a
// rounded plate in the theme's colour. It goes by the mean luminance of what is opaque in it; an icon with
// enough in it that does stand out (a white dot on a teal disc) is left alone.
// `darkGround`: what it will lie on. Cached.
sk_sp<SkImage> trayIconFitted(const sk_sp<SkImage> &icon, const Theme &theme, bool darkGround, int targetPx);

// Draws a tray icon centred at (cx, cy), `px` wide, or `platePx` when it had to get a plate. Every bar, a
// plugin's too, draws its tray icons with this. False if there is no picture (the caller draws a glyph).
bool drawTrayIcon(SkCanvas *c, const std::string &iconName, const std::string &themePath, const svc::SniPixmap *pixmap,
                  const Theme &theme, bool darkGround, float cx, float cy, float px, float platePx, float opacity = 1.f);

}  // namespace stillwater::ui
