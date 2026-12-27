// Settings on the accessibility bus (AT-SPI): libs/ui/ui/a11y does it, this is what only the app knows.
#include "app.hpp"

#include <algorithm>

namespace settings {
using stillwater::ui::AccessServer;
using stillwater::svc::monoMs;

void App::accessStart() {
    access_ = std::make_unique<stillwater::ui::AccessWindow>(
        ui_, stillwater::ui::AccessHooks{
                 .button = [this](SkPoint, bool down) { onButton(kit::Ui::kLeftButton, down, 0); },
                 .replaceText =
                     [this](const std::string &text) {
                         if (focus_) {
                             auto &e = editFor(focus_);
                             e.all = false;
                             e.cursor = e.text.size();
                             input_.edit(text, "", uint32_t(e.text.size()), 0);
                         } else if (stillwater::plugins::draw::TextState ts; plugUi_ && plugUi_->textState(ts)) {
                             const size_t at = std::min(size_t(ts.cursor), ts.surrounding.size());
                             plugUi_->ime(text, "", uint32_t(at), uint32_t(ts.surrounding.size() - at));
                             dirty_ = true;
                         }
                     },
                 .own = [this](const AccessServer::Request &r, const kit::AccessNode &n) { return accessOwn(r, n); },
             });
    access_->start("Settings");
}

bool App::accessOwn(const AccessServer::Request &r, const kit::AccessNode &n) {
    using Request = AccessServer::Request;
    if (r.kind == Request::SetValue && n.id == "scrollbar") {
        velocity_ = 0;
        scrollTarget_ = std::clamp(r.value, 0.f, maxScroll_);
        lastScroll_ = monoMs();
        dirty_ = true;
        return true;
    }
    if (r.kind == Request::Reveal) {
        // Under the title bar (content.cpp's kContentTop), over the notices.
        const float top = 72.f, bottom = float(wl_.height) - bottom_ - 16.f;
        const bool side = n.id.rfind("page/", 0) == 0 || n.id.rfind("group/", 0) == 0;
        const float by = n.y < top ? n.y - top : n.y + n.h > bottom ? n.y + n.h - bottom : 0.f;
        if (side) sideScroll_ = std::clamp(sideScroll_ + by, 0.f, sideMax_);
        else if (n.x >= contentLeft_) velocity_ = 0, scrollTarget_ = std::clamp(scrollTarget_ + by, 0.f, maxScroll_);
        dirty_ = true;
        return true;
    }
    return false;
}

}  // namespace settings
