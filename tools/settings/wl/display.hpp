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
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "ui/kit/touch_areas.hpp"
#include "myshell-settings-v1-client-protocol.h"
namespace settings::wl {
struct RulePush {
    std::string appId;
    bool blur = true;
    int opacity = 100;
    int edge = 0;
    bool appBlur = true;
};
class Display {
public:
    Display(); ~Display();
    Display(const Display &) = delete;
    wl_display *display = nullptr;
    wl_compositor *compositor = nullptr;
    wl_seat *seat = nullptr;
    uint32_t seatCaps = 0;                      // what the seat has, as last said: it may be said before there is an Input
    std::function<void(uint32_t)> seatChanged;  // Input's
    wl_surface *surface = nullptr;
    xdg_toplevel *toplevel = nullptr;
    wp_cursor_shape_manager_v1 *cursors = nullptr;
    zwp_text_input_manager_v3 *texts = nullptr;
    int width = 1000, height = 680;
    float scale = 1;
    bool running = true, configured = false, maximized = false, activated = false, ready = true, blur = false;
    std::function<void()> changed;
    void frame();
    void geometry(bool sidebarGlass, int sidebarWidth, bool titlebarGlass, int titlebarHeight);
    void move(uint32_t serial);
    void resize(uint32_t serial, uint32_t edges);
    void maximize();
    // Where a finger drags at once: after each ui.end().
    void touch(const stillwater::ui::kit::Ui &ui) { if (touch_) touchAreas_.update(touch_, compositor, surface, ui.touchAreas()); }
    // Raise and focus the window (xdg-activation): with `token` (another launch's), else a token of our own.
    void activate(const std::string &token);
    bool hasShellSettings() const { return settings_ != nullptr; }
    void pushWindowFrame(uint32_t borderPx, uint32_t radiusPx, uint32_t focusedArgb, uint32_t unfocusedArgb);
    void pushShadowHeights(uint32_t winPct, uint32_t popoutPct, uint32_t receiverPct, uint32_t ambientPct);
    void pushEdgeBloom(uint32_t strengthPct, uint32_t sizePx, uint32_t tailPct, uint32_t backPct, bool followShadows,
                       uint32_t reflectPct, bool allSides);
    void pushBlur(bool windows, bool popouts, bool dock, uint32_t radius, uint32_t passes,
                  uint32_t brightnessMille, uint32_t contrastMille, uint32_t saturationMille, uint32_t rimBoostMille);
    void pushWindowRules(const std::vector<RulePush> &rules);
    void pushCursorSize(uint32_t px);
    void pushDesktopBackground(uint32_t argb);
    void pushColorAdjustment(uint32_t temperatureK, uint32_t contrastPct, uint32_t gammaPct, bool invert);
    void pushPaperGrain(uint32_t strengthPct, uint32_t grainPx, uint32_t texturePct, bool hideFullscreen);
private:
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
    zmyshell_settings_v1 *settings_ = nullptr;
    xdg_activation_v1 *activation_ = nullptr;
    uint32_t settingsVer_ = 0;
    wl_callback *frame_ = nullptr;
    std::vector<std::pair<uint32_t, wl_output *>> outputs_;
};
}
