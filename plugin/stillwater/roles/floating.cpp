// Full UI mode (experimental; input.conf `floating_windows`, Settings > Desktop > Window arrangement, off as shipped):
// every workspace starts tiled (or, input.conf `floating_start`, floating), and any of them can become the other kind:
// one where windows lie over one another, put anywhere, the active one on top.
//  - Which it is belongs to the workspace (TileTree::floats), dynamic or numbered; a numbered one is left as it was the
//    last time (input.conf `floating_numbers`; a "t" before it: left tiled). Those of maximized and full-screen windows and the game's have no
//    choice; an extra monitor tiles.
//  - Turned from one into the other by the bar's button before the home icon (layoutToggle), or by hand: a window dragged onto the bar's empty part and held there, outlines show
//    the workspace the other way, dropped it is (roles/tile_drag.cpp, layoutSet). Tiled again, it keeps the windows
//    used last, as many as fit; the rest go onto new tiled workspaces beside it. Floating again, each is where it was.
//  - A window moved by its title bar follows the pointer as it is until that comes to an end of the strip or onto the
//    bar: from there it is carried as a tiled one is (freeCarry): its symbolic, the next workspace, the whole strip.
//    Over a workspace whose windows float it unfolds again.
//  - To the core these windows are tiled ones: which workspace has which is `tiles_` still, so minimizing, restoring,
//    maximizing, reloading and moving to a number are the same code. Only where one is comes from here (`freeRects_`,
//    asked by tileRects) and nothing is ever full (mainSpace).
//  - A new one opens a step down and right of the last (freeDefault). Its title bar moves it, its edges resize it: a
//    grip round every one of them, unseen (gripSync), whatever the app does at its own edges; Super + the left and the
//    right button too. Maximized and back it is where it was, whatever else came there meanwhile.
//  - Heights: the way from the desktop to the window level is shared out evenly, the lowest window at 1/n, the active
//    one at the window level itself; a dialog is just over its window (stackSync). The core goes by those alone:
//    the glass that shows the windows below, the shadows on each of them, and the dark line round each once there are
//    more than four (crates/compositor/src/render/stack.rs). What is above the active window is a popout, as ever.
//  - X11 apps' windows open on a workspace like this, where and as large as they ask (roles/x11_places.cpp).
//  - The mode turned off, every workspace is tiled again (freeModeChanged).

#include "interface.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr int kStep = 44;          // from one new window to the next
constexpr int kMinW = 240, kMinH = 160;
constexpr int kGripPx = 8;         // round a window, to resize it by
constexpr double kLoosen = 0.86;   // tiles that begin to float: a little smaller where they are
constexpr int kKeepX = 96, kKeepY = 48;  // so much of it stays in reach
constexpr uint32_t kTop = 1, kBottom = 2, kLeft = 4, kRight = 8;  // xdg_toplevel's resize edges
int at(double v) { return static_cast<int>(std::lround(v)); }
}  // namespace

bool Interface::freeMode() const {
    const auto it = settings_.input.find("floating_windows");
    return it != settings_.input.end() && it->second == "1";
}

// A window of this account's strip that floats now: on a workspace where windows lie over one another.
bool Interface::isFree(const Window &w) const {
    return freeMode() && tiles(w) && !w.output && !covers(w) && !outputOf(w.id) && floatsOn(tiledWorkspaceOf(w.id));
}

bool Interface::floatsOn(uint32_t ws) const {
    const auto t = tiles_.find(ws);
    return ws != kNoWorkspace && t != tiles_.end() && t->second.floats() && !isSolo(ws);
}

bool Interface::startsFloating() const {
    const auto it = settings_.input.find("floating_start");
    return freeMode() && it != settings_.input.end() && it->second == "1";
}

bool Interface::arrangeable(uint32_t ws) const { return ws >= 1 && ws != kNoWorkspace && ws < wsCount() && !isSolo(ws) && fixedOf(ws) <= kFixedCount; }

void Interface::layoutToggle() {
    const uint32_t ws = world.workspaces.active;
    if (!freeMode() || !arrangeable(ws) || drag_.phase != Drag::Idle) return;
    const bool on = !floatsOn(ws);
    freeNumberNote(fixedOf(ws), on);
    layoutSet(ws, on, world.focused() ? world.focused()->id : 0);
}

