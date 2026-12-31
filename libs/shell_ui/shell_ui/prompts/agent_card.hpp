// The AI agent talking with the person (glue/web_agent_talk.cpp): a card of the critical overlay at the top, in the pill's place. It takes no
// keyboard by itself and dims nothing: the person can look things up in other windows before they answer.
//   Ask    a question, up to four answers to choose from, a field for one's own, a microphone
//   Hand   something only the person can do in the window, which is theirs meanwhile: Go on; it folds away into the pill, not to be in their way
//   Done   what came of the task, and a field for what else
// The words are the agent's and stand under a title of ours. Nothing typed here can be read by a program (the overlay's input is secure).
#pragma once

#include "shell_ui/prompts/critical_overlay.hpp"

#include <functional>
#include <string>
#include <vector>

namespace stillwater::ui {

struct AgentCardSpec {
    enum Kind { Ask, Hand, Done } kind = Ask;
    std::string title, text;
    std::string note;                  // ours, smaller, below the text
    std::vector<std::string> choices;
    bool voice = false;                // there is a microphone and an engine for it
    bool show = false;                 // its window isn't in view: a button that goes there
};

class AgentCard : public OverlayContent {
public:
    // answer (the field's text), choice (its text), go, show, fold, mic, stop, close; touched: the person did something here.
    using Act = std::function<void(const std::string &what, const std::string &text)>;
    AgentCard(AgentCardSpec spec, Act act) : spec_(std::move(spec)), act_(std::move(act)) {}

    const AgentCardSpec &spec() const { return spec_; }
    const std::string &text() const { return field_.text; }
    void heard(const std::string &words);                  // dictated: into the field
    void setVoice(const std::string &step, bool on) { step_ = step, on_ = on; }  // what the microphone or the voice is at; on: it listens
    void setTold(bool told) { told_ = told; }              // the text was read aloud already

    float width(float screenW) const override { return std::min(480.f, screenW - 32); }
    float draw(kit::Ui &ui, float W) override;
    void click(const kit::Event &e) override;
    void key(uint32_t sym, uint32_t mods) override;
    bool lets(uint32_t sym, uint32_t mods) const override;
    CardWords words() const override;
    Typing typing() const override { return spec_.kind == AgentCardSpec::Hand ? Typing::None : Typing::Text; }
    bool ticking() const override { return spec_.kind != AgentCardSpec::Done || (state.focused && spec_.kind != AgentCardSpec::Hand); }

    static constexpr size_t kMost = 500;

private:
    void fire(const char *what, std::string text = {});
    void submit();
    AgentCardSpec spec_;
    Act act_;
    kit::LineEdit field_;
    int at_ = -1;  // the answer the arrow keys are on, -1: the field
    std::string step_;
    bool on_ = false, told_ = false;
};

}  // namespace stillwater::ui
