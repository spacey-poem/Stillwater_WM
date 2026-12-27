// Drag and drop for the plugin's UI (Host::dndStart, Host::nodeDrop; the core's
// side is crates/compositor/src/dnd.rs, docs/core-abi.md).
//
// A canvas that takes drops registers as a DropTarget for its node; a canvas
// that starts a drag is its DragSource. The hub (one, the Interface's) routes
// the module's dnd callbacks by node, draws the drag's icon (a live view of a
// crop of the source canvas, so what is dragged looks like what was picked
// up, following the pointer at its hot spot) and tells the source how it
// ended. A drag dropped on the canvas it came from arrives there as any
// drop (`own` true): the canvas decides whether that is a move within it.
//
// Text is offered and taken as the usual text types (textTypes()), so it goes
// to and from any client: terminals, browsers, editors, file managers (which
// make a text file of it).
#pragma once

#include "stillwater/plugin.hpp"

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::ui {

class DropTarget {
public:
    virtual ~DropTarget() = default;
    // Over it at x, y (its node's px): the action taken (an ms_dnd_action bit, 0 refuses) and
    // the index of the type wanted in `mime`.
    virtual uint32_t dndOver(double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime) = 0;
    virtual void dndLeave() {}
    virtual void dndDrop(double x, double y, std::string_view mime, std::string_view data, uint32_t action, bool own) = 0;
};

class DragSource {
public:
    virtual ~DragSource() = default;
    // Dropped (action: the one taken; MS_DND_MOVE: the original goes) or not.
    virtual void dndEnd(bool dropped, uint32_t action) = 0;
};

class Dnd {
public:
    // What follows the pointer: a crop of a canvas (its texture px), shown `w` x `h` (logical px)
    // with the pointer at hotX, hotY in it.
    struct Icon {
        ms_handle canvas = 0;
        ms_rect crop{};
        float w = 0, h = 0, hotX = 0, hotY = 0;
        float radius = 0;
    };

    explicit Dnd(const Host &host) : host_(host) {}
    ~Dnd();
    Dnd(const Dnd &) = delete;
    Dnd &operator=(const Dnd &) = delete;

    bool available() const { return host_.canDnd(); }
    // `node` takes drops through `t` (null: no longer). A destroyed node must be removed.
    void target(ms_handle node, DropTarget *t);
    // A text drag (as textItems()) from the button held now; false if the core can't.
    bool startText(DragSource *src, const std::string &text, uint32_t actions, const Icon &icon, double px, double py);
    bool start(DragSource *src, const std::vector<Host::DndItem> &items, uint32_t actions, const Icon &icon, double px, double py);
    bool dragging() const { return source_ != nullptr; }
    // A source going away mid-drag: its end is no longer told.
    void forget(DragSource *src);

    // The Interface's hooks.
    void pointer(double x, double y);
    uint32_t over(ms_handle node, double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime);
    void leave(ms_handle node);
    void drop(ms_handle node, double x, double y, std::string_view mime, std::string_view data, uint32_t action, bool own);
    void end(bool dropped, uint32_t action);

    // The text types, best first, and the index of the best one offered (-1: none).
    static const std::vector<std::string> &textTypes();
    static int pickText(const std::vector<std::string_view> &mimes);
    // A text/uri-list as text: file:// URLs as paths, one a line.
    static std::string textOf(std::string_view mime, std::string_view data);

private:
    void dropIcon();

    const Host &host_;
    std::map<ms_handle, DropTarget *> targets_;
    DragSource *source_ = nullptr;
    ms_handle icon_ = 0;
    Icon iconSpec_;
};

}  // namespace stillwater::ui