namespace {
// How that number was left: 1 floating, 0 tiled, -1 never said.
int numberLeft(const std::map<std::string, std::string> &input, uint32_t n) {
    const auto it = input.find("floating_numbers");
    if (it == input.end()) return -1;
    const std::string all = "," + it->second + ",", num = std::to_string(n) + ",";
    return all.find("," + num) != std::string::npos ? 1 : all.find(",t" + num) != std::string::npos ? 0 : -1;
}
}  // namespace

bool Interface::freeNumber(uint32_t n) const {
    const int left = n ? numberLeft(settings_.input, n) : 0;
    return left < 0 ? startsFloating() : left == 1;
}

void Interface::freeNumberNote(uint32_t n, bool on) {
    if (!n || freeNumber(n) == on) return;
    std::string all;
    for (uint32_t i = 1; i <= kFixedCount; ++i)
        if (const int left = i == n ? int(on) : numberLeft(settings_.input, i); left >= 0 && (i != n || on != startsFloating()))
            all += (all.empty() ? "" : ",") + std::string(left ? "" : "t") + std::to_string(i);
    settings_.input["floating_numbers"] = all.empty() ? "-" : all;
    saveInput();
}

// Where a new one goes, frame and all: a step on from those there.
ms_rect Interface::freeDefault(const TileTree &t, uint64_t id) const {
    const ms_rect a = tileArea();
    int minW = kMinW, minH = kMinH;
    if (const auto w = world.windows.find(id); w != world.windows.end()) {
        minW = std::max(minW, w->second.minW);
        minH = std::max(minH, w->second.minH + (decorated(w->second) ? decorationOuter({0, 0, 0, 0}).h : 0));
    }
    ms_rect r;
    r.w = std::min(a.w, std::max(minW, a.w * 3 / 5));
    r.h = std::min(a.h, std::max(minH, a.h * 7 / 10));
    if (const auto x = xAskOf(id, false); x && x->w > 1 && x->h > 1) {  // an X11 app says how large, and where
        const auto w = world.windows.find(id);
        const bool bar = w != world.windows.end() && decorated(w->second);
        const ms_rect o = bar ? decorationOuter(*x) : *x;
        r.w = std::min(a.w, o.w), r.h = std::min(a.h, o.h);
        if (xAskOf(id, true)) {
            r.x = std::clamp(o.x, a.x, a.x + a.w - r.w), r.y = std::clamp(o.y, a.y, a.y + a.h - r.h);
            return r;
        }
    }
    const int x0 = a.x + (a.w - r.w) / 4, y0 = a.y + (a.h - r.h) / 6;
    const int steps = std::max(1, std::min((a.x + a.w - r.w - x0) / kStep, (a.y + a.h - r.h - y0) / kStep) + 1);
    const std::vector<uint64_t> there = t.windows();
    auto taken = [&](int k) {
        return std::any_of(there.begin(), there.end(), [&](uint64_t o) {
            const auto f = freeRects_.find(o);
            return o != id && f != freeRects_.end() && std::abs(f->second.x - (x0 + k * kStep)) < 12 && std::abs(f->second.y - (y0 + k * kStep)) < 12;
        });
    };
    int k = 0;
    while (k < steps && taken(k)) ++k;
    if (k == steps) k = static_cast<int>(there.size()) % steps;
    r.x = x0 + k * kStep, r.y = y0 + k * kStep;
    return r;
}

// Within reach on this screen (the one it was put on may have been larger, or had its bar elsewhere).
ms_rect Interface::freeHeld(ms_rect r) const {
    const ms_rect a = tileArea();
    if (a.w <= 0) return r;
    r.w = std::min(r.w, std::max(a.w, world.output.rect.w)), r.h = std::min(r.h, a.h);
    r.x = std::clamp(r.x, a.x - std::max(0, r.w - kKeepX), a.x + std::max(0, a.w - kKeepX));
    r.y = std::clamp(r.y, a.y, a.y + std::max(0, a.h - kKeepY));
    return r;
}

