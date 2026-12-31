#include "wl/input.hpp"
#include "stillwater/plugin.h"
#include <algorithm>
#include <clocale>
#include <cstdlib>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <stdexcept>
namespace files::wl {
Input::Input(Display &wl) : wl_(wl) {
    repeatFd_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (repeatFd_ < 0) throw std::runtime_error("Cannot create keyboard repeat timer");
    xkb_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!xkb_) throw std::runtime_error("Cannot create xkb context");
    std::setlocale(LC_CTYPE, "");
    composeTable_ = xkb_compose_table_new_from_locale(xkb_, std::setlocale(LC_CTYPE, nullptr), XKB_COMPOSE_COMPILE_NO_FLAGS);
    if (composeTable_) compose_ = xkb_compose_state_new(composeTable_, XKB_COMPOSE_STATE_NO_FLAGS);
    wl.seatChanged = [this](uint32_t caps) { capabilities(caps); };
    capabilities(wl.seatCaps);  // said already, perhaps
    if (wl.texts && wl.seat) {
        text_ = zwp_text_input_manager_v3_get_text_input(wl.texts, wl.seat);
        static const zwp_text_input_v3_listener listener = {
            [](void *p, zwp_text_input_v3 *, wl_surface *s) {
                auto &i = *static_cast<Input *>(p); i.textEntered_ = s == i.wl_.surface; i.commitFocus();
            },
            [](void *p, zwp_text_input_v3 *, wl_surface *) {
                auto &i = *static_cast<Input *>(p); i.textEntered_ = false; i.enabled_ = false;
                i.pendingCommit_.clear(); i.pendingPreedit_.clear(); i.before_ = i.after_ = 0;
                if (i.edit) i.edit("", "", 0, 0);
            },
            [](void *p, zwp_text_input_v3 *, const char *s, int32_t, int32_t) { static_cast<Input *>(p)->pendingPreedit_ = s ? s : ""; },
            [](void *p, zwp_text_input_v3 *, const char *s) { static_cast<Input *>(p)->pendingCommit_ = s ? s : ""; },
            [](void *p, zwp_text_input_v3 *, uint32_t before, uint32_t after) { auto &i = *static_cast<Input *>(p); i.before_ = before; i.after_ = after; },
            [](void *p, zwp_text_input_v3 *, uint32_t serial) {
                auto &i = *static_cast<Input *>(p);
                if (serial == i.commitSerial_ && i.enabled_ && i.edit) i.edit(i.pendingCommit_, i.pendingPreedit_, i.before_, i.after_);
                i.pendingCommit_.clear(); i.pendingPreedit_.clear(); i.before_ = i.after_ = 0;
            }};
        zwp_text_input_v3_add_listener(text_, &listener, this);
    }
}
void Input::capabilities(uint32_t caps) {
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer_) {
        pointer_ = wl_seat_get_pointer(wl_.seat);
        if (wl_.cursors) cursor_ = wp_cursor_shape_manager_v1_get_pointer(wl_.cursors, pointer_);
        static const wl_pointer_listener listener = {
            [](void *p, wl_pointer *, uint32_t serial, wl_surface *, wl_fixed_t x, wl_fixed_t y) {
                auto &i = *static_cast<Input *>(p); i.enterSerial_ = serial; i.shape_ = 0;
                if (i.motion) i.motion(wl_fixed_to_double(x), wl_fixed_to_double(y));
                if (!i.shape_) i.cursor(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
            },
            [](void *p, wl_pointer *, uint32_t, wl_surface *) { auto &i = *static_cast<Input *>(p); i.enterSerial_ = 0; if (i.leave) i.leave(); },
            [](void *p, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) { auto &i = *static_cast<Input *>(p); if (i.motion) i.motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); },
            [](void *p, wl_pointer *, uint32_t serial, uint32_t, uint32_t b, uint32_t state) { auto &i = *static_cast<Input *>(p); i.lastSerial_ = serial; if (i.button) i.button(b, state == WL_POINTER_BUTTON_STATE_PRESSED, serial); },
            [](void *p, wl_pointer *ptr, uint32_t, uint32_t axis, wl_fixed_t value) {
                auto &i = *static_cast<Input *>(p);
                if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) i.axisY_ += wl_fixed_to_double(value);
                else if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL) i.axisX_ += wl_fixed_to_double(value);
                if (wl_pointer_get_version(ptr) < 5) i.axisFrame();
            },
            [](void *p, wl_pointer *) { static_cast<Input *>(p)->axisFrame(); },
            [](void *p, wl_pointer *, uint32_t source) { static_cast<Input *>(p)->axisSource_ = source; },
            [](void *p, wl_pointer *, uint32_t, uint32_t axis) {
                auto &i = *static_cast<Input *>(p);
                if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL || axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL) i.axisStop_ = true;
            },
            [](void *p, wl_pointer *ptr, uint32_t axis, int32_t value) {
                auto &i = *static_cast<Input *>(p);
                if (wl_pointer_get_version(ptr) < 8) {
                    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) i.value120Y_ += value * 120;
                    else if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL) i.value120X_ += value * 120;
                }
            },
            [](void *p, wl_pointer *, uint32_t axis, int32_t value) {
                auto &i = *static_cast<Input *>(p);
                if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) i.value120Y_ += value;
                else if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL) i.value120X_ += value;
            },
            [](void *, wl_pointer *, uint32_t, uint32_t) {}};
        wl_pointer_add_listener(pointer_, &listener, this);
        if (wl_.gestures) {
            pinch_ = zwp_pointer_gestures_v1_get_pinch_gesture(wl_.gestures, pointer_);
            static const zwp_pointer_gesture_pinch_v1_listener pinchListener = {
                [](void *p, zwp_pointer_gesture_pinch_v1 *, uint32_t, uint32_t, wl_surface *, uint32_t fingers) {
                    auto &i = *static_cast<Input *>(p);
                    if (i.pinchBegin) i.pinchBegin(fingers);
                },
                [](void *p, zwp_pointer_gesture_pinch_v1 *, uint32_t, wl_fixed_t dx, wl_fixed_t dy, wl_fixed_t scale, wl_fixed_t) {
                    auto &i = *static_cast<Input *>(p);
                    if (i.pinchUpdate) i.pinchUpdate(wl_fixed_to_double(scale), wl_fixed_to_double(dx), wl_fixed_to_double(dy));
                },
                [](void *p, zwp_pointer_gesture_pinch_v1 *, uint32_t, uint32_t, int32_t cancelled) {
                    auto &i = *static_cast<Input *>(p);
                    if (i.pinchEnd) i.pinchEnd(cancelled != 0);
                }
            };
            zwp_pointer_gesture_pinch_v1_add_listener(pinch_, &pinchListener, this);
        }
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && pointer_) {
        if (pinch_) { zwp_pointer_gesture_pinch_v1_destroy(pinch_); pinch_ = nullptr; }
        if (cursor_) wp_cursor_shape_device_v1_destroy(cursor_);
        cursor_ = nullptr; wl_pointer_destroy(pointer_); pointer_ = nullptr; if (leave) leave();
    }
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !touch_) {
        touch_ = wl_seat_get_touch(wl_.seat);
        static const wl_touch_listener touchListener = {
            [](void *p, wl_touch *, uint32_t serial, uint32_t, wl_surface *, int32_t id, wl_fixed_t x, wl_fixed_t y) {
                auto &i = *static_cast<Input *>(p);
                i.lastSerial_ = serial;
                if (i.touchDown) i.touchDown(id, wl_fixed_to_double(x), wl_fixed_to_double(y), serial);
            },
            [](void *p, wl_touch *, uint32_t, uint32_t, int32_t id) {
                auto &i = *static_cast<Input *>(p);
                if (i.touchUp) i.touchUp(id);
            },
            [](void *p, wl_touch *, uint32_t, int32_t id, wl_fixed_t x, wl_fixed_t y) {
                auto &i = *static_cast<Input *>(p);
                if (i.touchMotion) i.touchMotion(id, wl_fixed_to_double(x), wl_fixed_to_double(y));
            },
            [](void *, wl_touch *) {},
            [](void *p, wl_touch *) {
                auto &i = *static_cast<Input *>(p);
                if (i.touchCancel) i.touchCancel();
            },
            [](void *, wl_touch *, int32_t, wl_fixed_t, wl_fixed_t) {},
            [](void *, wl_touch *, int32_t, wl_fixed_t) {},
        };
        wl_touch_add_listener(touch_, &touchListener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_TOUCH) && touch_) {
        wl_touch_release(touch_);
        touch_ = nullptr;
        if (touchCancel) touchCancel();
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard_) {
        keyboard_ = wl_seat_get_keyboard(wl_.seat);
        static const wl_keyboard_listener listener = {
            [](void *p, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
                auto &i = *static_cast<Input *>(p); i.cancelRepeat();
                if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size) {
                    void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
                    if (map != MAP_FAILED) {
                        auto *km = xkb_keymap_new_from_buffer(i.xkb_, static_cast<const char *>(map), size - 1, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
                        munmap(map, size);
                        if (km) { if (i.state_) xkb_state_unref(i.state_); if (i.keymap_) xkb_keymap_unref(i.keymap_); i.keymap_ = km; i.state_ = xkb_state_new(km); }
                    }
                }
                close(fd);
            },
            [](void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {},
            [](void *p, wl_keyboard *, uint32_t, wl_surface *) { auto &i = *static_cast<Input *>(p); i.cancelRepeat(); if (i.compose_) xkb_compose_state_reset(i.compose_); },
            [](void *p, wl_keyboard *, uint32_t serial, uint32_t, uint32_t code, uint32_t state) { auto &i = *static_cast<Input *>(p); i.lastSerial_ = serial; i.keyEvent(code + 8, state == WL_KEYBOARD_KEY_STATE_PRESSED); },
            [](void *p, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
                auto &i = *static_cast<Input *>(p); if (!i.state_) return;
                xkb_state_update_mask(i.state_, dep, lat, lock, 0, 0, group);
                const uint32_t before = i.mods_;
                i.mods_ = 0;
                if (xkb_state_mod_name_is_active(i.state_, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) i.mods_ |= MS_MOD_SHIFT;
                if (xkb_state_mod_name_is_active(i.state_, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) i.mods_ |= MS_MOD_CTRL;
                if (xkb_state_mod_name_is_active(i.state_, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) i.mods_ |= MS_MOD_ALT;
                if (xkb_state_mod_name_is_active(i.state_, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0) i.mods_ |= MS_MOD_LOGO;
                if (i.mods_ != before && i.modsChanged) i.modsChanged();
            },
            [](void *p, wl_keyboard *, int32_t rate, int32_t delay) { auto &i = *static_cast<Input *>(p); i.repeatRate_ = rate; i.repeatDelay_ = delay; i.cancelRepeat(); }};
        wl_keyboard_add_listener(keyboard_, &listener, this);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && keyboard_) {
        cancelRepeat(); wl_keyboard_destroy(keyboard_); keyboard_ = nullptr;
    }
}
void Input::axisFrame() {
    if ((axisX_ || axisY_ || value120X_ || value120Y_ || axisStop_) && scroll) {
        scroll(axisX_, axisY_, value120X_, value120Y_, axisSource_, axisStop_);
    }
    axisX_ = 0; axisY_ = 0; value120X_ = 0; value120Y_ = 0; axisStop_ = false;
}
void Input::cancelRepeat() { repeatCode_ = 0; itimerspec t{}; timerfd_settime(repeatFd_, 0, &t, nullptr); uint64_t n; while (read(repeatFd_, &n, sizeof(n)) > 0) {} }
void Input::keyEvent(uint32_t code, bool pressed) {
    if (!pressed) { if (code == repeatCode_) cancelRepeat(); return; }
    if (!state_) return;
    emitKey(code, true);
    if (repeatRate_ > 0 && xkb_keymap_key_repeats(keymap_, code)) {
        repeatCode_ = code; itimerspec t{};
        const int ms = std::max(1, repeatDelay_);
        t.it_value = {ms / 1000, (ms % 1000) * 1000000L};
        t.it_interval = {0, 1000000000L / std::clamp(repeatRate_, 1, 1000)};
        timerfd_settime(repeatFd_, 0, &t, nullptr);
    }
}
void Input::emitKey(uint32_t code, bool composing) {
    uint32_t sym = xkb_state_key_get_one_sym(state_, code);
    std::string utf8; char buf[128]{};
    if (compose_ && composing && !(mods_ & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_LOGO))) {
        xkb_compose_state_feed(compose_, sym);
        switch (xkb_compose_state_get_status(compose_)) {
        case XKB_COMPOSE_COMPOSING: return;
        case XKB_COMPOSE_CANCELLED: xkb_compose_state_reset(compose_); return;
        case XKB_COMPOSE_COMPOSED:
            xkb_compose_state_get_utf8(compose_, buf, sizeof(buf)); utf8 = buf; sym = xkb_compose_state_get_one_sym(compose_); xkb_compose_state_reset(compose_); break;
        default: break;
        }
    }
    if (utf8.empty()) { xkb_state_key_get_utf8(state_, code, buf, sizeof(buf)); utf8 = buf; }
    if (key) key(sym, mods_, utf8);
}
void Input::repeat() { uint64_t n = 0; if (read(repeatFd_, &n, sizeof(n)) > 0 && repeatCode_ && state_) for (uint64_t j = 0; j < std::min(n, uint64_t(8)); ++j) emitKey(repeatCode_, false); }
void Input::cursor(uint32_t shape) {
    if (cursor_ && enterSerial_ && shape_ != shape) { wp_cursor_shape_device_v1_set_shape(cursor_, enterSerial_, shape); shape_ = shape; }
}
void Input::hideCursor() {
    if (pointer_ && enterSerial_ && shape_ != ~0u) { wl_pointer_set_cursor(pointer_, enterSerial_, nullptr, 0, 0); shape_ = ~0u; }
}
void Input::textFocus(bool focus, bool password, const std::string &s, size_t cur, int x, int y) {
    if (focus_ == focus && password_ == password && surrounding_ == s && textCursor_ == cur && rectX_ == x && rectY_ == y) return;
    const bool reset = focus_ != focus || password_ != password;
    focus_ = focus; password_ = password; surrounding_ = s; textCursor_ = cur; rectX_ = x; rectY_ = y;
    if (reset && enabled_ && text_) { zwp_text_input_v3_disable(text_); zwp_text_input_v3_commit(text_); ++commitSerial_; enabled_ = false; }
    commitFocus();
}
void Input::commitFocus() {
    if (!text_ || !textEntered_) return;
    if (focus_) {
        if (!enabled_) zwp_text_input_v3_enable(text_);
        zwp_text_input_v3_set_content_type(text_, password_ ? ZWP_TEXT_INPUT_V3_CONTENT_HINT_HIDDEN_TEXT | ZWP_TEXT_INPUT_V3_CONTENT_HINT_SENSITIVE_DATA : ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE,
            password_ ? ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD : ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
        if (!password_ && surrounding_.size() <= 4000) zwp_text_input_v3_set_surrounding_text(text_, surrounding_.c_str(), int(textCursor_), int(textCursor_));
        else zwp_text_input_v3_set_surrounding_text(text_, "", 0, 0);
        zwp_text_input_v3_set_cursor_rectangle(text_, rectX_, rectY_, 1, 24);
    } else if (enabled_) zwp_text_input_v3_disable(text_);
    else return;
    enabled_ = focus_; zwp_text_input_v3_commit(text_); ++commitSerial_;
}
Input::~Input() {
    wl_.seatChanged = nullptr;
    if (pinch_) zwp_pointer_gesture_pinch_v1_destroy(pinch_);
    if (text_) zwp_text_input_v3_destroy(text_);
    if (cursor_) wp_cursor_shape_device_v1_destroy(cursor_);
    if (touch_) wl_touch_release(touch_);
    if (pointer_) wl_pointer_destroy(pointer_);
    if (keyboard_) wl_keyboard_destroy(keyboard_);
    if (compose_) xkb_compose_state_unref(compose_);
    if (composeTable_) xkb_compose_table_unref(composeTable_);
    if (state_) xkb_state_unref(state_);
    if (keymap_) xkb_keymap_unref(keymap_);
    if (xkb_) xkb_context_unref(xkb_);
    if (repeatFd_ >= 0) close(repeatFd_);
}
}  // namespace files::wl
