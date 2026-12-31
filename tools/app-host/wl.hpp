// stillwater-app's Wayland side: one connection, one EGL context, any number of windows (an app's
// xdg_toplevels), the seat's pointer and keyboard routed to the window they are over or focused on,
// and the input method (zwp_text_input_v3): enabled while a field has the keyboard, told the text
// around the caret, the caret's rectangle and whether it is multi-line; its compositions and
// commits come back for the window it entered.
// Adapted from Settings' wl/ (which has one window).
#pragma once

#include "dnd.hpp"
#include "ui/kit/frame_damage.hpp"
#include "ui/kit/touch_areas.hpp"
#include "ui/skia_gpu.hpp"
#include <map>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

#include "cursor-shape-v1-client-protocol.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

class SkSurface;

namespace swapp {

class Display;

struct WindowSpec {
    std::string appId, title;
    int width = 480, height = 560, minWidth = 240, minHeight = 160;
    bool resizable = true;
};

class Window {
public:
    Window(Display &d, const WindowSpec &spec);
    ~Window();
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    wl_surface *surface = nullptr;
    int width = 0, height = 0;  // logical px
    float scale = 1;
    bool configured = false;
    bool framePending = false;  // a frame callback is out: paint when it comes back
    // A present() that swapped nothing has no frame callback to wait for: the next paint waits
    // until then (CLOCK_MONOTONIC ms, about one refresh) instead.
    uint64_t restUntil = 0;
    bool ready(uint64_t nowMs) const { return configured && !framePending && nowMs >= restUntil; }
    // The last frames (a quarter of a second of them, one after another) changed nothing.
    bool nothingNew() const { return empties_ >= 16; }
    std::function<void()> changed;       // configured, resized, scale changed
    std::function<void()> closeRequested;  // the compositor's close

    // One frame, drawn with damage (ui/kit/frame_damage.hpp, as Settings does):
    //   record()   a canvas to draw the whole window on, in logical px (the device scale already
    //              applied, so kit::pixelOffset snaps to device pixels); it records, draws nothing
    //   present()  repaints only the 32 px tiles whose drawing changed since the last frame, plus
    //              what the back buffer missed (EGL_EXT_buffer_age), and tells the compositor just
    //              those (eglSwapBuffersWithDamageKHR). A frame that changed nothing isn't swapped
    //              (no frame callback; a pending configure ack or region is still committed).
    //              True when it swapped.
    SkCanvas *record();
    bool present(const std::function<void(SkSurface *)> &onSurface = {});
    void move(uint32_t serial);  // xdg_toplevel.move with the press's serial
    // xdg_toplevel.resize with the press's serial: `edges` the xdg resize_edge bits (1 top, 2 bottom,
    // 4 left, 8 right). Only a resizable window.
    void resize(uint32_t serial, uint32_t edges);
    bool resizable = true;
    void setTitle(const std::string &title);
    void setParent(const Window *parent);  // a dialog over `parent` (nullptr: none)
    bool maximized = false;                // the last configure said so (full screen counts)
    bool fullscreen = false;               // the same
    bool activated = true;
    void setMaximized(bool on);
    void setFullscreen(bool on);
    void setMinSize(int w, int h);
    void keepAwake(bool on);  // the screens stay on while it shows (idle-inhibit)
    void minimize();
    // A framed window's look (frame.hpp): blur behind all of it (`glass`) and the part that is
    // opaque (logical px; w 0 none). Applied with the next commit; repeated values are skipped.
    struct Box {
        int x = 0, y = 0, w = 0, h = 0;
        bool operator==(const Box &) const = default;
    };
    void setRegions(bool glass, Box opaque);
    // Where a finger drags at once: after each ui.end().
    void touch(std::vector<stillwater::ui::kit::Ui::TouchArea> areas);

private:
    Display &d_;
    xdg_surface *xdg_ = nullptr;
    xdg_toplevel *top_ = nullptr;
    wp_viewport *viewport_ = nullptr;
    wp_fractional_scale_v1 *fractional_ = nullptr;
    zxdg_toplevel_decoration_v1 *decoration_ = nullptr;
    ext_background_effect_surface_v1 *effect_ = nullptr;
    stillwater::ui::kit::TouchAreas touchAreas_;
    zwp_idle_inhibitor_v1 *awake_ = nullptr;
    int minW_ = 0, minH_ = 0;
    bool regionsSet_ = false, glassSet_ = false;
    Box opaqueSet_;
    int regionW_ = 0, regionH_ = 0;
    wl_egl_window *egl_ = nullptr;
    EGLSurface es_ = EGL_NO_SURFACE;
    wl_callback *frame_ = nullptr;
    int empties_ = 0;  // nothingNew()
    void askFrame();
    int bw_ = 0, bh_ = 0;  // the buffer's size (device px)
    bool resized_ = false;  // the frame begun is the first at this size
    stillwater::ui::kit::FrameDamage damage_;
    bool commitOwed_ = false;  // a configure ack or a region waits for a commit
    SkSurface *begin();        // makes the EGL surface current; the back buffer as a Skia surface
    int bufferAge() const;
    uint64_t key_ = 0;     // its Skia surface in the shared Gpu
    friend class Display;
};

class Display {
public:
    Display();
    ~Display();
    Display(const Display &) = delete;
    Display &operator=(const Display &) = delete;

