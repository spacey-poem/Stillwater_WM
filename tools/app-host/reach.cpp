#include "reach.hpp"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>

namespace swapp {

using Request = stillwater::ui::AccessServer::Request;

namespace {
constexpr uint32_t kShift = 1, kNotPlain = 2 | 4 | 8;  // MS_MOD_*
constexpr float kLine = 96;                            // the least an arrow scrolls by, px
constexpr float kFar = 1e6;                            // to a list's end: whoever scrolls it stops there
}  // namespace

Reach::Reach(kit::Ui &ui, bool &dirty, const std::string &app, Hooks hooks)
    : ui_(ui), dirty_(dirty), hooks_(std::move(hooks)),
      nav_(ui, dirty,
           kit::KeyNav::Hooks{
               .rules = hooks_.rules,
               .home = hooks_.home,
               .button = hooks_.button,
               .key = hooks_.key,
               .typing = hooks_.typing,
               .stopTyping = hooks_.stopTyping,
               .selectAll = hooks_.selectAll,
               .inTerminal = hooks_.keepsTab,
               .terminal = [](bool) {},
               .reveal = [this](const kit::FocusMap &map, int i) { reveal(map[i], map.roves(i)); },
           }),
      access_(ui, stillwater::ui::AccessHooks{
                      .button = [this](SkPoint at, bool down) { hooks_.button(at, kit::Ui::kLeftButton, down); },
                      .replaceText = hooks_.replaceText,
                      .own =
                          [this](const Request &r, const kit::AccessNode &n) {
                              if (r.kind == Request::Focus && !kit::FocusMap::isField(n.is.role)) return nav_.grab(n);
                              if (r.kind == Request::Menu) return rightPress(n.id), true;
                              if (r.kind == Request::Reveal) return reveal(n, false), true;
                              return false;
                          },
                  }) {
    ui_.setFocusable(true);
    access_.start(app);
}

void Reach::readable() {
    const Acting a(acting_);
    if (access_.take()) dirty_ = true;
}

void Reach::after(uint64_t now) {
    const Acting a(acting_);
    access_.painted(ui_.moving(), now);
    nav_.painted();
}

void Reach::rightPress(const std::string &id) {
    SkPoint at{};
    if (!ui_.aim(id, &at)) return;
    hooks_.button(at, kit::Ui::kRightButton, true);
    hooks_.button(at, kit::Ui::kRightButton, false);
    ui_.unaim();
    dirty_ = true;
}

void Reach::scrollAt(const kit::AccessNode &n, float dx, float dy) {
    // Where it can be seen, so what it lies in gets it: a list that scrolled it out of view too
    const float x = std::clamp(n.x + n.w / 2, n.seenX + 1, std::max(n.seenX + 1, n.seenX + n.seenW - 1));
    const float y = std::clamp(n.y + n.h / 2, n.seenY + 1, std::max(n.seenY + 1, n.seenY + n.seenH - 1));
    hooks_.scroll({x, y}, dx, dy);
    dirty_ = true;
}

// Scrolls what it is clipped to until all of it shows. `more`: and one like it beyond, where that is cut off: the next arrow's.
void Reach::reveal(const kit::AccessNode &n, bool more) {
    const auto by = [](float at, float size, float from, float room, float margin) {
        if (at - margin < from) return at - margin - from;
        if (at + size + margin > from + room) return std::min(at + size + margin - from - room, at - margin - from);
        return 0.f;
    };
    // A window that clips nothing scrolls nothing: its edge is no list's
    const bool list = n.seenH < ui_.height() - 1 && more;
    const float dy = by(n.y, n.h, n.seenY, n.seenH, list ? std::min(n.h, std::max(0.f, (n.seenH - n.h) / 3)) : 0.f);
    const float dx = by(n.x, n.w, n.seenX, n.seenW, 0.f);
    if (dx != 0 || dy != 0) scrollAt(n, dx, dy);
}

bool Reach::key(uint32_t sym, uint32_t mods, const std::string &utf8) {
    const Acting a(acting_);
    const bool plain = !(mods & kNotPlain);
    if (plain && holds() && (sym == XKB_KEY_Menu || (sym == XKB_KEY_F10 && (mods & kShift)))) {
        nav_.second();
        return true;
    }
    // The end of what is drawn of a list isn't the list's: scroll, and the same key again
    const std::string held = nav_.holds();
    const bool home = sym == XKB_KEY_Home || sym == XKB_KEY_KP_Home, last = sym == XKB_KEY_End || sym == XKB_KEY_KP_End;
    if (plain && (home || last) && !held.empty() && !again_) {
        const std::vector<kit::AccessNode> nodes = ui_.accessNodes();
        const auto n = std::find_if(nodes.begin(), nodes.end(), [&](const kit::AccessNode &x) { return x.key == held; });
        if (n != nodes.end() && (n->is.role == kit::Role::ListItem || n->is.role == kit::Role::TreeItem) && n->seenH < ui_.height() - 1) {
            scrollAt(*n, 0, home ? -kFar : kFar);
            again_ = true;
            nav_.again(sym, mods, utf8);
            return true;
        }
    }
    again_ = false;
    if (nav_.key(sym, mods, utf8)) {
        if (!nav_.waiting()) tried_.clear();
        return true;
    }
    const bool up = sym == XKB_KEY_Up || sym == XKB_KEY_KP_Up, down = sym == XKB_KEY_Down || sym == XKB_KEY_KP_Down;
    const bool pageUp = sym == XKB_KEY_Prior || sym == XKB_KEY_KP_Prior, pageDown = sym == XKB_KEY_Next || sym == XKB_KEY_KP_Next;
    if (held.empty() || !plain || !(up || down || pageUp || pageDown)) return false;
    const std::vector<kit::AccessNode> nodes = ui_.accessNodes();
    const auto n = std::find_if(nodes.begin(), nodes.end(), [&](const kit::AccessNode &x) { return x.key == held; });
    if (n == nodes.end()) return false;
    if (pageUp || pageDown) {
        scrollAt(*n, 0, (pageDown ? .85f : -.85f) * n->seenH);
        return true;
    }
    const std::string try_ = held + (down ? "v" : "^");
    if (tried_ == try_) {
        tried_.clear();
        return true;  // that was all
    }
    tried_ = try_;
    scrollAt(*n, 0, (down ? 1.f : -1.f) * std::max(kLine, n->h * 1.5f));
    nav_.again(sym, mods, utf8);
    return true;
}

}  // namespace swapp
