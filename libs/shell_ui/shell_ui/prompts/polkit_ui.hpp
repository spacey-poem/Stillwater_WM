// The polkit "authentication required" prompt drawn by the plugin with Skia: the shell's
// PolkitOverlay.qml. A card on the critical overlay (translucent backdrop, the highest
// priority; every key is the overlay's while it is up, so nothing else reads what is typed):
//
//   icon, "Authentication required", the message the program gave
//   who: the user whose password is asked for (a chip each when polkit lists several)
//   the password field (a placeholder from PAM's prompt, dots, hold the eye to show it)
//   the error or info PAM gave, Details (the action and the program's own details), buttons
//
// While a module waits on the person instead of asking (PolkitView::waiting(): pam_fprintd's
// "Place your finger on the reader"), the field's place shows that, with a fingerprint (or a
// touch) glyph; each miss it reports shakes the card. Its prompt for the password comes after.
//
// The state is services/polkit_agent.hpp's PolkitView; what it asks (submit, cancel,
// select) goes through PolkitPromptAction to the glue. A wrong password shakes the card.
#pragma once

#include "stillwater/plugin.hpp"
#include "services/polkit_agent.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/ui.hpp"

#include <functional>
#include <string>

namespace stillwater::ui {

struct PolkitPromptAction {
    enum Kind { Submit, Cancel, Select } kind = Submit;
    std::string text;
    int index = 0;
};

// The prompt is the critical overlay's card (shell_ui/prompts/critical_overlay.hpp): the overlay owns the
// backdrop, the card's node and the input routing; this owns the state, the timers and the drawing.
class PolkitPrompt : public OverlayContent {
public:
    PolkitPrompt(const Host &host, CriticalOverlay &overlay);
    ~PolkitPrompt() override;
    void setHandler(std::function<void(const PolkitPromptAction &)> h) { handler_ = std::move(h); }

    bool isOpen() const { return open_; }
    // The agent's state changed: opens, updates or closes the prompt.
    void setView(const svc::PolkitView &v);
    bool timer(ms_handle t);

    float draw(kit::Ui &ui, float W) override;
    void click(const kit::Event &e) override;
    void key(uint32_t sym, uint32_t mods) override;
    bool axis(double dy) override;
    float offsetX() const override { return shakeX_; }
    CardWords words() const override;
    Typing typing() const override { return waiting() ? Typing::None : Typing::Secret; }

private:
    bool waiting() const { return view_.waiting(); }
    void close();
    void emit(const PolkitPromptAction &a) { if (handler_) handler_(a); }
    void submit();
    void shakeStep();

    const Host &host_;
    CriticalOverlay &overlay_;
    CriticalOverlay::Id id_ = 0;
    svc::PolkitView view_;
    kit::LineEdit field_;
    std::function<void(const PolkitPromptAction &)> handler_;
    ms_handle blink_ = 0, shake_ = 0;
    bool open_ = false, details_ = false;
    float detailsScroll_ = 0, detailsContent_ = 0, shakeX_ = 0;
    uint64_t shakeAt_ = 0;
    uint32_t seenFailures_ = 0, seenMisses_ = 0;
};

}  // namespace stillwater::ui
