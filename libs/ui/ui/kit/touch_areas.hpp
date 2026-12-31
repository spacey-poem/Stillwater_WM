#pragma once
// Where a finger drags at once in one of our windows (protocols/stillwater-touch-v1.xml): sliders, scrollbars, title bars.
// Header only, so the kit needs no Wayland: each app has the protocol generated beside its others.

#include "stillwater-touch-v1-client-protocol.h"
#include "ui/kit/ui.hpp"

#include <cstring>
#include <vector>

namespace stillwater::ui::kit {

class TouchAreas {
public:
    // One of the registry's globals; true if it was this one.
    static bool bind(stillwater_touch_v1 *&global, wl_registry *r, uint32_t name, const char *iface) {
        if (std::strcmp(iface, stillwater_touch_v1_interface.name) != 0 || global) return false;
        global = static_cast<stillwater_touch_v1 *>(wl_registry_bind(r, name, &stillwater_touch_v1_interface, 1));
        return true;
    }

    // After each ui.end(). `areas`: ui.touchAreas().
    void update(stillwater_touch_v1 *global, wl_compositor *compositor, wl_surface *surface, std::vector<Ui::TouchArea> areas) {
        if (!global || areas == said_) return;
        said_ = std::move(areas);
        if (!on_) on_ = stillwater_touch_v1_get_surface(global, surface);
        wl_region *any = wl_compositor_create_region(compositor), *side = wl_compositor_create_region(compositor);
        for (const auto &a : said_) {
            if (a.kind == Ui::TouchArea::Any) wl_region_add(any, a.x, a.y, a.w, a.h);
            else wl_region_subtract(any, a.x, a.y, a.w, a.h);
            if (a.kind == Ui::TouchArea::Sideways) wl_region_add(side, a.x, a.y, a.w, a.h);
            else wl_region_subtract(side, a.x, a.y, a.w, a.h);
        }
        stillwater_touch_surface_v1_set_drag_regions(on_, any, side);
        wl_region_destroy(any);
        wl_region_destroy(side);
    }

    // Before the surface goes.
    void end() {
        if (on_) stillwater_touch_surface_v1_destroy(on_);
        on_ = nullptr;
        said_.clear();
    }

private:
    stillwater_touch_surface_v1 *on_ = nullptr;
    std::vector<Ui::TouchArea> said_;
};

}  // namespace stillwater::ui::kit
