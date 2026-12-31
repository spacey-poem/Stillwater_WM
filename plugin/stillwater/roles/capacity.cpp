// How many windows each monitor tiles, from its room (util/tile_capacity.hpp: 640x480 logical px
// cells, so its scale counts) and the person's per-monitor choice (Settings > Display,
// ms_output_info.max_windows, monitors.json by connector), the one place a limit is set:
//  - the main monitor's caps every strip workspace (numbered ones too), an extra monitor's its own
//    desktop; new windows, drops and restores all go by it;
//  - no tile is smaller than the cell, nor than its window's own smallest size (xdg_toplevel's
//    min_size, ms_host.window_min_size) where that is larger: each tree is told its Space, and
//    nothing that doesn't fit it is ever made (roles/lanes.hpp);
//  - when that changes (scale, mode, the bar's room, a monitor plugged, the person's choice, a
//    window's own size) and a workspace no longer fits, its windows are arranged another way, else
//    the newest go, each alone, onto new workspaces at the dynamic ones' end (an extra monitor's,
//    as on unplugging).

#include "interface.hpp"
#include "util/tile_capacity.hpp"

#include <algorithm>

namespace stillwater::iface {

namespace {
constexpr int kGap = 10;  // between tiles (tiling.cpp's)
}  // namespace

tiling::Space Interface::tileSpace(ms_rect area, int limit) const {
    tiling::Space s;
    s.area = area;
    s.gap = kGap;
    s.rules.least = {tiles::kFitW - kGap, tiles::kFitH - kGap};
    s.rules.limit = limit;
    s.own = ownSizes_;
    return s;
}

// What the on-screen keyboard takes of the main monitor (glue/osk_glue.cpp), px.
tiling::Size Interface::keyboardRoom() const {
    const OutputInfo *m = mainOutputInfo();
    if (!m || world.output.rect.w <= 0) return {};
    return {std::max(0, m->rect.w - world.output.rect.w), std::max(0, m->rect.h - world.output.rect.h)};
}

// Where windows float (roles/floating.cpp) the trees only say who is where, and nothing is ever full.
tiling::Space Interface::mainSpace(bool floats) const {
    const ms_rect a = tileArea();
    if (!floats || a.w <= 0) {
        tiling::Space s = tileSpace(a, mainLimit());
        // The keyboard comes and goes: what fits without it stays, smaller for a while, and no window has to leave.
        if (const tiling::Size k = keyboardRoom(); a.w > 0 && a.h > 0 && (k.w || k.h)) {
            const auto less = [&](tiling::Size &z) { z.w = z.w * a.w / (a.w + k.w), z.h = z.h * a.h / (a.h + k.h); };
            less(s.rules.least);
            for (auto &[id, own] : s.own) less(own);
        }
        return s;
    }
    tiling::Space s;
    s.area = {0, 0, 1 << 14, 1 << 14};
    s.gap = 0;
    s.rules.least = {1, 1};
    s.rules.limit = s.most = 256;
    return s;
}

const OutputInfo *Interface::mainOutputInfo() const {
    for (auto &o : world.outputs)
        if (o.primary) return &o;
    return nullptr;
}

int Interface::mainLimit() const {
    const ms_rect a = tileArea();
    if (a.w <= 0) return 4;  // no output yet
    const OutputInfo *m = mainOutputInfo();
    const tiling::Size k = keyboardRoom();
    return tiles::limit(tiles::capacity(a.w + k.w, a.h + k.h, kGap), m ? static_cast<int>(m->maxWindows) : 0);
}

int Interface::outLimit(const OutputInfo &o) const {
    const ms_rect a = outTileArea(o);
    if (a.w <= 0) return 1;
    return tiles::limit(tiles::capacity(a.w, a.h, kGap), static_cast<int>(o.maxWindows));
}

TileTree &Interface::tileTree(uint32_t ws) {
    auto &t = tiles_[ws];
    t.setSpace(mainSpace(t.floats()));
    return t;
}

TileTree &Interface::outTree(uint32_t id) {
    auto &t = outTiles_[id];
    if (const OutputInfo *o = world.extraOutput(id)) t.setSpace(outSpace(*o));
    return t;
}

// A maximized window has its workspace (or monitor) to itself: nothing else opens or is dropped there.
bool Interface::holdsMaximized(const TileTree &t) const {
    for (uint64_t id : t.windows())
        if (auto w = world.windows.find(id); w != world.windows.end() && w->second.maximized()) return true;
    return false;
}

bool Interface::roomOn(uint32_t ws, uint64_t win) const {
    if (fixedOf(ws) == kAgentFixed && !agentBars(win)) return false;  // its own only
    auto it = tiles_.find(ws);
    if (it == tiles_.end()) return !isSolo(ws);
    if (!it->second.contains(win) && (isSolo(ws) || holdsMaximized(it->second))) return false;
    TileTree t = it->second;
    t.setSpace(mainSpace(t.floats()));
    return t.hasRoom(win);
}

void Interface::syncSpaces() {
    const tiling::Space tiled = mainSpace(), floats = mainSpace(true);
    for (auto &[ws, t] : tiles_) t.setSpace(t.floats() ? floats : tiled);
    for (auto &[id, t] : outTiles_)
        if (const OutputInfo *o = world.extraOutput(id)) t.setSpace(outSpace(*o));
}

// Before the window is placed, and whenever its client says another one.
void Interface::ownSize(uint32_t what, const Window &w) {
    tiling::Size s;
    if (what != MS_REMOVED) s.w = w.minW, s.h = w.minH;
    if (s.w > 0 && s.h > 0 && decorated(w)) {  // the tile holds our frame too
        const ms_rect o = decorationOuter({0, 0, s.w, s.h});
        s = {o.w, o.h};
    }
    if (s.w <= tiles::kFitW - kGap && s.h <= tiles::kFitH - kGap) s = {};
    auto it = ownSizes_.find(w.id);
    const tiling::Size was = it != ownSizes_.end() ? it->second : tiling::Size{};
    if (s.w == was.w && s.h == was.h) return;
    if (s.w || s.h) ownSizes_[w.id] = s;
    else ownSizes_.erase(it);
    syncSpaces();
    if (what == MS_CHANGED) limitsDue_ = true;
}

void Interface::enforceLimits() {
    if (enforcing_ || tileArea().w <= 0) return;
    enforcing_ = true;
    limitsDue_ = false;
    syncSpaces();
    // One workspace at a time: an insert renumbers those after it.
    for (int guard = 0; guard < 256; ++guard) {
        uint32_t from = kNoWorkspace;
        for (auto &[ws, t] : tiles_)
            if (ws != 0 && !t.floats() && !t.fits()) {
                from = ws;
                break;
            }
        if (from == kNoWorkspace) break;
        const std::string was = tiles_[from].text();
        const std::vector<uint64_t> out = tiles_[from].refit();
        const ms_rect a = tileArea();
        host.info("tiles: workspace " + std::to_string(from) + " " + was + " doesn't fit " + std::to_string(a.w) + "x" + std::to_string(a.h) + ", limit " +
                  std::to_string(mainLimit()) + ": " + tiles_[from].text() + ", " + std::to_string(out.size()) + " out");
        layoutWorkspace(from);
        for (uint64_t win : out) {
            uint32_t at = firstFixed();
            if (!insertWorkspace(at)) {
                tileTree(from).addWindow(win);  // nowhere to go: stays (over the limit)
                guard = 256;
                continue;
            }
            if (at <= from) ++from;
            tileTree(at).addWindow(win);
            host.moveToWorkspace(win, at);
            layoutWorkspace(at, win);
        }
        if (guard >= 256) layoutWorkspace(from);
    }
    for (auto &[id, t] : outTiles_) {
        if (!world.extraOutput(id) || t.fits()) continue;
        const std::vector<uint64_t> out = t.refit();
        for (uint64_t win : out) {
            outputToStrip(win);
            if (tiledWorkspaceOf(win) == kNoWorkspace && world.windows.count(win) && !world.windows.at(win).minimized()) t.addWindow(win);  // didn't go
        }
        layoutOutput(id);
    }
    enforcing_ = false;
    scheduleCleanup();
}

}  // namespace stillwater::iface
