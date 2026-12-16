// The extra monitors: every output but the main one (the core's
// ms_output_info; the main one holds the strip, the bars and the overview)
// is one plain desktop of its own, out of the strip's workspaces:
//  - its windows tile dwindle-style in its whole area (no bars there), at
//    most its Settings' limit (ms_output_info.max_windows; unset: the
//    strip's maxWindowsPerWorkspace), in its own px and at its own scale
//    (the core: item space MS_SPACE_OUTPUT(id), the window's surfaces enter
//    that output and get its fractional scale);
//  - a window gets there by being carried there (roles/tile_drag.cpp): the
//    pointer goes on across the monitor's edge and the card with it
//    (node_span), or, in the overview, over that monitor's symbol; the drop
//    lands it in the tile under the pointer as any drop does (the card
//    flying in and growing into the window hides its resize to the new
//    scale). Carried back onto the main output it goes into a workspace as
//    from any other;
//  - new windows open on the main output, but for a monitor that is a numbered
//    workspace and has the focus (roles/output_workspaces.cpp);
//  - a window's dialogs open on its monitor, centred;
//  - unplugged (or made the main one), a monitor's windows each go alone
//    onto a new workspace at the dynamic ones' end; plugged back, the ones
//    still around go back to it (outHome_, by connector);
//  - the overview shows the monitors' arrangement as a symbolic in the top
//    right (the strip moved aside for it: left for the column, down for the
//    row), each extra monitor with its windows' tiles; the one a carried
//    window is over, or the pointer, is lit, and lights up again a moment on
//    the drop; beside the strip each also has a live preview
//    (roles/output_previews.cpp);
//  - the main output's edge reveals (TOP, RIGHT...) and the hot corner don't
//    fire where another monitor carries on past that edge.
// Stashed across a reload ("out-tiles", "out-home").

#include "interface.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/palette.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr int kGap = 10;      // between tiles (tiling.cpp's)
constexpr int kMargin = 5;    // between the tiles and the output's edge
constexpr int kMaxTiles = 4;  // the most a tree holds
constexpr float kSymbolW = 260.f, kSymbolH = 150.f;  // the symbolic's most, main px
constexpr int kSymbolMargin = 28;                     // from the screen's edges
constexpr uint32_t kLitMs = 700;                      // a drop's light on the symbol

bool inside(const ms_rect &r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

}  // namespace

// ---- where things are --------------------------------------------------------

const OutputInfo *Interface::pointerOutput() const {
    for (auto &o : world.outputs)
        if (!o.primary && inside(o.rect, pointerX_, pointerY_)) return &o;
    return nullptr;
}

bool Interface::offMainAt(double x, double y) const {
    for (auto &o : world.outputs)
        if (!o.primary && inside(o.rect, x, y)) return true;
    return false;
}

ms_rect Interface::outTileArea(const OutputInfo &o) const {
    if (o.rect.w <= 2 * kMargin || o.rect.h <= 2 * kMargin) return {};
    return {kMargin, kMargin, o.rect.w - 2 * kMargin, o.rect.h - 2 * kMargin};
}

int Interface::outLimit(const OutputInfo &o) const {
    const int n = o.maxWindows > 0 ? static_cast<int>(o.maxWindows) : settings_.maxWindowsPerWorkspace;
    return std::clamp(n, 1, kMaxTiles);
}

std::vector<std::pair<uint64_t, ms_rect>> Interface::outTileRects(uint32_t id, const Dwindle &t) const {
    const OutputInfo *o = world.extraOutput(id);
    if (!o) return {};
    const ms_rect area = outTileArea(*o);
    if (area.w <= 0) return {};
    return t.layout(area, kGap, area.w >= area.h);
}

uint32_t Interface::outputOf(uint64_t win) const {
    for (auto &[id, t] : outTiles_)
        if (t.contains(win)) return id;
    return 0;
}

// ---- tiling ------------------------------------------------------------------

// The item space a window's rect is in: its extra output's, else its workspace.
uint32_t Interface::winSpace(const Window &w) const {
    if (w.output && world.extraOutput(w.output)) return MS_SPACE_OUTPUT(w.output);
    if (const uint32_t o = outputOf(w.id); o && world.extraOutput(o)) return MS_SPACE_OUTPUT(o);
    return w.workspace;
}

