#pragma once

#include "include/core/SkColor.h"
#include "include/core/SkRefCnt.h"

#include <cstddef>

namespace skottie {
class Animation;
}

namespace stillwater::ui {

class ColorObserverImpl;

class ColorObserver {
public:
    ColorObserver();
    ~ColorObserver();
    ColorObserver(const ColorObserver &) = delete;
    ColorObserver &operator=(const ColorObserver &) = delete;

    sk_sp<skottie::Animation> makeAnimation(const char *json, size_t len);
    void setColor(SkColor c);

private:
    sk_sp<ColorObserverImpl> impl_;
};

}  // namespace stillwater::ui
