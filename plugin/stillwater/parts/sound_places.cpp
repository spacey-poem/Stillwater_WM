#include "sound_places.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace stillwater::iface::sound {

namespace {
constexpr float kPerScreen = 6.f, kMostQuieter = 12.f;  // dB: a cue to where it is, never gone
}

Match match(const Stream &s, const std::vector<Win> &wins, uint64_t had) {
    if (s.channels > 2) return {0, "more than two channels", {}};
    auto pick = [&](auto same, const char *by) -> Match {
        const Win *one = nullptr;
        std::vector<uint64_t> all;
        for (const Win &w : wins)
            if (!w.dialog && same(w)) {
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
}

Place tuned(Place p, int strength, int away) {
    const float s = float(std::clamp(strength, 0, 100)) / 100.f;
    return {-1.f + (p.left + 1.f) * s, 1.f + (p.right - 1.f) * s, p.quieter * float(std::max(0, away)) / kPerScreen, strength <= 0};
}

Place place(const ms_rect &r, const ms_rect &area, int w, int h, bool strip) {
    if (r.w <= 0 || r.h <= 0 || area.w <= 0 || w <= 0 || h <= 0) return {};
    const float half = float(area.w) / 2, mid = float(area.x) + half;
    auto at = [&](int x) {  // (a window's frame of a few px from the edge is at the edge: its sound stays as it is, to the bit)
        const float v = std::clamp((float(x) - mid) / half, -1.f, 1.f);
        return v < -.98f ? -1.f : v > .98f ? 1.f : v;
    };
    Place p{at(r.x), at(r.x + r.w)};
    if (!strip) return p;
    const float inW = float(std::max(0, std::min(r.x + r.w, w) - std::max(r.x, 0))), inH = float(std::max(0, std::min(r.y + r.h, h) - std::max(r.y, 0)));
    const float hidden = 1.f - inW * inH / (float(r.w) * float(r.h));
    const float beyond = float(std::max({0, -(r.x + r.w), r.x - w})) / float(w) + float(std::max({0, -(r.y + r.h), r.y - h})) / float(h);
    p.quieter = std::min(kMostQuieter, kPerScreen * (hidden + beyond));
    return p;
}

}  // namespace stillwater::iface::sound