void Interface::layoutOutput(uint32_t id) {
    auto t = outTiles_.find(id);
    const OutputInfo *o = world.extraOutput(id);
    if (t == outTiles_.end() || !o) return;  // not yet told of it (a reload's replay): onOutputs() lays it out
    for (auto &[wid, r] : outTileRects(id, t->second)) {
        auto wit = world.windows.find(wid);
        if (wit == world.windows.end()) continue;
        const Window &w = wit->second;
        ms_rect box = r;
        // Fullscreen and maximized cover the monitor.
        if (w.fullscreen() || w.maximized()) box = {0, 0, o->rect.w, o->rect.h};
        else if (decorated(w)) box = decorationContent(box);
        layoutBoxes_[wid] = box;
        if (splashFollow(wid, box)) continue;
        if (inMotion(wid)) continue;  // a drop lands it itself, in the box above
        Item item;
        item.space(MS_SPACE_OUTPUT(id)).rect(box.x, box.y, box.w, box.h).configure(box.w, box.h);
        host.item(w.surface, item);
    }
    if (viewZoomedOut()) outSymbolsSync();
}

void Interface::layoutOutputs() {
    for (auto &[id, t] : outTiles_) layoutOutput(id);
}

// The window events of an extra output's windows (and of their dialogs).
// False: not one of them, the strip's tiling takes it.
bool Interface::outputWindow(uint32_t what, const Window &w) {
    const uint32_t in = outputOf(w.id);
    if (what == MS_REMOVED) {
        outHome_.erase(w.id);
        if (!in) return false;
        outTiles_[in].remove(w.id);
        layoutOutput(in);
        // Closed in a numbered monitor: the focus stays there (the core gave it to whatever was used last).
        if (w.focused() && outputFixed(in) && (lastUsedOn(in, 0, w.id) || (pointerOutput() && pointerOutput()->id == in))) focusOutput(in, w.id);
        return true;
    }
    // A dialog of a window on an extra output (its parent, its app's window: roles/dialogs.cpp):
    // opens centred on that monitor.
    if (const uint64_t owner = what == MS_ADDED && w.floating() && !w.output ? dialogOwner(w.id) : 0) {
        if (const uint32_t po = outputOf(owner)) {
            if (const OutputInfo *o = world.extraOutput(po)) {
                const int cw = std::min(w.rect.w, o->rect.w), ch = std::min(w.rect.h, o->rect.h);
                host.item(w.surface, Item().space(MS_SPACE_OUTPUT(po)).rect((o->rect.w - cw) / 2, (o->rect.h - ch) / 2, cw, ch).instant());
            }
            return true;
        }
    }
    if (!w.output && !in) return false;
    if (w.output && !in && tiles(w) && w.mapped()) {
        // On an output the core says (kept across a reload, the tree not stashed): into its tree.
        if (const uint32_t was = tiledWorkspaceOf(w.id); was != kNoWorkspace) {
            tiles_[was].remove(w.id);
            layoutWorkspace(was);
        }
        outTiles_[w.output].addWindow(w.id);
    }
    const uint32_t id = w.output ? w.output : in;
    if (in && !tiles(w)) {
        // Floated or minimized: out of the tree. A minimized one comes back
        // to the strip (its restore is the strip's).
        outTiles_[in].remove(w.id);
        layoutOutput(in);
        if (w.minimized()) {
            if (const uint32_t n = outputFixed(in)) {  // a numbered monitor's: back to it
                RestorePoint p;
                p.alone = true;  // no tile kept
                p.fixed = n;
                restorePoints_[w.id] = p;
            }
            releaseFromOutput(w.id, 0);
        }
        return true;
    }
    if (in && w.output && in != w.output) {
        outTiles_[in].remove(w.id);
        outTiles_[w.output].addWindow(w.id);
        layoutOutput(in);
    }
    if ((w.output || in) && tiles(w) && w.mapped()) tiledMapped_.insert(w.id);
    layoutOutput(id);
    return true;
}

