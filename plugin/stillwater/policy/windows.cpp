// How app windows look, from the shell's settings (protocols/settings.cpp):
//  - corners: the theme's window radius (set_window_frame), square when
//    maximized or fullscreen, with no rim (ring, reflection, bloom) then;
//  - height: the window height (set_shadow_heights) once the shell has
//    said it, a dialog or other floating window a step above;
//  - glass: shell app windows (Settings, X-MyShell-App entries) always
//    while window blur is on; the Glass windows rules by app id (the content's
//    opacity), or the app's own ext-background-effect request unless its
//    rule opts out (the original's whole-window request = the rule path).
//    Each the same glass (glassFor): the blurred desktop picture behind a
//    tiled window, live blur behind a floating one, and zoomed out
//    (the overview, a carried window's view) the desktop picture for every
//    one, as the original's overviewGlassFor. Until the shell sends rules,
//    the core's default glass;
//  - the edge cover (set_window_rule_edge): a ring of the frame's colour
//    over the inner N px of the app's content (Chrome's top hairline), a
//    DIM node with one rounded hole; not while maximized, fullscreen or in
//    the overview.

#include "interface.hpp"
#include "util/app_entry.hpp"

#include <algorithm>
#include <cctype>

namespace stillwater::iface {

namespace {
// A floating window over the tiled ones (the plan's "1.0 + small step").
constexpr float kFloatingStep = 0.1f;
constexpr float kSoloStep = 0.15f;  // on its way to or from its own workspace: over every window, under the bars
}  // namespace

// The original's Server::isShellAppWindow(): Settings (the shell's app id,
// titled "Settings"), and any app whose desktop entry says X-MyShell-App
// (app_entry.cpp); a player's video and its overlay are the picture, not an
// app window.
bool Interface::shellAppWindow(const Window &w) const {
    std::string a = w.appId;
    std::transform(a.begin(), a.end(), a.begin(), [](unsigned char c) { return std::tolower(c); });
    if (a.find("telemetry") != std::string::npos) return w.title == "Settings";
    if (pips_.count(w.id) || pipVideoFor(w)) return false;
    return app_entry::wantsShellGlass(w.appId);
}

// The glass behind a window that has some: live behind a floating one,
// else (tiled, or anything zoomed out) the blurred desktop picture.
// The height a window rests at: the shell's window height (floating a step
// up), else the core's own for a window.
float Interface::restZ(const Window &w) const {
    if (soloFlights_.count(w.id)) return heights_.window + kSoloStep;
    if (const auto s = stackZ_.find(w.id); s != stackZ_.end()) return s->second;  // lying over others (roles/floating.cpp)
    if (!look_.heightsSet) return heights_.zFor(1.f);
    return heights_.window + (w.floating() ? kFloatingStep : 0.f);
}

uint32_t Interface::glassFor(const Window &w) const {
    const uint32_t tws = tiledWorkspaceOf(w.id);
    if (stackZ_.count(w.id) || (freeMode() && floatsOn(tws != kNoWorkspace ? tws : w.workspace) && !viewAimedOut()))
        return MS_MATERIAL_STACK;  // the windows below it show through
    return w.floating() && !viewAimedOut() ? MS_MATERIAL_LIVE : MS_MATERIAL_DESKTOP;
}

// The glass a window has (MS_MATERIAL_NONE: none), and its content
// opacity: a shell app's, its rule's, or its own background-effect request.
uint32_t Interface::windowGlass(const Window &w, float *opacity) const {
    if (opacity) *opacity = 1.f;
    if (!look_.blurWindows) return MS_MATERIAL_NONE;
    const uint32_t glass = glassFor(w);
    auto rule = rules_.find(w.appId);
    const bool appAsks = blurCurrent_.count(w.surface) && (rule == rules_.end() || rule->second.appBlur);
    // A shell app draws its translucent shelf and box over the glass.
    if (shellAppWindow(w)) return glass;
    if (rule != rules_.end() && rule->second.blur) {
        if (opacity) *opacity = rule->second.opacity;
        return glass;
    }
    return appAsks ? glass : static_cast<uint32_t>(MS_MATERIAL_NONE);
}

void Interface::applyWindowLook(const Window &w) {
    Item it;
    // A player's controls window is square with its video: the video is
    // what goes fullscreen (the skin over it never does itself).
    const uint64_t video = pipVideoFor(w);
    auto v = video ? world.windows.find(video) : world.windows.end();
    const bool square = v != world.windows.end() ? v->second.fullscreen() : w.maximized() || w.fullscreen();
    // Square set outright: the core's own default squares only fullscreen.
    if (square) it.radius(0.f);
    else if (look_.windowRadius >= 0.f) it.radius(look_.windowRadius);
    else it.reset(MS_ITEM_RADIUS);

    // In motion (window_motion.cpp, a tile drag): flying ones carried over
    // the windows; the box filled as its card while it isn't the window.
    auto m = motions_.find(w.id);
    const bool dragged = drag_.win == w.id && drag_.phase != Drag::Idle && drag_.phase != Drag::Armed;
    const bool carried = dragged || (m != motions_.end() && (m->second.kind == WinMotion::Minimize || m->second.kind == WinMotion::Restore));
    const bool lowered = m != motions_.end() && m->second.lowered;
    // Growing back into its tile: its height and content are on their way (dragExpand, landLook).
    const bool landing = dragged && drag_.hero.heroing;
    if (landing) {}
    else if (carried && !lowered) host.item(w.surface, Item().z(carriedZ()).instant());
    else if (lowered || ((look_.heightsSet || stackZ_.count(w.id) || soloFlights_.count(w.id)) && !pips_.count(w.id))) it.z(restZ(w));

    float opacity = 1.f;
    const uint32_t glass = windowGlass(w, &opacity);
    if (ridesBarDrop(w.id)) {
        // Riding a drop out of the bar: the bar's material (its fill is the sheet's; hero::barFill).
        it.material(barDropGlass()).rim(true).contentOpacity(opacity);
    } else if (inMotion(w.id)) {
        uint32_t material;
        float fill[4];
        motionBody(w, material, fill);
        it.material(material).rim(true);
        if (!landing) it.contentOpacity(opacity);
    } else if (glass != MS_MATERIAL_NONE) {
        it.material(glass).rim(true).contentOpacity(opacity);
    } else if (rulesApplied_) {
        it.material(MS_MATERIAL_NONE).contentOpacity(1.f).reset(MS_ITEM_RIM);
    } else {
        it.reset(MS_ITEM_MATERIAL | MS_ITEM_CONTENT_OPACITY | MS_ITEM_RIM);
    }
    // The video carries the edge; a second ring over it would show round
    // its corners (and stay up over the video in fullscreen).
    if (video) it.rim(false);
    // Maximized or fullscreen at rest: the screen's edge, no ring,
    // reflection or bloom (a flight keeps its box's rim).
    if (square && !inMotion(w.id)) it.rim(false);
    host.item(w.surface, it);
    host.itemGlassBoxes(w.surface, glass != MS_MATERIAL_NONE ? appGlassBoxes(w) : std::vector<ms_rect>{});
    applyEdgeCover(w);
}

void Interface::applyEdgeCover(const Window &w) {
    auto rule = rules_.find(w.appId);
    const int inset = rule == rules_.end() ? 0 : rule->second.edgeInset;
    auto node = edgeCovers_.find(w.id);
    const bool show = inset > 0 && w.mapped() && !w.minimized() && !w.maximized() && !w.fullscreen() && !pips_.count(w.id) && !inMotion(w.id) && !soloFlights_.count(w.id) &&
                      !viewAimedOut();
    if (!show) {
        if (node != edgeCovers_.end()) {
            host.nodeDestroy(node->second);
            edgeCovers_.erase(node);
        }
        return;
    }
    if (node == edgeCovers_.end()) node = edgeCovers_.emplace(w.id, host.nodeCreate(MS_NODE_DIM)).first;
    const float *c = w.focused() ? look_.frameFocused : look_.frameUnfocused;
    const float r = look_.windowRadius >= 0 ? look_.windowRadius : 12.f;
    const ms_rect &b = w.rect;
    Node n;
    n.rect(b.x, b.y, b.w, b.h).radius(r).z(windowZ(w) + 0.002f)
        .color(c[0], c[1], c[2], c[3]).shadow(false).space(w.workspace);
    n.raw.set |= MS_NODE_SET_HOLES;
    n.raw.nholes = 1;
    n.raw.holes[0] = {b.x + inset, b.y + inset, std::max(1, b.w - 2 * inset), std::max(1, b.h - 2 * inset)};
    n.raw.hole_radius = std::max(0.f, r - inset);
    host.nodeSet(node->second, n);
}

void Interface::applyWindowLooks() {
    for (auto &[id, w] : world.windows) {
        applyWindowLook(w);
        applyDecoration(w);
    }
}

}  // namespace stillwater::iface
