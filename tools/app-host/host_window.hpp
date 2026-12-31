// A window of the host's own over the app's: the folder and file picker (folders.hpp), the card that asks for a server's address
// (endpoint_card.hpp). The app never draws in it, nor hears of its input; App routes that here while one is up.
#pragma once

#include "reach.hpp"
#include "ui/kit/ui.hpp"
#include "wl.hpp"

#include <functional>
#include <memory>
#include <string>

namespace swapp {

class HostWindow {
public:
    HostWindow(Display &d, const stillwater::ui::Theme &theme, const WindowSpec &spec) : d_(d), theme_(theme) {
        wl_ = std::make_unique<Window>(d, spec);
        wl_->changed = [this] { dirty_ = true; };
        wl_->closeRequested = [this] { finish(""); };
        ui_.plain = true;  // it asks for a yes
        title_ = spec.title;
        reach_ = std::make_unique<Reach>(ui_, dirty_, spec.title, Reach::Hooks{
            .button = [this](SkPoint, uint32_t b, bool down) { press(b, down); },
            .key = [this](uint32_t sym, uint32_t mods, const std::string &utf8) { typed(sym, mods, utf8); },
            .scroll = [this](SkPoint, float, float dy) { scroll(dy); },
            .replaceText = [this](const std::string &text) { replaceText(text); },
        });
    }
    virtual ~HostWindow() = default;

    Window *wl() const { return wl_.get(); }
    bool dirty() const { return dirty_; }
    bool ready(uint64_t nowMs) const { return wl_->ready(nowMs); }
    uint64_t restUntil() const { return wl_->framePending ? UINT64_MAX : wl_->restUntil; }
    void draw(uint64_t nowMs) {
        reach_->window(title_, wl_->width, wl_->height, wl_->activated);
        reach_->before();
        paint();
        reach_->after(nowMs);
    }
    // A key: the controls' (Tab, a ring's Enter), else the window's.
    void typed(uint32_t sym, uint32_t mods, const std::string &utf8) {
        if (!reach_->key(sym, mods, utf8)) key(sym, mods, utf8);
    }
    Reach &reach() { return *reach_; }

    void motion(double x, double y);
    void leave();
    void button(uint32_t button, bool down) {
        if (down) reach_->pressed();
        press(button, down);
    }
    virtual void scroll(double dy) {}
    virtual int fd() const { return -1; }  // read: readable()
    virtual void readable() {}
    // The answer, once ("" cancelled). The window may be destroyed in it.
    std::function<void(const std::string &answer)> done;

protected:
    virtual void paint() = 0;
    virtual void key(uint32_t sym, uint32_t mods, const std::string &utf8) = 0;
    virtual void replaceText(const std::string &) {}
    void press(uint32_t button, bool down);
    virtual void act(const stillwater::ui::kit::Event &e) = 0;
    void finish(const std::string &answer) {
        if (finished_) return;
        finished_ = true;
        if (done) done(answer);  // may destroy this
    }

    Display &d_;
    const stillwater::ui::Theme &theme_;
    std::unique_ptr<Window> wl_;
    stillwater::ui::kit::Ui ui_;
    std::string title_;
    bool dirty_ = true, pressed_ = false, finished_ = false;
    std::unique_ptr<Reach> reach_;
};

}  // namespace swapp
