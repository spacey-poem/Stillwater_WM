// Rules for the shell's layer surfaces, as item properties:
//  - the shell's pictures of the desktop (DesktopBackdropWindow.qml and its
//    fade and rim variants) exist for their buffers only: never shown,
//    never hit (the core makes its own desktop picture today);
//  - SET_LAYER_HITBOX <ns> 0: the surface stays shown but the pointer goes
//    through it (an OSD, the switcher while closed).

#include "interface.hpp"

namespace stillwater::iface {

namespace {
bool isPictureOnly(const std::string &ns) {
    return ns == "myshell-desktop-backdrop" || ns == "myshell-desktop-backdrop-fade" || ns == "myshell-desktop-backdrop-rim";
}
}  // namespace

void Interface::applyLayerRules(const LayerSurface &l) {
    if (isPictureOnly(l.nameSpace)) {
        host.item(l.surface, Item().opacity(0.f).passthrough(true).shadow(false).rim(false).material(MS_MATERIAL_NONE).instant());
        return;
    }
    if (hitboxOff_.count(l.nameSpace)) host.item(l.surface, Item().passthrough(true));
    applyGlass(l);
}

void Interface::setHitbox(const std::string &ns, bool enabled) {
    if (enabled) hitboxOff_.erase(ns);
    else hitboxOff_.insert(ns);
    if (isPictureOnly(ns)) return;
    for (auto &[h, l] : world.layers) {
        if (l.nameSpace != ns) continue;
        if (enabled) host.item(h, Item().reset(MS_ITEM_INPUT));
        else host.item(h, Item().passthrough(true));
    }
}

}  // namespace stillwater::iface