    wl_display *display = nullptr;
    wl_compositor *compositor = nullptr;
    wl_seat *seat = nullptr;
    wl_shm *shm = nullptr;  // the drag icon's buffer
    wl_data_device_manager *data = nullptr;
    std::unique_ptr<TextDnd> dnd;  // drag and drop of text (dnd.hpp)
    xdg_wm_base *wm = nullptr;
    wp_viewporter *viewporter = nullptr;
    wp_fractional_scale_manager_v1 *scales = nullptr;
    wp_cursor_shape_manager_v1 *cursors = nullptr;
    zxdg_decoration_manager_v1 *decorations = nullptr;
    zwp_text_input_manager_v3 *texts = nullptr;
    ext_background_effect_manager_v1 *effects = nullptr;
    stillwater_touch_v1 *touch = nullptr;
    zwp_idle_inhibit_manager_v1 *idle = nullptr;
    bool blur = false;  // the compositor blurs behind a surface that asks (its capabilities)
    PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC swapWithDamage = nullptr;  // EGL_KHR_swap_buffers_with_damage
    bool bufferAge = false;                                       // EGL_EXT_buffer_age
    bool logProfile = false;  // STILLWATER_APP_PROFILE=1: each frame's stages (ms) on stderr
    bool logDamage = false;  // STILLWATER_APP_DAMAGE=1: each present's repainted area on stderr

    EGLDisplay egl = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
    stillwater::ui::Gpu &gpu();        // made at the first call, with EGL; throws without them
    bool drawing() const { return gpu_ != nullptr; }
    void setUiFamily(const std::string &family);  // for gpu(), now or when it's made

    // Input, for the window it concerns (logical px in that window).
    std::function<void(Window *, double, double)> motion;
    std::function<void(Window *)> leave;
    std::function<void(Window *, uint32_t button, bool down, uint32_t serial)> button;
    std::function<void(Window *, double dx, double dy, int v120, uint32_t source)> scroll;
    std::function<void(Window *, int32_t id, double x, double y, uint32_t serial)> touchDown;
    std::function<void(Window *, int32_t id, double x, double y)> touchMotion;
    std::function<void(Window *, int32_t id)> touchUp;
    std::function<void(Window *)> touchCancel;
    void enableTouch();
    std::function<void(Window *, uint32_t sym, uint32_t mods, const std::string &utf8)> key;
    // A key let go (no repeat, no text): for an app that tracks what is held (Space, Shift, Alt).
    std::function<void(Window *, uint32_t sym, uint32_t mods)> keyUp;
    std::function<void(Window *, bool)> keyboardFocus;

    // The input method's state at one `done`: delete `before`/`after` bytes around the caret, insert
    // `commit`, then show `preedit` (its caret `preeditCursor` bytes in, -1 hidden).
    struct Ime {
        std::string commit, preedit;
        int32_t preeditCursor = -1;
        uint32_t before = 0, after = 0;
    };
    std::function<void(Window *, const Ime &)> ime;
    // What has the keyboard in `w` now (enabled false: nothing to type into). Sent to the input
    // method only when it changed. The caret rectangle is in the window's logical px.
    struct TextField {
        bool enabled = false, multiline = false;
        std::string surrounding;
        uint32_t cursor = 0, anchor = 0;
        int x = 0, y = 0, w = 1, h = 20;
        bool operator==(const TextField &) const = default;
    };
    void textInput(Window *w, const TextField &f);

    int repeatFd() const { return repeatFd_; }
    void repeat();  // the repeat timer fired
    void cursor(uint32_t shape);
    static constexpr uint32_t kNoCursor = ~0u;  // as a shape: none shown
    Window *pointerWindow() const { return pointerWin_; }
    Window *keyboardWindow() const { return keyWin_; }

private:
    friend class Window;
    friend class TextDnd;
    Window *find(wl_surface *s) const;
    void capabilities(uint32_t caps);
    uint32_t seatCaps_ = 0;  // what the seat has, as last said: it may be said before the keyboard's things are made
    void keyEvent(uint32_t code, bool pressed);
    void emitKey(uint32_t code, bool composing);
    void cancelRepeat();
    void axisFrame();
    void sendText();

    wl_registry *registry_ = nullptr;
    std::vector<Window *> windows_;
    void startDrawing();
    std::unique_ptr<stillwater::ui::Gpu> gpu_;
    std::string family_;
    wl_pointer *pointer_ = nullptr;
    wl_touch *touch_ = nullptr;
    bool wantTouch_ = false;
    std::map<int32_t, Window *> touchWins_;
    wl_keyboard *keyboard_ = nullptr;
    wp_cursor_shape_device_v1 *cursor_ = nullptr;
    zwp_text_input_v3 *text_ = nullptr;
    Window *textWin_ = nullptr;  // the window the input method entered
    TextField textWant_, textSent_;
    bool textSentAny_ = false;
    Ime imePending_;
    Window *pointerWin_ = nullptr, *keyWin_ = nullptr;
    xkb_context *xkb_ = nullptr;
    xkb_keymap *keymap_ = nullptr;
    xkb_state *state_ = nullptr;
    xkb_compose_table *composeTable_ = nullptr;
    xkb_compose_state *compose_ = nullptr;
    int repeatFd_ = -1, repeatRate_ = 25, repeatDelay_ = 600;
    uint32_t repeatCode_ = 0, enterSerial_ = 0, shape_ = 0, mods_ = 0;
    double axis_ = 0;
    double axisX_ = 0;  // horizontal: a touchpad's sideways swipe, a tilt wheel
    int value120_ = 0;
    uint32_t axisSource_ = WL_POINTER_AXIS_SOURCE_WHEEL;
};

}  // namespace swapp
