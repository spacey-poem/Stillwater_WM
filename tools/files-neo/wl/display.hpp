#pragma once
#include <wayland-client.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "xdg-shell-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "pointer-gestures-unstable-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "ui/kit/touch_areas.hpp"
#include "xdg-foreign-unstable-v2-client-protocol.h"
namespace files::wl {
class Display {
public:
    // parent: the asking app's xdg-foreign (v2) handle (a picker), set before the window's first
    // commit: the compositor knows from the start it is that window's dialog and opens it over it.
    explicit Display(const std::string &parent = {}); ~Display();
    Display(const Display &) = delete;
    wl_display *display = nullptr;
    wl_compositor *compositor = nullptr;
    wl_seat *seat = nullptr;
    uint32_t seatCaps = 0;                      // what the seat has, as last said: it may be said before there is an Input
    std::function<void(uint32_t)> seatChanged;  // Input's
    wl_shm *shm = nullptr;
    wl_data_device_manager *dataManager = nullptr;
    wl_surface *surface = nullptr;
    xdg_toplevel *toplevel = nullptr;
    wp_cursor_shape_manager_v1 *cursors = nullptr;
    zwp_text_input_manager_v3 *texts = nullptr;
    zwp_pointer_gestures_v1 *gestures = nullptr;
    int width = 960, height = 640;
    int outputWidth = 0;  // logical width of the active output (0 until known)
    float scale = 1;
    bool running = true, configured = false, maximized = false, activated = false, fullscreen = false, ready = true, blur = false;
    std::function<void()> changed;
    void frame();
    void geometry(bool sidebarGlass, int sidebarWidth, bool titlebarGlass, int titlebarHeight);
    void move(uint32_t serial);
    void resize(uint32_t serial, uint32_t edges);
    void maximize();
    // Where a finger drags at once: after each ui.end().
    void touch(const stillwater::ui::kit::Ui &ui) { if (touch_) touchAreas_.update(touch_, compositor, surface, ui.touchAreas()); }
    void fullscreenToggle();
    void inhibitIdle(bool on);
    void setTitle(const std::string &title);
    // Above another client's window, by its xdg-foreign (v2) handle: a file picker over the app
    // that asked for it. false when the compositor has no xdg-foreign.
    bool setParent(const std::string &handle);
private:
    zxdg_importer_v2 *importer_ = nullptr;
    zxdg_imported_v2 *imported_ = nullptr;
    wl_registry *registry_ = nullptr;
    xdg_wm_base *wm_ = nullptr;
    xdg_surface *xdg_ = nullptr;
    wp_viewporter *viewporter_ = nullptr;
    wp_viewport *viewport_ = nullptr;
    wp_fractional_scale_manager_v1 *scales_ = nullptr;
    wp_fractional_scale_v1 *fractional_ = nullptr;
    zxdg_decoration_manager_v1 *decorations_ = nullptr;
    zxdg_toplevel_decoration_v1 *decoration_ = nullptr;
    ext_background_effect_manager_v1 *effects_ = nullptr;
    stillwater_touch_v1 *touch_ = nullptr;
    stillwater::ui::kit::TouchAreas touchAreas_;
    ext_background_effect_surface_v1 *effect_ = nullptr;
    zwp_idle_inhibit_manager_v1 *idleInhibitManager_ = nullptr;
    zwp_idle_inhibitor_v1 *idleInhibitor_ = nullptr;
    wl_callback *frame_ = nullptr;
    struct Output {
        Display *disp = nullptr;
        wl_output *proxy = nullptr;
        uint32_t name = 0;
        int32_t modeW = 0;
        int32_t scale = 1;
    };
    std::vector<Output *> outputs_;
    wl_output *activeOutput_ = nullptr;
    void refreshOutputWidth();
};
}  // namespace files::wl
