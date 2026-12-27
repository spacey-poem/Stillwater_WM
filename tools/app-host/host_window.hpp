// A window of the host's own over the app's: the folder and file picker (folders.hpp), the card that asks for a server's address
// (endpoint_card.hpp). The app never draws in it, nor hears of its input; App routes that here while one is up.
#pragma once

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
    }
    virtual ~HostWindow() = default;

    Window *wl() const { return wl_.get(); }
    bool dirty() const { return dirty_; }
    bool ready(uint64_t nowMs) const { return wl_->ready(nowMs); }
    uint64_t restUntil() const { return wl_->framePending ? UINT64_MAX : wl_->restUntil; }
    virtual void paint() = 0;

    void motion(double x, double y);
    void leave();
    void button(uint32_t button, bool down);
    virtual void scroll(double dy) {}
    virtual int fd() const { return -1; }  // read: readable()
    virtual void readable() {}
    virtual void key(uint32_t sym, uint32_t mods, const std::string &utf8) = 0;

    // The answer, once ("" cancelled). The window may be destroyed in it.
    std::function<void(const std::string &answer)> done;

protected:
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
    bool dirty_ = true, pressed_ = false, finished_ = false;
};

}  // namespace swapp
