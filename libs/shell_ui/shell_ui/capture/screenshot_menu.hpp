// The screenshot button's menu drawn by the plugin with Skia (the shell's
// ScreenshotMenuPopout.qml): two rows beside the button, Screenshot (the
// whole screen; a left click on the button already takes the focused
// window), Screencast (the shell's RecordRegionOverlay.qml places the
// region) and Scrolling capture (shell_ui/capture/scroll_capture.hpp: a click picks the area). It grows out of the button with the popouts' hero, closes on a
// pick, Esc or a press anywhere else; a pick takes the menu off the screen
// at once, so a screenshot doesn't catch it.
#pragma once

#include "shell_ui/base/popout_frame.hpp"
#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/ui.hpp"

#include <functional>
#include <string>

namespace stillwater::ui {

class Gpu;

struct ShotMenuConfig : PopoutFrame {
    bool castEnabled = true; // screenRecorder.available && !recording (the shell says)
    bool scrollEnabled = true; // the core has window_scroll (scroll capture)
    bool operator==(const ShotMenuConfig &) const = default;
};

class ScreenshotMenu {
public:
    ScreenshotMenu(const Host &host, Gpu &gpu);
    ~ScreenshotMenu();
    // "screen", "screencast" or "scroll", after the menu is off the screen.
    void setHandler(std::function<void(const std::string &)> h) { handler_ = std::move(h); }

    bool isOpen() const { return open_; }
    void open(const hero::Launch &l);
    void close();
    void toggle(const hero::Launch &l) { open_ ? close() : open(l); }
    void update(const ShotMenuConfig &cfg);
    ms_rect box() const;
    void setGlass(uint32_t material);

    void pointer(double x, double y);
    // True when the press or release is its own; a press outside closes it (and isn't).
    bool button(uint32_t button, bool pressed);
    bool key(uint32_t sym);
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

private:
    void destroyNode();
    void pick(const std::string &what);
    bool contains(double x, double y) const;

    const Host &host_;
    Gpu &gpu_;
    ShotMenuConfig cfg_;
    hero::Sheet heroSheet_;
    kit::Ui ui_;
    std::function<void(const std::string &)> handler_;
    ms_handle canvas_ = 0, closeTimer_ = 0;
    bool open_ = false, closing_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;
    float x_ = 0, y_ = 0;
    double px_ = -1e4, py_ = -1e4;
};

}  // namespace stillwater::ui
