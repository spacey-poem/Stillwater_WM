// What the AI agent is doing, on screen while it works (glue/web_agent_glue.cpp): a glass pill at the top centre of the main
// output with its step in a line ("Clicking "Videos"") and Stop. The step is said by the interface from the act itself, never
// in the model's words. Another one, below it, says what is read aloud or dictated (glue/speech_glue.cpp). It is out of captures: the agent reads its window, but nobody's recording needs it.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"

#include <functional>
#include <string>

namespace stillwater::ui {

class Gpu;

struct AgentPillConfig {
    Theme theme;
    int32_t screenWidth = 0;
    double scale = 1.0;
    float z = 3.0f;     // the notice height
    float top = 0;      // where the room under a top bar begins
    std::string icon = "smart_toy";
    bool operator==(const AgentPillConfig &) const = default;
};

class AgentPill {
public:
    // What was pressed: the button, or the cross.
    enum Pressed { Button, Cross };
    AgentPill(const Host &host, Gpu &gpu, std::function<void(Pressed)> press);
    ~AgentPill();
    AgentPill(const AgentPill &) = delete;
    AgentPill &operator=(const AgentPill &) = delete;

    void update(const AgentPillConfig &cfg);
    // `button`: what its button says; `cross`: it can be put away beside that.
    void show(const std::string &step, bool paused, const std::string &button = "Stop", bool cross = false);
    void hide();
    void setGlass(uint32_t material);
    void pointer(double x, double y);
    // A button of the mouse: true if it was the pill's.
    bool button(double x, double y, bool pressed);
    bool owns(ms_handle node) const { return node && node == node_; }
    void paint(ms_handle node, const ms_canvas_target &t);
    ms_rect box() const;       // output logical px, when up
    ms_rect stopBox() const;  // the button
    ms_rect crossBox() const;
    std::string describe() const;

private:
    void place(bool animate);
    float buttonW() const;

    const Host &host_;
    Gpu &gpu_;
    std::function<void(Pressed)> press_;
    AgentPillConfig cfg_;
    ms_handle node_ = 0;
    std::string step_, button_ = "Stop";
    bool shown_ = false, paused_ = false, cross_ = false;
    int hover_ = 0, down_ = 0;  // 1: the button, 2: the cross
    uint32_t plays_ = 0;
    float w_ = 0;
    uint32_t material_ = MS_MATERIAL_NONE;
    kit::Ui ui_;
};

}  // namespace stillwater::ui
