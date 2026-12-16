// The server-side decoration's frame, drawn by the plugin with Skia (it
// replaced six core nodes: a slab, an icon, an island and three button
// icons). One canvas node per decorated window, the size of the whole frame
// (the content box plus the bar on top and the edge around it). The node
// carries the glass material, rim, shadow and corner radius (roles/
// decoration.cpp sets them); the texture holds what is drawn over the glass:
// the app's icon, the title, and the island with minimize / maximize / close.
// Everything else in the texture stays transparent.
//
// Pointer handling stays in roles/decoration.cpp (it hit-tests the same
// metrics below); the canvas only draws.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"
#include "ui/window_frame_metrics.hpp"

#include <map>
#include <memory>
#include <string>

namespace stillwater::ui {

class Gpu;


struct FrameSpec {
    int contentW = 0, contentH = 0;  // the window's content box (logical px)
    double scale = 1.0;              // the output's
    std::string appId, title;
    Rgba island{0.95f, 0.94f, 0.97f, 0.9f};  // set_decoration_palette
    bool maximized = false;                  // the middle button shows "restore"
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

private:
    struct State;
    void draw(State &s);

    const Host &host_;
    Gpu &gpu_;
    Theme theme_;
    int64_t themeStamp_ = -1;
    kit::Ui ui_;
    std::map<ms_handle, std::unique_ptr<State>> states_;
};

}  // namespace stillwater::ui
