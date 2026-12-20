// Drag and drop of text over wl_data_device, for the app's windows: drags coming in (another app's,
// the interface layer's, our own) and our own out of a window. Copies only. What takes a drop and
// what starts a drag is the drawing library's (plugins/draw.hpp, surfaceDragOver and friends).
#pragma once

#include <wayland-client.h>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace swapp {

class Display;
class Window;

class TextDnd {
public:
    explicit TextDnd(Display &d);
    ~TextDnd();
    TextDnd(const TextDnd &) = delete;
    TextDnd &operator=(const TextDnd &) = delete;

    // A drag with text in it over the window (its logical px): true where it would be taken.
    std::function<bool(Window *, double, double)> over;
    std::function<void(Window *)> leave;
    std::function<void(Window *, double, double, const std::string &)> drop;
    std::function<void()> ended;  // our own drag is over, dropped or not

    // What follows the pointer: w x h premultiplied ARGB px at `scale`, (dx, dy) logical px from the pointer.
    struct Icon {
        std::vector<uint32_t> px;
        int w = 0, h = 0, scale = 1, dx = 0, dy = 0;
    };
    // Drags `text` from `w` with its press's serial. False: no data device, or a drag is on already.
    bool start(Window *w, uint32_t serial, const std::string &text, const Icon &icon);
    void forget(Window *w);  // it is going

private:
    struct Offer {
        std::vector<std::string> mimes;
        uint32_t action = 0;
        std::string text() const;  // the type to ask for ("" no text in it)
    };
    void motion(double x, double y);
    void dropOffer();  // the drag's offer, done with
    void endSource();
    std::string read(wl_data_offer *o, const std::string &mime);

    Display &d_;
    wl_data_device *device_ = nullptr;
    std::map<wl_data_offer *, Offer> offers_;
    wl_data_offer *cur_ = nullptr;
    Window *win_ = nullptr;
    uint32_t serial_ = 0;
    double x_ = 0, y_ = 0;
    int taken_ = -1;  // what the source was last told (-1 nothing yet)
    wl_data_source *source_ = nullptr;
    std::string text_;
    wl_surface *icon_ = nullptr;
    wl_buffer *iconBuffer_ = nullptr;
};

}  // namespace swapp
