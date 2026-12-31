// The focused app's menu on a plugin's bar (sdk/wit/bar.wit bar-layout.menus; docs/plugins.md "Bars that show the
// app's menus"). The plugin places and draws the titles. The menu under one is the plugin's too with "menus.control"
// and an "app-menu" popout (stripOwn_): it reads what is in the open one, no other, and says what was picked. Else it
// is ours (shell_ui/bar/tray_menu.hpp, asMenuBar). Either way it is of the same tree as the menu pill's (services/app_menu.hpp),
// and what is picked is run here (app_menu_glue.cpp).
//
// The titles are always up, so what they cost the apps counts: exported menus (dbusmenu) come by themselves;
// an app without them has its controls read once the focus has rested on it, and again as the pointer comes to a
// title. A browser with no exported menu is read only then: to be read, it has to keep a tree of its pages.

#include "interface.hpp"

#include "ext/ext_host.hpp"
#include "services/app_menu.hpp"
#include "services/browser_tabs.hpp"
#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/launcher/command_palette.hpp"
#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/popouts/media_popout.hpp"
#include "shell_ui/bar/menu_pill.hpp"
#include "shell_ui/launcher/start_panel.hpp"
#include "shell_ui/bar/topbar.hpp"
#include "shell_ui/bar/tray_menu.hpp"

#include <algorithm>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace stillwater::iface {

namespace {
enum Stage { None, Settle, Read, Done, Again };
constexpr uint32_t kSettleMs = 150;  // the readers have let go of the window before
constexpr uint32_t kReadMs = 450;    // then: the focus rests here
constexpr uint32_t kDoneMs = 2600;   // a read has a deadline of 1.5 s
constexpr uint32_t kShieldMs = 400;  // a press over AT-SPI, and the app closing its menu after it
constexpr size_t kMaxTitles = 24, kMaxLabel = 48;

svc::MenuItem entry(int id, const std::string &label, bool enabled = true) {
    svc::MenuItem m;
    m.id = id, m.label = label, m.enabled = enabled;
    return m;
}
svc::MenuItem line() {
    svc::MenuItem m;
    m.id = -1, m.type = "separator";
    return m;
}
bool isTitle(const svc::MenuItem &m) { return m.visible && m.type != "separator" && !m.label.empty(); }

// Calls `f(key, item)` per title.
template <class F>
void eachTitle(const svc::MenuTree &tree, F f) {
    std::map<std::string, int> times;
    size_t n = 0;
    for (const svc::MenuItem &m : tree.menus) {
        if (!isTitle(m) || n >= kMaxTitles) continue;
        const int k = ++times[m.label];
        f(k > 1 ? m.label + "#" + std::to_string(k) : m.label, m);
        ++n;
    }
}

std::string shortLabel(std::string s, size_t most = kMaxLabel) {
    if (s.size() <= most) return s;
    size_t n = most;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xc0) == 0x80) --n;  // on a character
    return s.substr(0, n) + "…";
}
}  // namespace

void Interface::stripMenuStart() {
    if (stripMenu_ || !gpu_) return;
    stripMenu_ = new ui::TrayMenu(host, *gpu_);
    stripMenu_->asMenuBar();
    stripMenu_->setHandler([this](const ui::TrayMenuAction &a) { stripMenuAct(a); });
}

void Interface::stripMenuStop() {
    if (stripTimer_) host.timerCancel(stripTimer_);
    stripTimer_ = 0, stripStage_ = None;
    if (stripMenu_) stripMenu_->close();  // the app is told
    stripOwnLeft();
    if (stripShieldTimer_) host.timerCancel(stripShieldTimer_);
    if (stripShield_) host.nodeDestroy(stripShield_);
    stripShield_ = stripShieldTimer_ = 0;
    delete stripMenu_;
    stripMenu_ = nullptr;
    stripShows_ = 0, stripOf_ = ~0ull;
}

// The app's own menus where it has some; else its controls as we sort them.
const svc::MenuTree &Interface::stripTree() const { return appMenu_.own().menus.empty() ? appMenu_.tree() : appMenu_.own(); }

const svc::MenuItem *Interface::stripItem(const std::string &key) const {
    const svc::MenuItem *found = nullptr;
    if (stripFresh_) eachTitle(stripTree(), [&](const std::string &k, const svc::MenuItem &m) { if (k == key) found = &m; });
    return found;
}

bool Interface::stripWants(bool asked) const {
    const Window *f = world.focused();
    return f && stripFresh_ && menuTree_.menus.empty() && (asked || !svc::BrowserTabs::isBrowser(f->appId));
}