// Onto extra output `id`, into `slot` (else the shallowest tile); false if
// it is full or gone.
bool Interface::moveToOutput(uint64_t win, uint32_t id, const DwindleSlot *slot) {
    auto it = world.windows.find(win);
    const OutputInfo *o = world.extraOutput(id);
    if (it == world.windows.end() || !o) return false;
    const Window &w = it->second;
    const uint32_t from = outputOf(win);
    if (from == id) return true;
    auto &tree = outTiles_[id];
    if (static_cast<int>(tree.count()) >= outLimit(*o)) return false;
    if (from) {
        outTiles_[from].remove(win);
        layoutOutput(from);
    }
    if (const uint32_t was = tiledWorkspaceOf(win); was != kNoWorkspace) {
        tiles_[was].remove(win);
        layoutWorkspace(was);
    }
    // Parked on the home workspace (out of the strip's: an emptied one
    // goes), then fixed to that output.
    if (w.workspace != 0) host.moveToWorkspace(win, 0);
    host.item(w.surface, Item().space(MS_SPACE_OUTPUT(id)));
    if (slot) tree.insertAt(win, *slot);
    else tree.addWindow(win);
    outHome_.erase(win);
    layoutOutput(id);
    scheduleCleanup();
    return true;
}

void Interface::releaseFromOutput(uint64_t win, uint32_t ws) {
    if (const uint32_t from = outputOf(win)) {
        outTiles_[from].remove(win);
        layoutOutput(from);
    }
    auto it = world.windows.find(win);
    if (it == world.windows.end()) return;
    host.item(it->second.surface, Item().space(ws));
}

void Interface::outputToStrip(uint64_t win) {
    auto it = world.windows.find(win);
    if (it == world.windows.end()) return;
    releaseFromOutput(win, 0);
    if (it->second.minimized()) return;  // its restore places it
    uint32_t at = firstFixed();
    if (!insertWorkspace(at)) return;
    tiles_[at].addWindow(win);
    host.item(it->second.surface, Item().space(at));
    host.moveToWorkspace(win, at);
    layoutWorkspace(at, win);
}

// The monitors changed: windows off the ones gone (or made the main one)
// onto the strip, back to the ones come back, everything laid out again,
// the overview's room for the symbolic.
void Interface::onOutputs() {
    for (auto &o : world.outputs) outNames_[o.id] = o.name;
    brightnessOutputs();  // glue/brightness_glue.cpp: new monitors probed for DDC/CI
    // Gone, or the main one now.
    std::vector<uint32_t> gone;
    for (auto &[id, t] : outTiles_)
        if (!world.extraOutput(id)) gone.push_back(id);
    for (uint32_t id : gone) {
        const std::vector<uint64_t> wins = outTiles_[id].windows();
        outTiles_.erase(id);
        const auto name = outNames_.find(id);
        uint32_t number = 0;
        if (name != outNames_.end())
            if (auto m = monitorWorkspaces_.find(name->second); m != monitorWorkspaces_.end()) number = m->second;
        for (uint64_t win : wins) {
            if (!world.windows.count(win)) continue;
            // Not back to the one that became the main output: it is there already.
            const bool nowMain = std::any_of(world.outputs.begin(), world.outputs.end(), [&](const OutputInfo &o) { return o.id == id && o.primary; });
            if (name != outNames_.end() && !nowMain) outHome_[win] = name->second;
            // A numbered monitor's: its number is on the strip again, with them (as many as it takes).
            if (number) {
                const uint32_t at = ensureFixed(number);
                if (at != kNoWorkspace && static_cast<int>(tiles_[at].count()) < settings_.maxWindowsPerWorkspace) {
                    outputToWorkspace(win, at);
                    continue;
                }
            }
            outputToStrip(win);
        }
    }
    // Come back: their windows go home (as many as it takes).
    for (auto it = outHome_.begin(); it != outHome_.end();) {
        const OutputInfo *home = nullptr;
        for (auto &o : world.outputs)
            if (!o.primary && o.name == it->second) home = &o;
        auto w = world.windows.find(it->first);
        if (w == world.windows.end()) {
            it = outHome_.erase(it);
            continue;
        }
        if (!home || w->second.minimized() || w->second.fullscreen() || !tiles(w->second)) {
            ++it;
            continue;
        }
        const uint64_t win = it->first;
        ++it;
        moveToOutput(win, home->id);  // erases its outHome_ entry
    }
    scheduleCleanup();  // settleNumbered(): a number that is a monitor's now
    layoutOutputs();
    overviewParams();  // room for the symbolic, or none
    overviewChrome();
    windowsChanged();
}

// ---- carried there (roles/tile_drag.cpp) --------------------------------------

