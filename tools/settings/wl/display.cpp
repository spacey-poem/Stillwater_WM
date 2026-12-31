#include "wl/display.hpp"
#include <algorithm>
#include <cstring>
#include <stdexcept>
namespace settings::wl {
Display::Display() {
    display = wl_display_connect(nullptr);
    if (!display) throw std::runtime_error("Cannot connect to the Wayland display");
    registry_ = wl_display_get_registry(display);
    static const wl_registry_listener registryListener = {
        [](void *p, wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
            auto &d = *static_cast<Display *>(p);
#define BIND(field, type, cap) if (!std::strcmp(iface, #type)) d.field = static_cast<type *>(wl_registry_bind(r, name, &type##_interface, std::min({ver, uint32_t(cap), uint32_t(type##_interface.version)})))
            BIND(compositor, wl_compositor, 6);
            else if (!std::strcmp(iface, "wl_seat") && !d.seat) {
                d.seat = static_cast<wl_seat *>(wl_registry_bind(r, name, &wl_seat_interface, std::min({ver, uint32_t(9), uint32_t(wl_seat_interface.version)})));
                // Heard from here on: what it has is said once, and behind stillwater-between with a busy core it comes
                // within the roundtrip below. An event nobody listens for is thrown away: no pointer, no keyboard.
                static const wl_seat_listener listener = {
                    [](void *q, wl_seat *, uint32_t caps) {
                        auto &disp = *static_cast<Display *>(q);
                        disp.seatCaps = caps;
                        if (disp.seatChanged) disp.seatChanged(caps);
                    },
                    [](void *, wl_seat *, const char *) {}};
                wl_seat_add_listener(d.seat, &listener, &d);
            }
            else BIND(wm_, xdg_wm_base, 6);
            else BIND(viewporter_, wp_viewporter, 1);
            else BIND(scales_, wp_fractional_scale_manager_v1, 1);
            else BIND(cursors, wp_cursor_shape_manager_v1, 1);
            else BIND(texts, zwp_text_input_manager_v3, 1);
            else BIND(decorations_, zxdg_decoration_manager_v1, 1);
            else BIND(activation_, xdg_activation_v1, 1);
            else if (!std::strcmp(iface, "zmyshell_settings_v1") && !d.settings_) {
                d.settingsVer_ = std::min(ver, uint32_t(29));
                d.settings_ = static_cast<zmyshell_settings_v1 *>(
                    wl_registry_bind(r, name, &zmyshell_settings_v1_interface, d.settingsVer_));
            }
            else if (stillwater::ui::kit::TouchAreas::bind(d.touch_, r, name, iface)) {}
            else if (!std::strcmp(iface, "ext_background_effect_manager_v1") && !d.effects_) {
                d.effects_ = static_cast<ext_background_effect_manager_v1 *>(
                    wl_registry_bind(r, name, &ext_background_effect_manager_v1_interface, std::min(ver, uint32_t(1))));
                static const ext_background_effect_manager_v1_listener listener = {
                    [](void *q, ext_background_effect_manager_v1 *, uint32_t flags) {
                        auto &disp = *static_cast<Display *>(q);
                        const bool next = (flags & EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR) != 0;
                        if (disp.blur != next) { disp.blur = next; if (disp.changed) disp.changed(); }
                    }
                };
                ext_background_effect_manager_v1_add_listener(d.effects_, &listener, &d);
            }
#undef BIND
        },
        [](void *, wl_registry *, uint32_t) {}
    };
    wl_registry_add_listener(registry_, &registryListener, this);
    if (wl_display_roundtrip(display) < 0 || !compositor || !wm_)
        throw std::runtime_error("Compositor does not provide wl_compositor and xdg-shell");
    static const xdg_wm_base_listener wmListener = {[](void *, xdg_wm_base *wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }};
    xdg_wm_base_add_listener(wm_, &wmListener, this);
    surface = wl_compositor_create_surface(compositor);
    static const wl_surface_listener surfaceListener = {
        [](void *, wl_surface *, wl_output *) {}, [](void *, wl_surface *, wl_output *) {},
        [](void *p, wl_surface *, int32_t s) { auto &d = *static_cast<Display *>(p); if (!d.fractional_) { d.scale = std::max(1, s); if (d.changed) d.changed(); } },
        [](void *, wl_surface *, uint32_t) {}
    };
    wl_surface_add_listener(surface, &surfaceListener, this);
    if (viewporter_) viewport_ = wp_viewporter_get_viewport(viewporter_, surface);
    if (scales_ && viewport_) {
        fractional_ = wp_fractional_scale_manager_v1_get_fractional_scale(scales_, surface);
        static const wp_fractional_scale_v1_listener listener = {[](void *p, wp_fractional_scale_v1 *, uint32_t s) {
            auto &d = *static_cast<Display *>(p); d.scale = std::max(1.f / 120, s / 120.f); if (d.changed) d.changed();
        }};
        wp_fractional_scale_v1_add_listener(fractional_, &listener, this);
    }
    xdg_ = xdg_wm_base_get_xdg_surface(wm_, surface);
    static const xdg_surface_listener xdgListener = {[](void *p, xdg_surface *s, uint32_t serial) {
        auto &d = *static_cast<Display *>(p); xdg_surface_ack_configure(s, serial); d.configured = true; if (d.changed) d.changed();
    }};
    xdg_surface_add_listener(xdg_, &xdgListener, this);
    toplevel = xdg_surface_get_toplevel(xdg_);
    static const xdg_toplevel_listener topListener = {
        [](void *p, xdg_toplevel *, int32_t w, int32_t h, wl_array *states) {
            auto &d = *static_cast<Display *>(p);
            if (w > 0) d.width = w;
            if (h > 0) d.height = h;
            d.maximized = d.activated = false;
            const auto *v = static_cast<uint32_t *>(states->data);
            for (size_t i = 0; i < states->size / sizeof(uint32_t); ++i) {
                if (v[i] == XDG_TOPLEVEL_STATE_MAXIMIZED) d.maximized = true;
                if (v[i] == XDG_TOPLEVEL_STATE_ACTIVATED) d.activated = true;
            }
        },
        [](void *p, xdg_toplevel *) { static_cast<Display *>(p)->running = false; },
        [](void *, xdg_toplevel *, int32_t, int32_t) {}, [](void *, xdg_toplevel *, wl_array *) {}
    };
    xdg_toplevel_add_listener(toplevel, &topListener, this);
    xdg_toplevel_set_app_id(toplevel, "stillwater-settings");
    xdg_toplevel_set_title(toplevel, "Settings");
    xdg_toplevel_set_min_size(toplevel, 720, 480);
    if (decorations_) {
        decoration_ = zxdg_decoration_manager_v1_get_toplevel_decoration(decorations_, toplevel);
        static const zxdg_toplevel_decoration_v1_listener listener = {[](void *, zxdg_toplevel_decoration_v1 *, uint32_t) {}};
        zxdg_toplevel_decoration_v1_add_listener(decoration_, &listener, this);
        zxdg_toplevel_decoration_v1_set_mode(decoration_, ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    }
    if (effects_) effect_ = ext_background_effect_manager_v1_get_background_effect(effects_, surface);
    wl_surface_commit(surface);
}
void Display::geometry(bool sidebarGlass, int sidebarWidth, bool titlebarGlass, int titlebarHeight) {
    if (viewport_) {
        wl_surface_set_buffer_scale(surface, 1);
        wp_viewport_set_destination(viewport_, width, height);
    } else wl_surface_set_buffer_scale(surface, int(scale));
    xdg_surface_set_window_geometry(xdg_, 0, 0, width, height);

    const int sw = std::clamp(sidebarWidth, 0, width);
    const int th = std::clamp(titlebarHeight, 0, height);
    const int tw = width - sw;

    auto *opaque = wl_compositor_create_region(compositor);
    if (tw > 0 && height > th) {
        wl_region_add(opaque, sw, th, tw, height - th);
    }
    if (!sidebarGlass && sw > 0 && height > th) {
        wl_region_add(opaque, 0, th, sw, height - th);
    }
    if (!titlebarGlass && width > 0 && th > 0) {
        wl_region_add(opaque, 0, 0, width, th);
    }
    wl_surface_set_opaque_region(surface, opaque);
    wl_region_destroy(opaque);

    if (effect_) {
        if ((sidebarGlass && sw > 0 && height > th) || (titlebarGlass && width > 0 && th > 0)) {
            auto *blur = wl_compositor_create_region(compositor);
            if (titlebarGlass && width > 0 && th > 0) {
                wl_region_add(blur, 0, 0, width, th);
            }
            if (sidebarGlass && sw > 0 && height > th) {
                wl_region_add(blur, 0, th, sw, height - th);
            }
            ext_background_effect_surface_v1_set_blur_region(effect_, blur);
            wl_region_destroy(blur);
        } else {
            ext_background_effect_surface_v1_set_blur_region(effect_, nullptr);
        }
    }
}
void Display::activate(const std::string &token) {
    if (!activation_ || !surface) return;
    if (!token.empty()) {
        xdg_activation_v1_activate(activation_, token.c_str(), surface);
        return;
    }
    // A token of our own (the core takes any token under 10 s old), used once it arrives.
    auto *t = xdg_activation_v1_get_activation_token(activation_);
    static const xdg_activation_token_v1_listener listener = {[](void *p, xdg_activation_token_v1 *tok, const char *value) {
        auto &d = *static_cast<Display *>(p);
        if (d.activation_ && d.surface && value) xdg_activation_v1_activate(d.activation_, value, d.surface);
        xdg_activation_token_v1_destroy(tok);
    }};
    xdg_activation_token_v1_add_listener(t, &listener, this);
    if (seat) xdg_activation_token_v1_set_surface(t, surface);
    xdg_activation_token_v1_set_app_id(t, "stillwater-settings");
    xdg_activation_token_v1_commit(t);
}
void Display::frame() {
    ready = false;
    frame_ = wl_surface_frame(surface);
    static const wl_callback_listener listener = {[](void *p, wl_callback *cb, uint32_t) {
        auto &d = *static_cast<Display *>(p); wl_callback_destroy(cb); d.frame_ = nullptr; d.ready = true;
    }};
    wl_callback_add_listener(frame_, &listener, this);
}
void Display::move(uint32_t serial) { if (seat) xdg_toplevel_move(toplevel, seat, serial); }
void Display::resize(uint32_t serial, uint32_t edges) { if (seat) xdg_toplevel_resize(toplevel, seat, serial, edges); }
void Display::maximize() { if (maximized) xdg_toplevel_unset_maximized(toplevel); else xdg_toplevel_set_maximized(toplevel); }
void Display::pushWindowFrame(uint32_t borderPx, uint32_t radiusPx, uint32_t focusedArgb, uint32_t unfocusedArgb) {
    if (settings_ && settingsVer_ >= 2)
        zmyshell_settings_v1_set_window_frame(settings_, borderPx, radiusPx, focusedArgb, unfocusedArgb);
}
void Display::pushShadowHeights(uint32_t winPct, uint32_t popoutPct, uint32_t receiverPct, uint32_t ambientPct) {
    if (!settings_) return;
    if (settingsVer_ >= 24)
        zmyshell_settings_v1_set_shadow_heights(settings_, winPct, popoutPct, receiverPct, ambientPct);
    else if (settingsVer_ >= 21)
        zmyshell_settings_v1_set_shadow_elevation(settings_, popoutPct, receiverPct);
}
void Display::pushEdgeBloom(uint32_t strengthPct, uint32_t sizePx, uint32_t tailPct, uint32_t backPct, bool followShadows,
                            uint32_t reflectPct, bool allSides) {
    if (!settings_) return;
    if (settingsVer_ >= 26) zmyshell_settings_v1_set_edge_bloom(settings_, strengthPct, sizePx, tailPct);
    if (settingsVer_ >= 27) zmyshell_settings_v1_set_edge_bloom_shadows(settings_, followShadows ? 1u : 0u);
    if (settingsVer_ >= 28) zmyshell_settings_v1_set_edge_bloom_back_light(settings_, backPct);
    if (settingsVer_ >= 29) zmyshell_settings_v1_set_edge_bloom_transmission(settings_, reflectPct, allSides ? 1u : 0u);
}
void Display::pushBlur(bool windows, bool popouts, bool dock, uint32_t radius, uint32_t passes,
                       uint32_t brightnessMille, uint32_t contrastMille, uint32_t saturationMille, uint32_t rimBoostMille) {
    if (!settings_) return;
    if (settingsVer_ >= 15)
        zmyshell_settings_v1_set_blur(settings_, windows ? 1u : 0u, popouts ? 1u : 0u, dock ? 1u : 0u, radius, passes);
    if (settingsVer_ >= 16)
        zmyshell_settings_v1_set_blur_tone(settings_, brightnessMille, contrastMille, saturationMille);
    if (settingsVer_ >= 22)
        zmyshell_settings_v1_set_blur_rim(settings_, rimBoostMille);
}
void Display::pushWindowRules(const std::vector<RulePush> &rules) {
    if (!settings_ || settingsVer_ < 17) return;
    zmyshell_settings_v1_reset_window_rules(settings_);
    for (const auto &r : rules) {
        if (r.appId.empty()) continue;
        zmyshell_settings_v1_add_window_rule(settings_, r.appId.c_str(), r.blur ? 1u : 0u, uint32_t(std::clamp(r.opacity, 10, 100)));
        if (settingsVer_ >= 19) zmyshell_settings_v1_set_window_rule_edge(settings_, r.appId.c_str(), uint32_t(std::clamp(r.edge, 0, 8)));
        if (settingsVer_ >= 23) zmyshell_settings_v1_set_window_rule_app_blur(settings_, r.appId.c_str(), r.appBlur ? 1u : 0u);
    }
    zmyshell_settings_v1_apply_window_rules(settings_);
}
void Display::pushCursorSize(uint32_t px) {
    if (settings_) zmyshell_settings_v1_set_cursor_size(settings_, px);
}
void Display::pushDesktopBackground(uint32_t argb) {
    if (settings_ && settingsVer_ >= 4) zmyshell_settings_v1_set_desktop_background(settings_, argb);
}
void Display::pushColorAdjustment(uint32_t temperatureK, uint32_t contrastPct, uint32_t gammaPct, bool invert) {
    if (settings_ && settingsVer_ >= 7)
        zmyshell_settings_v1_set_color_adjustment(settings_, temperatureK, contrastPct, gammaPct, invert ? 1u : 0u);
}
void Display::pushPaperGrain(uint32_t strengthPct, uint32_t grainPx, uint32_t texturePct, bool hideFullscreen) {
    if (settings_ && settingsVer_ >= 8)
        zmyshell_settings_v1_set_paper_grain(settings_, strengthPct, grainPx, texturePct, hideFullscreen ? 1u : 0u);
}
Display::~Display() {
    if (settings_) zmyshell_settings_v1_destroy(settings_);
    if (activation_) xdg_activation_v1_destroy(activation_);
    if (frame_) wl_callback_destroy(frame_);
    if (effect_) ext_background_effect_surface_v1_destroy(effect_);
    if (decoration_) zxdg_toplevel_decoration_v1_destroy(decoration_);
    if (fractional_) wp_fractional_scale_v1_destroy(fractional_);
    touchAreas_.end();
    if (touch_) stillwater_touch_v1_destroy(touch_);
    if (viewport_) wp_viewport_destroy(viewport_);
    if (toplevel) xdg_toplevel_destroy(toplevel);
    if (xdg_) xdg_surface_destroy(xdg_);
    if (surface) wl_surface_destroy(surface);
    if (effects_) ext_background_effect_manager_v1_destroy(effects_);
    if (decorations_) zxdg_decoration_manager_v1_destroy(decorations_);
    if (texts) zwp_text_input_manager_v3_destroy(texts);
    if (cursors) wp_cursor_shape_manager_v1_destroy(cursors);
    if (scales_) wp_fractional_scale_manager_v1_destroy(scales_);
    if (viewporter_) wp_viewporter_destroy(viewporter_);
    if (wm_) xdg_wm_base_destroy(wm_);
    if (seat) wl_seat_destroy(seat);
    if (compositor) wl_compositor_destroy(compositor);
    if (registry_) wl_registry_destroy(registry_);
    if (display) wl_display_disconnect(display);
}
}