void Interface::stripMenuModel(ui::BarModel &m) {
    stripShows_ = ext_ ? ext_->menuTitles(skiaBar_) : 0;
    if (!stripOwn_.empty() && !stripOpening_ && !stripOwnUp()) stripOwnLeft();
    if (!stripShows_) {
        stripMenuShut();
        stripOf_ = ~0ull;
        return;
    }
    const Window *f = world.focused();
    const uint64_t of = f ? f->id : 0;
    if (of != stripOf_) {
        stripMenuShut();
        stripOf_ = of, stripFresh_ = false, stripReadAt_ = 0;
        if (stripTimer_) host.timerCancel(stripTimer_);
        stripTimer_ = host.timerStart(kSettleMs, false), stripStage_ = Settle;
        if (stripSeen_.size() > 64)
            for (auto it = stripSeen_.begin(); it != stripSeen_.end();) it = world.windows.count(it->first) ? std::next(it) : stripSeen_.erase(it);
    }
    stripTitles_.clear();
    if (stripFresh_) {
        appMenuBuild();
        eachTitle(stripTree(), [&](const std::string &k, const svc::MenuItem &) { stripTitles_.push_back(k); });
    }
    if (f && !stripTitles_.empty()) stripSeen_[of] = stripTitles_;
    else if (stripReadAt_ && host.timeMs() > stripReadAt_ + kDoneMs - 100) stripSeen_.erase(of);  // read, and it has none
    else if (const auto it = stripSeen_.find(of); f && it != stripSeen_.end()) stripTitles_ = it->second;

    using Title = ui::BarModel::MenuTitle;
    m.menus.push_back({Title::App, "app", shortLabel(f ? appMenuName() : "Desktop")});
    for (const std::string &k : stripTitles_) m.menus.push_back({Title::Menu, k, shortLabel(k.substr(0, k.rfind('#') == std::string::npos ? k.size() : k.rfind('#')))});
    if (!stripTitles_.empty()) m.menus.push_back({Title::More, "more", "»"});
    m.menuOpen = stripOpenKey();
}

std::vector<svc::MenuItem> Interface::stripItems(const std::string &key) const {
    if (key == "app") {
        const Window *f = world.focused();
        if (!f) return {entry(-6, "Overview"), entry(-7, "Settings…")};
        return {entry(-2, "New Window", !f->appId.empty()), line(), entry(-3, "Minimize"), entry(-4, "Close Window"), line(), entry(-5, "Quit " + appMenuName())};
    }
    std::vector<svc::MenuItem> out;
    if (key == "more") {  // the titles the bar had no room for
        ms_rect r{};
        for (const std::string &k : stripTitles_)
            if (const svc::MenuItem *m = stripItem(k); m && !(skiaBar_ && skiaBar_->targetRect("menu:" + k, r))) {
                out.push_back(*m);
                out.back().submenu = true;
            }
        return out;
    }
    if (const svc::MenuItem *m = stripItem(key)) out = m->items;
    return out;
}

// After the model: the menu's frame, and what is in it now.
void Interface::stripMenuSync(const ui::PopoutFrame &f) {
    if (!stripMenu_) return;
    ui::TrayMenuConfig tc;
    tc.frame() = f;
    tc.sideLeft = tc.sideRight = -1;  // under its title, not beside the bar
    stripMenu_->update(tc);
    if (stripOwnUp()) {
        if (stripMenuNow() && ext_) ext_->systemChanged({"app-menu"});
        return;
    }
    if (!stripMenu_->isOpen()) return;
    // One panel at a time, whatever opened the other (a key).
    if ((skiaStart_ && skiaStart_->isOpen()) || (skiaPalette_ && skiaPalette_->isOpen()) || (skiaControl_ && skiaControl_->isOpen()) || (skiaCal_ && skiaCal_->isOpen()) ||
        (skiaMedia_ && skiaMedia_->isOpen()) || (ext_ && ext_->popoutOpen()))
        return stripMenu_->close();
    const bool changed = stripMenuNow();
    stripMenu_->setEmptyText(stripWaits_ ? "Reading…" : "Nothing in it");
    if (changed) stripMenu_->setTree(stripShown_);
}