TileRects Interface::freeRectsOf(const TileTree &t) const {
    TileRects out;
    for (uint64_t id : t.windows()) {
        const auto f = freeRects_.find(id);
        out.emplace_back(id, freeHeld(f != freeRects_.end() ? f->second : freeDefault(t, id)));
    }
    return out;
}

// Those that have no place yet get one, before they are laid out.
void Interface::freePlace(const TileTree &t) {
    if (tileArea().w <= 0) return;
    for (uint64_t id : t.windows())
        if (!freeRects_.count(id)) {
            freeRects_[id] = freeDefault(t, id);
            const auto w = world.windows.find(id);
            const auto x = xAskOf(id, false);
            const bool hasXSize = x && x->w > 1 && x->h > 1;
            if (w != world.windows.end() && !w->second.mapped() && !hasXSize) freeNatural_.insert(id);
            if (const auto a = xAsks_.find(id); a != xAsks_.end()) {
                a->second.put = freeRects_[id], a->second.bar = w != world.windows.end() && decorated(w->second);
            }
        }
}

// Once a floating window configured with (0, 0) maps with its own size, adopt it as its frame rect.
bool Interface::freeSyncNatural(const Window &w) {
    if (!freeNatural_.count(w.id) || !w.mapped() || covers(w)) return false;
    if (w.rect.w <= 1 || w.rect.h <= 1) return false;
    const ms_rect a = tileArea();
    if (a.w <= 0 || a.h <= 0) return false;
    freeNatural_.erase(w.id);
    const ms_rect content{w.rect.x, w.rect.y, w.rect.w, w.rect.h};
    ms_rect outer = decorated(w) ? decorationOuter(content) : content;
    outer.w = std::min(a.w, std::max(1, outer.w));
    outer.h = std::min(a.h, std::max(1, outer.h));
    if (const auto f = freeRects_.find(w.id); f != freeRects_.end()) {
        outer.x = f->second.x;
        outer.y = f->second.y;
    }
    outer.x = std::clamp(outer.x, a.x, a.x + std::max(0, a.w - outer.w));
    outer.y = std::clamp(outer.y, a.y, a.y + std::max(0, a.h - outer.h));
    freeRects_[w.id] = outer;
    return true;
}

// ---- heights ----

float Interface::windowZ(const Window &w) const {
    if (soloFlights_.count(w.id)) return restZ(w);
    if (const auto s = stackZ_.find(w.id); s != stackZ_.end()) return s->second;
    return (look_.heightsSet ? heights_.window : 1.f) + (w.floating() ? 0.1f : 0.f);
}

// Every workspace's windows, the one used last on top: whoever's height changed is told.
void Interface::stackSync() {
    if (stackZ_.empty() && !freeMode()) return;
    std::map<uint64_t, float> next;
    if (freeMode()) {
        const Window *f = world.focused();
        auto rank = [&](uint64_t id) {
            if (f && f->id == id) return size_t(0);
            return size_t(std::find(focusOrder_.begin(), focusOrder_.end(), id) - focusOrder_.begin()) + 1;
        };
        // Whose tiles it is in says it first: the world here may be from before an insert.
        auto on = [&](const Window &w) {
            const uint32_t ws = tiledWorkspaceOf(w.id);
            return ws != kNoWorkspace ? ws : w.workspace;
        };
        auto in = [&](const Window &w) { return w.mapped() && !w.minimized() && !w.output && !covers(w) && !pips_.count(w.id) && floatsOn(on(w)); };
        // A window and its dialogs are one: as high as the one of them used last, the dialogs over it.
        struct Row {
            size_t group;
            uint64_t root;
            int depth;
            size_t own;
            uint64_t id;
        };
        std::map<uint32_t, std::vector<Row>> stacks;
        std::map<uint64_t, size_t> group;
        for (const auto &[id, w] : world.windows) {
            if (!in(w)) continue;
            uint64_t root = id;
            int depth = 0;
            for (; depth < 8; ++depth) {
                const auto o = world.windows.find(dialogOwner(root));
                if (o == world.windows.end() || o->first == id || !in(o->second) || on(o->second) != on(w)) break;
                root = o->first;
            }
            stacks[on(w)].push_back({0, root, depth, rank(id), id});
            const auto g = group.emplace(root, rank(id)).first;
            g->second = std::min(g->second, rank(id));
        }
        const float top = look_.heightsSet ? heights_.window : heights_.zFor(1.f);
        for (auto &[ws, rows] : stacks) {
            for (Row &r : rows) r.group = group[r.root];
            std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {  // from the top down
                return std::make_tuple(a.group, a.root, -a.depth, a.own, a.id) < std::make_tuple(b.group, b.root, -b.depth, b.own, b.id);
            });
            for (size_t i = 0; i < rows.size(); ++i) next[rows[i].id] = top * static_cast<float>(rows.size() - i) / static_cast<float>(rows.size());
        }
    }
    if (next == stackZ_) return;
    const std::map<uint64_t, float> was = std::exchange(stackZ_, std::move(next));
    for (const auto &[id, w] : world.windows) {
        const auto a = was.find(id);
        const auto b = std::as_const(stackZ_).find(id);
        if ((a == was.end()) == (b == stackZ_.end()) && (a == was.end() || a->second == b->second)) continue;
        if (!w.mapped()) continue;
        // At once: a height on its way would have its shadow drawn anew for each step.
        if (!inMotion(id) && drag_.win != id && !pips_.count(id)) host.item(w.surface, Item().z(restZ(w)).instant());
        applyWindowLook(w);
        applyDecoration(w);
    }
}

