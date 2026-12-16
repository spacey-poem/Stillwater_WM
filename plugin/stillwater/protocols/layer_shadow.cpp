// zmyshell_layer_shadow_manager_v1 (protocols/myshell-layer-shadow-v1.xml,
// the original's layer_shadow_protocol.cpp). The shell describes its layer
// surfaces' glass by namespace (Qt recreates wl_surfaces on hide; the
// namespace is stable): the rounded rect inside the buffer that casts the
// shadow and bounds the blur (a popout's box animating in a full-size
// buffer), whether it blurs what's behind, and its height. Each becomes
// item properties of every surface with that namespace.

#include "interface.hpp"

#include <algorithm>

namespace stillwater::iface {

namespace {
// Requests, in XML order.
enum : uint32_t { kDestroy = 0, kSetShape, kUnsetShape, kSetBlur, kSetRaiseProgress, kSetElevation };
}  // namespace

// shadow_model.hpp's zForLevel: level 1 at the window height, 2 at the
// popout height, and the same step again above.
float Heights::zFor(float level) const {
    const float wz = window > 0.f ? window : 0.f;
    if (level <= 1.f) return (level > 0.f ? level : 0.f) * wz;
    const float step = (popout > wz ? popout : wz) - wz;
    if (level <= 2.f) return wz + (level - 1.f) * step;
    return wz + step + (level - 2.f) * step;
}

void Interface::layerShadowRequest(ms_handle, uint32_t opcode, const Args &a) {
    if (opcode == kDestroy || opcode > kSetElevation) return;
    std::string ns(a.s(0));
    if (opcode == kUnsetShape) {
        glass_[ns].hasShape = false;
        applyGlass(ns);
        return;
    }
    LayerGlass &g = glass_[ns];
    switch (opcode) {
    case kSetShape:  // namespace, x, y, w, h, radius, alpha
        g.hasShape = true;
        g.shape = {a.i(1), a.i(2), a.i(3), a.i(4)};
        g.radius = a.u(5);
        g.alpha = a.u(6);
        break;
    case kSetBlur:
        g.blur = a.u(1) != 0;
        break;
    case kSetRaiseProgress:  // v3: 0..1000 = chrome (1) to popout (2)
        g.level = 1.0f + a.u(1) / 1000.0f;
        break;
    case kSetElevation:
        g.level = a.u(1) / 1000.0f;
        break;
    default:
        return;
    }
    applyGlass(ns);
}

void Interface::applyGlass(const std::string &ns) {
    if (offScreenGlass_) return;  // kept for an account not on screen
    for (auto &[h, l] : world.layers)
        if (l.nameSpace == ns) applyGlass(l);
    // The Skia bar leaves the Qt bar's status and quick segments showing.
    if (ns.rfind("myshell-topbar-", 0) == 0) skiaBarSync();
}

// A surface without a declared shape keeps the core's fallback look; one
// with a shape casts its shadow from the shape, blurs behind it if asked
// (live above the windows, the cached desktop picture at rest) and gets the
// glass rim with the blur.
void Interface::applyGlass(const LayerSurface &l) {
    auto it = glass_.find(l.nameSpace);
    if (it == glass_.end()) return;
    const LayerGlass &g = it->second;
    if (!g.hasShape) {
        host.item(l.surface, Item().reset(MS_ITEM_Z | MS_ITEM_ORDER | MS_ITEM_MATERIAL | MS_ITEM_RIM | MS_ITEM_SHADOW | MS_ITEM_RADIUS));
        host.itemShape(l.surface, nullptr, 0.f, 1.f);
        return;
    }
    const float level = g.level >= 0.f ? g.level : (l.layer == MS_LAYER_OVERLAY ? 2.0f : 1.0f);
    // Above the windows (popouts, overlays) what's behind is a window as
    // often as not: live blur. At rest beside them (the islands, the
    // dock), the cached desktop picture is what's behind.
    const bool overWindows = l.layer == MS_LAYER_OVERLAY || level > 1.25f;
    const uint32_t material = !g.blur ? MS_MATERIAL_NONE : overWindows ? MS_MATERIAL_LIVE : MS_MATERIAL_DESKTOP;
    Item item = Item().z(heights_.zFor(level)).shadow(g.alpha > 0).material(material).curve(MS_CURVE_INSTANT);
    // The compact bar shadows at a popout's height, as the sheets hanging
    // from it (one shade, one shadow), but stays in the chrome slot: window
    // flights (1.4) pass over it, not under. Small steps between its parts
    // (the strip a hair under the segments) are kept.
    if (compactTopBar() && l.nameSpace.rfind("myshell-topbar", 0) == 0 && level > 1.25f)
        item.order(heights_.zFor(std::min(1.25f + (level - 2.0f), 1.25f)));
    else
        item.reset(MS_ITEM_ORDER);
    // At rest an island (sidebar, top bar, menu bar, dock) draws its own
    // glass and edge (QML): it still blooms, as the original's edge layers
    // did with dock glass on — the bloom alone, no ring over its edge.
    // As the original's updateLayerEdge: only an overlay surface that casts
    // a shadow (the compact top bar's islands cast none at rest, and its
    // strip is a top-layer surface: no bloom in compact).
    const std::string &ns = l.nameSpace;
    // The compact top bar is opaque on myshell-core (its drops hang from it
    // as one material): no bloom; its level shadow is its edge.
    const bool island = (ns == "myshell-floatingdock" || ns.rfind("myshell-sidebar", 0) == 0 ||
                         (ns.rfind("myshell-topbar", 0) == 0 && !compactTopBar())) &&
                        l.layer == MS_LAYER_OVERLAY && g.alpha > 0;
    if (g.blur) item.rim(true);
    else if (island && look_.blurDock && level <= 1.25f) item.rimBloom();  // at rest (islands are overlay surfaces: the level says)
    else item.rim(false);
    host.item(l.surface, item);
    host.itemShape(l.surface, &g.shape, static_cast<float>(g.radius), g.alpha / 255.0f);
    heroFollowShape(l, g.shape);
}

std::string Interface::layerGlassText(const std::string &ns) const {
    auto it = glass_.find(ns);
    if (it == glass_.end() || !it->second.hasShape) return "";
    const LayerGlass &g = it->second;
    return " glass " + std::to_string(g.shape.x) + "," + std::to_string(g.shape.y) + " " + std::to_string(g.shape.w) + "x" +
           std::to_string(g.shape.h) + " r " + std::to_string(g.radius) + " shadow " + std::to_string(g.alpha) + " level " +
           std::to_string(g.level) + (g.blur ? " blur" : "");
}

}  // namespace stillwater::iface