uint64_t Interface::outWindowAt(uint32_t id, double lx, double ly) const {
    auto t = outTiles_.find(id);
    if (t == outTiles_.end()) return 0;
    for (auto &[wid, r] : outTileRects(id, t->second))
        if (wid != drag_.win && inside(r, lx, ly)) return wid;
    return 0;
}

// dragSlotAt() on an extra output: the half (and quarter) under the
// pointer, as its tree stands without the carried window. False: no room.
bool Interface::outSlotAt(const OutputInfo &o, double lx, double ly, DwindleSlot &slot) const {
    const ms_rect b = outTileArea(o);
    if (b.w <= 0) return false;
    const double fx = std::clamp((lx - b.x) / b.w, 0.0, 0.999), fy = std::clamp((ly - b.y) / b.h, 0.0, 0.999);
    const bool land = b.w >= b.h;
    slot = DwindleSlot{};
    slot.firstHalf = (land ? fx : fy) < 0.5;
    slot.firstSub = (land ? fy : fx) < 0.5;
    DwindleShape shape;
    if (auto t = outTiles_.find(o.id); t != outTiles_.end()) shape = t->second.shape(drag_.win);
    if (shape.total >= outLimit(o)) return false;
    switch (shape.total) {
    case 0:
        slot.whole = true;
        return true;
    case 1:
        return true;
    case 2:
        slot.split = true;
        return true;
    case 3:
        if ((slot.firstHalf ? shape.first : shape.second) != 1) return false;
        slot.split = true;
        return true;
    default:
        return false;
    }
}

// dragPreview() on an extra output: the tree as the drop would leave it.
std::vector<std::pair<uint64_t, ms_rect>> Interface::outPreview(uint32_t id, Drag::Target target, uint64_t other, const DwindleSlot &slot) const {
    Dwindle t;
    if (auto it = outTiles_.find(id); it != outTiles_.end()) t = it->second.clone();
    if (target == Drag::Output) {
        if (drag_.fromOutput == id) {
            if (other) t.swap(drag_.win, other);
        } else {
            t.insertAt(drag_.win, slot);
        }
    }
    auto rects = outTileRects(id, t);
    if (target != Drag::Output && drag_.fromOutput == id) {
        // Its own tile only (a drop now puts it back there).
        rects.erase(std::remove_if(rects.begin(), rects.end(), [&](auto &p) { return p.first != drag_.win; }), rects.end());
    }
    return rects;
}

// ---- the overview's symbolic -------------------------------------------------

ms_rect Interface::outSymbolsBox() const {
    if (world.outputs.size() < 2) return {};
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (auto &o : world.outputs) {
        x0 = std::min(x0, o.rect.x), y0 = std::min(y0, o.rect.y);
        x1 = std::max(x1, o.rect.x + o.rect.w), y1 = std::max(y1, o.rect.y + o.rect.h);
    }
    const float lw = static_cast<float>(std::max(1, x1 - x0)), lh = static_cast<float>(std::max(1, y1 - y0));
    const float k = std::min(kSymbolW / lw, kSymbolH / lh);
    const int w = static_cast<int>(std::lround(lw * k)), h = static_cast<int>(std::lround(lh * k));
    const ms_rect u = world.output.usable.w > 0 ? world.output.usable : world.output.rect;
    return {u.x + u.w - kSymbolMargin - w, u.y + kSymbolMargin, w, h};
}

uint32_t Interface::outSymbolAt(double x, double y, double *lx, double *ly) const {
    const ms_rect box = outSymbolsBox();
    if (box.w <= 0 || viewProgress() < 0.5f) return 0;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (auto &o : world.outputs) {
        x0 = std::min(x0, o.rect.x), y0 = std::min(y0, o.rect.y);
        x1 = std::max(x1, o.rect.x + o.rect.w), y1 = std::max(y1, o.rect.y + o.rect.h);
    }
    const double k = static_cast<double>(box.w) / std::max(1, x1 - x0);
    for (auto &o : world.outputs) {
        if (o.primary) continue;
        const ms_rect r{box.x + static_cast<int>(std::lround((o.rect.x - x0) * k)), box.y + static_cast<int>(std::lround((o.rect.y - y0) * k)),
                        static_cast<int>(std::lround(o.rect.w * k)), static_cast<int>(std::lround(o.rect.h * k))};
        if (inside(r, x, y)) {
            if (lx) *lx = (x - r.x) / k;
            if (ly) *ly = (y - r.y) / k;
            return o.id;
        }
    }
    return 0;
}