// ---- moved and resized by hand ----

bool Interface::freeGrab(uint64_t id, uint32_t edges) {
    const auto it = world.windows.find(id);
    if (it == world.windows.end() || !isFree(it->second) || drag_.phase != Drag::Idle || ov_.open || inMotion(id)) return false;
    const auto f = freeRects_.find(id);
    if (f == freeRects_.end()) return false;
    soloLand(id);
    freeNatural_.erase(id);
    freeGrab_ = {id, edges, freeHeld(f->second), {pointerX_, pointerY_}};
    return true;
}

// Where window `id` (its content `content`, or a part of its frame) is put while it's in the hand: as it was where it
// was taken hold of and where that was, so that the core adds the pointer's way since by itself.
bool Interface::freeFollows(uint64_t id) const { return freeGrab_.win == id && !freeGrab_.edges && host.canFollow(); }

void Interface::freeApply(const Window &w, const ms_rect &outer) {
    const bool follows = freeFollows(w.id);
    ms_rect box = follows ? freeGrab_.from : outer;
    if (decorated(w)) box = decorationContent(box);
    layoutBoxes_[w.id] = decorated(w) ? decorationContent(outer) : outer;
    if (follows) host.nodeFollow(w.surface, freeGrab_.press.first, freeGrab_.press.second);
    host.item(w.surface, Item().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).instant());
    applyDecoration(w, MS_CURVE_INSTANT);
}

void Interface::freePointer() {
    if (!freeGrab_.win) return;
    const auto it = world.windows.find(freeGrab_.win);
    if (it == world.windows.end()) return;
    const Window &w = it->second;
    const ms_rect f = freeGrab_.from;
    const int dx = at(pointerX_ - freeGrab_.press.first), dy = at(pointerY_ - freeGrab_.press.second);
    ms_rect r = f;
    if (!freeGrab_.edges) {
        r.x += dx, r.y += dy;
        if ((dx || dy) && (stripEndAt() || barAt(pointerX_, pointerY_))) return freeCarry();
    } else {
        const int bar = decorated(w) ? decorationOuter({0, 0, 0, 0}).h : 0;
        const int minW = std::max(kMinW, w.minW), minH = std::max(kMinH, w.minH + bar), top = tileArea().y;
        int x0 = f.x, y0 = f.y, x1 = f.x + f.w, y1 = f.y + f.h;
        if (freeGrab_.edges & kLeft) x0 = std::min(x0 + dx, x1 - minW);
        if (freeGrab_.edges & kRight) x1 = std::max(x1 + dx, x0 + minW);
        if (freeGrab_.edges & kTop) y0 = std::clamp(y0 + dy, std::min(top, y1 - minH), y1 - minH);
        if (freeGrab_.edges & kBottom) y1 = std::max(y1 + dy, y0 + minH);
        r = {x0, y0, x1 - x0, y1 - y0};
    }
    freeRects_[w.id] = r;
    freeApply(w, r);
    spatial_.viewMoved();  // its sound goes along
}

