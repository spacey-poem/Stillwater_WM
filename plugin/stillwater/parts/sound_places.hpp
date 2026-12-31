// Whose window a sound is, and where on the screen that window is: the rules only (docs/spatial-audio-plan.md). No core,
// no PipeWire; parts/spatial_part.* does something with it. Test: sound_places_test.
#pragma once

#include "spatial/where.hpp"
#include "stillwater/plugin.h"

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::iface::sound {

struct Stream {
    uint32_t pid = 0;            // as the app says
    std::string scope;           // its app-*.scope
    std::vector<uint32_t> above;  // its parents within that scope, the nearest first
    int channels = 2;
    std::string title;           // its own name for what it plays ("Playback" from Chrome, whatever it is)
    bool corked = false;         // paused, as far as the sound goes
    bool own = false;            // it was a window of its own process: with that closed it's nobody's, not that of who started it
};

struct Win {
    uint64_t id = 0;
    uint32_t pid = 0;
    std::string scope;
    bool dialog = false;  // rides another window
    bool game = false;
    std::string title;
    std::string app;  // its app id (a web app has its own)
    bool pip = false;  // a browser's picture-in-picture window: its page is another's
};

// A media player (MPRIS) and what it says it plays.
struct Player {
    uint32_t pid = 0;
    std::string title, artist;
    bool playing = false;
    bool operator==(const Player &) const = default;
};

inline constexpr const char *kNoWindow = "no window";  // a Match's why

struct Match {
    uint64_t window = 0;    // 0: none
    std::string why;        // how it was found, or why it wasn't
    std::vector<uint64_t> among;  // several could be: these
    uint64_t page = 0;      // window is a picture-in-picture one: the window it is from, 0: not known
};

// The stream's own process has exactly one window, else its nearest parent process with any, else its scope (`own`: neither of these). Several: nobody's,
// as a guess would put the sound where it isn't; but `had`, whose it was, stays it while it is among them.
Match match(const Stream &s, const std::vector<Win> &wins, uint64_t had);

// The one window of `among` whose title has what the player plays (or, when none has, who plays it); 0: none, or several.
uint64_t titled(const std::vector<Win> &wins, const std::vector<uint64_t> &among, const std::string &title, const std::string &artist);

// All of them. Where match() finds several (a Chrome-family browser draws every web app's windows from one process, and its
// streams don't say whose they are) its media player tells: it turns to whichever page started last, and so did the newest
// stream. So the one stream that is nobody's yet, while the others are known, is the titled window's, if no other
// that plays has that one. `settled`: neither streams nor players changed a moment ago; before, the player may still name the page before.
//
// A browser's picture-in-picture window (Chrome's, Firefox's) says neither which page it is from nor that it plays: taken to be what
// plays. The browser's only stream is its; of several the one it had, else the one of the window its player names, else those nobody
// knows, else, all being one window's, them all. It closed: they are their page's again.
struct Item {
    Stream stream;
    uint64_t had = 0;     // its page's window
    uint64_t hadPip = 0;  // the picture-in-picture window it was in
    Match match;
};
void matchAll(std::vector<Item *> &items, const std::vector<Win> &wins, const std::vector<Player> &players, bool settled);

using spatial::Place;

// `r`: the window, `area`: what a window filling the screen has (its sound is then as the app made it), both in the main
// screen's px. strip: it is one of the strip's, so further away the further it is off the screen of `w` x `h`; else (another monitor)
// only to the side.
Place place(const ms_rect &r, const ms_rect &area, int w, int h, bool strip);

}  // namespace stillwater::iface::sound
