// org_kde_kwin_appmenu (protocols/kde-appmenu.xml, the original's
// appmenu_protocol.cpp): Qt/KDE apps tell where their menus live on D-Bus
// (service, object path) for a surface; the shell's menu bar shows the
// focused window's (EVENT:APP_MENU <service> <path> <x11 id> <window id>,
// "-" for none). Not yet: a dialog falling back to its parent's menu
// (the plugin doesn't know window parents), X11 windows' ids.

#include "interface.hpp"

namespace stillwater::iface {

namespace {
enum : uint32_t { kManagerCreate = 0, kManagerRelease };
enum : uint32_t { kSetAddress = 0, kMenuRelease };
}  // namespace

void Interface::appMenuRequest(ms_handle obj, uint32_t opcode, const Args &a) {
    const std::string &iface = objects_[obj];
    if (iface == "org_kde_kwin_appmenu_manager") {
        if (opcode != kManagerCreate) return;
        const ms_handle menu = a.obj(0), surface = a.obj(1);
        appMenus_[menu] = AppMenu{surface, "", ""};
        host.setTag(menu, std::to_string(surface));
        return;
    }
    if (opcode != kSetAddress) return;
    auto it = appMenus_.find(obj);
    if (it == appMenus_.end()) return;
    it->second.service = std::string(a.s(0));
    it->second.path = std::string(a.s(1));
    refreshAppMenu();
}

void Interface::appMenuGone(ms_handle obj) {
    if (appMenus_.erase(obj)) refreshAppMenu();
}

std::string Interface::appMenuEvent() const {
    std::string service = "-", path = "-";
    const Window *f = world.focused();
    if (f)
        for (auto &[obj, m] : appMenus_)
            if (m.surface == f->surface && !m.service.empty()) {
                service = m.service;
                path = m.path.empty() ? "-" : m.path;
            }
    return "EVENT:APP_MENU " + service + " " + path + " 0 " + (f ? std::to_string(f->id) : "0");
}

// Told only when it changes.
void Interface::refreshAppMenu() {
    std::string e = appMenuEvent();
    if (e == sentAppMenu_) return;
    sentAppMenu_ = e;
    broadcast(e);
    menuBusTarget();  // the Skia menu pill reads it itself
    skiaBarSync();
}

}  // namespace stillwater::iface
