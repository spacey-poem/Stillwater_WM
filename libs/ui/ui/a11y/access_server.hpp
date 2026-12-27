// A window on the accessibility bus (AT-SPI2, over sd-bus): what buildAccess() made of a frame, for
// screen readers, our own reader (services/atspi_reader) and whatever drives apps by their controls.
//
// The bus is served by a thread of its own, so a reader never waits for a frame, nor a frame for a
// reader. It registers at once but costs the app nothing until someone looks into the window: then
// wanted() turns true, the app draws with Ui::setAccess(true) and hands over the nodes; a minute
// after the last question it is false again (as long as nobody listens to events). A question that
// comes before there are nodes waits for them, briefly.
//
// What a reader asks to be done comes back as Requests, for the app's own thread: nothing is done here.
#pragma once

#include "ui/kit/access.hpp"

#include <memory>
#include <string>
#include <vector>

namespace stillwater::ui {

class AccessServer {
public:
    struct Request {
        enum Kind {
            Press,     // the first action, "click"
            Open,      // kAccOpen's
            Menu,      // kAccMenu's
            SetValue,  // `value`, in the node's range
            SetText,   // `text` in place of all of it
            Focus,     // the keyboard to it
            Reveal,    // scroll it into view
        } kind = Press;
        std::string key;  // the node's
        float value = 0;
        std::string text;
    };

    AccessServer();
    ~AccessServer();
    AccessServer(const AccessServer &) = delete;
    AccessServer &operator=(const AccessServer &) = delete;

    // `app`: the application's name. Nothing happens with NO_AT_BRIDGE set.
    void start(const std::string &app);
    void stop();

    // Readable when wanted() changed or a request came (-1: not started). take() empties it.
    int fd() const;
    bool wanted() const;
    std::vector<Request> take();

    void publish(std::vector<kit::AccessNode> nodes);
    void window(const std::string &title, int width, int height, bool active);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

}  // namespace stillwater::ui