bool Interface::stripMenuNow() {
    const std::string key = stripOpenKey();
    // Opened by a title we remembered, before the app's menus were here: it is told now.
    if (const svc::MenuItem *m = stripItem(key); m && !stripId_) {
        stripId_ = m->id;
        appMenuPill({ui::MenuAction::AboutToShow, stripId_});
        appMenuPill({ui::MenuAction::Opened, stripId_});
    }
    const uint64_t now = host.timeMs();
    const bool waited = std::exchange(stripWaits_, !stripFresh_ || now < stripOpenAt_ + 1500 || (stripReadAt_ && now < stripReadAt_ + kDoneMs - 100));
    svc::MenuTree t;
    t.menus = stripItems(key);
    if (t == stripShown_) return waited != stripWaits_;
    stripShown_ = std::move(t);
    return true;
}

void Interface::stripMenuOpen(const std::string &key) {
    if (!stripMenu_ || !skiaBar_) return;
    ms_rect r{};
    const bool there = !key.empty() && skiaBar_->targetRect("menu:" + key, r);
    const bool over = !stripOwn_.empty();  // from the title beside
    stripNext_ = key;
    if (over && there) stripOwnLeft();  // its card goes as the next one comes
    else stripMenuShut();
    stripNext_.clear();
    if (!there) return skiaBarSync();
    if (barPluginDraws("app-menu")) {
        stripId_ = stripPick_ = 0;
        stripShown_ = {}, stripWaits_ = true;
        stripOpenAt_ = host.timeMs();
        if (!stripTimer_) stripTimer_ = host.timerStart(1600, false), stripStage_ = Again;
        stripOwn_ = key, stripOpening_ = true;
        stripShown_.menus = stripItems(key);  // drawn as it opens
        barPluginOpen("app-menu", sysId("title " + key), "menu:" + key, !over);
        stripOpening_ = false;
        return skiaBarSync();
    }
    broadcast("EVENT:SHELL_OPEN close panels");
    skiaBar_->closeMenu();
    if (skiaStart_) skiaStart_->close();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    if (skiaControl_) skiaControl_->close();
    if (skiaPalette_) skiaPalette_->close();
    if (skiaTrayMenu_) skiaTrayMenu_->close();
    if (ext_ && ext_->popoutOpen()) ext_->closePopout();
    ui::hero::Launch l;
    l.origin = r, l.hasOrigin = true, l.originRadius = skiaBar_->targetRadius("menu:" + key), l.key = "menu:" + key;
    stripId_ = stripPick_ = 0;
    stripShown_ = {};
    stripOpenAt_ = host.timeMs();
    if (!stripTimer_) stripTimer_ = host.timerStart(1600, false), stripStage_ = Again;
    stripMenu_->open(key, key, l);
    skiaBarSync();
}

void Interface::stripMenuRequested(int id) {
    std::string key;
    eachTitle(stripTree(), [&](const std::string &k, const svc::MenuItem &m) { if (m.id == id) key = k; });
    if (!key.empty()) stripMenuOpen(key);
}

// The open title's menu is left. Where the app draws its menus in its own page (Electron) there is no pop-up of its to
// close: its title is pressed once more, unless the next title does that.
void Interface::stripMenuLeave(int id, bool picked) {
#ifdef MYSHELL_HAVE_SDBUS
    const svc::AppMenuHow how = appMenu_.how(id);
    bool inPage = !picked && appMenuOpenIn_ && how.kind == svc::AppMenuHow::Open && how.item.title && atspiBus_ && atspiTree_.level(how.item.key());
    if (inPage && host.popupsOpen(appMenuOpenIn_)) {
        host.popupsDismiss(appMenuOpenIn_);
        inPage = false;
    }
    if (const svc::MenuItem *next = inPage && !stripNext_.empty() ? stripItem(stripNext_) : nullptr) {
        const svc::AppMenuHow to = appMenu_.how(next->id);
        if (to.kind == svc::AppMenuHow::Open && to.item.title) inPage = false;
    }
    appMenuPill({ui::MenuAction::Closed, id, picked});
    if (!inPage) return;
    atspiPressedIn_.clear();  // nothing to learn from it
    atspiBus_->activate(how.item);
#else
    (void)id, (void)picked;
#endif
}

// An app that draws its menus in its page (Electron) still has the picked one open as our card goes. Our rows often lie
// over its own menu bar: the pointer coming in there would open the menu beside, and what was picked be gone.
void Interface::stripShield() {
    const Window *f = world.focused();
    if (!f || !appMenuOpenIn_) return;
    if (!stripShield_) stripShield_ = host.nodeCreate(MS_NODE_RECT);
    if (!stripShield_) return;
    const ms_rect r = f->rect;
    host.nodeSet(stripShield_, Node().screen().rect(r.x, r.y, r.w, r.h).z(heights_.zFor(2.f)).color(0, 0, 0, 0).catchPointer(true).instant());
    if (stripShieldTimer_) host.timerCancel(stripShieldTimer_);
    stripShieldTimer_ = host.timerStart(kShieldMs, false);
}

