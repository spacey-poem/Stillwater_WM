#include "shell_ui/bar/color_observer.hpp"

#include "modules/skottie/include/Skottie.h"
#include "modules/skottie/include/SkottieProperty.h"

#include <vector>

namespace stillwater::ui {

class ColorObserverImpl final : public skottie::PropertyObserver {
public:
    void onColorProperty(const char[], const LazyHandle<skottie::ColorPropertyHandle> &handle) override {
        if (handle) handles_.push_back(handle());
    }
    void setColor(SkColor c) {
        for (auto &h : handles_) {
            if (h) h->set(c);
        }
    }
private:
    std::vector<std::unique_ptr<skottie::ColorPropertyHandle>> handles_;
};

ColorObserver::ColorObserver() : impl_(sk_make_sp<ColorObserverImpl>()) {}
ColorObserver::~ColorObserver() = default;

sk_sp<skottie::Animation> ColorObserver::makeAnimation(const char *json, size_t len) {
    sk_sp<skottie::PropertyObserver> observer(SkSafeRef(impl_.get()));
    return skottie::Animation::Builder().setPropertyObserver(observer).make(json, len);
}

void ColorObserver::setColor(SkColor c) {
    if (impl_) impl_->setColor(c);
}

}  // namespace stillwater::ui
