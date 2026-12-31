#include "wl/display.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
namespace files::wl {
Display::Display(const std::string &parent) {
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
            else BIND(shm, wl_shm, 1);
            else BIND(dataManager, wl_data_device_manager, 3);
            else BIND(wm_, xdg_wm_base, 6);
            else BIND(viewporter_, wp_viewporter, 1);
            else BIND(scales_, wp_fractional_scale_manager_v1, 1);
            else BIND(cursors, wp_cursor_shape_manager_v1, 1);
            else BIND(texts, zwp_text_input_manager_v3, 1);
            else BIND(decorations_, zxdg_decoration_manager_v1, 1);
            else BIND(gestures, zwp_pointer_gestures_v1, 3);
            else BIND(idleInhibitManager_, zwp_idle_inhibit_manager_v1, 1);
            else BIND(importer_, zxdg_importer_v2, 1);
            else if (!std::strcmp(iface, "wl_output")) {
                auto *proxy = static_cast<wl_output *>(
                    wl_registry_bind(r, name, &wl_output_interface, std::min(ver, uint32_t(4))));
                auto *out = new Output{&d, proxy, name, 0, 1};
                d.outputs_.push_back(out);
                static const wl_output_listener outListener = {
                    [](void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *, int32_t) {},
                    [](void *q, wl_output *, uint32_t flags, int32_t w, int32_t, int32_t) {
                        if (flags & WL_OUTPUT_MODE_CURRENT) static_cast<Output *>(q)->modeW = w;
                    },
                    [](void *q, wl_output *) { static_cast<Output *>(q)->disp->refreshOutputWidth(); },
                    [](void *q, wl_output *, int32_t factor) { static_cast<Output *>(q)->scale = std::max(1, factor); },
                    [](void *, wl_output *, const char *) {},
                    [](void *, wl_output *, const char *) {},
                };
                wl_output_add_listener(proxy, &outListener, out);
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
        [](void *p, wl_registry *, uint32_t name) {
            auto &d = *static_cast<Display *>(p);
            for (auto it = d.outputs_.begin(); it != d.outputs_.end(); ++it) {
                if ((*it)->name == name) {
                    if (d.activeOutput_ == (*it)->proxy) d.activeOutput_ = nullptr;
                    wl_output_destroy((*it)->proxy);
                    delete *it;
                    d.outputs_.erase(it);
                    d.refreshOutputWidth();
                    break;
                }
            }
        }
    };
    wl_registry_add_listener(registry_, &registryListener, this);
    if (wl_display_roundtrip(display) < 0 || !compositor || !wm_)
        throw std::runtime_error("Compositor does not provide wl_compositor and xdg-shell");
    static const xdg_wm_base_listener wmListener = {[](void *, xdg_wm_base *wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }};
    xdg_wm_base_add_listener(wm_, &wmListener, this);
    surface = wl_compositor_create_surface(compositor);
    static const wl_surface_listener surfaceListener = {
        [](void *p, wl_surface *, wl_output *o) {
            auto &d = *static_cast<Display *>(p);
            d.activeOutput_ = o;
            d.refreshOutputWidth();
        },
        [](void *p, wl_surface *, wl_output *o) {
            auto &d = *static_cast<Display *>(p);
            if (d.activeOutput_ == o) {
                d.activeOutput_ = nullptr;
                d.refreshOutputWidth();
            }
        },
        [](void *p, wl_surface *, int32_t s) { auto &d = *static_cast<Display *>(p); if (!d.fractional_) { d.scale = std::max(1, s); d.refreshOutputWidth(); if (d.changed) d.changed(); } },
        [](void *, wl_surface *, uint32_t) {}
    };
    wl_surface_add_listener(surface, &surfaceListener, this);
    if (viewporter_) viewport_ = wp_viewporter_get_viewport(viewporter_, surface);
    if (scales_ && viewport_) {
        fractional_ = wp_fractional_scale_manager_v1_get_fractional_scale(scales_, surface);
        static const wp_fractional_scale_v1_listener listener = {[](void *p, wp_fractional_scale_v1 *, uint32_t s) {
            auto &d = *static_cast<Display *>(p); d.scale = std::max(1.f / 120, s / 120.f); d.refreshOutputWidth(); if (d.changed) d.changed();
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
            d.fullscreen = false;
            const auto *v = static_cast<uint32_t *>(states->data);
            for (size_t i = 0; i < states->size / sizeof(uint32_t); ++i) {
                if (v[i] == XDG_TOPLEVEL_STATE_MAXIMIZED) d.maximized = true;
                if (v[i] == XDG_TOPLEVEL_STATE_ACTIVATED) d.activated = true;
                if (v[i] == XDG_TOPLEVEL_STATE_FULLSCREEN) d.fullscreen = true;
            }
        },
        [](void *p, xdg_toplevel *) { static_cast<Display *>(p)->running = false; },
        [](void *, xdg_toplevel *, int32_t, int32_t) {}, [](void *, xdg_toplevel *, wl_array *) {}
    };
    xdg_toplevel_add_listener(toplevel, &topListener, this);
    xdg_toplevel_set_app_id(toplevel, "stillwater-files-neo");  // its desktop entry, stillwater-files-neo.desktop
    xdg_toplevel_set_title(toplevel, "Files");
    xdg_toplevel_set_min_size(toplevel, 780, 480);
    if (decorations_) {
        decoration_ = zxdg_decoration_manager_v1_get_toplevel_decoration(decorations_, toplevel);
        static const zxdg_toplevel_decoration_v1_listener listener = {[](void *, zxdg_toplevel_decoration_v1 *, uint32_t) {}};
        zxdg_toplevel_decoration_v1_add_listener(decoration_, &listener, this);
        zxdg_toplevel_decoration_v1_set_mode(decoration_, ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    }
    if (effects_) effect_ = ext_background_effect_manager_v1_get_background_effect(effects_, surface);
    if (!parent.empty()) setParent(parent);
    wl_surface_commit(surface);
}

void Display::setTitle(const std::string &title) { xdg_toplevel_set_title(toplevel, title.c_str()); }

bool Display::setParent(const std::string &handle) {
    if (!importer_ || handle.empty()) return false;
    if (imported_) zxdg_imported_v2_destroy(imported_);
    imported_ = zxdg_importer_v2_import_toplevel(importer_, handle.c_str());
    // A handle that's gone (the app closed its window) only loses the parent
    static const zxdg_imported_v2_listener listener = {[](void *p, zxdg_imported_v2 *imp) {
        auto &d = *static_cast<Display *>(p);
        if (d.imported_ == imp) { zxdg_imported_v2_destroy(imp); d.imported_ = nullptr; }
    }};
    zxdg_imported_v2_add_listener(imported_, &listener, this);
    zxdg_imported_v2_set_parent_of(imported_, surface);
    return true;
}

void Display::geometry(bool sidebarGlass, int sidebarWidth, bool titlebarGlass, int titlebarHeight) {
    if (viewport_) {
        wl_surface_set_buffer_scale(surface, 1);
        wp_viewport_set_destination(viewport_, width, height);
    } else wl_surface_set_buffer_scale(surface, int(scale));
    xdg_surface_set_window_geometry(xdg_, 0, 0, width, height);

    // Define opaque and blur regions: the sidebar and titlebar are transparent
    // when glass is active; everything else is opaque.  This is how the app
    // "gains transparency by defining the bounds".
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
void Display::fullscreenToggle() {
    if (!toplevel) return;
    if (fullscreen) xdg_toplevel_unset_fullscreen(toplevel);
    else xdg_toplevel_set_fullscreen(toplevel, nullptr);
}

void Display::inhibitIdle(bool on) {
    if (on) {
        if (!idleInhibitor_ && idleInhibitManager_ && surface) {
            idleInhibitor_ = zwp_idle_inhibit_manager_v1_create_inhibitor(idleInhibitManager_, surface);
            wl_surface_commit(surface);
        }
    } else {
        if (idleInhibitor_) {
            zwp_idle_inhibitor_v1_destroy(idleInhibitor_);
            idleInhibitor_ = nullptr;
            wl_surface_commit(surface);
        }
    }
}

void Display::refreshOutputWidth() {
    const Output *chosen = nullptr;
    for (const Output *o : outputs_) {
        if (o->proxy == activeOutput_ && o->modeW > 0) { chosen = o; break; }
    }
    if (!chosen) {
        for (const Output *o : outputs_) {
            if (o->modeW > 0) { chosen = o; break; }
        }
    }
    const float div = fractional_ ? std::max(1.f, scale) : float(chosen ? chosen->scale : 1);
    const int next = chosen ? std::max(1, int(std::lround(float(chosen->modeW) / div))) : 0;
    if (next != outputWidth) {
        outputWidth = next;
        if (changed) changed();
    }
}

Display::~Display() {
    for (Output *o : outputs_) {
        wl_output_destroy(o->proxy);
        delete o;
    }
    outputs_.clear();
    if (imported_) zxdg_imported_v2_destroy(imported_);
    if (importer_) zxdg_importer_v2_destroy(importer_);
    if (idleInhibitor_) zwp_idle_inhibitor_v1_destroy(idleInhibitor_);
    if (idleInhibitManager_) zwp_idle_inhibit_manager_v1_destroy(idleInhibitManager_);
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
    if (gestures) zwp_pointer_gestures_v1_destroy(gestures);
    if (texts) zwp_text_input_manager_v3_destroy(texts);
    if (cursors) wp_cursor_shape_manager_v1_destroy(cursors);
    if (scales_) wp_fractional_scale_manager_v1_destroy(scales_);
    if (viewporter_) wp_viewporter_destroy(viewporter_);
    if (wm_) xdg_wm_base_destroy(wm_);
    if (dataManager) wl_data_device_manager_destroy(dataManager);
    if (shm) wl_shm_destroy(shm);
    if (seat) wl_seat_destroy(seat);
    if (compositor) wl_compositor_destroy(compositor);
    if (registry_) wl_registry_destroy(registry_);
    if (display) wl_display_disconnect(display);
}
}  // namespace files::wl
