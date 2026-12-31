// The keyboard through all of a window's controls: Tab and Shift+Tab from stop to stop, F6 from region to region, arrows
// inside a list or a toolbar (and on past its end), Enter or Space to press. kit/focus_map.hpp says where it goes, from what
// a frame says about itself; a press is the pointer's own path (Ui::aim, then the app's button handler).
//
// For a window that is controls and nothing else, as Settings. Files has a home for the keyboard, its files, and so its own
// (tools/files-neo/keyboard_focus.cpp).
//
// The app calls: key() first in its key handler, sync() before a frame, painted() after one, pointer() at a press of the mouse,
// typing() when a text field of its own takes the keyboard.
#pragma once

#include "ui/kit/focus_map.hpp"
#include "ui/kit/ui.hpp"

#include <deque>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace stillwater::ui::kit {

class KeyNav {
public:
    struct Hooks {
        std::function<FocusMap::Rules()> rules;                 // its scope: the dialog or menu open now
        std::string home;                                       // the region Tab goes into from nowhere
        std::function<void(SkPoint, uint32_t button, bool down)> button;
        std::function<void(uint32_t, uint32_t, const std::string &)> key;  // the app's handler again, for a key that waited
        std::function<bool()> typing;                           // a text field has the keyboard
        std::function<void()> stopTyping;                       // it lets go, keeping what was typed
        std::function<void()> selectAll;                        // what the field has: it was come to by Tab
        std::function<bool()> inTerminal;                       // the terminal has it: only Ctrl+Tab is ours
        std::function<void(bool)> terminal;                     // it gets it, or loses it
        std::function<void(const FocusMap &, int)> reveal;      // scroll what it lies in until it is in view
    };
    // `dirty`: a frame is due.
    KeyNav(Ui &ui, bool &dirty, Hooks hooks) : ui_(ui), dirty_(dirty), hooks_(std::move(hooks)) {}

    // True: it was the keyboard's own, or waits for the next frame.
    bool key(uint32_t sym, uint32_t mods, const std::string &utf8);
    void sync();
    void painted();
    void pointer();
    void typing() { key_.clear(), field_ = false; }
    // What the region showed is something else now: on its first control, if the keyboard was in it.
    void restart(const std::string &region);
    // From the accessibility bus: this control is to have the keyboard.
    bool grab(const AccessNode &n);
    // The control the keyboard is on (its AccessNode::key), "": none.
    std::string holds() const { return held() ? key_ : std::string(); }
    // Keys or a first control wait for a frame.
    bool waiting() const { return !queue_.empty() || (shown_ && entry_ > 0); }
    // The control's second press, as a right click does.
    void second();
    // This key once more after the next frame, before what else waits.
    void again(uint32_t sym, uint32_t mods, const std::string &utf8) { wait({sym, mods, utf8}, true); }
    // A menu or dialog has just opened: if the keyboard was in use, it goes to its first control (a field only if `fields`).
    void enter(bool fields);
    // One of this region's controls has the ring.
    bool in(const std::string &region) const { return shown_ && !key_.empty() && region_ == region; }

private:
    struct Key { uint32_t sym = 0, mods = 0; std::string utf8; };
    FocusMap map() const { return FocusMap(ui_.accessNodes(), hooks_.rules()); }
    bool held() const { return shown_ && !key_.empty() && !field_ && !hooks_.typing(); }
    int current(const FocusMap &map) const;
    void to(const FocusMap &map, int i);
    void press(const std::string &id, float along = -1.f, const AccessRange &range = {}, uint32_t button = Ui::kLeftButton);
    bool arrow(const FocusMap &map, int cur, uint32_t sym, bool menu);
    void wait(Key k, bool first = false);

    Ui &ui_;
    bool &dirty_;
    Hooks hooks_;
    std::string key_;         // the control that has it (AccessNode::key)
    std::string region_, stop_;  // where it is, for when its control goes
    float x_ = 0, y_ = 0;
    bool shown_ = false;      // by the keyboard: the ring is drawn
    bool field_ = false;      // key_ is a text field with keys of its own, not known to typing()
    std::string scope_;       // the dialog or menu in the last frame, and what each covered
    struct Back {
        std::string scope, key, region, stop;
        float x, y;
    };
    std::vector<Back> back_;  // what had it in the scopes this one lies over
    FocusMap::Memory last_;
    int entry_ = 0;           // frames left for a region or menu just opened to show its first control
    std::string entryRegion_;
    bool entryLast_ = false, entryField_ = false;
    int tries_ = 0;           // frames a Tab has waited for something to go to
    std::deque<Key> queue_;   // keys that wait for the frame that shows what the last one did
    bool replay_ = false;
};

}  // namespace stillwater::ui::kit
