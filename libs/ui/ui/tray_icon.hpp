#pragma once

#include "services/sni_watcher.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"

#include <string>

namespace stillwater::ui {

// Resolves an SNI tray item's icon into a cached SkImage: prefers `pixmap`
// (ARGB32 network byte order) when valid, otherwise searches `themePath` and
// system icon themes via kit::iconImage(`iconName`, `targetPx`).
sk_sp<SkImage> trayIconImage(const std::string &iconName,
                             const std::string &themePath,
                             const svc::SniPixmap *pixmap,
                             int targetPx);

}  // namespace stillwater::ui
