// Whose window a sound is, and where that is (parts/sound_places.hpp).
#include "sound_places.hpp"

#include <cmath>
#include <cstdio>

using namespace stillwater::iface::sound;

int main() {
    int fails = 0;
    auto check = [&](const char *what, bool ok) { std::printf("%s %s\n", ok ? "ok  " : "FAIL", what), fails += !ok; };
    const std::vector<Win> wins = {{1, 100, "a.scope"}, {2, 200, "b.scope"}, {3, 200, "b.scope"}, {4, 300, "c.scope"}, {5, 300, "c.scope", true}, {6, 400, "g.scope", false, true}};
    auto of = [&](Stream s, uint64_t had = 0) { return match(s, wins, had); };
    check("its process's only window", of({100, "a.scope", {}}).window == 1);
    check("a dialog isn't counted", of({300, "c.scope", {}}).window == 4);
    check("two windows: nobody's", of({200, "b.scope", {}}).window == 0 && of({200, "b.scope", {}}).why == "2 windows (its process)");
    check("two windows: it stays with the one it had", of({200, "b.scope", {}}, 3).window == 3);
    check("not with one that is no longer its", of({100, "a.scope", {}}, 3).window == 1);
    check("a helper's parent", of({150, "a.scope", {140, 100}}).window == 1);
    check("a helper whose parent has two isn't given its scope's", of({250, "a.scope", {200}}).window == 0);
    check("one that only shares the scope", of({150, "a.scope", {}}).window == 1);
    Stream closed{160, "a.scope", {100}};
    closed.own = true;
    check("its own window closed: not that of who started it", of(closed).window == 0 && of(closed).why == kNoWindow);
    check("no pid, no scope", of({0, "", {}}).window == 0 && of({0, "", {}}).why == "no window");
    check("windows without a scope aren't those of a stream without", match({9, "", {}}, {{1, 100, ""}}, 0).window == 0);
    check("a game is left alone", of({400, "g.scope", {}}).window == 0 && of({400, "g.scope", {}}, 6).window == 0);
    check("surround is left alone", of({100, "a.scope", {}, 6}).window == 0);

    // A browser (pid 500) with three web apps, and two streams that don't say whose they are.
    std::vector<Win> web = {{11, 500, "w.scope", false, false, "Night Ferry | YouTube Music"}, {12, 500, "w.scope", false, false, "Harbour Lights - Spotify"}, {13, 500, "w.scope", false, false, "Inbox"}, {14, 600, "", false, false, "Night Ferry"}};
    auto item = [](uint64_t had, bool corked = false, const char *title = "Playback") { return Item{{510, "w.scope", {500}, 2, title, corked}, had, {}}; };
    auto all = [&](std::vector<Item> v, std::vector<Player> p, bool settled = true) {
        std::vector<Item *> i;
        for (Item &x : v) i.push_back(&x);
        matchAll(i, web, p, settled);
        std::vector<uint64_t> w;
        for (Item &x : v) w.push_back(x.match.window);
        return w;
    };
    using V = std::vector<uint64_t>;
    const Player ferry{500, "Night Ferry", "Mira Vale", true}, harbour{500, "harbour lights", "", true};
    check("a web app by what its player plays", all({item(0)}, {ferry}) == V{11});
    check("not before it has settled", all({item(0)}, {ferry}, false) == V{0});
    check("a second one starts: it is the new title's, the first stays", all({item(11), item(0)}, {harbour}) == (V{11, 12}));
    check("a second one, the player still at the first: nobody's yet", all({item(11), item(0)}, {ferry}) == (V{11, 0}));
    check("two at once, neither known: neither", all({item(0), item(0)}, {ferry}) == (V{0, 0}));
    check("one that stopped doesn't count", all({item(0, true), item(0)}, {ferry}) == (V{0, 11}));
    check("a stopped one keeps its window, and a new one may have the same", all({item(11, true), item(0)}, {ferry}) == (V{11, 11}));
    check("paused: nobody's", all({item(0)}, {{500, "Night Ferry", "", false}}) == V{0});
    check("another program's player says nothing here", all({item(0)}, {{600, "Night Ferry", "", true}}) == V{0});
    check("a title no window has: nobody's, or whose it was", all({item(0)}, {{500, "Slack Water", "", true}}) == V{0} && all({item(12)}, {{500, "Slack Water", "", true}}) == V{12});
    check("the only stream goes with its title", all({item(12)}, {ferry}) == V{11});
    check("a stream that names itself", all({item(0, false, "Inbox"), item(0, false, "Night Ferry")}, {}) == (V{13, 11}));
    web[2].title = "Night Ferry (live)";
    check("a title two windows have: nobody's", all({item(0)}, {ferry}) == V{0});
    web[2].title = "Inbox", web[0].title = "Mira Vale - YouTube Music";
    check("by the artist when no window has the title", all({item(0)}, {ferry}) == V{11});

    const ms_rect area{8, 8, 1904, 1000};
    auto at = [&](ms_rect r, bool strip = true) { return place(r, area, 1920, 1080, strip); };
    auto is = [](Place p, float l, float r, float q) { return std::fabs(p.left - l) < .02f && std::fabs(p.right - r) < .02f && std::fabs(p.quieter - q) < .1f; };
    check("a window filling the tiles: exactly as it was", at(area) == Place{});
    check("and so with a frame of its own", at({11, 11, 1898, 994}) == Place{});
    check("full screen: exactly as it was", at({0, 0, 1920, 1080}) == Place{});
    check("the left half", is(at({8, 8, 948, 1000}), -1, 0, 0));
    check("the right half", is(at({964, 8, 948, 1000}), 0, 1, 0));
    check("a small one in the middle", is(at({860, 400, 200, 200}), -.105f, .105f, 0));
    check("a screen to the right", is(at({1928, 8, 1904, 1000}), 1, 1, 6));
    check("a screen down: quieter, no side", is(at({8, 1088, 1904, 1000}), -1, 1, 6));
    check("zoomed out, in the middle: its picture's width", is(at({480, 270, 960, 540}), -.504f, .504f, 0));
    check("zoomed out, the next one half in view", is(at({1500, 270, 840, 540}), .567f, 1, 3));
    check("half way out", is(at({968, 8, 1904, 1000}), .008f, 1, 3));
    check("far away: no quieter than 12 dB", at({19200, 8, 1904, 1000}).quieter == 12.f);
    check("half the strength: half way there", is(tuned({0, 1, 6}, 50, 6), -.5f, 1, 6));
    check("no strength, nothing for being away: as it was", tuned({1, 1, 12}, 0, 0) == Place{-1, 1, 0, true});
    check("another monitor: the side only", is(at({1920, 0, 1280, 800}, false), 1, 1, 0));
    check("nothing to go by: as it was", at({}) == Place{} && place(area, {}, 1920, 1080, true) == Place{});
    std::printf("%s\n", fails ? "FAILED" : "all good");
    return fails != 0;
}
