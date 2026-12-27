// The two halves of a kit window on the accessibility bus put together: the frames' nodes go to the
// server, and what a reader asks for is done as the person would do it, by the window's own input
// path, without moving the pointer. An app gives it the few things only it knows.
#pragma once

#include "ui/a11y/access_server.hpp"
#include "ui/kit/ui.hpp"

#include <functional>

namespace stillwater::ui {

struct AccessHooks {
    // The left button at the kit's pointer (Ui::aim put it there; `at` is where).
    std::function<void(SkPoint at, bool down)> button;
    // `text` in place of all that the focused field has.
    std::function<void(const std::string &text)> replaceText;
    // Something of the app's own: Open, Menu, Reveal, a scroll bar's SetValue. True: it was that.
    std::function<bool(const AccessServer::Request &, const kit::AccessNode &)> own;
};

class AccessWindow {
public:
    AccessWindow(kit::Ui &ui, AccessHooks hooks) : ui_(ui), hooks_(std::move(hooks)) {}

    void start(const std::string &app) { server_.start(app); }
    void stop() { server_.stop(); }
    int fd() const { return server_.fd(); }
    // fd() was readable. True: a frame is due.
    bool take();
    // After Ui::end(). `moving`: more frames follow by themselves.
    void painted(bool moving, uint64_t now);
    // The title, size and whether the keyboard is in it.
    void window(const std::string &title, int w, int h, bool active) { server_.window(title, w, h, active); }
    // One of its presses is being carried out: the window's edges and the like aren't meant.
    bool acting() const { return acting_; }

private:
    bool act(const AccessServer::Request &r);
    bool press(const std::string &id, float along, const kit::AccessRange &range);

    kit::Ui &ui_;
    AccessHooks hooks_;
    AccessServer server_;
    uint64_t published_ = 0;
    bool acting_ = false;
    bool read_ = false;
};

}  // namespace stillwater::ui
