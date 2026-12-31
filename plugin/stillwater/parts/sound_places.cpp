#include "sound_places.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace stillwater::iface::sound {

Match match(const Stream &s, const std::vector<Win> &wins, uint64_t had) {
    if (s.channels > 2) return {0, "more than two channels", {}};
    auto pick = [&](auto same, const char *by) -> Match {
        const Win *one = nullptr;
        std::vector<uint64_t> all;
        for (const Win &w : wins)
            if (!w.dialog && !w.pip && same(w)) {
                all.push_back(w.id);
                if (!one || w.id == had) one = &w;
            }
        if (all.empty()) return {};
        if (all.size() > 1 && one->id != had) return {0, std::to_string(all.size()) + " windows (" + by + ")", all};
        if (one->game) return {0, "a game", {}};
        return {one->id, by, all.size() > 1 ? all : std::vector<uint64_t>{}};
    };
    Match m;
    if (s.pid > 1) m = pick([&](const Win &w) { return w.pid == s.pid; }, "its process");
    for (size_t i = 0; m.why.empty() && !s.own && i < s.above.size(); ++i)
        if (s.above[i] > 1) m = pick([&](const Win &w) { return w.pid == s.above[i]; }, "a parent process");
    if (m.why.empty() && !s.own && !s.scope.empty()) m = pick([&](const Win &w) { return w.scope == s.scope; }, "its scope");
    if (m.why.empty()) m.why = kNoWindow;
    return m;
}

namespace {
std::string lower(const std::string &s) {
    std::string out = s;
    for (char &c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}
}  // namespace

uint64_t titled(const std::vector<Win> &wins, const std::vector<uint64_t> &among, const std::string &title, const std::string &artist) {
    for (const std::string &what : {lower(title), lower(artist)}) {
        if (what.size() < 2) continue;
        uint64_t one = 0;
        int n = 0;
        for (const Win &w : wins)
            if (std::find(among.begin(), among.end(), w.id) != among.end() && lower(w.title).find(what) != std::string::npos) one = w.id, ++n;
        if (n) return n == 1 ? one : 0;
    }
    return 0;
}

// Picture-in-picture windows take their streams.
static void pictures(std::vector<Item *> &items, const std::vector<Win> &wins, const std::vector<Player> &players, bool settled) {
    std::vector<const Win *> pips;
    for (const Win &w : wins)
        if (w.pip) pips.push_back(&w);
    if (pips.empty()) return;
    std::sort(pips.begin(), pips.end(), [](const Win *a, const Win *b) { return a->id > b->id; });  // the newest first
    auto browsers = [](const Item *i, const Win &w) {
        const Stream &s = i->stream;
        return s.channels <= 2 && (s.pid == w.pid || (!s.own && (std::find(s.above.begin(), s.above.end(), w.pid) != s.above.end() || (!s.scope.empty() && s.scope == w.scope))));
    };
    auto in = [&](Item *i, const Win &w) {
        i->match = {w.id, "its picture-in-picture window", {}, i->match.window};
    };
    std::vector<const Win *> empty;
    for (const Win *w : pips) {
        bool any = false;
        for (Item *i : items)
            if (i->hadPip == w->id && browsers(i, *w)) in(i, *w), any |= !i->stream.corked;
        if (!any) empty.push_back(w);
    }
    for (const Win *w : empty) {
        std::vector<Item *> live, unknown;
        for (Item *i : items)
            if (!i->stream.corked && i->match.page == 0 && i->match.window != w->id && browsers(i, *w) && std::none_of(pips.begin(), pips.end(), [&](const Win *p) { return p->id == i->match.window; })) {
                live.push_back(i);
                if (!i->match.window) unknown.push_back(i);
            }
        if (live.size() < 2) {
            for (Item *i : live) in(i, *w);
            continue;
        }
        if (!settled) {  // looked at again then
            live[0]->match.among.push_back(w->id);
            continue;
        }
        uint64_t named = 0;
        std::vector<uint64_t> pages;
        for (const Win &p : wins)
            if (p.pid == w->pid && !p.pip && !p.dialog) pages.push_back(p.id);
        for (const Player &p : players)
            if (p.playing && p.pid == w->pid && !named) named = titled(wins, pages, p.title, p.artist);
        std::vector<Item *> its;
        for (Item *i : live)
            if (named && i->match.window == named) its.push_back(i);
        if (its.empty()) its = unknown;
        if (its.empty() && std::all_of(live.begin(), live.end(), [&](const Item *i) { return i->match.window == live[0]->match.window; })) its = live;
        for (Item *i : its) in(i, *w);
    }
}

void matchAll(std::vector<Item *> &items, const std::vector<Win> &wins, const std::vector<Player> &players, bool settled) {
    std::map<std::vector<uint64_t>, std::vector<Item *>> shared;
    for (Item *i : items) {
        i->match = match(i->stream, wins, i->had);
        if (!i->match.among.empty()) shared[i->match.among].push_back(i);
    }
    auto win = [&](uint64_t id) { return std::find_if(wins.begin(), wins.end(), [&](const Win &w) { return w.id == id; }); };
    auto give = [&](Item *i, uint64_t id, const char *why) { i->match.window = win(id)->game ? 0 : id, i->match.why = win(id)->game ? "a game" : why; };
    for (auto &[among, all] : shared) {
        std::vector<Item *> live, open;
        for (Item *i : all) {
            // Its own title says it (mpv's windows); a browser's never does.
            if (const uint64_t own = titled(wins, among, i->stream.title, {})) give(i, own, "its title");
            if (i->stream.corked) continue;
            live.push_back(i);
            if (!i->match.window) open.push_back(i);
        }
        if (!settled || live.empty()) continue;
        const Player *says = nullptr;
        int playing = 0;
        for (const Player &p : players)
            if (p.playing && p.pid && std::any_of(among.begin(), among.end(), [&](uint64_t id) { return win(id)->pid == p.pid; })) says = &p, ++playing;
        const uint64_t id = playing == 1 ? titled(wins, among, says->title, says->artist) : 0;
        if (!id) continue;
        // The only one there is: also when it was another's (a tab went to a window of its own).
        if (live.size() == 1) give(live[0], id, "what its player plays");
        else if (open.size() == 1 && std::none_of(live.begin(), live.end(), [&](const Item *i) { return i->match.window == id; })) give(open[0], id, "what its player plays");
    }
    pictures(items, wins, players, settled);
}

Place place(const ms_rect &r, const ms_rect &area, int w, int h, bool strip) {
    if (r.w <= 0 || r.h <= 0) return {};
    return spatial::where(float(r.x), float(r.y), float(r.w), float(r.h), {float(area.x), float(area.y), float(area.w), float(area.h), float(w), float(h)}, strip);
}

}  // namespace stillwater::iface::sound
