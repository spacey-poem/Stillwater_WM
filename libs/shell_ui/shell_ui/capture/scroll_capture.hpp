// Scroll capture's overlay drawn by the plugin with Skia (the screenshot menu's
// third row; the capture itself is glue/scroll_capture_glue.cpp), in three phases.
//
//   pick     the whole screen takes the pointer: the window under it is
//            outlined, a dot marks the point, a pill at the bottom says what
//            to do (Cancel). A click inside a window picks that point: the
//            scrolling area under it is what gets captured. Esc cancels; a
//            click outside any window does nothing.
//   running  only the pill: progress (the rows so far) and Stop (keeps what
//            was captured). The pointer and keys go back to the apps.
//   done     the pill says how it went: Open and Copy when a picture was
//            saved; it goes by itself after a while, or with its ×.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"

#include <functional>
#include <string>

namespace stillwater::ui {

class Gpu;

struct ScrollCapConfig {
    Theme theme;
    int32_t x = 0, y = 0, w = 0, h = 0;  // the output (logical px)
    double scale = 1.0;
    float z = 3.0f;
    float radius = 18.0f;
    bool operator==(const ScrollCapConfig &) const = default;
};

// pick (x, y: the point on the screen), cancel, stop, open, copy.
struct ScrollCapAction {
    std::string verb;
    double x = 0, y = 0;
};

class ScrollCaptureOverlay {
public:
    ScrollCaptureOverlay(const Host &host, Gpu &gpu);
    ~ScrollCaptureOverlay();
    void setHandler(std::function<void(const ScrollCapAction &)> h) { handler_ = std::move(h); }
    // The window under a point of the screen (output px), w 0 if none: what pick outlines.
    void setHitTest(std::function<ms_rect(double, double)> h) { hitTest_ = std::move(h); }
    void update(const ScrollCapConfig &cfg);

    void begin();                          // pick
    void running();                        // the glue started the capture
    void progress(int rows, bool capturing);  // rows so far; false: still finding the area
    void done(bool saved, const std::string &text);
    void close();

    bool picking() const { return phase_ == Phase::Pick; }
    bool active() const { return phase_ != Phase::Idle; }
    std::string describe() const;

    void pointer(double x, double y);
    // True when the press or release is its own.
    bool button(uint32_t button, bool pressed);
    bool key(uint32_t sym);
    bool timer(ms_handle t);
    void paint(ms_handle node, const ms_canvas_target &t);
    bool owns(ms_handle node) const { return node && (node == pick_ || node == pill_); }

private:
    enum class Phase { Idle, Pick, Running, Done };
    void destroy(ms_handle &n);
    void placePill();
    kit::Box pillBox();
    void drawPill(kit::Ui &ui, float x, float y);
    std::string pillText() const;
    void emit(const std::string &verb, double x = 0, double y = 0);
    void damage(ms_handle n) const {
        if (n) host_.canvasDamage(n);
    }

    const Host &host_;
    Gpu &gpu_;
    ScrollCapConfig cfg_;
    kit::Ui ui_, pillUi_;
    std::function<void(const ScrollCapAction &)> handler_;
    std::function<ms_rect(double, double)> hitTest_;
    Phase phase_ = Phase::Idle;
    ms_handle pick_ = 0, pill_ = 0, doneTimer_ = 0, tick_ = 0;
    ms_rect hover_{};
    double px_ = -1e4, py_ = -1e4;
    int rows_ = 0;
    bool capturing_ = false, saved_ = false;
    std::string doneText_;
    kit::Box pillBox_{};
};

}  // namespace stillwater::ui