bool Interface::freeGrabEnd(bool cancelled) {
    if (!freeGrab_.win) return false;
    const auto grab = std::exchange(freeGrab_, {});
    const auto it = world.windows.find(grab.win);
    if (it == world.windows.end()) return true;
    ms_rect &r = freeRects_[grab.win];
    if (cancelled) r = grab.from;
    const ms_rect held = freeHeld(r);
    // Where it was let go, then back into reach if it was pushed out of it.
    if (grab.edges) {
        if (auto xt = xTops_.find(grab.win); xt != xTops_.end()) {
            xt->second.resizeHold = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
            xt->second.sizeInit = false;
        }
    }
    freeApply(it->second, r);
    if (held.x != r.x || held.y != r.y || held.w != r.w || held.h != r.h) {
        r = held;
        if (const uint32_t ws = tiledWorkspaceOf(grab.win); ws != kNoWorkspace) layoutWorkspace(ws);
        applyDecoration(it->second, MS_CURVE_WINDOW_RESIZE);
    }
    return true;
}

// At an end of the strip, or the bar: carried on as a tiled window is (roles/tile_drag.cpp), from where it is now. No
// drop puts it back where it was picked up.
void Interface::freeCarry() {
    const auto it = world.windows.find(freeGrab_.win);
    const uint32_t ws = tiledWorkspaceOf(freeGrab_.win);
    if (it == world.windows.end() || ws == kNoWorkspace) return;
    const Window &w = it->second;
    ms_rect now = freeGrab_.from;
    now.x += at(pointerX_ - freeGrab_.press.first), now.y += at(pointerY_ - freeGrab_.press.second);
    const auto grab = std::exchange(freeGrab_, {});
    layoutBoxes_[w.id] = decorated(w) ? decorationContent(now) : now;
    drag_ = Drag{};
    drag_.phase = Drag::Armed;
    drag_.win = grab.win;
    drag_.ws = drag_.view = ws;
    drag_.press = grab.press;
    dragBegin();
    freeRects_[grab.win] = grab.from;
    if (drag_.phase != Drag::Dragging) return;
    const ms_rect box = layoutBoxes_[w.id] = decorated(w) ? decorationContent(grab.from) : grab.from;
    host.item(w.surface, Item().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).instant());
    dragPointer();
}

// ---- the grip ----

ms_rect Interface::frameRect(const Window &w) const {
    if (freeGrab_.win == w.id)
        if (const auto f = freeRects_.find(w.id); f != freeRects_.end()) return f->second;
    return decorated(w) ? decorationOuter(w.rect) : w.rect;
}

// Under its window, so that only what sticks out catches the pointer.
void Interface::gripSync(const Window &w, uint32_t curve) {
    if (!w.mapped() || w.minimized() || inMotion(w.id) || !isFree(w)) return gripDrop(w.id);
    ms_handle &grip = grips_[w.id];
    if (!grip) {
        grip = host.nodeCreate(MS_NODE_RECT);
        // (Faint: no shadow falls on it.)
        host.nodeSet(grip, Node().color(0.f, 0.f, 0.f, 0.f).material(MS_MATERIAL_NONE).rim(false).shadow(false).catchPointer(true).opacity(0.1f).instant());
    }
    ms_rect r = frameRect(w);
    if (freeGrab_.win == w.id) curve = MS_CURVE_INSTANT;
    else if (curve == MS_CURVE_DEFAULT) curve = MS_CURVE_WINDOW_RESIZE;
    if (freeFollows(w.id)) {
        r = freeGrab_.from;
        host.nodeFollow(grip, freeGrab_.press.first, freeGrab_.press.second);
    }
    host.nodeSet(grip, Node().rect(r.x - kGripPx, r.y - kGripPx, r.w + 2 * kGripPx, r.h + 2 * kGripPx).space(winSpace(w)).curve(curve).z(windowZ(w) - 0.003f));
}