void Interface::stripMenuAct(const ui::TrayMenuAction &a) {
    switch (a.kind) {
    case ui::TrayMenuAction::Opened: break;  // stripMenuSync, once it is known what the title is
    case ui::TrayMenuAction::AboutToShow:
        stripOpenAt_ = host.timeMs();
        if (!stripTimer_) stripTimer_ = host.timerStart(1600, false), stripStage_ = Again;
        appMenuPill({ui::MenuAction::AboutToShow, a.id});
        appMenuPill({ui::MenuAction::Opened, a.id});
        break;
    case ui::TrayMenuAction::Left: appMenuPill({ui::MenuAction::Closed, a.id}); break;
    case ui::TrayMenuAction::Activate:  // it closes next
        stripPick_ = a.id;
        stripShield();
        break;
    case ui::TrayMenuAction::Closed: {
        const int pick = std::exchange(stripPick_, 0), id = std::exchange(stripId_, 0);
        if (id) stripMenuLeave(id, pick != 0);
        else if (!pick) appMenuClose();  // one opened under "more"
        if (pick < 0) appMenuBuiltin(pick);
        else if (pick) appMenuPill({ui::MenuAction::Activate, pick});
        break;
    }
    }
}

// A menu bar: with a menu open, a pass over another title opens that one. With none, it is about to be asked for.
void Interface::stripMenuHover(const std::string &key) {
    if (!stripMenu_) return;
    if (const std::string open = stripOpenKey(); !open.empty()) {
        if (key != open) stripMenuOpen(key);
        return;
    }
    const uint64_t now = host.timeMs();
    if (!stripWants(true) || (stripReadAt_ && now < stripReadAt_ + 3000)) return;
    stripReadAt_ = now;
    paletteAtspiRead();
}

bool Interface::stripMenuKey(uint32_t sym) {
    bool took = stripMenu_->key(sym) || stripMenuBeside(sym);
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) took = true;  // with nothing chosen: not the app's
    if (!stripMenu_->isOpen()) skiaBarSync();
    return took;
}

bool Interface::stripMenuBeside(uint32_t sym) {
    const std::string open = stripOpenKey();
    if (open.empty() || (sym != XKB_KEY_Left && sym != XKB_KEY_Right)) return false;
    std::vector<std::string> on;
    ms_rect r{};
    const auto add = [&](const std::string &k) { if (skiaBar_ && skiaBar_->targetRect("menu:" + k, r)) on.push_back(k); };
    add("app");
    for (const std::string &k : stripTitles_) add(k);
    add("more");
    const auto at = std::find(on.begin(), on.end(), open);
    if (at != on.end() && on.size() > 1) {
        const size_t i = size_t(at - on.begin()), n = on.size();
        stripMenuOpen(on[(i + (sym == XKB_KEY_Right ? 1 : n - 1)) % n]);  // round the end
    }
    return true;
}

// ---- the menu drawn by the bar's plugin ----

bool Interface::stripOwnUp() const { return !stripOwn_.empty() && ext_ && ext_->barPopout() == "app-menu:" + sysId("title " + stripOwn_); }

std::string Interface::stripOpenKey() const { return !stripOwn_.empty() ? stripOwn_ : stripMenu_ && stripMenu_->isOpen() ? stripMenu_->itemKey() : std::string(); }

void Interface::stripOwnLeft() {
    if (stripOwn_.empty()) return;
    stripOwn_.clear();
    stripMenuAct({ui::TrayMenuAction::Closed, 0});
}

void Interface::stripMenuShut() {
    if (stripMenu_ && stripMenu_->isOpen()) stripMenu_->close();
    if (stripOwn_.empty()) return;
    const bool up = stripOwnUp();
    stripOwnLeft();
    if (up) ext_->closePopout();
}

namespace {
constexpr size_t kMaxItems = 512;
// Every entry that shows, the open menu's own first, then level by level: f(id, parent's id, item).
template <class Id, class F>
void eachEntry(const std::vector<svc::MenuItem> &menus, Id id, F f) {
    std::vector<std::pair<const std::vector<svc::MenuItem> *, std::string>> todo{{&menus, {}}};
    size_t n = 0;
    for (size_t at = 0; at < todo.size() && at < 128; ++at) {
        const auto [items, parent] = todo[at];
        for (size_t k = 0; k < items->size() && n < kMaxItems; ++k) {
            const svc::MenuItem &m = (*items)[k];
            if (!m.visible) continue;
            ++n;
            const std::string key = m.type == "separator" ? parent + " line " + std::to_string(k) : std::to_string(m.id);
            const std::string own = id("entry " + key);
            f(own, parent, m);
            if (!m.items.empty()) todo.emplace_back(&m.items, own);
        }
    }
}
}  // namespace

