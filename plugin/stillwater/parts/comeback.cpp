#include "comeback.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <utility>

namespace stillwater::iface {

namespace {
// On one line, and not for ever.
std::string plain(std::string s) {
    if (s.size() > 512) s.resize(512);
    for (char &c : s)
        if (static_cast<unsigned char>(c) < 0x20) c = ' ';
    return s;
}
}  // namespace

uint64_t Comeback::procStart(uint32_t pid) {
    if (!pid) return 0;
    std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    std::getline(in, s);
    const size_t at = s.rfind(')');  // (its name may hold anything)
    if (at == std::string::npos || at + 2 >= s.size() || s[at + 2] == 'Z') return 0;
    std::istringstream f(s.substr(at + 1));
    std::string skip;
    for (int i = 0; i < 19; ++i) f >> skip;
    uint64_t t = 0;
    f >> t;
    return t;
}

void Comeback::save(std::ostream &o, const Was &w) {
    o << "was\t" << w.id << ' ' << w.pid << ' ' << w.start << ' ' << w.ws << ' ' << w.fixed << ' ' << w.minimized << ' ' << w.floating << ' '
      << std::quoted(plain(w.output)) << ' ' << std::quoted(plain(w.app)) << ' ' << std::quoted(plain(w.title)) << '\n';
    for (const std::string &s : w.scopes) o << "was-scope\t" << w.id << ' ' << std::quoted(plain(s)) << '\n';
}

bool Comeback::line(const std::string &kind, std::istream &in) {
    if (kind == "was") {
        Was w;
        if (all_.size() < 1024 && in >> w.id >> w.pid >> w.start >> w.ws >> w.fixed >> w.minimized >> w.floating >> std::quoted(w.output) >>
                                      std::quoted(w.app) >> std::quoted(w.title))
            all_.push_back(std::move(w));
    } else if (kind == "was-scope") {
        uint64_t id = 0;
        std::string s;
        if (in >> id >> std::quoted(s))
            for (Was &w : all_)
                if (w.id == id && w.scopes.size() < 8) w.scopes.push_back(s);
    } else if (kind == "was-active") {
        in >> active >> activeFixed >> focused;
    } else if (kind == "tiles" || kind == "out-tiles") {
        uint32_t where = 0;
        TileTree t;
        if (trees_.size() < 256 && in >> where && t.load(in)) trees_.push_back(t.lanes());
    } else if (kind == "float-user") {
        uint64_t id = 0;
        ms_rect r{};
        if (in >> id >> r.x >> r.y >> r.w >> r.h) floats[id] = r;
    } else if (kind == "free-ws") {
        if (uint32_t ws = 0; floating.size() < 256 && in >> ws) floating.insert(ws);
    } else if (kind == "free") {
        uint64_t id = 0;
        ms_rect r{};
        if (frees.size() < 1024 && in >> id >> r.x >> r.y >> r.w >> r.h && r.w > 0 && r.h > 0 && r.w < 1 << 16 && r.h < 1 << 16) frees[id] = r;
    } else if (kind == "on-top") {
        uint64_t id = 0;
        bool put = false;
        if (in >> id >> put) onTop[id] = put;
    } else {
        return false;
    }
    return true;
}

const Comeback::Was *Comeback::of(uint64_t now) const {
    const auto it = std::find_if(all_.begin(), all_.end(), [&](const Was &w) { return now && w.now == now; });
    return it == all_.end() ? nullptr : &*it;
}

const Comeback::Was *Comeback::claim(uint64_t now, uint32_t pid, uint64_t start, const std::string &app, const std::string &title) {
    if (const Was *w = of(now)) return w;
    const std::string called = plain(title);
    Was *best = nullptr;
    int most = 0;
    for (Was &w : all_) {
        if (w.now) continue;
        int fits = 0;
        if (w.pid == pid && w.start == start && start) fits = w.app != app ? 0 : w.title == called ? 5 : 4;
        // Another process: only once that one is no more.
        else if (!app.empty() && w.app == app && (w.title == called || reopened_.count(app)) && !(w.start && alive(w.pid) == w.start))
            fits = w.title == called ? 3 : 2;
        if (fits > most) most = fits, best = &w;
    }
    if (best) best->now = now;
    return best;
}

tiling::Lanes Comeback::lanes(const Was &w, const std::function<bool(uint64_t)> &there) const {
    for (const tiling::Lanes &t : trees_) {
        if (!t.contains(w.id)) continue;
        std::vector<tiling::Lanes::Lane> out;
        for (const auto &lane : t.lanes()) {
            tiling::Lanes::Lane l{{}, lane.weight};
            for (const auto &tile : lane.tiles) {
                const auto it = std::find_if(all_.begin(), all_.end(), [&](const Was &o) { return o.id == tile.id && o.now; });
                if (it != all_.end() && (it->id == w.id || there(it->now))) l.tiles.push_back({it->now, tile.weight});
            }
            if (!l.tiles.empty()) out.push_back(std::move(l));
        }
        return tiling::Lanes::of(std::move(out), t.flipped());
    }
    return {};
}

std::vector<std::string> Comeback::takeScopes(const std::function<bool(const Was &)> &is) {
    std::vector<std::string> out;
    for (Was &w : all_) {
        if (w.now || w.scopes.empty() || (w.start && alive(w.pid) == w.start) || !is(w)) continue;
        for (std::string &s : std::exchange(w.scopes, {}))
            if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(std::move(s));
    }
    return out;
}

std::vector<std::string> Comeback::ended() const {
    std::vector<std::string> out;
    for (const Was &w : all_)
        if (!w.now && !w.app.empty() && !(w.start && alive(w.pid) == w.start) && std::find(out.begin(), out.end(), w.app) == out.end()) out.push_back(w.app);
    return out;
}

}  // namespace stillwater::iface
