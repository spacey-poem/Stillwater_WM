// The real process behind an X11 window. Every X11 app reaches the core through
// xwayland-satellite, one Wayland client, so a window's client pid is satellite's. This asks the
// X server itself (Xwayland, on satellite's DISPLAY) instead: the X client that owns the top-level
// window with that WM_CLASS (and title), and its pid by the X-Resource extension (the server's
// own record of the socket peer), else the window's _NET_WM_PID.
//
// Every reply is waited for at most a few ms (Xwayland sits behind satellite, which is a client
// of this compositor: a blocking wait on this thread could deadlock), and the connection is made
// only when asked, which is only for a satellite window: Xwayland is up by then (satellite starts
// it on the first X connection).
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

namespace stillwater::iface {

class X11Clients {
public:
    explicit X11Clients(std::string display);
    ~X11Clients();
    X11Clients(const X11Clients &) = delete;
    X11Clients &operator=(const X11Clients &) = delete;

    // The pid behind the viewable top-level whose WM_CLASS (instance or class, case-blind) is
    // `appId`, narrowed by its title when several are; 0 when there is none, they belong to
    // different processes, or the server didn't answer in time.
    uint32_t pidFor(const std::string &appId, const std::string &title);
    // What a top-level asked of its window manager as it opened (EWMH and ICCCM; satellite passes
    // little of it on). Found as pidFor finds it; false unless exactly one window matches.
    struct Asks {
        bool above = false, fullscreen = false, modal = false;
        bool companion = true;    // its type: none, normal or utility (no dialog, splash, dock, menu, ...)
        bool ofAWindow = false;   // transient for a window that is on screen
        int w = 0, h = 0;         // the size it asked for (X px)
    };
    bool asksOf(const std::string &appId, const std::string &title, Asks &out);
    // A top-level as the X server has it. Places are X px of the whole X screen.
    struct Top {
        int x = 0, y = 0, w = 0, h = 0;
        int origW = 0, origH = 0;     // initial size from CreateNotify / pre-map ConfigureNotify
        int minW = 0, minH = 0;       // WM_NORMAL_HINTS PMinSize (X px)
        int homeX = 0, homeY = 0;     // where satellite puts it at every configure: its output's corner
        bool homeKnown = false;       // seen to
        std::optional<std::pair<int, int>> asked;  // where its app wanted it as it opened
        int askW = 0, askH = 0;       // and how large (0: it didn't say)
    };
    // The X window behind one of ours, by class, title, then size; `taken`: X windows known to be others'. `mark` tells it
    // again after a reload (it is left on the window). 0: none, or no answer in time.
    uint32_t topFor(const std::string &appId, const std::string &title, uint64_t mark, const std::set<uint32_t> &taken, int w, int h);
    // What there is of it now, null once it has gone. What the server said meanwhile is taken in first (pump()).
    const Top *top(uint32_t id) const;
    // Puts it at x, y, past the window manager (satellite, which has no place to give it); that and `mark` are written down on it.
    void put(uint32_t id, int x, int y, uint64_t mark);
    // Readable when the server has something to say; -1: not connected (then no top() is there any more).
    int fd() const;
    void pump();

    // What the last pidFor saw ("" if nothing to say): for `msg plugin launches`.
    const std::string &lastNote() const { return note_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string note_;
};

}  // namespace stillwater::iface
