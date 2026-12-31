#pragma once
#include "wl/display.hpp"
#include "pointer-gestures-unstable-v1-client-protocol.h"
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <string>
namespace files::wl {
class Input {
public:
    explicit Input(Display &); ~Input();
    std::function<void(double, double)> motion;
    std::function<void()> leave;
    std::function<void()> modsChanged;  // Shift/Ctrl/Alt/Logo went down or up
    std::function<void(uint32_t, bool, uint32_t)> button;
    std::function<void(double, double, int, int, uint32_t, bool)> scroll;
    std::function<void(uint32_t fingers)> pinchBegin;
    std::function<void(double scale, double dx, double dy)> pinchUpdate;
    std::function<void(bool cancelled)> pinchEnd;
    std::function<void(uint32_t, uint32_t, const std::string &)> key;
    std::function<void(const std::string &, const std::string &, uint32_t, uint32_t)> edit;
    std::function<void(int32_t id, double x, double y, uint32_t serial)> touchDown;
    std::function<void(int32_t id, double x, double y)> touchMotion;
    std::function<void(int32_t id)> touchUp;
    std::function<void()> touchCancel;
    uint32_t mods() const { return mods_; }
    // The serial of the last key or button press: what wl_data_device_set_selection asks for
    uint32_t serial() const { return lastSerial_; }
    int repeatFd() const { return repeatFd_; }
    void repeat();
    void cursor(uint32_t shape);
    void hideCursor();  // no pointer picture until the next cursor()
    void textFocus(bool enabled, bool password, const std::string &, size_t cursor, int x, int y);
private:
    void capabilities(uint32_t);
    void keyEvent(uint32_t code, bool pressed);
    void emitKey(uint32_t code, bool composing);
    void cancelRepeat();
    void axisFrame();
    void commitFocus();
    Display &wl_;
    wl_pointer *pointer_ = nullptr;
    wl_touch *touch_ = nullptr;
    zwp_pointer_gesture_pinch_v1 *pinch_ = nullptr;
    wl_keyboard *keyboard_ = nullptr;
    wp_cursor_shape_device_v1 *cursor_ = nullptr;
    zwp_text_input_v3 *text_ = nullptr;
    xkb_context *xkb_ = nullptr;
    xkb_keymap *keymap_ = nullptr;
    xkb_state *state_ = nullptr;
    xkb_compose_table *composeTable_ = nullptr;
    xkb_compose_state *compose_ = nullptr;
    int repeatFd_ = -1, repeatRate_ = 25, repeatDelay_ = 600;
    uint32_t repeatCode_ = 0, enterSerial_ = 0, shape_ = 0, mods_ = 0;
    double axisX_ = 0, axisY_ = 0;
    int value120X_ = 0, value120Y_ = 0;
    uint32_t axisSource_ = WL_POINTER_AXIS_SOURCE_WHEEL;
    bool axisStop_ = false;
    bool textEntered_ = false, focus_ = false, password_ = false, enabled_ = false;
    std::string surrounding_, pendingPreedit_, pendingCommit_;
    size_t textCursor_ = 0;
    int rectX_ = 0, rectY_ = 0;
    uint32_t before_ = 0, after_ = 0, commitSerial_ = 0, lastSerial_ = 0;
};
}  // namespace files::wl
