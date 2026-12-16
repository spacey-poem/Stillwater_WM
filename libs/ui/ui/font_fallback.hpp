// The shaper's font manager: fontconfig's, with its fallback answers kept per character
// (font_fallback.cpp says why). Gpu shapes with it; everything else uses the manager itself.
#pragma once

#include "include/core/SkFontMgr.h"
#include "include/core/SkRefCnt.h"

namespace stillwater::ui {
sk_sp<SkFontMgr> fallbackCached(sk_sp<SkFontMgr> inner);
}