void Interface::outSymbolsClear() {
    for (auto &[id, s] : outSymbols_) {
        if (s.frame) host.nodeDestroy(s.frame);
        if (s.edge) host.nodeDestroy(s.edge);
        for (ms_handle n : s.tiles) host.nodeDestroy(n);
    }
    outSymbols_.clear();
}

// Drawn with the overview's chrome (overviewChrome), faded with its zoom.
void Interface::outSymbolsSync() {
    outPointed(outPoint_, outPointWin_);
    outPreviewsSync();
    const ms_rect box = outSymbolsBox();
    const float open = viewProgress();
    if (box.w <= 0 || (open <= 0.f && outSymbols_.empty())) {
        if (box.w <= 0) outSymbolsClear();
        return;
    }
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (auto &o : world.outputs) {
        x0 = std::min(x0, o.rect.x), y0 = std::min(y0, o.rect.y);
        x1 = std::max(x1, o.rect.x + o.rect.w), y1 = std::max(y1, o.rect.y + o.rect.h);
    }
    const double k = static_cast<double>(box.w) / std::max(1, x1 - x0);
    auto map = [&](int x, int y, int w, int h) {
        return ms_rect{box.x + static_cast<int>(std::lround((x - x0) * k)), box.y + static_cast<int>(std::lround((y - y0) * k)),
                       std::max(1, static_cast<int>(std::lround(w * k))), std::max(1, static_cast<int>(std::lround(h * k)))};
    };
    // Gone monitors' symbols go.
    for (auto it = outSymbols_.begin(); it != outSymbols_.end();) {
        const bool known = std::any_of(world.outputs.begin(), world.outputs.end(), [&](const OutputInfo &o) { return o.id == it->first; });
        if (known) {
            ++it;
            continue;
        }
        if (it->second.frame) host.nodeDestroy(it->second.frame);
        if (it->second.edge) host.nodeDestroy(it->second.edge);
        for (ms_handle n : it->second.tiles) host.nodeDestroy(n);
        it = outSymbols_.erase(it);
    }
    const ui::kit::Palette &P = themePalette();
    const ui::Rgba a = P.primary;
    const float gap = 4.f;  // between neighbouring monitors' symbols
    for (auto &o : world.outputs) {
        OutSymbol &s = outSymbols_[o.id];
        ms_rect r = map(o.rect.x, o.rect.y, o.rect.w, o.rect.h);
        r = {r.x + 2, r.y + 2, std::max(1, r.w - static_cast<int>(gap)), std::max(1, r.h - static_cast<int>(gap))};
        const bool lit = !o.primary && (o.id == outHover_ || o.id == outLit_ || o.id == outPoint_);
        if (!s.frame) {
            s.frame = host.nodeCreate(MS_NODE_RECT);
            // Over a carried window's card: the monitor it is over stays in sight, lit.
            host.nodeSet(s.frame, Node().screen().z(carriedZ() + 0.05f).order(heights_.zFor(2.f) + 0.02f).shadow(false).opacity(0.f).catchPointer(false).instant());
            // Its outline: the fills alone are lost on a wallpaper of their own lightness.
            s.edge = host.nodeCreate(MS_NODE_OUTLINE);
            host.nodeSet(s.edge, Node().screen().z(carriedZ() + 0.052f).order(heights_.zFor(2.f) + 0.022f).shadow(false).opacity(0.f).catchPointer(false).instant());
        }
        Node n;
        n.rect(r.x, r.y, r.w, r.h).radius(6.f).opacity(open);
        // In the theme's colours, as the workspace tints: the main monitor its primary container,
        // the others its highest surface, the one a drop is over its primary.
        if (lit) n.color(a.r, a.g, a.b, 0.55f);
        else if (o.primary) n.color(P.primaryContainer.r, P.primaryContainer.g, P.primaryContainer.b, 0.62f);
        else n.color(P.surfaceContainerHighest.r, P.surfaceContainerHighest.g, P.surfaceContainerHighest.b, 0.55f);
        host.nodeSet(s.frame, n.curve(MS_CURVE_WINDOW_FADE));
        const ui::Rgba ec = lit ? P.primary : P.colorOnSurface;
        const ui::Rgba halo = P.surface;  // the other end of the theme: one of the two shows on anything
        host.nodeSet(s.edge, Node().rect(r.x, r.y, r.w, r.h).radius(6.f).color(ec.r, ec.g, ec.b, lit ? 1.f : 0.85f).color2(halo.r, halo.g, halo.b, 0.6f)
                                 .ring(lit ? 2.5f : 1.5f).opacity(open).curve(MS_CURVE_WINDOW_FADE));
        // An extra monitor's windows, as its tiles stand.
        std::vector<ms_rect> tiles;
        size_t pointed = SIZE_MAX;  // the one pointed at
        if (!o.primary) {
            if (auto t = outTiles_.find(o.id); t != outTiles_.end())
                for (auto &[wid, tr] : outTileRects(o.id, t->second)) {
                    if (wid == outPointWin_) pointed = tiles.size();
                    const ms_rect m = map(o.rect.x + tr.x, o.rect.y + tr.y, tr.w, tr.h);
                    tiles.push_back({m.x + 3, m.y + 3, std::max(1, m.w - 6), std::max(1, m.h - 6)});
                }
        }
        while (s.tiles.size() > tiles.size()) {
            host.nodeDestroy(s.tiles.back());
            s.tiles.pop_back();
        }
        while (s.tiles.size() < tiles.size()) {
            const ms_handle t = host.nodeCreate(MS_NODE_RECT);
            host.nodeSet(t, Node().screen().z(carriedZ() + 0.051f).order(heights_.zFor(2.f) + 0.021f).shadow(false).opacity(0.f).catchPointer(false).instant());
            s.tiles.push_back(t);
        }
        for (size_t i = 0; i < tiles.size(); ++i) {
            const ms_rect &t = tiles[i];
            const ui::Rgba c = i == pointed ? P.primary : ui::alpha(P.colorOnSurface, 0.80f);
            host.nodeSet(s.tiles[i], Node().rect(t.x, t.y, t.w, t.h).radius(3.f).color(c.r, c.g, c.b, c.a).opacity(open).instant());
        }
    }
}

