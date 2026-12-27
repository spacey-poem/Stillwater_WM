// A server-side titlebar, drawn by the plugin with Skia: one canvas node per
// decorated window, the bar's size. It is our own apps' titlebar: the theme's
// windowBar at the bar's opacity (over glass; opaque without), a hairline under
// it, the app's icon, the title and the same minimize / maximize / close.
// The node carries the glass, its rim and its corners; the window's shadow is
// another node's (roles/decoration.cpp sets both).
//
// The pointer comes from roles/decoration.cpp, in the bar's own logical px.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"
#include "shell_ui/base/window_frame_metrics.hpp"

#include "include/core/SkPicture.h"
#include "include/core/SkRefCnt.h"

#include <map>
#include <memory>
#include <string>

namespace stillwater::ui {

class Gpu;

struct FrameSpec {
    int width = 0;       // the bar's (logical px)
    double scale = 1.0;  // the output's
    std::string appId, title;
    bool focused = true;
    bool glass = true;       // the node has glass: the bar at the theme's opacity, else opaque
    bool maximized = false;  // the middle button restores
};

class WindowFrame {
public:
    WindowFrame(const Host &host, Gpu &gpu);
    ~WindowFrame();  // destroys every node it still owns
    WindowFrame(const WindowFrame &) = delete;
    WindowFrame &operator=(const WindowFrame &) = delete;

    ms_handle create();
    // Sizes the texture and repaints what changed since the last call.
    void configure(ms_handle node, const FrameSpec &spec);
    void destroy(ms_handle node);
    bool owns(ms_handle node) const { return states_.count(node) != 0; }
    void paint(ms_handle node, const ms_canvas_target &t);
    // The bar as it is drawn for `spec`, in its own px (a carried window's picture: base/carry_icon.hpp). While painting.
    sk_sp<SkPicture> picture(const FrameSpec &spec);

    // The pointer over the bar, and off it (0: off every bar).
    void pointer(ms_handle node, float x, float y);
    // A left press: true on one of the buttons. The release: the button it was a click of
    // ("minimize", "maximize", "close"), or "".
    bool press(ms_handle node);
    std::string release(ms_handle node);

private:
    struct State;
    void draw(State &s);
    void theme();  // read again if it changed

    const Host &host_;
    Gpu &gpu_;
    Theme theme_;
    int64_t themeStamp_ = -1;
    ms_handle over_ = 0;  // the bar with the pointer
    std::map<ms_handle, std::unique_ptr<State>> states_;
};

}  // namespace stillwater::ui
