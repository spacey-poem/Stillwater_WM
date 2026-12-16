// The rim bake-off's compositor side (`msg plugin rimbench N [live|desktop]
// [rim|norim] [popout]`, `msg plugin rimbench off`; popout: at the set
// popout height instead of 3.5): N toast-sized glass cards
// (360x72, radius 16, shadow) drifting over the screen every frame, so the
// core's edge strips rebuild every frame, the way tools/settings' Skia rims
// (SETTINGS_RIM_BENCH) do in the client. Read the cost with
// `myshell-core msg stats --reset`, wait, `myshell-core msg stats`.

#include "interface.hpp"

#include <cmath>
#include <sstream>

namespace stillwater::iface {

std::string Interface::rimBenchMsg(std::string_view args) {
    for (ms_handle n : rimBench_.nodes) host.nodeDestroy(n);
    rimBench_.nodes.clear();
    if (rimBench_.timer) host.timerCancel(rimBench_.timer);
    rimBench_.timer = 0;
    std::istringstream in{std::string(args)};
    std::string first;
    in >> first;
    if (first.empty() || first == "off") return "rimbench off";
    const int n = std::max(1, std::min(32, std::atoi(first.c_str())));
    rimBench_.material = MS_MATERIAL_LIVE;
    rimBench_.rim = true;
    rimBench_.popout = false;
    rimBench_.still = false;
    for (std::string w; in >> w;) {
        if (w == "desktop") rimBench_.material = MS_MATERIAL_DESKTOP;
        else if (w == "live") rimBench_.material = MS_MATERIAL_LIVE;
        else if (w == "norim") rimBench_.rim = false;
        else if (w == "rim") rimBench_.rim = true;
        else if (w == "popout") rimBench_.popout = true;
        else if (w == "still") rimBench_.still = true;
        else return "usage: rimbench N [live|desktop] [rim|norim] [popout] [still] | off";
    }
    for (int i = 0; i < n; ++i) {
        const ms_handle node = host.nodeCreate(MS_NODE_RECT);
        if (!node) return "rimbench: no node_create in this core";
        host.nodeSet(node, Node()
                               .screen()
                               .z((rimBench_.popout ? heights_.zFor(2.f) : 3.5f) + 0.01f * float(i))
                               .radius(16.f)
                               .color(1.f, 1.f, 1.f, 0.10f)
                               .material(rimBench_.material)
                               .rim(rimBench_.rim)
                               .shadow(true)
                               .instant());
        rimBench_.nodes.push_back(node);
    }
    rimBench_.frame = 0;
    if (rimBench_.still) {
        // A bar's worth of glass along the top, still: what moves is under it.
        const float W = float(std::max(world.output.rect.w, 400));
        for (int i = 0; i < n; ++i)
            host.nodeSet(rimBench_.nodes[size_t(i)], Node().rect(int32_t(8.f + float(i) * (W - 16.f) / float(n)), 8, int32_t((W - 16.f) / float(n)) - 8, 40).instant());
    } else {
        rimBench_.timer = host.timerStart(16, true);
        rimBenchTimer(rimBench_.timer);
    }
    std::ostringstream s;
    s << "rimbench " << n << (rimBench_.material == MS_MATERIAL_LIVE ? " live" : " desktop") << (rimBench_.rim ? " rim" : " norim") << (rimBench_.popout ? " popout" : "") << (rimBench_.still ? " still" : "");
    return s.str();
}

bool Interface::rimBenchTimer(ms_handle t) {
    if (!t || t != rimBench_.timer) return false;
    const ms_rect out = world.output.rect;
    const float W = float(std::max(out.w, 400)), H = float(std::max(out.h, 300));
    const float f = float(rimBench_.frame++);
    const int n = int(rimBench_.nodes.size());
    for (int i = 0; i < n; ++i) {
        // Each card on its own slow Lissajous path, kept on screen.
        const float ph = float(i) * 1.7f;
        const float x = (W - 360.f) * (0.5f + 0.5f * std::sin(f * 0.011f + ph));
        const float y = (H - 72.f) * (0.5f + 0.5f * std::sin(f * 0.017f + ph * 1.3f));
        host.nodeSet(rimBench_.nodes[size_t(i)], Node().rect(int32_t(x), int32_t(y), 360, 72).instant());
    }
    return true;
}

}  // namespace stillwater::iface
