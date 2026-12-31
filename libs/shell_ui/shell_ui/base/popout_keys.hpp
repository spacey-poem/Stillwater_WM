// The keyboard in a popout of the bar's (the Control menu, the notifications, the shortcuts): the kit's KeyNav, as Settings has it, with what
// a popout needs around it. Opened by a key its first control has the keyboard; opened by the pointer Tab goes in, and until then what is typed
// is the window's. Escape is the popout's own.
//
// The popout calls: opened() and closed(), key() after its own keys, pointer() at a press of the mouse, before() and after() around a frame,
// timer() with its timers.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/kit/key_nav.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace stillwater::ui {

class PopoutKeys {
public:
    struct Hooks {
        std::function<void(uint32_t button, bool down)> button;  // the Ui aims at the control: its press() and release()
        std::function<void(const kit::AccessNode &)> reveal;     // scroll until it is in view
        std::function<void()> damage;
        // Where a key goes from this control, by id, where the popout has its own idea of it ("": nowhere, but it is the popout's key).
        std::function<std::optional<std::string>(const kit::AccessNode &, uint32_t sym)> way = {};
    };
    // `order`: its regions (Ui::Groups) as Tab goes through them; `home`: the one a key starts in.
    PopoutKeys(const Host &host, kit::Ui &ui, std::vector<std::string> order, std::string home, Hooks hooks);
    ~PopoutKeys();

    void opened(bool byKey);
    void closed();
    bool key(uint32_t sym, uint32_t mods);
    void pointer();
    void before();
    void after();
    bool timer(ms_handle t);
    // Another page of it: on its first control, if the keyboard is in it.
    void turned();
    // A control has the keyboard, or is about to.
    bool active() const { return on_ && (nav_->waiting() || !nav_->holds().empty()); }
    // For the screen reader: the control that has it, and what the page says before its first one.
    std::optional<kit::AccessNode> held() const;
    std::string intro() const;

private:
    void go();

    const Host &host_;
    kit::Ui &ui_;
    kit::FocusMap::Rules rules_;
    std::string home_;
    Hooks hooks_;
    std::unique_ptr<kit::KeyNav> nav_, was_;  // was_: the one before, whose press may be what closed or opened this
    bool on_ = false;
    bool dirty_ = false, replay_ = false;
    ms_handle timer_ = 0;
};

}  // namespace stillwater::ui
