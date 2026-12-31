// The keyboard in all of the window: Tab and Shift+Tab from stop to stop, F6 from region to region,
// arrows inside a toolbar, a list, the tree or a menu, Enter or Space to press. Where it goes is made
// from what the frame says about itself (kit/focus_map.hpp), and a press is the pointer's own path
// (Ui::aim, onButton): a new control needs nothing here, only its group where it is drawn.
//
// The folder's files are the keyboard's home: while kb_.key is empty the keys are theirs, as they always
// were (app.cpp), and on an item's page the page's. Text fields keep their own focus (focus_), the page's
// terminal its own (termFocus_). Any press of the mouse puts the keyboard back home and the ring away.
#include "app.hpp"

#include "ui/kit/terminal.hpp"

#include <algorithm>
#include <cctype>

namespace files {
using kit::FocusMap;
using kit::Role;

namespace {
bool starts(const std::string &s, const char *prefix) { return s.rfind(prefix, 0) == 0; }
bool isFile(const std::string &id) { return starts(id, "file/"); }
constexpr int kEntryTries = 12;  // frames a menu or a dialog has to show its first control
}  // namespace

// What the keyboard can't leave now: the viewer, a dialog or a menu by its group's key; "": the window.
std::string App::kbScope() const {
    if (mediaViewer_.isOpen()) return "viewer";
    if (!registry_.empty() && registry_.hasOverlay()) return "pluginDialog";
    if (pwDlg_.open) return "passwordDialog";
    if (extractDlg_.open) return "extractDialog";
    if (confirm_.open) return "confirmDialog";
    if (conflictDlg_.open) return "conflictDialog";
    if (nameDlg_.open) return "nameDialog";
    if (errDialogOpen_) return "errorDialog";
    if (openWithDialogOpen_) return "openWithDialog";
    if (contextMenuOpen_) return "menu";
    return {};
}

std::string App::kbHome() const { return page_.open ? "page" : settingsOpen_ ? "settings" : "folder"; }

FocusMap App::kbMap() const {
    FocusMap::Rules rules;
    rules.scope = kbScope();
    rules.order = {"titlebar", "filterpop", "sidebar", "strip", "columns", "folder", "page", "settings", "panel", "status", "toasts"};
    rules.asDrawn = {"page", "settings"};
    rules.skip = [](const kit::AccessNode &n) {
        // Backgrounds that take a press, and what the arrows do in the tree (kbArrow)
        return n.id == "folder/bg" || n.id == "sidebar" || n.id == "panel/handle" || n.id == "page/media/stage" ||
               n.id == "filter/icon" ||
               starts(n.id, "viewer/edge/") || starts(n.id, "tree/toggle/");
    };
    return FocusMap(ui_.accessNodes(), rules);
}

// A control (not a text field) has the keyboard.
bool App::kbHeld() const { return kb_.shown && !kb_.key.empty() && !kb_.field && !focus_; }

int App::kbCurrent(const FocusMap &map) const {
    if (focus_)
        if (const int i = map.typing(); i >= 0) return i;
    if (page_.open && termOpen_ && termFocus_ && !mediaViewer_.isOpen())
        if (const int i = map.findId("page/term/grid"); i >= 0) return i;
    if (!kb_.key.empty()) {
        const int i = map.find(kb_.key);
        return i >= 0 ? i : map.nearest(kb_.region, kb_.x, kb_.y);
    }
    if (const int i = map.typing(); i >= 0) return i;  // a plugin's field
    if (kbHome() == "folder" && kbScope().empty()) {
        if (const int i = map.find(kbFileKey()); i >= 0) return i;
        for (int i = map.tab(-1, 1, "folder", {}); i >= 0;) return isFile(map[i].id) ? i : -1;
    }
    return -1;
}

// The file the arrows are on; with none, the first in view: Tab into the folder shows where it is.
std::string App::kbFileKey() const {
    const auto &items = fsModel_.items();
    if (selectedItem_ >= 0 && selectedItem_ < int(items.size())) return "k:file:" + items[size_t(selectedItem_)].path;
    if (selectionCount() == 1) return "k:file:" + *selectedPaths_.begin();
    return kb_.file.empty() ? std::string() : "k:file:" + kb_.file;
}

// Before a frame: the scope it will show, and whose the ring is in it.
void App::kbSync() {
    const std::string scope = kbScope();
    if (scope != kb_.scope) {
        const auto it = std::find_if(kb_.back.begin(), kb_.back.end(), [&](const auto &b) { return b.first == scope; });
        if (it != kb_.back.end()) {
            kb_.key = it->second;  // closed: back to what opened it
            kb_.back.erase(it, kb_.back.end());
            kb_.entry = 0;
        } else {
            kb_.back.push_back({kb_.scope, kb_.field ? std::string() : kb_.key});
            kb_.key.clear();
            // A menu opened by the keyboard is on its first row; a dialog on its field or its Enter
            kb_.entry = kb_.shown && scope == "menu" ? kEntryTries : 0;
        }
        kb_.field = false;
        kb_.scope = scope;
        if (scope.empty()) kb_.back.clear();
    }
    // A shell just opened, or clicked into, has the keyboard
    if (page_.open && termOpen_ && termFocus_ && term_) kb_.key.clear();
    std::string ring;
    if (kb_.shown && !focus_) {
        if (!kb_.key.empty()) ring = kb_.key;
        else if (scope.empty() && !page_.open && !settingsOpen_) ring = kbFileKey();
    }
    ui_.setFocus(ring);
}

// After a frame: what waited for it.
void App::kbPainted() {
    if (!ui_.accessOn()) return;
    if (kb_.shown) {
        if (kb_.entry > 0) {
            const FocusMap map = kbMap();
            if (const int i = map.entry(kb_.entryLast); i >= 0) {
                kb_.entry = 0;
                kbTo(map, i);
            } else {
                --kb_.entry;
                dirty_ = true;
            }
        } else if (ui_.focusLost() && !kb_.key.empty()) {
            // Its control is gone (a crumb, a tag removed, Back at the first folder): the nearest there
            const FocusMap map = kbMap();
            if (const int i = map.nearest(kb_.region, kb_.x, kb_.y); i >= 0 && !FocusMap::isField(map[i].is.role) && !isFile(map[i].id)) kbTo(map, i);
            else kb_.key.clear(), dirty_ = true;
        } else if (kb_.key.empty() && !focus_ && kb_.scope.empty() && kbHome() == "folder" && selectedItem_ < 0 && selectionCount() == 0 &&
                   (ui_.focusLost() || kb_.file.empty())) {
            // Home in a folder with nothing selected (another one, or back by Escape): on its first in view
            const FocusMap map = kbMap();
            const int i = kbCurrent(map);
            const std::string file = i >= 0 && isFile(map[i].id) ? map[i].is.key.substr(5) : std::string();
            if (file != kb_.file) kb_.file = file, dirty_ = true;
        }
    }
    if (kb_.queue.empty()) return;
    // One key a frame: the next may be about what this one changes
    const KbFocus::Key k = std::move(kb_.queue.front());
    kb_.queue.pop_front();
    kb_.replay = true;
    key(k.sym, k.mods, k.utf8);
    kb_.replay = false;
    if (!kb_.queue.empty()) dirty_ = true;
}

void App::kbPointer() {
    if (!kb_.shown && kb_.key.empty()) return;
    kb_.shown = kb_.field = false;
    kb_.key.clear();
    kb_.queue.clear();
    for (auto &b : kb_.back) b.second.clear();
    kb_.entry = 0;
    ui_.setAccess(false, kit::Ui::kForKeyboard);
    ui_.setFocus({});
    dirty_ = true;
}

void App::kbPress(const std::string &id, uint32_t button, float along, const kit::AccessRange &range) {
    SkPoint at{};
    if (!ui_.aim(id, &at, along, range)) return;
    // The views ask where the pointer is, not only what was hit; two presses are never a double click
    const double x = px_, y = py_;
    px_ = at.x(), py_ = at.y();
    lastItemClick_ = lastAddrClick_ = 0;
    onButton(button, true, 0);
    onButton(button, false, 0);
    lastItemClick_ = lastAddrClick_ = 0;
    px_ = x, py_ = y;
    ui_.unaim();
    dirty_ = true;
}

void App::kbTo(const FocusMap &map, int i) {
    if (i < 0) return;
    const kit::AccessNode &n = map[i];
    const std::string &region = map.regionOf(i);
    const bool field = FocusMap::isField(n.is.role);
    kb_.shown = true;
    kb_.field = false;
    kb_.region = region;
    kb_.x = n.x + n.w / 2, kb_.y = n.y + n.h / 2;
    if (focus_ && !(field && (n.is.states & kit::kAccFocused))) {
        if (editingPath_) editingPath_ = false;
        focus(0);  // keeps what was typed, as a click elsewhere does
    }
    termFocus_ = false;
    if (settingsOpen_)
        if (auto *p = registry_.findPluginForPage(activeSettingsPage_)) p->settingsBlur();
    // Folded to icons, the sidebar unfolds while the keyboard is in it
    if (region == "sidebar" && !(sidebarOpen_ && !sidebarAutoCollapsed())) kb_.shade = sidebarHover_ = true;
    else if (kb_.shade && kbScope().empty()) kb_.shade = sidebarHover_ = false;

    if (n.is.role == Role::Terminal) {
        kb_.key.clear();
        termFocus_ = true;
    } else if (isFile(n.id)) {
        kb_.key.clear();
        kb_.file = n.is.key.substr(5);  // "file:"
    } else if (field) {
        kb_.key = n.key;
        kbReveal(map, i);
        kbPress(n.id);
        if (focus_) {
            kb_.key.clear();
            if (focus_ != 3 && focus_ != 10) {
                auto &e = editFor(focus_);
                e.all = !e.text.empty();
            }
        } else {
            kb_.key = n.key;  // a plugin's: it has the keys, we only know it was the last
            kb_.field = true;
        }
    } else {
        kb_.key = n.key;
        kb_.last[map.stopOf(i)] = n.key;
        kbReveal(map, i);
    }
    dirty_ = true;
}

// Scrolls what it lies in until it is in view.
void App::kbReveal(const FocusMap &map, int i) {
    const kit::AccessNode &n = map[i];
    const std::string &region = map.regionOf(i), &group = map.groupOf(i);
    constexpr float kRoom = 12.f;
    const auto into = [&](float &scroll, float most, float from, float to, float a, float size) {
        const float by = a - kRoom < from ? a - kRoom - from : a + size + kRoom > to ? std::min(a + size + kRoom - to, a - kRoom - from) : 0.f;
        scroll = std::clamp(scroll + by, 0.f, std::max(0.f, most));
    };
    const float h = float(wl_.height);
    if (group == "menu") {
        into(menuScroll_, menuMaxScroll_, menuBoxY_, menuBoxY_ + menuBoxH_, n.y, n.h);
    } else if (region == "sidebar") {
        if (n.id != "nav/settings") into(sidebarScroll_, sidebarMaxScroll_, kTitlebarH, h - 52.f, n.y, n.h);
    } else if (region == "panel") {
        into(treeScroll_, treeMaxScroll_, kTitlebarH, h - statusBarH(), n.y, n.h);
    } else if (region == "strip") {
        into(stripScroll_, stripMaxScroll_, contentLeft_, float(wl_.width) - folderPanelW(), n.x, n.w);
    } else if (region == "page" && group != "pageHeader" && group != "pageTerminal") {
        auto &du = page_.docUi;
        const auto inside = [&](const kit::Box &b) { return b.w > 0.f && n.x >= b.x - 1.f && n.x + n.w <= b.right() + 1.f; };
        if (starts(n.id, "page/arch/row/")) {
            into(du.archScroll, du.archMax, du.archListBox.y, du.archListBox.bottom(), n.y, n.h);
        } else if (starts(n.id, "page/doc/thumb/")) {
            into(du.stripScroll, du.stripMax, du.stripBox.y, du.stripBox.bottom(), n.y, n.h);
        } else if (starts(n.id, "page/pkg/") && inside(du.pvBox) && du.pkgMax > 0.f) {
            into(du.pkgScroll, du.pkgMax, du.pvBox.y, du.pvBox.bottom(), n.y, n.h);
        } else if (starts(n.id, "page/win/") && inside(du.pvBox) && du.winMax > 0.f) {
            into(du.winScroll, du.winMax, du.pvBox.y, du.pvBox.bottom(), n.y, n.h);
        } else {
            const kit::Box a = pageArea();
            const int idx = pageIndex();
            const float dock = idx >= 0 && pageHasTerminal(fsModel_.items()[size_t(idx)]) ? pageTermHeight(a.h - 56.f) : 0.f;
            into(page_.scroll, page_.maxScroll, a.y + 56.f, a.bottom() - dock, n.y, n.h);
        }
    }
}

// An arrow, Home or End while a control has the keyboard. False: the key goes on to the page or viewer.
bool App::kbArrow(const FocusMap &map, int cur, uint32_t sym) {
    const kit::AccessNode &n = map[cur];
    const std::string scope = kbScope();
    const bool left = sym == XKB_KEY_Left || sym == XKB_KEY_KP_Left, right = sym == XKB_KEY_Right || sym == XKB_KEY_KP_Right;
    const bool up = sym == XKB_KEY_Up || sym == XKB_KEY_KP_Up, down = sym == XKB_KEY_Down || sym == XKB_KEY_KP_Down;

    if (n.is.role == Role::Slider) {
        if (scope == "viewer") return false;  // its own arrows seek
        if (n.id == "page/media/seek") {      // by time, not by a share of the length
            if (left || right) key(right ? XKB_KEY_l : XKB_KEY_j, 0, right ? "l" : "j");
            return left || right;
        }
        const kit::AccessRange &g = n.is.range;
        const float step = g.step > 0 ? g.step : (g.to - g.from) / 20.f;
        float v = g.value;
        if (left || down) v -= step;
        else if (right || up) v += step;
        else v = sym == XKB_KEY_Home || sym == XKB_KEY_KP_Home ? g.from : g.to;
        kbPress(n.id, kit::Ui::kLeftButton, std::clamp((v - g.from) / (g.to - g.from), 0.f, 1.f), g);
        return true;
    }
    if (starts(n.id, "openwith/app/") && (up || down)) {
        // The rows out of view aren't drawn: by their number
        const int to = std::clamp(openWithChosenApp_ + (down ? 1 : -1), 0, int(openWithApps_.size()) - 1);
        openWithChosenApp_ = to;
        const float top = float(to) * 50.f, view = std::min(float(openWithApps_.size()) * 50.f - 2.f, 320.f);
        openWithScroll_ = std::clamp(openWithScroll_, std::max(0.f, top + 48.f - view), top);
        kb_.key = "h:openwith/app/" + std::to_string(to);
        dirty_ = true;
        return true;
    }
    if (n.is.role == Role::TreeItem && (left || right)) {
        const std::string path = n.id.substr(9);  // "tree/nav/"
        const bool can = n.is.states & kit::kAccExpandable, open = n.is.states & kit::kAccExpanded;
        if (can && open != right) {
            toggleTreeBranch(path);
            dirty_ = true;
        } else if (right && can) {
            if (const int c = map.arrow(cur, 0, 1, false); c >= 0 && map[c].x > n.x + 1.f) kbTo(map, c);
        } else if (left) {
            // The branch it is on: the last one above that starts further left
            int c = cur;
            while ((c = map.arrow(c, 0, -1, false)) >= 0)
                if (map[c].x < n.x - 1.f) { kbTo(map, c); break; }
        }
        return true;
    }

    int to = -1;
    if (left || right) to = map.arrow(cur, right ? 1 : -1, 0, false);
    else if (up || down) to = map.arrow(cur, 0, down ? 1 : -1, scope == "menu");
    else if (map.roves(cur)) to = map.end(cur, sym == XKB_KEY_End || sym == XKB_KEY_KP_End);
    if (to >= 0) {
        kbTo(map, to);
        if (map[to].is.role == Role::Radio) kbPress(map[to].id);  // radio buttons are chosen as the arrows pass
        return true;
    }
    if (starts(n.id, "page/arch/row/") && (up || down)) {
        // The rows past the edge aren't drawn yet: scrolled one on, and the key again
        auto &du = page_.docUi;
        const float s = std::clamp(du.archScroll + (down ? n.h : -n.h), 0.f, du.archMax);
        if (s != du.archScroll) {
            du.archScroll = s;
            kb_.queue.push_front({sym, 0, {}});
            dirty_ = true;
        }
        return true;
    }
    // At the end of a list the key does nothing; one control by itself leaves the page its arrows
    return map.roves(cur) || !((scope.empty() && page_.open) || scope == "viewer");
}

// The first to see a key. True: it was the keyboard's own, or waits for the next frame.
bool App::kbKey(uint32_t sym, uint32_t mods, const std::string &utf8) {
    const bool ctrl = mods & MS_MOD_CTRL, alt = mods & MS_MOD_ALT, shift = mods & MS_MOD_SHIFT, logo = mods & MS_MOD_LOGO;
    if (!kb_.queue.empty() && !kb_.replay) {
        if (kb_.queue.size() < 32) kb_.queue.push_back({sym, mods, utf8});
        return true;
    }
    if (alt || logo) return false;
    const bool tab = sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab;
    const bool back = shift || sym == XKB_KEY_ISO_Left_Tab;
    // The terminal's Tab is the shell's, as F6 and all the rest: Ctrl+Tab leaves it
    const bool inTerm = page_.open && !mediaViewer_.isOpen() && term_ && termOpen_ && termFocus_ && kbScope().empty();
    if (inTerm ? !(tab && ctrl) : ctrl && !(kbHeld() && sym == XKB_KEY_space)) return false;

    const bool travel = tab || sym == XKB_KEY_F6;
    const bool enter = sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter, space = sym == XKB_KEY_space;
    const bool arrow = sym == XKB_KEY_Left || sym == XKB_KEY_Right || sym == XKB_KEY_Up || sym == XKB_KEY_Down || sym == XKB_KEY_Home ||
                       sym == XKB_KEY_End || sym == XKB_KEY_KP_Left || sym == XKB_KEY_KP_Right || sym == XKB_KEY_KP_Up ||
                       sym == XKB_KEY_KP_Down || sym == XKB_KEY_KP_Home || sym == XKB_KEY_KP_End;
    const bool menuKey = sym == XKB_KEY_Menu || (sym == XKB_KEY_F10 && shift);
    const std::string scope = kbScope();
    const bool held = kbHeld();
    const bool letter = !utf8.empty() && static_cast<unsigned char>(utf8[0]) > ' ' && utf8[0] != 0x7f;

    if (!travel && !held) {
        // A menu opened by the mouse, and now the arrows
        if (scope == "menu" && arrow && !focus_) {
            kb_.shown = true;
            kb_.entry = kEntryTries;
            kb_.entryLast = sym == XKB_KEY_Up || sym == XKB_KEY_KP_Up || sym == XKB_KEY_End || sym == XKB_KEY_KP_End;
            ui_.setAccess(true, kit::Ui::kForKeyboard);
            dirty_ = true;
            return true;
        }
        // Tabbed into a folder with nothing selected: the ring is on a file, and the key is about that one
        if (kb_.shown && scope.empty() && !focus_ && !page_.open && !settingsOpen_ && selectedItem_ < 0 && selectionCount() == 0 &&
            !kb_.file.empty() && (enter || space || arrow || menuKey)) {
            const auto &items = fsModel_.items();
            for (size_t i = 0; i < items.size(); ++i)
                if (items[i].path == kb_.file) {
                    selectedItem_ = selectAnchor_ = int(i);
                    if (space) selectedPaths_ = {kb_.file};
                    break;
                }
        }
        return false;
    }
    if (held && !travel && !enter && !space && !arrow && !menuKey) {
        if (sym == XKB_KEY_Escape) {
            if (!scope.empty() || page_.open || settingsOpen_) return false;  // closes that
            kb_.key.clear();                                                  // back to the files
            if (kb_.shade) kb_.shade = sidebarHover_ = false;
            dirty_ = true;
            return true;
        }
        if (scope == "viewer" || (scope.empty() && page_.open)) return false;  // their own letters
        if (!scope.empty() && scope != "menu") return !letter;                 // a dialog's field isn't edited from its buttons
        if (sym == XKB_KEY_Delete || sym == XKB_KEY_KP_Delete || sym == XKB_KEY_BackSpace)
            return kb_.region != "status";                                     // never the files from somewhere else
        if (!letter) return false;
    }

    // By what the window shows: the frame after the last change
    if (!ui_.accessOn() || (dirty_ && !kb_.replay)) {
        ui_.setAccess(true, kit::Ui::kForKeyboard);
        kb_.queue.push_back({sym, mods, utf8});
        dirty_ = true;
        return true;
    }
    ui_.setAccess(true, kit::Ui::kForKeyboard);  // a reader may have had it on
    const FocusMap map = kbMap();
    const int cur = kbCurrent(map);

    if (travel) {
        if (scope == "viewer") mediaViewer_.wakeChrome();
        const int to = tab ? map.tab(cur, back ? -1 : 1, kbHome(), kb_.last) : map.region(cur, back ? -1 : 1, kbHome(), kb_.last);
        if (to < 0 && ++kb_.tries < kEntryTries) {  // nothing there yet: the viewer's bars are on their way in
            kb_.queue.push_front({sym, mods, utf8});
            dirty_ = true;
            return true;
        }
        kb_.tries = 0;
        kbTo(map, to);
        return true;
    }
    if (cur < 0) {
        kb_.key.clear();
        return false;
    }
    const kit::AccessNode &n = map[cur];
    if (arrow) return kbArrow(map, cur, sym);
    if (enter || space) {
        // In a dialog Enter is its answer unless a button has the keyboard: Space ticks a box
        const bool button = n.is.role == Role::Button || n.is.role == Role::Link;
        const bool dialog = !scope.empty() && scope != "menu" && scope != "viewer";
        if (enter && dialog && !button) return false;
        if (n.id == "pwdlg/field/reveal") pwDlg_.reveal = !pwDlg_.reveal, dirty_ = true;  // held by the mouse, a switch here
        else kbPress(n.id);
        return true;
    }
    if (menuKey) {
        if (starts(n.id, "place/")) kbPress(n.id, kit::Ui::kRightButton);
        else if (starts(n.id, "dlcard/") && !pick_) openPage(std::atoi(n.id.c_str() + 7), false);
        return true;
    }
    // A letter: to the row that begins with it; from a toolbar, to the file (app.cpp)
    if (scope == "menu" || kb_.region == "sidebar" || kb_.region == "panel") {
        if (const int i = map.named(cur, utf8); i >= 0) kbTo(map, i);
        return true;
    }
    kb_.key.clear();
    dirty_ = true;
    return false;
}

// From the accessibility bus: this control is to have the keyboard.
bool App::kbGrab(const kit::AccessNode &n) {
    ui_.setAccess(true, kit::Ui::kForKeyboard);
    const FocusMap map = kbMap();
    const int i = map.find(n.key);
    if (i < 0) return false;
    if (isFile(n.id)) {
        const auto &items = fsModel_.items();
        const std::string path = n.is.key.substr(5);
        for (size_t k = 0; k < items.size(); ++k)
            if (items[k].path == path) selectedItem_ = selectAnchor_ = int(k);
        ensureItemVisible(selectedItem_);
    }
    kbTo(map, i);
    return true;
}

}  // namespace files
