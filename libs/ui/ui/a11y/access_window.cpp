#include "ui/a11y/access_window.hpp"

#include <algorithm>

namespace stillwater::ui {

using Request = AccessServer::Request;

bool AccessWindow::take() {
    const std::vector<Request> asked = server_.take();
    const bool on = server_.wanted();
    bool frame = on != read_;
    read_ = on;
    ui_.setAccess(on);
    for (const Request &r : asked) frame |= act(r);
    return frame;
}

void AccessWindow::painted(bool moving, uint64_t now) {
    if (!read_ || !ui_.accessOn()) return;  // on for the keyboard alone: nobody to tell
    // An animation is told a few times a second, and once it has ended.
    if (moving && now - published_ < 150) return;
    published_ = now;
    server_.publish(ui_.accessNodes());
}

bool AccessWindow::press(const std::string &id, float along, const kit::AccessRange &range) {
    SkPoint at{};
    if (!ui_.aim(id, &at, along, range)) return false;
    acting_ = true;
    hooks_.button(at, true);
    hooks_.button(at, false);
    acting_ = false;
    ui_.unaim();
    return true;
}

bool AccessWindow::act(const Request &r) {
    // By what the window shows now: it may have changed since the reader looked.
    const std::vector<kit::AccessNode> nodes = ui_.accessNodes();
    const auto it = std::find_if(nodes.begin(), nodes.end(), [&](const kit::AccessNode &n) { return n.key == r.key; });
    if (it == nodes.end() || it->id.empty() || (it->is.states & kit::kAccDisabled)) return false;
    if (hooks_.own && hooks_.own(r, *it)) return true;
    const bool field = it->is.role == kit::Role::Entry || it->is.role == kit::Role::Password;
    switch (r.kind) {
    case Request::Press:
        return (it->is.states & kit::kAccPressable) && press(it->id, -1, {});
    case Request::Focus:
        return field && press(it->id, -1, {});
    case Request::SetValue: {
        const kit::AccessRange &g = it->is.range;
        return g.any() && press(it->id, (r.value - g.from) / (g.to - g.from), g);
    }
    case Request::SetText:
        if (!field) return false;
        // Focused already, a press would only move the caret.
        if (!(it->is.states & kit::kAccFocused) && !press(it->id, -1, {})) return false;
        hooks_.replaceText(r.text);
        return true;
    case Request::Open:
    case Request::Menu:
    case Request::Reveal: break;
    }
    return false;
}

}  // namespace stillwater::ui
