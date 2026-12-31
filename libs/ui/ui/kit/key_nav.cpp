#include "ui/kit/key_nav.hpp"

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cmath>

namespace stillwater::ui::kit {

namespace {
constexpr int kTries = 12;
constexpr uint32_t kShift = 1u << 0, kCtrl = 1u << 1, kAlt = 1u << 2, kLogo = 1u << 3;  // MS_MOD_*

bool isUp(uint32_t s) { return s == XKB_KEY_Up || s == XKB_KEY_KP_Up; }
bool isDown(uint32_t s) { return s == XKB_KEY_Down || s == XKB_KEY_KP_Down; }
bool isLeft(uint32_t s) { return s == XKB_KEY_Left || s == XKB_KEY_KP_Left; }
bool isRight(uint32_t s) { return s == XKB_KEY_Right || s == XKB_KEY_KP_Right; }
bool isHome(uint32_t s) { return s == XKB_KEY_Home || s == XKB_KEY_KP_Home; }
bool isEnd(uint32_t s) { return s == XKB_KEY_End || s == XKB_KEY_KP_End; }
}  // namespace

int KeyNav::current(const FocusMap &map) const {
    if (hooks_.typing())
        if (const int i = map.typing(); i >= 0) return i;
    if (hooks_.inTerminal())
        for (int i = 0; i < map.size(); ++i)
            if (map[i].is.role == Role::Terminal && !map.stopOf(i).empty()) return i;
    if (key_.empty()) return map.typing();
    const int i = map.find(key_);
    return i >= 0 ? i : map.nearest(region_, x_, y_, stop_);
}

void KeyNav::wait(Key k, bool first) {
    if (first) queue_.push_front(std::move(k));
    else if (queue_.size() < 32) queue_.push_back(std::move(k));
    dirty_ = true;
}

// Before a frame: the scope it will show, and whose the ring is in it.
void KeyNav::sync() {
    const std::string scope = hooks_.rules().scope;
    if (scope != scope_) {
        const auto it = std::find_if(back_.begin(), back_.end(), [&](const auto &b) { return b.scope == scope; });
        if (it != back_.end()) {
            key_ = it->key, region_ = it->region, stop_ = it->stop, x_ = it->x, y_ = it->y;  // closed: back to what opened it
            back_.erase(it, back_.end());
        } else {
            back_.push_back({scope_, field_ ? std::string() : key_, region_, stop_, x_, y_});
            key_.clear();  // a dialog starts on its field, or on nothing: Enter is its answer
        }
        entry_ = 0;
        field_ = false;
        scope_ = scope;
        if (scope.empty()) back_.clear();
    }
    if (hooks_.inTerminal()) key_.clear();
    ui_.setFocus(shown_ && !hooks_.typing() ? key_ : std::string());
}

// After a frame: what waited for it.
void KeyNav::painted() {
    if (!ui_.accessOn()) return;
    if (shown_ && entry_ > 0) {
        const FocusMap m = map();
        const int i = entryRegion_.empty() ? m.entry(entryLast_) : m.tab(-1, 1, entryRegion_, {});
        // Never into a field by itself: what is typed next goes to the search
        if (i >= 0 && (entryField_ || !FocusMap::isField(m[i].is.role)) && (entryRegion_.empty() || m.regionOf(i) == entryRegion_)) entry_ = 0, to(m, i);
        else --entry_, dirty_ = true;
    } else if (shown_ && ui_.focusLost() && !key_.empty()) {
        // Its control is gone (a row removed, Back on the first page): the nearest there
        const FocusMap m = map();
        if (const int i = m.nearest(region_, x_, y_, stop_); i >= 0 && !FocusMap::isField(m[i].is.role)) to(m, i);
        else key_.clear(), dirty_ = true;
    }
    if (queue_.empty()) return;
    // One key a frame: the next may be about what this one changes
    const Key k = std::move(queue_.front());
    queue_.pop_front();
    replay_ = true;
    hooks_.key(k.sym, k.mods, k.utf8);
    replay_ = false;
    if (!queue_.empty()) dirty_ = true;
}

void KeyNav::pointer() {
    if (!shown_ && key_.empty()) return;
    shown_ = field_ = false;
    key_.clear();
    queue_.clear();
    for (auto &b : back_) b.key.clear();
    entry_ = 0;
    ui_.setAccess(false, Ui::kForKeyboard);
    ui_.setFocus({});
    dirty_ = true;
}

void KeyNav::restart(const std::string &region) {
    if (!in(region)) return;
    key_.clear();
    field_ = false;
    entry_ = kTries;
    entryField_ = false;
    entryRegion_ = region;
    dirty_ = true;
}

void KeyNav::enter(bool fields) {
    if (!shown_ || !key_.empty()) return;
    entry_ = kTries;
    entryRegion_.clear();
    entryField_ = fields;
    dirty_ = true;
}

void KeyNav::second() {
    if (!held() || !ui_.accessOn()) return;
    const FocusMap m = map();
    if (const int i = m.find(key_); i >= 0) press(m[i].id, -1.f, {}, Ui::kRightButton);
}

void KeyNav::press(const std::string &id, float along, const AccessRange &range, uint32_t button) {
    SkPoint at{};
    if (!ui_.aim(id, &at, along, range)) return;
    hooks_.button(at, button, true);
    hooks_.button(at, button, false);
    ui_.unaim();
    dirty_ = true;
}

void KeyNav::to(const FocusMap &map, int i) {
    if (i < 0) return;
    const AccessNode &n = map[i];
    const bool field = FocusMap::isField(n.is.role);
    shown_ = true;
    field_ = false;
    region_ = map.regionOf(i);
    stop_ = map.stopOf(i);
    x_ = n.x + n.w / 2, y_ = n.y + n.h / 2;
    if (hooks_.typing() && !(field && (n.is.states & kAccFocused))) hooks_.stopTyping();
    hooks_.terminal(n.is.role == Role::Terminal);
    dirty_ = true;
    if (n.is.role == Role::Terminal) {
        key_.clear();
        return;
    }
    key_ = n.key;
    hooks_.reveal(map, i);
    if (!field) {
        last_[map.stopOf(i)] = n.key;
        return;
    }
    press(n.id);
    if (hooks_.typing()) key_.clear(), hooks_.selectAll();
    else key_ = n.key, field_ = true;
}

// An arrow, Home or End while a control has the keyboard. False: the key is the app's.
bool KeyNav::arrow(const FocusMap &map, int cur, uint32_t sym, bool menu) {
    const AccessNode &n = map[cur];
    const bool left = isLeft(sym), right = isRight(sym), up = isUp(sym), down = isDown(sym);
    if (n.is.role == Role::Slider && !((up || down) && !n.is.range.vertical)) {
        // Up and down go on past one that lies flat: a page is walked through without changing what is in it
        const AccessRange &g = n.is.range;
        const float step = g.step > 0 ? g.step : (g.to - g.from) / 20.f;
        const float v = left || down ? g.value - step : right || up ? g.value + step : isHome(sym) ? g.from : g.to;
        press(n.id, std::clamp((v - g.from) / (g.to - g.from), 0.f, 1.f), g);
        return true;
    }
    if ((left || right) && (n.is.role == Role::TreeItem || n.is.role == Role::ListItem)) {
        const bool can = n.is.states & kAccExpandable, open = n.is.states & kAccExpanded;
        if (can && open != right) {
            press(n.id);
            return true;
        }
        if (left && !can)  // what it is under: the last branch above
            for (int c = cur; (c = map.arrow(c, 0, -1, false)) >= 0;)
                if (map[c].is.states & kAccExpandable) { to(map, c); return true; }
        if (right && can) { to(map, map.arrow(cur, 0, 1, false)); return true; }
    }
    int i = -1;
    if (left || right) i = map.arrow(cur, right ? 1 : -1, 0, false);
    else if (up || down) i = map.arrow(cur, 0, down ? 1 : -1, menu);
    else if (map.roves(cur)) i = map.end(cur, isEnd(sym));
    const bool inside = i >= 0;
    if (!inside && (left || right || up || down) && !menu) {
        i = map.beyond(cur, right ? 1 : left ? -1 : 0, down ? 1 : up ? -1 : 0);
        // Into a field only by Tab: the arrows would be its own from there
        if (i >= 0 && FocusMap::isField(map[i].is.role)) i = -1;
    }
    if (i < 0) return menu || !(up || down);  // nothing further that way: the app scrolls to what is
    to(map, i);
    if (inside && map[i].is.role == Role::Radio) press(map[i].id);  // radio buttons are chosen as the arrows pass
    return true;
}

bool KeyNav::key(uint32_t sym, uint32_t mods, const std::string &utf8) {
    if (!queue_.empty() && !replay_) {
        wait({sym, mods, utf8});
        return true;
    }
    const bool shift = mods & kShift, ctrl = mods & kCtrl;
    if (mods & (kAlt | kLogo)) return false;
    const bool tab = sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab, back = shift || sym == XKB_KEY_ISO_Left_Tab;
    // The terminal's Tab is the shell's, as F6 and all the rest: Ctrl+Tab leaves it
    if (hooks_.inTerminal() ? !(tab && ctrl) : ctrl) return false;
    const bool travel = tab || sym == XKB_KEY_F6;
    const bool enter = sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter, space = sym == XKB_KEY_space;
    const bool resetKey = sym == XKB_KEY_BackSpace || sym == XKB_KEY_Delete || sym == XKB_KEY_KP_Delete;
    const bool arrows = isLeft(sym) || isRight(sym) || isUp(sym) || isDown(sym) || isHome(sym) || isEnd(sym);
    const std::string scope = hooks_.rules().scope;
    if (!travel) {
        if (!held()) return false;
        if (sym == XKB_KEY_Escape) {
            if (!scope.empty()) return false;  // closes that
            key_.clear();
            dirty_ = true;
            return true;
        }
        if (!enter && !space && !arrows && !resetKey) {
            const bool letter = !utf8.empty() && static_cast<unsigned char>(utf8[0]) > ' ' && utf8[0] != 0x7f;
            if (letter && scope.empty()) key_.clear(), dirty_ = true;  // to the app: its search
            return letter && !scope.empty();                           // a dialog's field isn't edited from its buttons
        }
    }
    // By what the window shows: the frame after the last change
    const bool ready = ui_.accessOn() && (!dirty_ || replay_);
    ui_.setAccess(true, Ui::kForKeyboard);
    if (!ready) {
        wait({sym, mods, utf8});
        return true;
    }
    const FocusMap m = map();
    const int cur = current(m);
    if (travel) {
        const int i = tab ? m.tab(cur, back ? -1 : 1, hooks_.home, last_) : m.region(cur, back ? -1 : 1, hooks_.home, last_);
        if (i < 0 && ++tries_ < kTries) {
            wait({sym, mods, utf8}, true);
            return true;
        }
        tries_ = 0;
        to(m, i);
        return true;
    }
    if (cur < 0) {
        key_.clear();
        return false;
    }
    const AccessNode &n = m[cur];
    if (arrows) return arrow(m, cur, sym, n.is.role == Role::MenuItem || n.is.role == Role::CheckItem);
    if (resetKey) {
        if (n.is.role != Role::Slider) return false;
        if (const Ui::Origin *o = ui_.origin(n.id); o && o->set && o->locked) {
            const AccessRange &g = n.is.range;
            const float span = g.to - g.from;
            if (std::fabs(span) > 0) {
                const float tol = std::max(std::fabs(span) * 0.002f, g.step > 0 ? g.step * 0.25f : 1e-4f);
                if (std::fabs(g.value - o->value) > tol) {
                    press(n.id, std::clamp((o->value - g.from) / span, 0.f, 1.f), g);
                    return true;
                }
            }
        }
        return false;
    }
    // In a dialog Enter is its answer unless a button has the keyboard: Space ticks a box
    if (enter && !scope.empty() && n.is.role != Role::Button && n.is.role != Role::Link) return false;
    if (n.is.role != Role::Slider) press(n.id);
    return true;
}

bool KeyNav::grab(const AccessNode &n) {
    ui_.setAccess(true, Ui::kForKeyboard);
    const FocusMap m = map();
    const int i = m.find(n.key);
    if (i < 0) return false;
    to(m, i);
    return true;
}

}  // namespace stillwater::ui::kit
