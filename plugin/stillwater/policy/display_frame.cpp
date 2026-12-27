// The display frame: the screen's bezel as a body in the height model. Four
// CASTER nodes just outside the output's edges, in screen space: nothing
// drawn, never hit, only their shadow falling in over the screen. They rest
// at the chrome's height (the dock, the islands, the top bar: Theme's
// heightChrome) and sink to the window height while a maximized or
// fullscreen window covers the screen (a shadow never falls on a body at
// its caster's height, so the frame's goes); the overview lifts them again.

#include "interface.hpp"

namespace stillwater::iface {

namespace {
constexpr float kChromeLevel = 1.25f;  // Theme.heightChrome
constexpr int kThick = 64;             // past any shadow's offset: the outer edge never shows
// Clear of the screen's edge: at a fractional scale the core rounds a
// shadow's area to physical px (position and size apart), so its cut-out
// under the caster can land a pixel inside it and leave the edge row unshaded.
constexpr int kGap = 2;
}  // namespace

bool Interface::screenCovered() const {
    if (viewAimedOut()) return false;
    for (auto &[id, w] : world.windows) {
        if (!w.mapped() || w.minimized() || w.output || !(w.maximized() || w.fullscreen())) continue;
        if (w.workspace == world.workspaces.active || (w.fullscreen() && pipMatches(w))) return true;
    }
    return false;
}

void Interface::displayFrame() {
    const int W = world.output.rect.w, H = world.output.rect.h;
    if (W <= 0 || H <= 0) return;
    if (!frame_[0])
        for (ms_handle &n : frame_) {
            n = host.nodeCreate(MS_NODE_CASTER);
            host.nodeSet(n, Node().screen().radius(0.f).shadow(true).rim(false).material(MS_MATERIAL_NONE).instant());
        }
    if (W != frameW_ || H != frameH_) {  // a new size lands at once
        frameW_ = W;
        frameH_ = H;
        // Top and bottom take the corners, the sides fill between: no overlap.
        const int o = kThick + kGap;
        const ms_rect r[4] = {{-o, -o, W + 2 * o, kThick},
                              {-o, H + kGap, W + 2 * o, kThick},
                              {-o, -kGap, kThick, H + 2 * kGap},
                              {W + kGap, -kGap, kThick, H + 2 * kGap}};
        for (int i = 0; i < 4; ++i) host.nodeSet(frame_[i], Node().rect(r[i].x, r[i].y, r[i].w, r[i].h).instant());
    }
    // The height springs (a maximize, a workspace change).
    const float z = screenCovered() ? restZ(Window{}) : heights_.zFor(kChromeLevel);
    for (ms_handle n : frame_) host.nodeSet(n, Node().z(z).curve(MS_CURVE_WINDOW_MORPH));
}

void Interface::displayFrameUnload() {
    for (ms_handle &n : frame_) {
        if (n) host.nodeDestroy(n);
        n = 0;
    }
}

}  // namespace stillwater::iface
