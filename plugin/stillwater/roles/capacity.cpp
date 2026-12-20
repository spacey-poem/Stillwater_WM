// How many windows each monitor tiles, from its room (util/tile_capacity.hpp:
// 640x480 logical px cells, so its scale counts) and the person's per-monitor
// choice (Settings > Display, ms_output_info.max_windows, monitors.json by
// connector):
//  - the main monitor's limit caps every strip workspace (numbered ones too),
//    an extra monitor's its own desktop;
//  - each tree is told its monitor's grid (Dwindle::setGrid): new windows
//    fill the long axis first (columns on a landscape monitor), then rows;
//  - when a monitor changes (scale, mode, the bar's room, plugged, the
//    person's choice) and a workspace holds more than now fits, its newest
//    windows over the limit go, each alone, onto new workspaces at the
//    dynamic ones' end (an extra monitor's, as on unplugging).

#include "interface.hpp"
#include "util/tile_capacity.hpp"

#include <algorithm>

namespace stillwater::iface {

namespace {
constexpr int kGap = 10;  // between tiles (tiling.cpp's)
}  // namespace

DwindleGrid Interface::gridIn(ms_rect area) const {
    if (area.w <= 0 || area.h <= 0) return {};
    const auto c = tiles::capacity(area.w, area.h, kGap);
    const bool land = area.w >= area.h;
    return {land ? c.cols : c.rows, land ? c.rows : c.cols, tiles::kFloorW, tiles::kFloorH};
}

const OutputInfo *Interface::mainOutputInfo() const {
    for (auto &o : world.outputs)
        if (o.primary) return &o;
    return nullptr;
}

int Interface::mainLimit() const {
    const ms_rect a = tileArea();
    if (a.w <= 0) return std::clamp(settings_.maxWindowsPerWorkspace, 1, tiles::kMostTiles);  // no output yet
    const OutputInfo *m = mainOutputInfo();
    return tiles::limit(tiles::capacity(a.w, a.h, kGap), m ? static_cast<int>(m->maxWindows) : 0);
}

int Interface::outLimit(const OutputInfo &o) const {
    const ms_rect a = outTileArea(o);
    if (a.w <= 0) return 1;
    return tiles::limit(tiles::capacity(a.w, a.h, kGap), static_cast<int>(o.maxWindows));
}

Dwindle &Interface::tileTree(uint32_t ws) {
    auto &t = tiles_[ws];
    t.setGrid(gridIn(tileArea()));
    return t;
}

Dwindle &Interface::outTree(uint32_t id) {
    auto &t = outTiles_[id];
    if (const OutputInfo *o = world.extraOutput(id)) t.setGrid(gridIn(outTileArea(*o)));
    return t;
}

void Interface::syncGrids() {
    const DwindleGrid main = gridIn(tileArea());
    for (auto &[ws, t] : tiles_) t.setGrid(main);
    for (auto &[id, t] : outTiles_)
        if (const OutputInfo *o = world.extraOutput(id)) t.setGrid(gridIn(outTileArea(*o)));
}

// The newest window of a tree (window ids only grow).
static uint64_t newest(const Dwindle &t) {
    const auto wins = t.windows();
    return wins.empty() ? 0 : *std::max_element(wins.begin(), wins.end());
}

void Interface::enforceLimits() {
    if (enforcing_ || tileArea().w <= 0) return;
    enforcing_ = true;
    syncGrids();
    // One window at a time: an insert renumbers the workspaces after it.
    for (int guard = 0; guard < 256; ++guard) {
        uint64_t win = 0;
        uint32_t from = kNoWorkspace;
        const int lim = mainLimit();
        for (auto &[ws, t] : tiles_)
            if (ws != 0 && static_cast<int>(t.count()) > lim) {
                win = newest(t), from = ws;
                break;
            }
        if (win) {
            tiles_[from].remove(win);
            layoutWorkspace(from);
            uint32_t at = firstFixed();
            if (!insertWorkspace(at)) {
                tileTree(from).addWindow(win);  // nowhere to go: stays (over the limit)
                layoutWorkspace(from);
                break;
            }
            tileTree(at).addWindow(win);
            host.moveToWorkspace(win, at);
            layoutWorkspace(at, win);
            continue;
        }
        uint32_t out = 0;
        for (auto &[id, t] : outTiles_)
            if (const OutputInfo *o = world.extraOutput(id); o && static_cast<int>(t.count()) > outLimit(*o)) {
                win = newest(t), out = id;
                break;
            }
        if (!win) break;
        outputToStrip(win);
        if (outputOf(win) == out) break;  // didn't move
    }
    enforcing_ = false;
    scheduleCleanup();
}

}  // namespace stillwater::iface
