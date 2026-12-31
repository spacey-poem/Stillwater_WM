#include "wl.hpp"

#include "stillwater/plugin.h"

#include "ui/kit/egl_back.hpp"

#include <chrono>
#include <GLES2/gl2.h>

#include <algorithm>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace swapp {

// ---- Display ----

Display::Display() {
    display = wl_display_connect(nullptr);
    if (!display) throw std::runtime_error("cannot connect to the Wayland display");
    registry_ = wl_display_get_registry(display);
    static const wl_registry_listener registryListener = {
        [](void *p, wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
            auto &d = *static_cast<Display *>(p);
#define BIND(field, type, cap)                                                                                 \
    if (!std::strcmp(iface, #type) && !d.field)                                                                    \
    d.field = static_cast<type *>(wl_registry_bind(r, name, &type##_interface, std::min({ver, uint32_t(cap), uint32_t(type##_interface.version)})))
            BIND(compositor, wl_compositor, 6);
            else if (!std::strcmp(iface, "wl_seat") && !d.seat) {
                d.seat = static_cast<wl_seat *>(wl_registry_bind(r, name, &wl_seat_interface, std::min({ver, uint32_t(9), uint32_t(wl_seat_interface.version)})));
                // Heard from here on: what it has is said once, and behind stillwater-between with a busy core it comes
                // within the roundtrip below. An event nobody listens for is thrown away: no pointer, no keyboard.
                static const wl_seat_listener listener = {
                    [](void *q, wl_seat *, uint32_t caps) {
                        auto &disp = *static_cast<Display *>(q);
                        disp.seatCaps_ = caps;
                        if (disp.xkb_) disp.capabilities(caps);
                    },
                    [](void *, wl_seat *, const char *) {}};
                wl_seat_add_listener(d.seat, &listener, &d);
            }
            else BIND(shm, wl_shm, 1);
            else BIND(data, wl_data_device_manager, 3);
            else BIND(wm, xdg_wm_base, 6);
            else BIND(viewporter, wp_viewporter, 1);
            else BIND(scales, wp_fractional_scale_manager_v1, 1);
            else BIND(cursors, wp_cursor_shape_manager_v1, 1);
            else BIND(decorations, zxdg_decoration_manager_v1, 1);
            else BIND(texts, zwp_text_input_manager_v3, 1);
            else BIND(idle, zwp_idle_inhibit_manager_v1, 1);
            else if (stillwater::ui::kit::TouchAreas::bind(d.touch, r, name, iface)) {}
            else if (!std::strcmp(iface, "ext_background_effect_manager_v1") && !d.effects) {
                d.effects = static_cast<ext_background_effect_manager_v1 *>(
                    wl_registry_bind(r, name, &ext_background_effect_manager_v1_interface, 1));
                static const ext_background_effect_manager_v1_listener listener = {[](void *q, ext_background_effect_manager_v1 *, uint32_t flags) {
                    static_cast<Display *>(q)->blur = (flags & EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR) != 0;
                }};
                ext_background_effect_manager_v1_add_listener(d.effects, &listener, &d);
            }
#undef BIND
        },
        [](void *, wl_registry *, uint32_t) {}};
    wl_registry_add_listener(registry_, &registryListener, this);
    if (wl_display_roundtrip(display) < 0 || !compositor || !wm)
        throw std::runtime_error("the compositor has no wl_compositor or xdg-shell");
    static const xdg_wm_base_listener wmListener = {
        [](void *, xdg_wm_base *w, uint32_t serial) { xdg_wm_base_pong(w, serial); }};
    xdg_wm_base_add_listener(wm, &wmListener, this);

    // Input.
    repeatFd_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (repeatFd_ < 0) throw std::runtime_error("cannot create the key repeat timer");
    xkb_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!xkb_) throw std::runtime_error("cannot create an xkb context");
    std::setlocale(LC_CTYPE, "");
    composeTable_ = xkb_compose_table_new_from_locale(xkb_, std::setlocale(LC_CTYPE, nullptr), XKB_COMPOSE_COMPILE_NO_FLAGS);
    if (composeTable_) compose_ = xkb_compose_state_new(composeTable_, XKB_COMPOSE_STATE_NO_FLAGS);
    capabilities(seatCaps_);  // said already, perhaps
    // The input method: its events land on the window it entered and take effect at `done`.
    if (texts && seat) {
        text_ = zwp_text_input_manager_v3_get_text_input(texts, seat);
        static const zwp_text_input_v3_listener listener = {
            [](void *p, zwp_text_input_v3 *, wl_surface *s) {
                auto &d = *static_cast<Display *>(p);
                d.textWin_ = d.find(s);
                d.textSentAny_ = false;  // a new enter: say everything again
                d.sendText();
            },
            [](void *p, zwp_text_input_v3 *, wl_surface *) {
                auto &d = *static_cast<Display *>(p);
                if (d.textWin_ && d.ime) d.ime(d.textWin_, Ime{});  // the composition goes
                d.textWin_ = nullptr;
                d.imePending_ = {};
            },
            [](void *p, zwp_text_input_v3 *, const char *text, int32_t begin, int32_t) {
                auto &d = *static_cast<Display *>(p);
                d.imePending_.preedit = text ? text : "";
                d.imePending_.preeditCursor = begin;
            },
            [](void *p, zwp_text_input_v3 *, const char *text) { static_cast<Display *>(p)->imePending_.commit = text ? text : ""; },
            [](void *p, zwp_text_input_v3 *, uint32_t before, uint32_t after) {
                auto &d = *static_cast<Display *>(p);
                d.imePending_.before = before;
                d.imePending_.after = after;
            },
            [](void *p, zwp_text_input_v3 *, uint32_t) {
                // Applied whatever its serial: a commit the method sent before our latest state is
                // still what was typed (the next state we send says where it landed).
                auto &d = *static_cast<Display *>(p);
                Ime e = std::move(d.imePending_);
                d.imePending_ = {};
                if (d.textWin_ && d.ime) d.ime(d.textWin_, e);
            },
        };
        zwp_text_input_v3_add_listener(text_, &listener, this);
    }
    dnd = std::make_unique<TextDnd>(*this);
    wl_display_roundtrip(display);
}

void Display::textInput(Window *w, const TextField &f) {
    if (!text_ || w != textWin_) return;
    textWant_ = f;
    sendText();
}

void Display::sendText() {
    if (!text_ || !textWin_) return;
    const TextField &f = textWant_;
    if (textSentAny_ && f == textSent_) return;
    const bool wasOn = textSentAny_ && textSent_.enabled;
    if (f.enabled) {
        if (!wasOn) zwp_text_input_v3_enable(text_);
        zwp_text_input_v3_set_content_type(text_, ZWP_TEXT_INPUT_V3_CONTENT_HINT_COMPLETION | ZWP_TEXT_INPUT_V3_CONTENT_HINT_SPELLCHECK |
                                                      (f.multiline ? ZWP_TEXT_INPUT_V3_CONTENT_HINT_AUTO_CAPITALIZATION : 0),
                                           ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
        zwp_text_input_v3_set_surrounding_text(text_, f.surrounding.c_str(), int32_t(f.cursor), int32_t(f.anchor));
        zwp_text_input_v3_set_text_change_cause(text_, ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_OTHER);
        zwp_text_input_v3_set_cursor_rectangle(text_, f.x, f.y, std::max(1, f.w), std::max(1, f.h));
    } else if (wasOn || !textSentAny_) {
        zwp_text_input_v3_disable(text_);
    }
    zwp_text_input_v3_commit(text_);
    textSent_ = f;
    textSentAny_ = true;
}

Window *Display::find(wl_surface *s) const {
    if (!s) return nullptr;
    for (auto *w : windows_)
        if (w->surface == s) return w;
    return nullptr;
}

void Display::capabilities(uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer_) {
        pointer_ = wl_seat_get_pointer(seat);
        if (cursors) cursor_ = wp_cursor_shape_manager_v1_get_pointer(cursors, pointer_);
        static const wl_pointer_listener listener = {
            [](void *p, wl_pointer *, uint32_t serial, wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
                auto &d = *static_cast<Display *>(p);
                d.enterSerial_ = serial;
                d.shape_ = 0;
                d.pointerWin_ = d.find(s);
                if (d.pointerWin_ && d.motion) d.motion(d.pointerWin_, wl_fixed_to_double(x), wl_fixed_to_double(y));
                if (!d.shape_) d.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
            },
            [](void *p, wl_pointer *, uint32_t, wl_surface *) {
                auto &d = *static_cast<Display *>(p);
                d.enterSerial_ = 0;
                if (auto *w = d.pointerWin_; w && d.leave) d.leave(w);
                d.pointerWin_ = nullptr;
            },
            [](void *p, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
                auto &d = *static_cast<Display *>(p);
                if (d.pointerWin_ && d.motion) d.motion(d.pointerWin_, wl_fixed_to_double(x), wl_fixed_to_double(y));
            },
            [](void *p, wl_pointer *, uint32_t serial, uint32_t, uint32_t b, uint32_t state) {
                auto &d = *static_cast<Display *>(p);
                if (d.pointerWin_ && d.button) d.button(d.pointerWin_, b, state == WL_POINTER_BUTTON_STATE_PRESSED, serial);
            },
            [](void *p, wl_pointer *ptr, uint32_t, uint32_t axis, wl_fixed_t value) {
                auto &d = *static_cast<Display *>(p);
                if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) d.axis_ += wl_fixed_to_double(value);
                else if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL) d.axisX_ += wl_fixed_to_double(value);
                if (wl_pointer_get_version(ptr) < 5) d.axisFrame();
            },
            [](void *p, wl_pointer *) { static_cast<Display *>(p)->axisFrame(); },
            [](void *p, wl_pointer *, uint32_t source) { static_cast<Display *>(p)->axisSource_ = source; },
            [](void *, wl_pointer *, uint32_t, uint32_t) {},
            [](void *p, wl_pointer *ptr, uint32_t axis, int32_t value) {
                if (wl_pointer_get_version(ptr) < 8 && axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
                    static_cast<Display *>(p)->value120_ += value * 120;
            },
            [](void *p, wl_pointer *, uint32_t axis, int32_t value) {
                if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) static_cast<Display *>(p)->value120_ += value;
            },
            [](void *, wl_pointer *, uint32_t, uint32_t) {}};
        wl_pointer_add_listener(pointer_, &listener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && pointer_) {
        if (cursor_) wp_cursor_shape_device_v1_destroy(cursor_);
        cursor_ = nullptr;
        wl_pointer_destroy(pointer_);
        pointer_ = nullptr;
        if (pointerWin_ && leave) leave(pointerWin_);
        pointerWin_ = nullptr;
    }
    if (wantTouch_ && (caps & WL_SEAT_CAPABILITY_TOUCH) && !touch_) {
        touch_ = wl_seat_get_touch(seat);
        static const wl_touch_listener touchListener = {
            [](void *p, wl_touch *, uint32_t serial, uint32_t, wl_surface *s, int32_t id, wl_fixed_t x, wl_fixed_t y) {
                auto &d = *static_cast<Display *>(p);
                Window *w = d.find(s);
                if (!w) return;
                d.touchWins_[id] = w;
                if (d.touchDown) d.touchDown(w, id, wl_fixed_to_double(x), wl_fixed_to_double(y), serial);
            },
            [](void *p, wl_touch *, uint32_t, uint32_t, int32_t id) {
                auto &d = *static_cast<Display *>(p);
                auto it = d.touchWins_.find(id);
                if (it == d.touchWins_.end()) return;
                Window *w = it->second;
                d.touchWins_.erase(it);
                if (d.touchUp) d.touchUp(w, id);
            },
            [](void *p, wl_touch *, uint32_t, int32_t id, wl_fixed_t x, wl_fixed_t y) {
                auto &d = *static_cast<Display *>(p);
                auto it = d.touchWins_.find(id);
                if (it == d.touchWins_.end()) return;
                if (d.touchMotion) d.touchMotion(it->second, id, wl_fixed_to_double(x), wl_fixed_to_double(y));
            },
            [](void *, wl_touch *) {},
            [](void *p, wl_touch *) {
                auto &d = *static_cast<Display *>(p);
                std::vector<Window *> wins;
                for (auto &[_, w] : d.touchWins_)
                    if (std::find(wins.begin(), wins.end(), w) == wins.end()) wins.push_back(w);
                d.touchWins_.clear();
                if (d.touchCancel)
                    for (Window *w : wins) d.touchCancel(w);
            },
            [](void *, wl_touch *, int32_t, wl_fixed_t, wl_fixed_t) {},
            [](void *, wl_touch *, int32_t, wl_fixed_t) {},
        };
        wl_touch_add_listener(touch_, &touchListener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_TOUCH) && touch_) {
        wl_touch_release(touch_);
        touch_ = nullptr;
        std::vector<Window *> wins;
        for (auto &[_, w] : touchWins_)
            if (std::find(wins.begin(), wins.end(), w) == wins.end()) wins.push_back(w);
        touchWins_.clear();
        if (touchCancel)
            for (Window *w : wins) touchCancel(w);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard_) {
        keyboard_ = wl_seat_get_keyboard(seat);
        static const wl_keyboard_listener listener = {
            [](void *p, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
                auto &d = *static_cast<Display *>(p);
                d.cancelRepeat();
                if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size) {
                    void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
                    if (map != MAP_FAILED) {
                        auto *km = xkb_keymap_new_from_buffer(d.xkb_, static_cast<const char *>(map), size - 1,
                                                              XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
                        munmap(map, size);
                        if (km) {
                            if (d.state_) xkb_state_unref(d.state_);
                            if (d.keymap_) xkb_keymap_unref(d.keymap_);
                            d.keymap_ = km;
                            d.state_ = xkb_state_new(km);
                        }
                    }
                }
                close(fd);
            },
            [](void *p, wl_keyboard *, uint32_t, wl_surface *s, wl_array *) {
                auto &d = *static_cast<Display *>(p);
                d.keyWin_ = d.find(s);
                if (d.keyWin_ && d.keyboardFocus) d.keyboardFocus(d.keyWin_, true);
            },
            [](void *p, wl_keyboard *, uint32_t, wl_surface *) {
                auto &d = *static_cast<Display *>(p);
                d.cancelRepeat();
                if (d.compose_) xkb_compose_state_reset(d.compose_);
                if (auto *w = d.keyWin_; w && d.keyboardFocus) d.keyboardFocus(w, false);
                d.keyWin_ = nullptr;
            },
            [](void *p, wl_keyboard *, uint32_t, uint32_t, uint32_t code, uint32_t state) {
                static_cast<Display *>(p)->keyEvent(code + 8, state == WL_KEYBOARD_KEY_STATE_PRESSED);
            },
            [](void *p, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
                auto &d = *static_cast<Display *>(p);
                if (!d.state_) return;
                xkb_state_update_mask(d.state_, dep, lat, lock, 0, 0, group);
                d.mods_ = 0;
                auto on = [&](const char *m) { return xkb_state_mod_name_is_active(d.state_, m, XKB_STATE_MODS_EFFECTIVE) > 0; };
                if (on(XKB_MOD_NAME_SHIFT)) d.mods_ |= MS_MOD_SHIFT;
                if (on(XKB_MOD_NAME_CTRL)) d.mods_ |= MS_MOD_CTRL;
                if (on(XKB_MOD_NAME_ALT)) d.mods_ |= MS_MOD_ALT;
                if (on(XKB_MOD_NAME_LOGO)) d.mods_ |= MS_MOD_LOGO;
            },
            [](void *p, wl_keyboard *, int32_t rate, int32_t delay) {
                auto &d = *static_cast<Display *>(p);
                d.repeatRate_ = rate;
                d.repeatDelay_ = delay;
                d.cancelRepeat();
            }};
        wl_keyboard_add_listener(keyboard_, &listener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && keyboard_) {
        cancelRepeat();
        wl_keyboard_destroy(keyboard_);
        keyboard_ = nullptr;
        keyWin_ = nullptr;
    }
}

void Display::axisFrame() {
    if ((axis_ || axisX_ || value120_) && pointerWin_ && scroll) scroll(pointerWin_, axisX_, axis_, value120_, axisSource_);
    axis_ = 0;
    axisX_ = 0;
    value120_ = 0;
}

void Display::cancelRepeat() {
    repeatCode_ = 0;
    itimerspec t{};
    timerfd_settime(repeatFd_, 0, &t, nullptr);
    uint64_t n;
    while (read(repeatFd_, &n, sizeof(n)) > 0) {
    }
}

void Display::keyEvent(uint32_t code, bool pressed) {
    if (!pressed) {
        if (code == repeatCode_) cancelRepeat();
        if (state_ && keyWin_ && keyUp) keyUp(keyWin_, xkb_state_key_get_one_sym(state_, code), mods_);
        return;
    }
    if (!state_) return;
    emitKey(code, true);
    if (repeatRate_ > 0 && xkb_keymap_key_repeats(keymap_, code)) {
        repeatCode_ = code;
        itimerspec t{};
        const int ms = std::max(1, repeatDelay_);
        t.it_value = {ms / 1000, (ms % 1000) * 1000000L};
        t.it_interval = {0, 1000000000L / std::clamp(repeatRate_, 1, 1000)};
        timerfd_settime(repeatFd_, 0, &t, nullptr);
    }
}

void Display::emitKey(uint32_t code, bool composing) {
    uint32_t sym = xkb_state_key_get_one_sym(state_, code);
    std::string utf8;
    char buf[128]{};
    if (compose_ && composing && !(mods_ & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_LOGO))) {
        xkb_compose_state_feed(compose_, sym);
        switch (xkb_compose_state_get_status(compose_)) {
        case XKB_COMPOSE_COMPOSING: return;
        case XKB_COMPOSE_CANCELLED: xkb_compose_state_reset(compose_); return;
        case XKB_COMPOSE_COMPOSED:
            xkb_compose_state_get_utf8(compose_, buf, sizeof(buf));
            utf8 = buf;
            sym = xkb_compose_state_get_one_sym(compose_);
            xkb_compose_state_reset(compose_);
            break;
        default: break;
        }
    }
    if (utf8.empty()) {
        xkb_state_key_get_utf8(state_, code, buf, sizeof(buf));
        utf8 = buf;
    }
    if (keyWin_ && key) key(keyWin_, sym, mods_, utf8);
}

void Display::repeat() {
    uint64_t n = 0;
    if (read(repeatFd_, &n, sizeof(n)) > 0 && repeatCode_ && state_)
        for (uint64_t j = 0; j < std::min(n, uint64_t(8)); ++j) emitKey(repeatCode_, false);
}

void Display::cursor(uint32_t shape) {
    if (cursor_ && enterSerial_ && shape_ != shape) {
        if (shape == kNoCursor) wl_pointer_set_cursor(pointer_, enterSerial_, nullptr, 0, 0);
        else wp_cursor_shape_device_v1_set_shape(cursor_, enterSerial_, shape);
        shape_ = shape;
    }
}

// Made at the first use: an app that runs with no window (App::background_) draws nothing.
void Display::startDrawing() {
    // EGL: one context for every window (each has its own EGLSurface).
    egl = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(display));
    if (!eglInitialize(egl, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_ES_API))
        throw std::runtime_error("EGL initialization failed");
    const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint count = 0;
    if (!eglChooseConfig(egl, attrs, &config, 1, &count) || count != 1) throw std::runtime_error("no RGBA EGL config");
    const EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    context = eglCreateContext(egl, config, EGL_NO_CONTEXT, ctx);
    if (context == EGL_NO_CONTEXT) throw std::runtime_error("cannot create an EGL context");
    if (const char *ext = eglQueryString(egl, EGL_EXTENSIONS)) {
        if (std::strstr(ext, "EGL_KHR_swap_buffers_with_damage"))
            swapWithDamage = reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(eglGetProcAddress("eglSwapBuffersWithDamageKHR"));
        bufferAge = std::strstr(ext, "EGL_EXT_buffer_age") != nullptr;
    }
    if (const char *v = std::getenv("STILLWATER_APP_DAMAGE")) logDamage = *v && std::strcmp(v, "0") != 0;
    if (const char *v = std::getenv("STILLWATER_APP_PROFILE")) logProfile = *v && std::strcmp(v, "0") != 0;
    // Surfaceless until the first window (Mesa has EGL_KHR_surfaceless_context): Skia's context
    // is made here, once.
    if (!eglMakeCurrent(egl, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
        throw std::runtime_error("EGL has no surfaceless context");
    gpu_ = std::make_unique<stillwater::ui::Gpu>(stillwater::ui::GpuEnv{
        [](const char *name) { return reinterpret_cast<void *>(eglGetProcAddress(name)); },
        [](int level, const std::string &s) { std::cerr << "stillwater-app/skia[" << level << "]: " << s << '\n'; }});
    if (!family_.empty()) gpu_->setUiFamily(family_);
}

stillwater::ui::Gpu &Display::gpu() {
    if (!gpu_) startDrawing();
    return *gpu_;
}

void Display::enableTouch() {
    wantTouch_ = true;
    if (seat) capabilities(seatCaps_);
}

void Display::setUiFamily(const std::string &family) {
    family_ = family;
    if (gpu_) gpu_->setUiFamily(family);
}

Display::~Display() {
    dnd.reset();
    gpu_.reset();
    if (egl != EGL_NO_DISPLAY) {
        eglMakeCurrent(egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (context != EGL_NO_CONTEXT) eglDestroyContext(egl, context);
        eglTerminate(egl);
    }
    if (cursor_) wp_cursor_shape_device_v1_destroy(cursor_);
    if (text_) zwp_text_input_v3_destroy(text_);
    if (texts) zwp_text_input_manager_v3_destroy(texts);
    if (effects) ext_background_effect_manager_v1_destroy(effects);
    if (touch) stillwater_touch_v1_destroy(touch);
    if (idle) zwp_idle_inhibit_manager_v1_destroy(idle);
    if (pointer_) wl_pointer_destroy(pointer_);
    if (touch_) wl_touch_release(touch_);
    if (keyboard_) wl_keyboard_destroy(keyboard_);
    if (compose_) xkb_compose_state_unref(compose_);
    if (composeTable_) xkb_compose_table_unref(composeTable_);
    if (state_) xkb_state_unref(state_);
    if (keymap_) xkb_keymap_unref(keymap_);
    if (xkb_) xkb_context_unref(xkb_);
    if (repeatFd_ >= 0) close(repeatFd_);
    if (decorations) zxdg_decoration_manager_v1_destroy(decorations);
    if (cursors) wp_cursor_shape_manager_v1_destroy(cursors);
    if (scales) wp_fractional_scale_manager_v1_destroy(scales);
    if (viewporter) wp_viewporter_destroy(viewporter);
    if (wm) xdg_wm_base_destroy(wm);
    if (data) wl_data_device_manager_destroy(data);
    if (shm) wl_shm_destroy(shm);
    if (seat) wl_seat_destroy(seat);
    if (compositor) wl_compositor_destroy(compositor);
    if (registry_) wl_registry_destroy(registry_);
    if (display) wl_display_disconnect(display);
}

// ---- Window ----

namespace {
uint64_t nextKey = 1;
}

Window::Window(Display &d, const WindowSpec &spec) : d_(d) {
    width = spec.width;
    height = spec.height;
    resizable = spec.resizable;
    key_ = nextKey++;
    surface = wl_compositor_create_surface(d.compositor);
    static const wl_surface_listener surfaceListener = {
        [](void *, wl_surface *, wl_output *) {}, [](void *, wl_surface *, wl_output *) {},
        [](void *p, wl_surface *, int32_t s) {
            auto &w = *static_cast<Window *>(p);
            if (!w.fractional_) {
                w.scale = std::max(1, s);
                if (w.changed) w.changed();
            }
        },
        [](void *, wl_surface *, uint32_t) {}};
    wl_surface_add_listener(surface, &surfaceListener, this);
    if (d.viewporter) viewport_ = wp_viewporter_get_viewport(d.viewporter, surface);
    if (d.scales && viewport_) {
        fractional_ = wp_fractional_scale_manager_v1_get_fractional_scale(d.scales, surface);
        static const wp_fractional_scale_v1_listener listener = {[](void *p, wp_fractional_scale_v1 *, uint32_t s) {
            auto &w = *static_cast<Window *>(p);
            w.scale = std::max(1.f / 120, s / 120.f);
            if (w.changed) w.changed();
        }};
        wp_fractional_scale_v1_add_listener(fractional_, &listener, this);
    }
    xdg_ = xdg_wm_base_get_xdg_surface(d.wm, surface);
    static const xdg_surface_listener xdgListener = {[](void *p, xdg_surface *s, uint32_t serial) {
        auto &w = *static_cast<Window *>(p);
        xdg_surface_ack_configure(s, serial);
        w.configured = true;
        w.commitOwed_ = true;
        if (w.changed) w.changed();
    }};
    xdg_surface_add_listener(xdg_, &xdgListener, this);
    top_ = xdg_surface_get_toplevel(xdg_);
    static const xdg_toplevel_listener topListener = {
        [](void *p, xdg_toplevel *, int32_t w, int32_t h, wl_array *states) {
            auto &win = *static_cast<Window *>(p);
            if (w > 0) win.width = w;
            if (h > 0) win.height = h;
            win.maximized = win.fullscreen = false;
            win.activated = false;
            const uint32_t *st = static_cast<const uint32_t *>(states->data);
            for (size_t i = 0; i < states->size / sizeof(uint32_t); ++i) {
                if (st[i] == XDG_TOPLEVEL_STATE_MAXIMIZED || st[i] == XDG_TOPLEVEL_STATE_FULLSCREEN) win.maximized = true;
                if (st[i] == XDG_TOPLEVEL_STATE_FULLSCREEN) win.fullscreen = true;
                if (st[i] == XDG_TOPLEVEL_STATE_ACTIVATED) win.activated = true;
            }
        },
        [](void *p, xdg_toplevel *) {
            auto &w = *static_cast<Window *>(p);
            if (w.closeRequested) w.closeRequested();
        },
        [](void *, xdg_toplevel *, int32_t, int32_t) {}, [](void *, xdg_toplevel *, wl_array *) {}};
    xdg_toplevel_add_listener(top_, &topListener, this);
    xdg_toplevel_set_app_id(top_, spec.appId.c_str());
    xdg_toplevel_set_title(top_, spec.title.c_str());
    xdg_toplevel_set_min_size(top_, spec.minWidth, spec.minHeight);
    if (!spec.resizable) {
        xdg_toplevel_set_min_size(top_, spec.width, spec.height);
        xdg_toplevel_set_max_size(top_, spec.width, spec.height);
    }
    if (d.decorations) {
        decoration_ = zxdg_decoration_manager_v1_get_toplevel_decoration(d.decorations, top_);
        static const zxdg_toplevel_decoration_v1_listener listener = {[](void *, zxdg_toplevel_decoration_v1 *, uint32_t) {}};
        zxdg_toplevel_decoration_v1_add_listener(decoration_, &listener, this);
        zxdg_toplevel_decoration_v1_set_mode(decoration_, ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    }
    d.gpu();  // EGL, before its first surface
    egl_ = wl_egl_window_create(surface, std::max(1, width), std::max(1, height));
    es_ = eglCreateWindowSurface(d.egl, d.config, reinterpret_cast<EGLNativeWindowType>(egl_), nullptr);
    if (es_ == EGL_NO_SURFACE) throw std::runtime_error("cannot create the window's EGL surface");
    wl_surface_commit(surface);
    d.windows_.push_back(this);
}

SkSurface *Window::begin() {
    const int w = std::max(1, int(std::ceil(width * scale)));
    const int h = std::max(1, int(std::ceil(height * scale)));
    const bool fresh = resized_ = w != bw_ || h != bh_;
    if (fresh) {
        bw_ = w;
        bh_ = h;
        wl_egl_window_resize(egl_, w, h, 0, 0);
    }
    if (!eglMakeCurrent(d_.egl, es_, es_, d_.context)) throw std::runtime_error("cannot make the window current");
    eglSwapInterval(d_.egl, 0);
    // The buffer is scaled down to the window's logical size (fractional scale), else the integer scale.
    if (viewport_) {
        wl_surface_set_buffer_scale(surface, 1);
        wp_viewport_set_destination(viewport_, width, height);
    } else
        wl_surface_set_buffer_scale(surface, int(scale));
    xdg_surface_set_window_geometry(xdg_, 0, 0, width, height);
    glViewport(0, 0, bw_, bh_);
    auto *s = d_.gpu().begin(key_, 0, 0x8058, bw_, bh_, fresh, true);
    if (!s) throw std::runtime_error("Skia cannot wrap the window's framebuffer");
    return s;
}

int Window::bufferAge() const {
    if (!d_.bufferAge) return 0;
    EGLint age = 0;
    if (!eglQuerySurface(d_.egl, es_, EGL_BUFFER_AGE_EXT, &age)) return 0;
    return stillwater::ui::kit::backHasSize(d_.egl, es_, bw_, bh_) ? int(age) : 0;
}

SkCanvas *Window::record() {
    const int w = std::max(1, int(std::ceil(width * scale)));
    const int h = std::max(1, int(std::ceil(height * scale)));
    // Recorded in device px with the scale on the canvas: the picture plays back 1:1.
    SkCanvas *c = damage_.begin(float(w), float(h), 1.f);
    c->scale(scale, scale);
    return c;
}

// The callback of the next commit: ready() says no until it has come.
void Window::askFrame() {
    framePending = true;
    frame_ = wl_surface_frame(surface);
    static const wl_callback_listener listener = {[](void *p, wl_callback *cb, uint32_t) {
        auto &w = *static_cast<Window *>(p);
        wl_callback_destroy(cb);
        w.frame_ = nullptr;
        w.framePending = false;
    }};
    wl_callback_add_listener(frame_, &listener, this);
}

bool Window::present(const std::function<void(SkSurface *)> &onSurface) {
    using clock = std::chrono::steady_clock;
    const auto ms = [](clock::time_point a, clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    const auto t0 = clock::now();
    SkSurface *s = begin();  // current first: the buffer's age is this surface's
    if (onSurface) onSurface(s);
    const SkRegion &repaint = damage_.end(bufferAge());
    const auto t1 = clock::now();
    if (repaint.isEmpty()) {
        timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const uint64_t now = uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec / 1000000);
        empties_ = now < restUntil + 150 ? empties_ + 1 : 1;
        // Many in a row: a callback after all, which doesn't come while the window is hidden, so nor does the next frame.
        const bool ask = nothingNew() && !framePending;
        if (ask) askFrame();
        if (commitOwed_ || ask) wl_surface_commit(surface);
        commitOwed_ = false;
        restUntil = now + 16;
        return false;
    }
    empties_ = 0;
    std::vector<int> rects;
    damage_.paint(s, rects);
    d_.gpu().end(s);
    const auto t2 = clock::now();
    if (d_.logDamage) {
        long area = 0;
        for (size_t i = 0; i + 3 < rects.size(); i += 4) area += long(rects[i + 2]) * rects[i + 3];
        std::fprintf(stderr, "stillwater-app: damage %ld of %ld px in %zu rects\n", area, long(bw_) * bh_, rects.size() / 4);
    }
    commitOwed_ = false;
    askFrame();
    const bool wrongSize = resized_ && !stillwater::ui::kit::backHasSize(d_.egl, es_, bw_, bh_);
    const bool ok = d_.swapWithDamage && !rects.empty()
                        ? d_.swapWithDamage(d_.egl, es_, rects.data(), EGLint(rects.size() / 4))
                        : eglSwapBuffers(d_.egl, es_);
    if (!ok) throw std::runtime_error("EGL swap failed");
    if (wrongSize) {  // seen in a buffer of the old size: once more, whole
        damage_.invalidate();
        if (changed) changed();
    }
    if (d_.logProfile)
        std::fprintf(stderr, "stillwater-app: profile damage %.2f replay %.2f swap %.2f\n", ms(t0, t1), ms(t1, t2), ms(t2, clock::now()));
    return true;
}

void Window::move(uint32_t serial) {
    if (d_.seat && serial) xdg_toplevel_move(top_, d_.seat, serial);
}

void Window::resize(uint32_t serial, uint32_t edges) {
    if (resizable && d_.seat && serial && edges) xdg_toplevel_resize(top_, d_.seat, serial, edges);
}

void Window::setMaximized(bool on) {
    if (on) xdg_toplevel_set_maximized(top_);
    else xdg_toplevel_unset_maximized(top_);
}

void Window::setFullscreen(bool on) {
    if (on) xdg_toplevel_set_fullscreen(top_, nullptr);
    else xdg_toplevel_unset_fullscreen(top_);
}

void Window::setMinSize(int w, int h) {
    if (w == minW_ && h == minH_) return;
    minW_ = w, minH_ = h;
    xdg_toplevel_set_min_size(top_, w, h);
    commitOwed_ = true;
    if (configured && !framePending) wl_surface_commit(surface), commitOwed_ = false;
}

void Window::keepAwake(bool on) {
    if (on == (awake_ != nullptr) || !d_.idle) return;
    if (on) awake_ = zwp_idle_inhibit_manager_v1_create_inhibitor(d_.idle, surface);
    else zwp_idle_inhibitor_v1_destroy(awake_), awake_ = nullptr;
}

void Window::minimize() { xdg_toplevel_set_minimized(top_); }

void Window::setRegions(bool glass, Box opaque) {
    if (regionsSet_ && glass == glassSet_ && opaque == opaqueSet_ && regionW_ == width && regionH_ == height) return;
    regionsSet_ = true, glassSet_ = glass, opaqueSet_ = opaque, regionW_ = width, regionH_ = height;
    wl_region *o = wl_compositor_create_region(d_.compositor);
    if (!glass) wl_region_add(o, 0, 0, width, height);
    else if (opaque.w > 0 && opaque.h > 0) wl_region_add(o, opaque.x, opaque.y, opaque.w, opaque.h);
    wl_surface_set_opaque_region(surface, o);
    wl_region_destroy(o);
    commitOwed_ = true;
    if (!d_.effects) return;
    if (!effect_) effect_ = ext_background_effect_manager_v1_get_background_effect(d_.effects, surface);
    if (glass) {
        // All of it: the compositor glasses the whole window (one rim, one lens); the frame paints
        // its opaque parts over the glass.
        wl_region *b = wl_compositor_create_region(d_.compositor);
        wl_region_add(b, 0, 0, width, height);
        ext_background_effect_surface_v1_set_blur_region(effect_, b);
        wl_region_destroy(b);
    } else {
        ext_background_effect_surface_v1_set_blur_region(effect_, nullptr);
    }
}

void Window::touch(std::vector<stillwater::ui::kit::Ui::TouchArea> areas) {
    touchAreas_.update(d_.touch, d_.compositor, surface, std::move(areas));
}

void Window::setTitle(const std::string &title) { xdg_toplevel_set_title(top_, title.c_str()); }

void Window::setParent(const Window *parent) { xdg_toplevel_set_parent(top_, parent ? parent->top_ : nullptr); }

Window::~Window() {
    auto &v = d_.windows_;
    v.erase(std::remove(v.begin(), v.end(), this), v.end());
    if (d_.pointerWin_ == this) d_.pointerWin_ = nullptr;
    if (d_.keyWin_ == this) {
        d_.keyWin_ = nullptr;
        d_.cancelRepeat();
    }
    if (d_.textWin_ == this) d_.textWin_ = nullptr;
    if (d_.dnd) d_.dnd->forget(this);
    d_.gpu().forget(key_);
    eglMakeCurrent(d_.egl, EGL_NO_SURFACE, EGL_NO_SURFACE, d_.context);
    if (es_ != EGL_NO_SURFACE) eglDestroySurface(d_.egl, es_);
    if (egl_) wl_egl_window_destroy(egl_);
    if (frame_) wl_callback_destroy(frame_);
    if (decoration_) zxdg_toplevel_decoration_v1_destroy(decoration_);
    if (effect_) ext_background_effect_surface_v1_destroy(effect_);
    touchAreas_.end();
    if (awake_) zwp_idle_inhibitor_v1_destroy(awake_);
    if (fractional_) wp_fractional_scale_v1_destroy(fractional_);
    if (viewport_) wp_viewport_destroy(viewport_);
    if (top_) xdg_toplevel_destroy(top_);
    if (xdg_) xdg_surface_destroy(xdg_);
    if (surface) wl_surface_destroy(surface);
    wl_display_flush(d_.display);
}

}  // namespace swapp
