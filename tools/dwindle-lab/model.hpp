// The lab around lanes.hpp: one screen, its bar and limits, its workspaces. The rules around the
// tiling that the interface layer keeps elsewhere (margins and gap: roles/tiling.cpp; new
// windows: placeNewWindow; the other workspaces) are here in small.
#pragma once

#include "lanes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace dwindlelab {

using namespace stillwater::tiling;

constexpr int kGap = 10, kMargin = 5;  // tiling.cpp's

inline bool inside(const ms_rect &r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

enum class Edge { None, Bottom, Top, Left, Right };

struct Screen {
    int w = 1920, h = 1080;  // physical px, as it stands (a portrait one is taller than wide)
    double scale = 1;
    Edge edge = Edge::Bottom;
    int bar = 42;            // logical px the bar keeps
    int chosen = 0;          // windows per workspace (0: Auto, as many as fit)
    int least = 566, comfortable = 800;  // widths; the heights are 3/4 of them
    Fill fill = Fill::Comfortable;
    std::map<uint64_t, Size> own;

    int lw() const { return int(std::lround(w / scale)); }
    int lh() const { return int(std::lround(h / scale)); }
    ms_rect area() const {
        ms_rect r{0, 0, lw(), lh()};
        const int b = edge == Edge::None ? 0 : bar;
        if (edge == Edge::Top) r.y += b;
        if (edge == Edge::Left) r.x += b;
        if (edge == Edge::Top || edge == Edge::Bottom) r.h -= b;
        if (edge == Edge::Left || edge == Edge::Right) r.w -= b;
        return {r.x + kMargin, r.y + kMargin, std::max(1, r.w - 2 * kMargin), std::max(1, r.h - 2 * kMargin)};
    }
    Space space() const {
        Space s;
        s.area = area();
        s.gap = kGap;
        // 566 x 422 is tile_capacity.hpp's 576 x 432 cell less the gap.
        s.rules.least = {least, int(std::lround((least + kGap) * 0.75)) - kGap};
        s.rules.comfortable = {comfortable, int(std::lround(comfortable * 0.75))};
        s.rules.fill = fill;
        s.rules.limit = chosen > 0 ? chosen : 16;
        s.own = own;
        return s;
    }
    // `ids` placed one after another; what has no room goes to `over`.
    Lanes filled(const std::vector<uint64_t> &ids, std::vector<uint64_t> *over = nullptr) const {
        const Space s = space();
        Lanes l;
        for (uint64_t id : ids)
            if (!l.place(id, s) && over) over->push_back(id);
        return l;
    }
};

struct Lab {
    Screen screen;
    // What a change of the screen does: true, the arrangements stay and only give way where they no
    // longer fit (refit), as a live session would; false, every window is placed again in order.
    bool keep = false;
    std::vector<Lanes> ws = std::vector<Lanes>(1);
    size_t active = 0;
    std::vector<uint64_t> order;                // every window, in the order it came to its workspace
    std::vector<std::vector<uint64_t>> groups;  // who is with whom, as last arranged by hand
    uint64_t next = 1;

    Lanes &now() { return ws[active]; }
    const Lanes &now() const { return ws[active]; }

    // After anything done by hand: empty workspaces go (never the last), the arrangement is noted.
    void settle() {
        for (size_t i = ws.size(); i-- > 0;)
            if (ws[i].empty() && ws.size() > 1) {
                ws.erase(ws.begin() + long(i));
                if (active > i || active == ws.size()) --active;
            }
        groups.clear();
        for (auto &l : ws) groups.push_back(ordered(l));
    }
    std::vector<uint64_t> ordered(const Lanes &l) const {
        std::vector<uint64_t> out;
        for (uint64_t id : order)
            if (l.contains(id)) out.push_back(id);
        return out;
    }
    void alone(uint64_t id, size_t where) {
        Lanes l;
        l.place(id, screen.space());
        ws.insert(ws.begin() + long(where), std::move(l));
    }
    void reopen() {
        ws.clear();
        std::vector<uint64_t> over;
        for (auto &g : groups) ws.push_back(screen.filled(g, &over));
        for (uint64_t id : over) alone(id, ws.size());
        if (ws.empty()) ws.emplace_back();
        active = std::min(active, ws.size() - 1);
    }
    void changed() {
        if (!keep) return reopen();
        const Space s = screen.space();
        for (size_t i = 0, n = ws.size(); i < n; ++i)
            for (uint64_t id : ws[i].refit(s)) alone(id, ws.size());
    }
    // A new window: here while there's room, else on a workspace of its own after this one.
    void open() {
        const uint64_t id = next++;
        order.push_back(id);
        if (!now().place(id, screen.space())) alone(id, ++active);
        settle();
    }
    void remove(uint64_t id) {
        const Space s = screen.space();
        for (auto &l : ws)
            if (l.contains(id)) l.remove(id, s);
        std::erase(order, id);
        screen.own.erase(id);
        settle();
    }
    void removeNewest() {
        if (!order.empty()) remove(*std::max_element(order.begin(), order.end()));
        if (order.empty()) next = 1;
    }
    void clear() {
        ws.assign(1, {});
        order.clear();
        groups.clear();
        screen.own.clear();
        active = 0, next = 1;
    }
    void fill(int count) {  // on one workspace
        clear();
        groups.emplace_back();
        for (int i = 0; i < count; ++i) order.push_back(next), groups[0].push_back(next++);
        reopen();
    }
    // The window's own smallest size, one step round: none, 800x600, 1100x700.
    void nextOwn(uint64_t id) {
        auto it = screen.own.find(id);
        if (it == screen.own.end()) screen.own[id] = {800, 600};
        else if (it->second.w == 800) it->second = {1100, 700};
        else screen.own.erase(it);
        const bool was = std::exchange(keep, true);  // only what must give way
        changed();
        keep = was;
        settle();
    }
    // To workspace `to` (ws.size(): a new one): as dropped (`as`), else placed as a new window.
    void move(uint64_t id, size_t to, const Lanes *as = nullptr) {
        const Space s = screen.space();
        if (to > ws.size() || (to < ws.size() && ws[to].contains(id))) return;
        if (to < ws.size() && as) ws[to] = *as;
        else if (to < ws.size() && !ws[to].place(id, s)) return;
        now().remove(id, s);
        if (to == ws.size()) alone(id, to);
        std::erase(order, id);
        order.push_back(id);
        settle();
    }
    uint64_t windowAt(double x, double y) const {
        for (auto &[id, r] : now().layout(screen.space()))
            if (inside(r, x, y)) return id;
        return 0;
    }
};

struct Preset {
    const char *name;
    int w, h;
    double scale;
};
inline constexpr Preset kPresets[] = {
    {"Laptop", 1366, 768, 1},      {"Full HD", 1920, 1080, 1},     {"QHD", 2560, 1440, 1},      {"4K at 150%", 3840, 2160, 1.5},
    {"Ultrawide", 3440, 1440, 1},  {"Ultrawide FHD", 2560, 1080, 1}, {"Super ultrawide", 5120, 1440, 1}, {"Square", 1920, 1920, 1},
    {"FHD portrait", 1080, 1920, 1}, {"QHD portrait", 1440, 2560, 1}, {"4K port. 150%", 2160, 3840, 1.5}, {"UW portrait", 1440, 3440, 1},
};

}  // namespace dwindlelab
