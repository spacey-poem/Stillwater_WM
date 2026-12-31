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
    navStart();
}

void App::navStart() {
    ui_.setFocusable(true);
    nav_ = std::make_unique<kit::KeyNav>(
        ui_, dirty_,
        kit::KeyNav::Hooks{
            .rules = [this] { return navRules(); },
            .home = "content",
            .button =
                [this](SkPoint at, uint32_t b, bool down) {
                    const double x = px_, y = py_;
                    px_ = at.x(), py_ = at.y();
                    lastClick_ = 0;
                    onButton(b, down, 0);
                    px_ = x, py_ = y;
                },
            .key = [this](uint32_t sym, uint32_t mods, const std::string &utf8) { key(sym, mods, utf8); },
            .typing = [this] { return focus_ || (plugUi_ && plugUi_->typing()); },
            .stopTyping =
                [this] {
                    focus(0);
                    if (plugUi_) plugUi_->stopTyping();
                },
            .selectAll =
                [this] {
                    if (focus_) editFor(focus_).all = !editFor(focus_).text.empty();
                },
            .inTerminal = [this] { return term_ && termOpen_ && termFocus_ && navRules().scope.empty(); },
            .terminal = [this](bool on) { termFocus_ = on; },
            .reveal =
                [this](const kit::FocusMap &map, int i) {
                    if (map.regionOf(i) == "content") bringIntoView(map[i], false);
                    else if (map.regionOf(i) == "sidebar" && map[i].id != "search") bringIntoView(map[i], true);
                },
        });
}

kit::FocusMap::Rules App::navRules() const {
    kit::FocusMap::Rules rules;
    const bool bt = page_ && page_->id == "bluetooth" && (status_.bluetooth.pairingRequest.active || !forgetPath_.empty());
    rules.scope = keySetter_.open ? "keys/dialog" : bt ? "bt/dialog" : "";
    rules.order = {"titlebar", "sidebar", "content", "terminal", "notices"};
    rules.asDrawn = {"sidebar"};  // the search, then the list, however far that is scrolled
    rules.under = {"sidebar", "content"};  // the terminal and the notices float over the page, the unfolded sidebar too
    rules.skip = [](const kit::AccessNode &n) {
        // Backgrounds that take a press, and a slider's marks: the arrows step it
        return n.id == "titlebar" || n.id == "side/drag" || n.id == "term/dock" || n.id == "term/bar" || n.id == "bt/overlay/scrim" ||
               n.id == "bt/overlay/dialog" || n.id == "keys/dlg/scrim" || n.id == "keys/dlg/box" || n.id.find("/tick/") != std::string::npos;
    };
    return rules;
}

// Scrolls the page, or the list of pages, until it is under the title bar (content.cpp's kContentTop) and over what floats below.
void App::bringIntoView(const kit::AccessNode &n, bool side) {
    float top = 112.f, bottom = float(wl_.height) - 16.f;
    // (112: with a section's title over it; in the list the search field stays there)
    if (!side) {
        bottom -= bottom_;
        if (n.x + n.w > termDock_.x) bottom = std::max(top + n.h, std::min(bottom, termDock_.y - 8.f));
    }
    const float y = n.y + (side ? 0.f : scrollValue_ - scrollTarget_);  // where it will be: the page may still be on its way
    const float by = y < top ? y - top : y + n.h > bottom ? std::min(y + n.h - bottom, y - top) : 0.f;
    if (side) sideScroll_ = std::clamp(sideScroll_ + by, 0.f, sideMax_);
    else velocity_ = 0, scrollTarget_ = std::clamp(scrollTarget_ + by, 0.f, maxScroll_);
    dirty_ = true;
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
    if (r.kind == Request::Focus && !kit::FocusMap::isField(n.is.role)) return nav_->grab(n);
    if (r.kind == Request::Reveal) {
        const bool side = n.id.rfind("page/", 0) == 0 || n.id.rfind("group/", 0) == 0;
        if (side || n.x >= contentLeft_) bringIntoView(n, side);
        return true;
    }
    return false;
}

}  // namespace settings