void Interface::gripDrop(uint64_t id) {
    const auto g = grips_.find(id);
    if (g == grips_.end()) return;
    if (g->second) host.nodeDestroy(g->second);
    grips_.erase(g);
}

// Dropped by a drag: under the pointer as it was picked up, in the workspace's px.
ms_rect Interface::freeDropAt(uint64_t id, double x, double y) const {
    const auto f = freeRects_.find(id);
    ms_rect r = f != freeRects_.end() ? f->second : freeDefault(TileTree{}, id);
    r.x = at(x - r.w * drag_.grip.first), r.y = at(y - r.h * drag_.grip.second);
    return freeHeld(r);
}

// ---- a workspace from the one into the other ----

// The most recently used first (`first` before all), those never focused last.
std::vector<uint64_t> Interface::byUse(std::vector<uint64_t> v, uint64_t first) const {
    auto rank = [&](uint64_t id) { return id == first ? -1 : std::find(focusOrder_.begin(), focusOrder_.end(), id) - focusOrder_.begin(); };
    std::stable_sort(v.begin(), v.end(), [&](uint64_t a, uint64_t b) { return rank(a) < rank(b); });
    return v;
}

// As many as fit, in the order they lie from the left (from the top on a portrait screen); the others go to `over`.
Lanes Interface::tiledAs(uint32_t ws, uint64_t first, std::vector<uint64_t> &over) const {
    const auto it = tiles_.find(ws);
    if (it == tiles_.end()) return {};
    TileTree t;
    t.setSpace(mainSpace());
    for (uint64_t id : byUse(it->second.windows(), first)) {
        if (t.empty() || t.hasRoom(id)) t.addWindow(id);
        else over.push_back(id);
    }
    const bool wide = mainSpace().landscape();
    auto middle = [&](uint64_t id) {
        const auto f = freeRects_.find(id);
        const ms_rect r = f != freeRects_.end() ? f->second : ms_rect{};
        return wide ? r.x + r.w / 2 : r.y + r.h / 2;
    };
    std::vector<uint64_t> in = t.windows();
    std::stable_sort(in.begin(), in.end(), [&](uint64_t a, uint64_t b) { return middle(a) < middle(b); });
    TileTree sorted;
    sorted.setSpace(mainSpace());
    for (uint64_t id : in) sorted.addWindow(id);
    return sorted.fits() ? sorted.lanes() : t.lanes();  // (windows with a large smallest size: the order that fits)
}

// Each where it floated last; else over its tile, a little smaller. Alone it would look tiled still: as a new one.
TileRects Interface::floatingAs(uint32_t ws) const {
    TileRects out;
    const auto it = tiles_.find(ws);
    if (it == tiles_.end() || tileArea().w <= 0) return out;
    const TileRects now = it->second.lanes().layout(mainSpace());
    for (auto [id, r] : now) {
        if (const auto f = freeRects_.find(id); f != freeRects_.end()) r = f->second;
        else if (now.size() == 1) r = freeDefault(it->second, id);
        else {
            int minW = kMinW, minH = kMinH;
            if (const auto w = world.windows.find(id); w != world.windows.end())
                minW = std::max(minW, w->second.minW), minH = std::max(minH, w->second.minH + (decorated(w->second) ? decorationOuter({0, 0, 0, 0}).h : 0));
            const int w = std::min(r.w, std::max(minW, at(r.w * kLoosen))), h = std::min(r.h, std::max(minH, at(r.h * kLoosen)));
            r = {r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h};
        }
        out.emplace_back(id, freeHeld(r));
    }
    return out;
}

TileRects Interface::layoutPreview(uint32_t ws, uint64_t first) const {
    if (!floatsOn(ws)) return floatingAs(ws);
    std::vector<uint64_t> over;
    return tiledAs(ws, first, over).layout(mainSpace());
}

