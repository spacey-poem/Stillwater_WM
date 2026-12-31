// A window of this process by keyboard and on the accessibility bus: kit::KeyNav (Tab, arrows, Enter) and ui::AccessWindow over
// one kit::Ui, for the app's windows and for the host's own (the pickers, the address card, the installer). What an app draws and
// hit-tests by itself is in it once the app says so (controls.region, begin-group: docs/plugins.md "Keyboard and screen readers").
//
// The owner calls: key() first in its key handler, pressed() at a press of the mouse, before() ahead of Ui::begin(), after() behind
// Ui::end(), readable() when fd() is.
#pragma once

#include "ui/a11y/access_window.hpp"
#include "ui/kit/key_nav.hpp"

#include <functional>
#include <string>

namespace swapp {

namespace kit = stillwater::ui::kit;

class Reach {
public:
    struct Hooks {
        std::function<void(SkPoint at, uint32_t button, bool down)> button;             // the owner's own way of a press
        std::function<void(uint32_t sym, uint32_t mods, const std::string &)> key;       // its key handler, for a key that waited
        std::function<void(SkPoint at, float dx, float dy)> scroll;                      // a wheel there, px
        std::function<kit::FocusMap::Rules()> rules = [] { return kit::FocusMap::Rules{}; };
        std::function<bool()> typing = [] { return false; };
        std::function<void()> stopTyping = [] {};
        std::function<void()> selectAll = [] {};
        std::function<bool()> keepsTab = [] { return false; };                           // a text area has the keyboard: Ctrl+Tab leaves it
        std::function<void(const std::string &)> replaceText = [](const std::string &) {};
        std::string home;                                                                // the region Tab goes into first
    };
    // `dirty`: a frame is due. `app`: what a screen reader calls the program.
    Reach(kit::Ui &ui, bool &dirty, const std::string &app, Hooks hooks);

    // True: it was the keyboard's own.
    bool key(uint32_t sym, uint32_t mods, const std::string &utf8);
    void pressed() { nav_.pointer(); }
    void before() { nav_.sync(); }
    void after(uint64_t now);
    // A menu or a dialog has just come up (`menu`: which).
    void opened(bool menu) { nav_.enter(!menu); }
    void window(const std::string &title, int w, int h, bool active) { access_.window(title, w, h, active); }
    int fd() const { return access_.fd(); }
    void readable();
    // A control has the ring.
    bool holds() const { return !nav_.holds().empty(); }
    // One of its own presses or keys is under way: nothing it goes through may be destroyed now.
    bool acting() const { return acting_ > 0; }

private:
    struct Acting {
        int &n;
        explicit Acting(int &c) : n(c) { ++n; }
        ~Acting() { --n; }
    };
    void reveal(const kit::AccessNode &n, bool more);
    void rightPress(const std::string &id);
    void scrollAt(const kit::AccessNode &n, float dx, float dy);

    kit::Ui &ui_;
    bool &dirty_;
    Hooks hooks_;
    kit::KeyNav nav_;
    stillwater::ui::AccessWindow access_;
    std::string tried_;  // the control an arrow went no further from: what is there was scrolled for once
    bool again_ = false; // this Home or End has scrolled there already
    int acting_ = 0;
};

}  // namespace swapp