void Interface::outFlash(uint32_t id) {
    outLit_ = id;
    if (outLitTimer_) host.timerCancel(outLitTimer_);
    outLitTimer_ = host.timerStart(kLitMs, false);
    outSymbolsSync();
}

bool Interface::outTimer(ms_handle t) {
    if (!t || t != outLitTimer_) return false;
    outLitTimer_ = 0;
    outLit_ = 0;
    outSymbolsSync();
    return true;
}

// ---- status and the stash ------------------------------------------------------

std::string Interface::outStatus() const {
    std::ostringstream s;
    for (auto &o : world.outputs) {
        s << (o.primary ? "main " : "extra ") << o.id << ' ' << o.name << ' ' << o.rect.x << ',' << o.rect.y << ' ' << o.rect.w << 'x' << o.rect.h
          << " @" << o.scale;
        if (!o.primary) {
            if (const uint32_t n = outputFixed(o.id)) s << " number " << n;
            s << " limit " << outLimit(o) << " windows";
            if (auto t = outTiles_.find(o.id); t != outTiles_.end())
                for (uint64_t w : t->second.windows()) s << ' ' << w;
        }
        s << '\n';
    }
    s << "pointer " << std::lround(pointerX_) << ' ' << std::lround(pointerY_) << '\n';
    for (auto &[w, name] : outHome_) s << "home " << w << ' ' << name << '\n';
    return s.str();
}

void Interface::saveOutTiles(std::ostream &o) const {
    for (auto &[id, t] : outTiles_) {
        if (t.empty()) continue;
        o << "out-tiles\t" << id << '\t';
        t.save(o);
        o << '\n';
    }
    for (auto &[w, name] : outHome_) o << "out-home\t" << w << ' ' << name << '\n';
}

void Interface::loadOutTiles(const std::string &kind, std::istream &line) {
    if (kind == "out-tiles") {
        uint32_t id = 0;
        if (!(line >> id) || !id) return;
        Dwindle t;
        if (t.load(line)) outTiles_[id] = std::move(t);
    } else if (kind == "out-home") {
        uint64_t w = 0;
        std::string name;
        if (line >> w >> name) outHome_[w] = name;
    }
}

}  // namespace stillwater::iface