void Interface::layoutSet(uint32_t ws, bool floats, uint64_t first) {
    if (!arrangeable(ws) || (floats && !freeMode())) return;
    if (tileTree(ws).floats() == floats) return;
    const uint64_t uid = workspaceUid(ws);
    if (floats) {
        for (auto &[id, r] : floatingAs(ws)) freeRects_[id] = r;
        tileTree(ws).setFloats(true);
    } else {
        for (uint64_t id : tiles_[ws].windows()) freeNatural_.erase(id);
        std::vector<uint64_t> over;
        Lanes as = tiledAs(ws, first, over);
        tileTree(ws).arrange(std::move(as));
        tiles_[ws].setFloats(false);
        uint32_t to = kNoWorkspace;
        for (uint64_t id : over) {
            if (to == kNoWorkspace || !roomOn(to, id)) {
                uint32_t next = (to == kNoWorkspace ? indexOfUid(uid) : to) + 1;  // (a numbered one's: at the dynamic ones' end)
                if (!insertWorkspace(next)) {
                    tileTree(indexOfUid(uid)).addWindow(id);  // nowhere to go
                    continue;
                }
                to = next;
                tiles_[to].setFloats(false);
            }
            tileTree(to).addWindow(id);
            host.moveToWorkspace(id, to);
            layoutWorkspace(to, id);
        }
        ws = indexOfUid(uid);
    }
    tileTree(ws);  // (its room, the other kind's now)
    layoutWorkspace(ws);
    stackSync();
    applyWindowLooks();
    splitHandlesSync();
    scheduleCleanup();
    windowsChanged();
    skiaBarSync();
}

// ---- the mode on and off with windows open ----

void Interface::freeModeChanged() {
    freeGrab_ = {};
    if (drag_.phase != Drag::Idle) dragFinish();
    if (freeMode()) {
        for (uint32_t ws = 1; ws < wsCount(); ++ws)
            if (const uint32_t n = fixedOf(ws); n ? freeNumber(n) : startsFloating()) layoutSet(ws, true);
        return;
    }
    const uint64_t top = world.focused() ? world.focused()->id : 0;
    std::vector<uint64_t> uids;
    for (const auto &[ws, t] : tiles_)
        if (t.floats()) uids.push_back(workspaceUid(ws));
    for (uint64_t uid : uids)
        if (const uint32_t ws = indexOfUid(uid); ws != kNoWorkspace) layoutSet(ws, false, top);
    freeRects_.clear();
    freeNatural_.clear();
    stackSync();
}

uint32_t Interface::indexOfUid(uint64_t uid) const {
    syncWorkspaceUids();
    const auto i = std::find(wsUids_.begin(), wsUids_.end(), uid);
    return i == wsUids_.end() ? kNoWorkspace : static_cast<uint32_t>(i - wsUids_.begin());
}

// msg plugin floating: the workspaces whose windows float, then each such window from the top of its workspace down: id,
// app, workspace, height, frame. floating set <workspace> on|off (tests): as the bar's gesture.
std::string Interface::freeMsg(std::string_view args) {
    std::ostringstream o;
    if (std::istringstream in{std::string(args)}; !args.empty()) {
        std::string verb, to;
        uint32_t ws = 0;
        if (!(in >> verb >> ws >> to) || verb != "set") return "floating [set <workspace> on|off]";
        layoutSet(ws, to == "on");
        if (const uint32_t n = fixedOf(ws)) freeNumberNote(n, to == "on");
        return floatsOn(ws) ? "floating" : "tiled";
    }
    o << (freeMode() ? "on" : "off");
    for (const auto &[ws, t] : tiles_)
        if (t.floats()) o << " ws" << ws;
    o << '\n';
    std::vector<std::pair<float, uint64_t>> v;
    for (const auto &[id, z] : stackZ_) v.emplace_back(-z, id);
    std::sort(v.begin(), v.end());
    for (const auto &[z, id] : v) {
        const auto w = world.windows.find(id);
        if (w == world.windows.end()) continue;
        const auto f = tiles(w->second) ? freeRects_.find(id) : freeRects_.end();
        const ms_rect r = f != freeRects_.end() ? f->second : w->second.rect;
        o << id << ' ' << w->second.appId << " ws " << w->second.workspace << " z " << -z << " at " << r.x << ',' << r.y << ' ' << r.w << 'x' << r.h << '\n';
    }
    return o.str();
}

}  // namespace stillwater::iface
