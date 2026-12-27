// The menu a plugin's bar draws itself (sdk/wit/system.wit part "menu"): what is in it, and what its items
// do. The same menus the built-in bar has: a window's or a pin's (shell_ui/bar/dock_menu.hpp), an app's in the
// launcher (shell_ui/launcher/start_panel.cpp), a tray icon's (com.canonical.dbusmenu). The plugin is told labels and
// opaque ids; which window or app they stand for stays here.
#include "interface.hpp"
#include "shell_ui/launcher/command_palette.hpp"
#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#include "shell_ui/bar/dock_menu.hpp"
#include "shell_ui/popouts/media_popout.hpp"
#include "shell_ui/launcher/start_panel.hpp"
#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/bar/topbar.hpp"
#include "shell_ui/bar/tray_menu.hpp"

#include <algorithm>
#include <functional>

namespace stillwater::iface {

namespace {
template <class Items>
ext::MenuShape shapeOf(const Items &items) {
    ext::MenuShape s;
    for (const auto &i : items) {
        if (!i.parent.empty()) continue;
        if (i.kind == "window") s.strip = true;
        else if (i.kind == "separator") ++s.separators;
        else ++s.rows;
    }
    return s;
}
}  // namespace

std::vector<ui::DockWindow> Interface::dockWindows() const {
    std::vector<ui::DockWindow> out;
    for (const auto &[id, w] : world.windows)
        if (w.mapped())
            out.push_back({id, w.appId, w.title, w.workspace, w.minimized(), w.maximized(), w.focused(), windowHung(id), floatUser_.count(id) ? 2 : inContainer(id) ? 0 : canFloatContain(w) ? 1 : 0,
                           host.canCaptureHide() ? (w.captureHidden() ? 2 : 1) : 0});
    return out;
}

void Interface::barMenuTarget(const std::string &kind, const std::string &id) {
#ifdef MYSHELL_HAVE_SDBUS
    if (barMenuKind_ == "tray" && trayMenuBus_ && !(kind == "tray" && id == barMenuId_)) {
        trayMenuBus_->closed(0);
        trayMenuBus_->target("", "");
    }
#endif
    if (kind != barMenuKind_ || id != barMenuId_) barMenuTree_ = {};
    barMenuKind_ = kind, barMenuId_ = id;
    barMenuSeen_.clear();
}

std::vector<Interface::BarMenuItem> Interface::barMenuItems(BarMenuAbout &about) const {
    std::vector<BarMenuItem> out;
    if (barMenuKind_.empty()) return out;
    const std::string scope = "menu " + barMenuKind_ + " " + barMenuId_ + " ";
    auto add = [&](const std::string &slug, const char *kind, const std::string &label, const std::string &glyph, std::vector<std::string> act = {}) -> BarMenuItem & {
        BarMenuItem i;
        i.id = sysId(scope + slug), i.kind = kind, i.label = label, i.glyph = glyph, i.act = std::move(act);
        return out.emplace_back(std::move(i));
    };
    auto line = [&](const std::string &slug) {
        if (!out.empty() && out.back().kind != "separator") add(slug, "separator", "", "");
    };
    const auto cat = apps_ ? apps_->get() : nullptr;

#ifdef MYSHELL_HAVE_SDBUS
    if (barMenuKind_ == "tray") {
        for (const svc::SniItem &s : sniItems_)
            if (s.key == barMenuId_) about.name = !s.title.empty() ? s.title : s.id;
        std::function<void(const std::vector<svc::MenuItem> &, const std::string &, int)> walk = [&](const std::vector<svc::MenuItem> &items, const std::string &parent, int depth) {
            for (const svc::MenuItem &m : items) {
                if (!m.visible || out.size() >= 256) continue;
                const std::string slug = "item " + std::to_string(m.id);
                const bool sub = m.submenu || !m.items.empty();
                BarMenuItem &i = add(slug, m.type == "separator" ? "separator" : !m.toggleType.empty() ? "toggle" : "action", m.label, "");
                i.parent = parent, i.enabled = m.enabled, i.on = m.toggleState == 1, i.submenu = sub, i.shortcut = m.shortcut, i.tray = m.id;
                const std::string id = i.id;  // `i` moves as more come
                if (sub && depth < 6) walk(m.items, id, depth + 1);
            }
        };
        walk(barMenuTree_.menus, "", 0);
        return out;
    }
#endif
    if (barMenuKind_ == "app") {  // the launcher's: StartPanel::buildMenu
        const svc::AppEntry *a = cat ? cat->find(barMenuId_) : nullptr;
        if (!a) return out;
        about.name = a->name, about.icon = a->hasIcon ? a->key() : std::string(), about.subtitle = !a->genericName.empty() ? a->genericName : a->comment;
        add("open", "action", "Open in a new workspace", "add_to_queue", {"launch", a->id, "new"});
        for (const svc::AppAction &x : a->actions) add("act " + x.id, "action", x.name, "subdirectory_arrow_right", {"action", a->id, x.id});
        line("s1");
        const bool quick = std::find(cat->quick.begin(), cat->quick.end(), a->id) != cat->quick.end();
        const bool full = std::find(cat->quick.begin(), cat->quick.end(), std::string()) == cat->quick.end();
        BarMenuItem &q = add("quick", "toggle", !quick && full ? "Pinned apps are full" : "Pinned here", "bookmark", {"quick", a->id, quick ? "remove" : "add"});
        q.on = quick, q.enabled = quick || !full;
        add("pin", "toggle", "Pinned to the bar", "keep", {"pin", a->id, ""}).on = std::find(cat->dock.begin(), cat->dock.end(), a->id) != cat->dock.end();
        add("details", "action", "Details", "info", {"details", a->id, ""});
        return out;
    }

    // A window's, a pin's or the home button's: DockMenu::drawPane and click.
    ui::DockMenuConfig cfg;
    cfg.windows = dockWindows(), cfg.catalog = cat, cfg.browserTabs = browserTabs_;
    ui::DockMenu menu;
    menu.setTarget(barMenuKind_, barMenuId_);
    const ui::DockMenu::Info d = menu.info(cfg);
    if (d.gone) return out;
    about.name = d.name, about.subtitle = d.subtitle, about.icon = d.home || (d.app && !d.app->hasIcon) ? std::string() : d.iconKey, about.hung = d.hung;
    const std::string wid = d.win ? std::to_string(d.win->id) : std::string();
    if (d.win) {
        add("min", "window", d.win->minimized ? "Restore" : "Minimize", d.win->minimized ? "expand_content" : "minimize", {"dock", d.win->minimized ? "restore" : "minimize", wid});
        add("max", "window", d.win->maximized ? "Unmaximize" : "Maximize", d.win->maximized ? "filter_none" : "crop_square", {"dock", "maximize", wid}).enabled = !d.win->minimized;
        bool ownNew = false;
        if (d.app)
            for (const svc::AppAction &x : d.app->actions) {
                std::string n = x.name;
                std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                ownNew |= n.find("new window") != std::string::npos;
            }
        if (d.app && !ownNew) add("new", "window", "New", "open_in_new", {"dock", "new", d.app->id});
        if (d.win->container) add("float", "window", d.win->container == 2 ? "Unfloat" : "Float", d.win->container == 2 ? "pip_exit" : "picture_in_picture_alt", {"dock", "float", wid});
        add("close", "window", d.hung ? "Ask to close" : "Close", "close", {"dock", "close", wid});
    } else if (d.home) {
        add("widgets", "toggle", "Show widgets", "widgets", {"dock", "widgets", !cat || cat->showWidgets ? "off" : "on"}).on = !cat || cat->showWidgets;
    } else {
        add("open", "action", "Open", "open_in_new", {"dock", "launchpin", barMenuId_});
    }
    if (d.app && !d.hung)
        for (const svc::AppAction &x : d.app->actions) add("act " + x.id, "action", x.name, "subdirectory_arrow_right", {"action", d.app->id, x.id});
    if (d.isBrowser && !d.tabs.empty() && d.win && !d.hung) {
        BarMenuItem &t = add("tabs", "action", "Open tabs", "tab");
        t.submenu = true;
        const std::string parent = t.id;
        add("newtab", "action", "New tab", "add", {"dock", "new_tab", std::to_string(d.tabs.front().windowId) + " " + wid}).parent = parent;
        for (const auto &x : d.tabs) {
            BarMenuItem &i = add("tab " + std::to_string(x.id) + " " + std::to_string(x.windowId), "action", x.title.empty() ? x.url : x.title, "tab", {"dock", "activate_tab", std::to_string(x.id) + " " + std::to_string(x.windowId) + " " + wid});
            i.parent = parent, i.on = x.active;
        }
    }
    if (d.app) {
        line("s1");
        add("pinned", "toggle", "Pinned to the bar", "keep", {"dock", "pinned", d.app->id + (d.pinned ? " off" : " on")}).on = d.pinned;
        if (d.pinned) add("place", "toggle", "Always use a new workspace", "add_to_queue", {"dock", "placement", d.app->id + (d.placement.empty() ? " new" : " none")}).on = !d.placement.empty();
        if (d.pinned && !d.placement.empty()) add("off", "toggle", "Open off screen", "visibility_off", {"dock", "placement", d.app->id + (d.placement == "offscreen" ? " new" : " offscreen")}).on = d.placement == "offscreen";
    }
    if (d.win && d.win->capture) add("capture", "toggle", "Hide from screen capture", "screen_share", {"dock", "capturehide", wid + (d.win->capture == 2 ? " off" : " on")}).on = d.win->capture == 2;
    if (!d.home) line("s2");
    if (d.app) add("details", "action", "Details", "info", {"details", d.app->id, ""});
    if (d.win) add("force", "action", "Force stop", "dangerous", {"dock", "forcequit", wid}).confirm = true;
    while (!out.empty() && out.back().kind == "separator") out.pop_back();
    return out;
}

// Before a program is stopped from a plugin's menu: our own card, whatever the plugin's item looked like
// (docs/plugins.md "Actions"). The one card at a time.
void Interface::barMenuAsk(uint64_t window, const std::string &name) {
    if (!overlay_) return;
    if (barAsk_.card) overlay_->close(barAsk_.card);
    barAsk_ = {}, barAsk_.window = window, barAskName_ = name;
    ui::NoticeSpec spec;
    spec.icon = "dangerous";
    spec.title = "Stop " + (name.empty() ? std::string("this app") : name) + "?";
    spec.body = "It ends at once: anything unsaved in it is lost.";
    spec.buttons = {{"cancel", "Cancel"}, {"force", "Force stop"}};
    spec.destructive = true;
    barAsk_.content = std::make_shared<ui::NoticeContent>(std::move(spec), [this](const std::string &action) {
        const HungCard was = std::exchange(barAsk_, {});
        if (overlay_ && was.card) overlay_->close(was.card);
        host.info("force stop of " + barAskName_ + (action == "force" ? ": yes" : ": no"));
        if (action == "force" && world.windows.count(was.window)) shellAct({"dock", "forcequit", std::to_string(was.window)});
    });
    barAsk_.card = overlay_->show(barAsk_.content.get(), ui::Backdrop::Translucent, 0.4f, 60);
}

// The menu's item `target` was picked. A switch stays up to show its new state; anything else is the end of it.
void Interface::barMenuPick(const std::string &target) {
    BarMenuAbout about;
    const auto items = barMenuItems(about);
    const auto it = std::find_if(items.begin(), items.end(), [&](const BarMenuItem &i) { return i.id == target; });
    if (it == items.end() || !it->enabled || it->kind == "separator") return;
#ifdef MYSHELL_HAVE_SDBUS
    if (barMenuKind_ == "tray") {
        if (it->submenu || !trayMenuBus_) return;
        trayMenuBus_->activate(it->tray);
        if (ext_) ext_->closePopout();
        return;
    }
#endif
    if (it->act.size() < 3) return;
    const ui::ShellAction a{it->act[0], it->act[1], it->act[2]};
    const bool stays = it->kind == "toggle";
    const uint64_t ends = it->confirm ? std::strtoull(it->act[2].c_str(), nullptr, 10) : 0;
    if (!stays && ext_) ext_->closePopout();
    if (ends) return barMenuAsk(ends, about.name);
    shellAct(a);
    if (stays) skiaBarSync();
}

void Interface::barMenuOpened(const std::string &target) {
#ifdef MYSHELL_HAVE_SDBUS
    if (barMenuKind_ != "tray" || !trayMenuBus_) return;
    BarMenuAbout about;
    for (const BarMenuItem &i : barMenuItems(about))
        if (i.id == target && i.submenu) trayMenuBus_->aboutToShow(i.tray), trayMenuBus_->opened(i.tray);
#else
    (void)target;
#endif
}

// From skiaBarSync: `open` is the plugin's popout that is up ("" none).
void Interface::barMenuSync(const std::string &open) {
    if (barMenuKind_.empty() || !barMenuWaits_.empty()) return;
    const bool own = open.rfind("menu", 0) == 0;
    if (!own && !(open == "launcher" && barMenuKind_ == "app")) return barMenuTarget("", "");
    BarMenuAbout about;
    const auto items = barMenuItems(about);
    if (items.empty() && own) {  // its window closed, its icon went
        barMenuTarget("", "");
        if (ext_) ext_->closePopout();
        return;
    }
    std::string seen = about.name + "\n" + about.subtitle + "\n" + about.icon + (about.hung ? "\n!" : "\n");
    for (const BarMenuItem &i : items) seen += i.id + i.label + i.glyph + i.shortcut + char('0' + i.enabled + 2 * i.on + 4 * i.submenu) + "\n";
    if (seen == barMenuSeen_) return;
    const bool first = barMenuSeen_.empty();
    barMenuSeen_ = std::move(seen);
    if (first || !ext_) return;
    if (own) ext_->menuShape(skiaBar_, shapeOf(items));  // a pin's switch has more under it once on
    ext_->systemChanged({"menu"});
}

// Whether the bar in force draws the system's popout `kind` itself.
bool Interface::barPluginDraws(const std::string &kind) const { return ext_ && skiaBar_ && ext_->drawsPopout(skiaBar_, kind); }

// ---- a window's flight drawn by the bar (WIT window-motion; roles/window_motion.cpp) ----

// Its picture handed over, the window hidden until it lands. 0: the host's own flights.
ms_handle Interface::barFlight(const Window &w, const ms_rect &box, const MinTile &t, bool minimizing) {
    if (!ext_ || !skiaBar_ || w.output || decorated(w) || w.fullscreen() || cameraZoom_ < 0.999f || box.w <= 0 || box.h <= 0 || t.rect.w <= 0) return 0;
    if (settings_.barShrink || !ext_->flightMs(skiaBar_, minimizing)) return 0;
    ext::WindowFlight f;
    f.window = w.id;
    f.surface = w.surface;
    f.appId = rideRoot(w).appId;
    f.iconOf = rideRoot(w).id;
    f.minimizing = minimizing;
    f.box = box, f.tile = t.rect;
    f.radius = w.maximized() ? 0.f : windowRadius();
    f.tileRadius = float(t.radius), f.iconPx = float(std::min({t.iconPx, t.rect.w, t.rect.h}));  // (a pill with a title is wider than its icon)
    uint32_t material;
    motionBody(w, material, f.body, true);
    f.translucent = windowGlass(w, &f.opacity) != MS_MATERIAL_NONE;
    f.glass = f.translucent ? MS_MATERIAL_LIVE : MS_MATERIAL_NONE;
    f.z = carriedZ(), f.order = heights_.zFor(2.f) + 0.01f;
    return ext_->flightOpen(skiaBar_, f);
}
uint32_t Interface::barFlightMs(bool minimizing) const { return ext_ && skiaBar_ ? ext_->flightMs(skiaBar_, minimizing) : 0; }
bool Interface::barFlightStep(ms_handle flight, float t) { return ext_ && skiaBar_ && ext_->flightStep(skiaBar_, flight, t); }
void Interface::barFlightAim(ms_handle flight, const ms_rect &box, const ms_rect &tile) {
    if (ext_ && skiaBar_) ext_->flightAim(skiaBar_, flight, box, tile);
}
void Interface::barFlightClose(ms_handle flight) {
    if (flight && ext_ && skiaBar_) ext_->flightClose(skiaBar_, flight);
}

// Opens it out of the bar's button `key`. `pressed`: by a click there. False: the built-in one is to open.
bool Interface::barPluginOpen(const std::string &kind, const std::string &tab, const std::string &key, bool pressed) {
    if (!barPluginDraws(kind)) return false;
    broadcast("EVENT:SHELL_OPEN close panels");
    skiaBar_->closeMenu();
    if (skiaStart_) skiaStart_->close();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    if (skiaControl_) skiaControl_->close();
    barCardsClose();
    if (skiaPalette_) skiaPalette_->close();
    if (skiaTrayMenu_) skiaTrayMenu_->close();
    ui::hero::Launch from;
    ms_rect r{};
    if (skiaBar_->targetRect(key, r)) from.origin = r, from.hasOrigin = true, from.originRadius = skiaBar_->targetRadius(key);
    if (from.hasOrigin && kind == "media")  // the song and its buttons beside it (`mediaButtons`) are one thing
        for (const char *k : {"previous", "play", "next"})
            if (ms_rect b{}; skiaBar_->targetRect(k, b) && b.w > 0 && b.y == r.y) {
                const int x1 = std::max(from.origin.x + from.origin.w, b.x + b.w);
                from.origin.x = std::min(from.origin.x, b.x), from.origin.w = x1 - from.origin.x;
            }
    if (kind == "control" && brightness_) brightness_->refresh();
    ext::MenuShape shape;
    if (kind == "menu") {
        BarMenuAbout about;
        shape = shapeOf(barMenuItems(about));
    }
    ext_->openPopout(skiaBar_, kind, tab, from, pressed, shape);
    barMenuWaits_.clear();
    skiaBarSync();
    return true;
}

// A right click on an app of the bar (`kind`, `id` as DockMenu::setTarget's), or a tray icon's menu.
bool Interface::barPluginMenu(const std::string &kind, const std::string &id, const std::string &key) {
    if (!barPluginDraws("menu")) return false;
    barMenuWaits_ = key;
    barMenuTarget(kind, id);
    if (kind != "tray") return barPluginOpen("menu", sysId(kind + " " + id), key, true);
#ifdef MYSHELL_HAVE_SDBUS
    const auto it = std::find_if(sniItems_.begin(), sniItems_.end(), [&](const svc::SniItem &s) { return s.key == id; });
    if (it == sniItems_.end() || !trayMenuBus_) {
        barMenuWaits_.clear();
        return false;
    }
    trayMenuBus_->target(it->service, it->menuPath);  // opened once its items are here (trayMenuBusReady)
    trayMenuBus_->aboutToShow(0);
#endif
    return true;
}

// The tray icon's items came, or changed.
void Interface::barMenuTree(const svc::MenuTree &tree) {
    if (barMenuKind_ != "tray") return;
    barMenuTree_ = tree;
    if (barMenuWaits_.empty()) return skiaBarSync();
    if (tree.menus.empty()) return;
#ifdef MYSHELL_HAVE_SDBUS
    if (trayMenuBus_) trayMenuBus_->opened(0);
#endif
    const std::string key = barMenuWaits_;
    barPluginOpen("menu", sysId("tray " + barMenuId_), key, true);
}

}  // namespace stillwater::iface