// Part "app-menu": what is in the open menu, and only while it is open.
std::vector<ext::SystemItem> Interface::stripSystemRead() const {
    std::vector<ext::SystemItem> out;
    if (stripOwn_.empty()) return out;
    const auto yes = [](bool b) { return std::string(b ? "true" : "false"); };
    const std::string name = stripOwn_ == "app" ? (world.focused() ? appMenuName() : std::string("Desktop")) : stripOwn_ == "more" ? std::string() : stripOwn_.substr(0, stripOwn_.rfind('#'));
    out.push_back({"about", {{"name", shortLabel(name)}, {"reading", yes(stripWaits_)}}});
    eachEntry(stripShown_.menus, [&](const std::string &s) { return sysId(s); }, [&](const std::string &id, const std::string &parent, const svc::MenuItem &m) {
        out.push_back({id, {{"kind", m.type == "separator" ? "separator" : m.toggleType.empty() ? "action" : "toggle"}, {"label", shortLabel(m.label, 256)}, {"enabled", yes(m.enabled)},
                            {"on", yes(m.toggleState == 1)}, {"submenu", yes(m.submenu || !m.items.empty())}, {"parent", parent}, {"shortcut", shortLabel(m.shortcut, 64)}}});
    });
    return out;
}

void Interface::stripSystemAct(const std::string &action, const std::string &target) {
    if (!stripOwnUp()) return;
    int id = 0;
    bool sub = false;
    eachEntry(stripShown_.menus, [&](const std::string &s) { return sysId(s); }, [&](const std::string &own, const std::string &, const svc::MenuItem &m) {
        if (own == target && m.enabled && m.type != "separator") id = m.id, sub = m.submenu || !m.items.empty();
    });
    if (!id) return;
    if (action == "app-menu-open" && sub) stripMenuAct({ui::TrayMenuAction::AboutToShow, id});
    else if (action == "app-menu-leave" && sub) stripMenuAct({ui::TrayMenuAction::Left, id});
    else if (action == "app-menu" && !sub) {
        stripMenuAct({ui::TrayMenuAction::Activate, id});
        stripMenuShut();
    }
}

bool Interface::stripMenuTimer(ms_handle t) {
    if (!t) return false;
    if (stripMenu_ && stripMenu_->timer(t)) return skiaBarSync(), true;
    if (t == stripShieldTimer_) {
        host.nodeDestroy(std::exchange(stripShield_, 0));
        stripShieldTimer_ = 0;
        return true;
    }
    if (t != stripTimer_) return false;
    stripTimer_ = 0;
    const int stage = std::exchange(stripStage_, int(None));
    if (stage == Settle) {
        stripFresh_ = true;
        stripTimer_ = host.timerStart(kReadMs, false), stripStage_ = Read;
    } else if (stage == Read && stripWants(false)) {
        stripReadAt_ = host.timeMs();
        paletteAtspiRead();
        stripTimer_ = host.timerStart(kDoneMs, false), stripStage_ = Done;
        return true;
    }
    skiaBarSync();
    return true;
}

// msg plugin skiabar menus: "title x y w h key" per title placed, "row x y label" per row of the open menu.
std::string Interface::stripMenuMsg() {
    if (!stripShows_) return "the bar shows no menus";
    std::string out = "of " + (world.focused() ? appMenuName() : std::string("nothing")) + "\n";
    std::vector<std::string> keys{"app"};
    keys.insert(keys.end(), stripTitles_.begin(), stripTitles_.end());
    keys.push_back("more");
    for (const std::string &k : keys) {
        ms_rect r{};
        if (skiaBar_ && skiaBar_->targetRect("menu:" + k, r))
            out += "title " + std::to_string(r.x) + " " + std::to_string(r.y) + " " + std::to_string(r.w) + " " + std::to_string(r.h) + " " + k + "\n";
    }
    if (stripMenu_ && stripMenu_->isOpen()) out += "open " + stripMenu_->itemKey() + "\n" + stripMenu_->layout();
    else if (stripOwnUp()) out += "open " + stripOwn_ + "\nthe bar's own\n";
    return out;
}

}  // namespace stillwater::iface
