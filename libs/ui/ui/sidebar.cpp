#include "ui/sidebar.hpp"
#include "util/time_format.hpp"
#include "util/workspace_assignments.hpp"

#include "ui/draw_util.hpp"
#include "ui/hero.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"
#include "ui/tray_icon.hpp"

#include "modules/skottie/include/Skottie.h"

#include "include/core/SkBitmap.h"
#include "include/core/SkBlendMode.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkImageFilters.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <sstream>

namespace stillwater::ui {

using kit::clamp01;
using kit::fade;
using kit::mix;

namespace {
// SideDock.qml's measures (logical px): the gap from the screen's top and bottom edge and between
// islands, the glass ring round an island's content, the status cells' spacing, the divider.
constexpr float kEdgeGap = 5, kIslandGap = 5, kRing = 2, kCellSpacing = 4, kDividerH = 9, kPopoutGap = 8;
// FloatingDock.qml's: the menu pane's width, the gutter each side of a cell, the icon area's inset,
// the gap between workspaces, between tray tiles, the separator line, the tray's cap, the header's
// share of the launcher gap, how many window icons still leave room for the pins.
constexpr float kMenuW = 320, kGutter = 8, kIconInset = 4, kGroupGap = 6, kTileGap = 4, kSepLine = 2, kTrayMax = 240,
                kLauncherGap = 6, kFadeEdge = 18;
constexpr size_t kMaxIconsWithPins = 6;
// A numbered workspace's number (BarGroup::fixed): its strip over the cells, and its size.
constexpr float kFixedStrip = 13, kFixedFont = 10;
// The bottom bar's room over it (canonical: across the column) for the dock menu's header and pane.
constexpr float kBottomMenu = 480;
// The bottom bar's media card's length along it.
constexpr float kWideMedia = 240;
// The thin bottom bar's clock (its time and day in one line): its length along the bar.
constexpr float kThinClock = 110;
// The side bar's measures (bar style on the left or right edge): its one margin (everything on it,
// islands, icons, dividers, dock, keeps to a column this far in from the bar's sides and the
// screen's ends), the room inside the clock island round its text, the room between sections, the
// room between the dock's groups and round its separators. Its status cells tile the column; its
// dividers take the islands' kDividerH.
constexpr float kBarMargin = 4, kBarTextPad = 4, kBarGap = 10, kBarGroupGap = 10;
constexpr uint32_t kEscape = 0xff1b;
const SkSamplingOptions kSampling(SkFilterMode::kLinear, SkMipmapMode::kLinear);

std::string now(const char *fmt) {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    stillwater::timefmt::localTimeOf(t, tm);
    char buf[32];
    std::strftime(buf, sizeof buf, fmt, &tm);
    return buf;
}
float lerp(float a, float b, float t) { return a + (b - a) * t; }
float ramp(float t, float a, float b) { return std::clamp((t - a) / (b - a), 0.f, 1.f); }
kit::Box kb(float x, float y, float w, float h) { return {x, y, w, h}; }
// Settings shares the shell's app id: the cog (FloatingDock's windowGlyph).
std::string iconKeyFor(const std::string &appId) {
    std::string l = appId;
    for (char &c : l) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (l.find("telemetry") != std::string::npos) return "preferences-system";
    return appId.empty() ? "application-x-executable" : appId;
}
bool contains(const std::vector<std::string> &v, const std::string &s) { return std::find(v.begin(), v.end(), s) != v.end(); }
// The side bar's one divider: 1 px, across the column (kBarMargin in from each side), this colour (the
// status icons' split, the rule over the dock, the dock's own separators all alike).
Rgba barDivider(const kit::Palette &P) { return alpha(P.outlineVariant, P.outlineVariant.a * 0.8f); }
}  // namespace

SideBar::SideBar(const Host &host, Gpu &gpu, IconPath iconPath) : host_(host), gpu_(gpu), iconPath_(std::move(iconPath)), icons_(host, iconPath_) {}

SideBar::~SideBar() {
    if (canvas_) {
        gpu_.forget(canvas_);
        host_.nodeDestroy(canvas_);
    }
}

std::string SideBar::stash() const {
    std::ostringstream o;
    o << canvas_;
    return o.str();
}

void SideBar::adopt(std::string_view stash) {
    std::istringstream in{std::string(stash)};
    in >> canvas_;
    // An older version's icon nodes ("node=key"): the icons are drawn here now.
    std::string pair;
    while (in >> pair) {
        const size_t eq = pair.find('=');
        if (eq != std::string::npos) host_.nodeDestroy(std::stoull(pair.substr(0, eq)));
    }
    placed_ = false;
}

float SideBar::boxW() const {
    const float W = model_.dockWidth > 0 ? model_.dockWidth : 42;
    return W - 2 * model_.inset;
}
// The column sits at the canonical canvas's far side (the screen's edge): the menu's room before it.
float SideBar::colX() const { return cw_ - (model_.dockWidth > 0 ? model_.dockWidth : 42); }

float SideBar::dockW() const { return model_.bar ? cw_ - colX() : boxW(); }
// Along the bar the cells are square, sized by Settings > Dock > Icon size on the bottom bar (or
// nearly the bar's thickness), centred across the bar: the gutter is what is left.
float SideBar::dockGutter() const {
    if (!model_.bar) return kGutter;
    const float W = dockW();
    if (edge() != 2) return kBarMargin;  // the side bar: its cells the column's width, as its islands
    const float cell = model_.dockIcon > 0 ? std::clamp(model_.dockIcon + 10, 16.f, W - 2) : W - 8;
    return (W - cell) / 2;
}
// A dock icon's size in its cell: along the bottom bar Settings > Dock > Icon size, centred in the
// bar-thick cell (kept 2 px inside it); along the side bar the cell (the column's width) less 4 px;
// else the cell less 12 px.
float SideBar::dockGlyph(float cell) const {
    if (edge() == 2 && model_.dockIcon > 0) return std::round(std::min(model_.dockIcon, cell - 2));
    if (model_.bar) return std::round(cell - (edge() != 2 ? 4 : 6));
    return std::round(cell - 12);
}
float SideBar::dockX() const { return model_.bar ? colX() : colX() + model_.inset; }
bool SideBar::sideBar() const { return model_.bar && edge() != 2; }
float SideBar::groupGap() const { return sideBar() ? kBarGroupGap : kGroupGap; }
float SideBar::sepLine() const { return sideBar() ? 1.f : kSepLine; }

// Canonical (the right edge's layout) to the canvas on its edge: as is on the right, mirrored
// across the column on the left, turned at the bottom (along the column is right to left there,
// so the clock ends at the right and the start tile at the left).
kit::Box SideBar::M(const kit::Box &b) const {
    switch (edge()) {
    case 1: return {cw_ - b.x - b.w, b.y, b.w, b.h};
    case 2: return {L_ - b.y - b.h, b.x, b.h, b.w};
    default: return b;
    }
}

SkPoint SideBar::MP(float x, float y) const {
    switch (edge()) {
    case 1: return {cw_ - x, y};
    case 2: return {L_ - y, x};
    default: return {x, y};
    }
}

void SideBar::toCanon(float sx, float sy, float &cx, float &cy) const {
    switch (edge()) {
    case 1: cx = cw_ - sx, cy = sy; break;
    case 2: cx = sy, cy = L_ - sx; break;
    default: cx = sx, cy = sy; break;
    }
}

ms_rect SideBar::screenRect(const Box &b) const {
    const kit::Box m = M(b);
    return {int32_t(std::lround(x0_ + m.x)), int32_t(std::lround(y0_ + m.y)), int32_t(std::lround(m.w)), int32_t(std::lround(m.h))};
}

float SideBar::Easer::operator()(const std::string &key, float target, const char *curve, bool firm, bool enabled) {
    if (!live) return target;
    if (!enabled) {
        bar.ui_.snap(key, target);
        return target;
    }
    return bar.ui_.ease(key, target, curve, firm);
}

// ---- the dock's model (FloatingDock.syncDock, syncWindows, minimizedTray.sync) --------------

void SideBar::syncRows(const BarModel &m) {
    const uint64_t now = host_.timeMs();
    const bool animate = synced_;
    std::set<uint64_t> minimizedNow;
    for (const BarCell &c : m.minimized) minimizedNow.insert(c.window);
    // A window moving to another workspace's row isn't a close and an open: its old cell goes at
    // once and the new one is there already (else every icon below shows twice while the one
    // eases out and the other in).
    std::set<uint64_t> wantedIds, hadIds;
    for (const BarGroup &g : m.groups)
        if (g.workspace != 0)
            for (const BarCell &bc : g.cells) wantedIds.insert(bc.window);
    for (const Row &r : rows_)
        for (const Cell &cell : r.cells)
            if (!cell.leaving) hadIds.insert(cell.id);
    // The rows wanted, in order: home, then each workspace with windows.
    struct Want {
        uint64_t uid;
        uint32_t ws;
        const std::vector<BarCell> *cells;
        uint32_t fixed;
    };
    static const std::vector<BarCell> none;
    std::vector<Want> wanted{{m.homeUid, 0, &none, 0}};
    for (const BarGroup &g : m.groups)
        if (g.workspace != 0) wanted.push_back({g.uid, g.workspace, &g.cells, g.fixed});
    std::set<uint64_t> wantedUids;
    for (const Want &w : wanted) wantedUids.insert(w.uid);

    // Workspaces that are gone: their windows leave with them.
    for (size_t k = rows_.size(); k-- > 0;) {
        Row &row = rows_[k];
        if (row.leaving || wantedUids.count(row.uid)) continue;
        for (size_t g = row.cells.size(); g-- > 0;) {
            if (animate && !row.cells[g].leaving && wantedIds.count(row.cells[g].id)) {
                row.cells.erase(row.cells.begin() + long(g));
            } else if (animate && !row.cells[g].leaving) {
                row.cells[g].leaving = true, row.cells[g].since = now;
                row.cells[g].moved = minimizedNow.count(row.cells[g].id) > 0;
            } else if (!animate) {
                row.cells.erase(row.cells.begin() + long(g));
            }
        }
        if (animate && !row.cells.empty()) {
            row.leaving = true;
            row.live = 0;
        } else {
            rows_.erase(rows_.begin() + long(k));
        }
    }
    size_t c = 0;
    for (const Want &w : wanted) {
        while (c < rows_.size() && rows_[c].leaving) ++c;
        size_t e = c;
        while (e < rows_.size() && (rows_[e].leaving || rows_[e].uid != w.uid)) ++e;
        if (e >= rows_.size()) {
            Row r;
            r.uid = w.uid;
            rows_.insert(rows_.begin() + long(c), r);
        } else if (e > c) {
            Row r = std::move(rows_[e]);
            rows_.erase(rows_.begin() + long(e));
            rows_.insert(rows_.begin() + long(c), std::move(r));
        }
        Row &row = rows_[c];
        row.ws = w.ws;
        row.live = w.cells->size();
        row.fixed = w.fixed;
        // Its windows (syncWindows).
        std::set<uint64_t> want;
        for (const BarCell &bc : *w.cells) want.insert(bc.window);
        for (Cell &cell : row.cells) {
            if (cell.leaving || want.count(cell.id)) continue;
            if (animate && wantedIds.count(cell.id)) {
                cell.leaving = true, cell.since = 0, cell.gone = true;  // moved rows: erased below
            } else if (animate) {
                cell.leaving = true, cell.since = now;
                cell.moved = minimizedNow.count(cell.id) > 0;
            } else {
                cell.leaving = true, cell.since = 0;  // reaped below
            }
        }
        if (!animate) std::erase_if(row.cells, [](const Cell &x) { return x.leaving; });
        else std::erase_if(row.cells, [](const Cell &x) { return x.leaving && x.gone && x.since == 0; });
        size_t ci = 0;
        for (const BarCell &bc : *w.cells) {
            while (ci < row.cells.size() && row.cells[ci].leaving) ++ci;
            size_t ce = ci;
            while (ce < row.cells.size() && (row.cells[ce].leaving || row.cells[ce].id != bc.window)) ++ce;
            if (ce >= row.cells.size()) {
                Cell cell;
                cell.id = bc.window, cell.appId = bc.appId, cell.focused = bc.focused, cell.hung = bc.hung;
                const bool arriving = animate && !hadIds.count(bc.window);
                cell.fresh = arriving;
                cell.moved = arriving && lastMinimized_.count(bc.window) > 0;
                cell.shown = !arriving;
                if (arriving) ui_.snap("sh:win:" + std::to_string(bc.window), 0.f);
                row.cells.insert(row.cells.begin() + long(ci), cell);
            } else {
                if (ce > ci) {
                    Cell cell = std::move(row.cells[ce]);
                    row.cells.erase(row.cells.begin() + long(ce));
                    row.cells.insert(row.cells.begin() + long(ci), std::move(cell));
                }
                row.cells[ci].appId = bc.appId;
                row.cells[ci].focused = bc.focused;
                row.cells[ci].hung = bc.hung;
            }
            ++ci;
        }
        ++c;
    }
    if (!wanted.empty()) synced_ = true;
}

void SideBar::syncTray(const BarModel &m) {
    const uint64_t now = host_.timeMs();
    std::set<uint64_t> incoming;
    for (const BarCell &c : m.minimized) incoming.insert(c.window);
    bool flying = false;
    // Restored windows go at once (their box is on its way out of the tile).
    const size_t before = tray_.size();
    std::erase_if(tray_, [&](const TrayTile &t) { return !incoming.count(t.id); });
    flying = tray_.size() != before;
    for (const BarCell &c : m.minimized) {
        auto it = std::find_if(tray_.begin(), tray_.end(), [&](const TrayTile &t) { return t.id == c.window; });
        if (it != tray_.end()) {
            it->appId = c.appId;
            continue;
        }
        // At the front (the newest on top), laid out at once so its tile is the minimize box's
        // target; shown once the box has landed on it. Windows minimized before the dock started
        // have no box coming.
        TrayTile t;
        t.id = c.window, t.appId = c.appId, t.landed = !traySynced_, t.since = now;
        tray_.insert(tray_.begin(), t);
        if (traySynced_) flying = true;
    }
    traySynced_ = true;
    // A box flying to or out of the tray would cross the menu: it folds back first.
    if (flying && menuOpen_) closeMenu();
    lastMinimized_ = incoming;
}

void SideBar::minimizeLanded(uint64_t window) {
    for (TrayTile &t : tray_)
        if (t.id == window && !t.landed) {
            t.landed = true;
            ui_.snap("tile:p:" + std::to_string(window), 0.f);
            ui_.snap("sh:min:" + std::to_string(window), 0.f);
            damageAll();
        }
}

void SideBar::minimizeTouched(uint64_t window) {
    for (TrayTile &t : tray_)
        if (t.id == window && !t.landed) t.iconHeld = true, t.heldAt = host_.timeMs();
    minimizeLanded(window);
}

void SideBar::minimizeIconLanded(uint64_t window) {
    for (TrayTile &t : tray_)
        if (t.id == window && t.iconHeld) {
            t.iconHeld = false, t.carried = true;
            ui_.snap("sh:min:" + std::to_string(window), 0.f);
            damageAll();
        }
}

// ---- the layout -------------------------------------------------------------------------------

SideBar::Frame SideBar::frame(Easer &e) {
    Frame f;
    const float H = L_, inset = model_.inset, bw = boxW();
    // The dock's cells are its own (dockW), edge-to-edge in bar mode.
    const float dbw = dockW(), gut = dockGutter(), iconSize = dbw - 2 * gut;
    const float headerH = kGutter + iconSize + kLauncherGap / 2;
    const uint64_t t = host_.timeMs();
    const bool geo = e.live && placed_ && t > placedAt_ + 300;
    f.progress = e.live ? spring_.value : 0.f;
    f.raised = clamp01(f.progress);
    // The side bar: no glass ring (the bar is the ground), its islands the column's width, kBarMargin
    // from the screen's ends.
    const bool side = sideBar();
    const float sbW = cw_ - colX();
    f.ring = restGlass() && !side ? kRing : 0;
    f.full = bw - 2 * f.ring;
    f.slide = e("slide", revealed_ ? 0.f : bw + 20, "standard");
    f.left = side ? colX() + kBarMargin + f.slide : colX() + inset + f.slide;
    const float islandW = side ? sbW - 2 * kBarMargin : bw;
    const float islandH = side ? islandW : f.full + 2 * f.ring;
    const float endGap = side ? kBarMargin : kEdgeGap, sectionGap = side ? kBarGap : kIslandGap;

    // The clock, flush with the top: the thin bottom bar's in one line, as long as it needs.
    const bool thinBar = thin();
    const float clockLen = thinBar ? kThinClock : islandH;  // square, as the start tile (an icon's shape)
    f.clock = {f.left, endGap, islandW, clockLen};
    const float clockBottom = endGap + clockLen;

    float statusTop = 0, statusH = 0;
    if (thinBar) {
        // The thin bottom bar: everything in one row along the bar, each cell the bar's breadth
        // across; a pill as long as its glyphs; a divider's gap between the icons and the shortcuts.
        statusTop = clockBottom + kIslandGap;
        const float ix = f.left + f.ring, w = f.full, cellLen = std::min(f.full, 28.f);
        // Canonical y runs right to left on the bottom bar: lay the cells out in the top bar's
        // reading order (icons, divider, shortcuts, settings) and flip them across the block.
        std::vector<std::pair<Frame::StatusCell, float>> pend;
        float acc = 2;
        auto put = [&](Frame::StatusCell c, float len) {
            pend.emplace_back(std::move(c), len);
            acc += len + kCellSpacing;
        };
        float split = 0;
        for (const BarStatus &st : model_.status) {
            Frame::StatusCell c;
            c.key = "status:" + st.key;
            c.status = &st;
            const float n = float(st.glyphs.size());
            put(std::move(c), st.glyphs.empty() ? cellLen : std::max(cellLen, 18 + n * 16 + (n - 1) * 3 + 8));
        }
        split = acc;
        if (!model_.status.empty()) acc += kDividerH - kCellSpacing;
        for (size_t i = 0; i <= model_.shortcuts.size(); ++i) {
            Frame::StatusCell c;
            if (i < model_.shortcuts.size()) c.key = "sc:" + model_.shortcuts[i].id, c.glyph = model_.shortcuts[i].glyph;
            else c.key = "square", c.glyph = model_.quickOpen ? "close" : "tune";
            put(std::move(c), cellLen);
        }
        const float total = acc - kCellSpacing + 2;  // the block's inner length
        // Cell starts so far: recompute them in order, then flip.
        {
            float pos = 2;
            size_t k = 0;
            for (auto &[c, len] : pend) {
                if (k++ == model_.status.size() && !model_.status.empty()) pos += kDividerH - kCellSpacing;
                c.x = ix + 2;
                c.y = e("st:y:" + c.key, total - pos - len, "standard", false, geo);
                c.w = w - 4, c.h = len;
                c.opacity = e("st:o:" + c.key, 1.f, "fade");
                f.statusCells.push_back(std::move(c));
                pos += len + kCellSpacing;
            }
        }
        statusH = acc - kCellSpacing + 2 + 2 * f.ring;
        f.status = {f.left, e("isl:status:y", statusTop, "standard", false, geo), bw, e("isl:status:h", statusH, "standard", false, geo)};
        for (Frame::StatusCell &c : f.statusCells) c.y += f.status.y + f.ring;
        if (!model_.status.empty()) f.statusSplit = f.status.y + f.ring + total - split - (kDividerH - kCellSpacing) / 2 + kCellSpacing / 2;
    } else if (side) {
        // The side bar: its column tiled with square cells, two to a row, nothing between them (a
        // cell is its button: the hover square is the whole cell, the room between two glyphs is
        // what their cells leave round them), each glyph in the middle of its cell; a pill a row of
        // its own; a divider, then the shortcuts and the square the same way.
        const float x0 = colX() + f.slide, colW = sbW - 2 * kBarMargin;
        const float S = colW / 2, pitch = S;
        auto colX0 = [&](int col) { return col < 0 ? (sbW - S) / 2 : col == 0 ? kBarMargin : kBarMargin + S; };
        statusTop = clockBottom + sectionGap;
        std::vector<Frame::StatusCell> cells;
        float y = 0;
        auto put = [&](Frame::StatusCell c, int col, bool wide) {
            c.x = x0 + e("st:x:" + c.key, wide ? kBarMargin : colX0(col), "standard", false, geo);
            c.y = e("st:y:" + c.key, y, "standard", false, geo);  // along the block; placed below
            c.w = wide ? colW : S, c.h = S;
            c.opacity = e("st:o:" + c.key, 1.f, "fade");
            cells.push_back(std::move(c));
        };
        // The icons: a pill takes a row; a row's last icon alone sits in the middle.
        const size_t n1 = model_.status.size();
        int col = 0;
        for (size_t i = 0; i < n1; ++i) {
            const bool wide = !model_.status[i].glyphs.empty();
            if (wide && col) y += pitch, col = 0;
            const bool alone = !wide && col == 0 && (i + 1 == n1 || !model_.status[i + 1].glyphs.empty());
            Frame::StatusCell c;
            c.key = "status:" + model_.status[i].key;
            c.status = &model_.status[i];
            put(std::move(c), wide || alone ? -1 : col, wide);
            if (wide || col == 1 || alone) y += pitch, col = 0;
            else col = 1;
        }
        float split = -1;
        // The divider: kDividerH between the rows either side of it, its line in the middle.
        if (n1 > 0) split = y + kDividerH / 2, y += kDividerH;
        const size_t n2 = model_.shortcuts.size() + 1;
        for (size_t i = 0; i < n2; ++i) {
            Frame::StatusCell c;
            if (i < model_.shortcuts.size()) c.key = "sc:" + model_.shortcuts[i].id, c.glyph = model_.shortcuts[i].glyph;
            else c.key = "square", c.glyph = model_.quickOpen ? "close" : "tune";
            const bool alone = i % 2 == 0 && i + 1 == n2;
            put(std::move(c), alone ? -1 : int(i % 2), false);
            if (i % 2 == 1 || alone) y += pitch;
        }
        statusH = y;
        f.status = {x0, e("isl:status:y", statusTop, "standard", false, geo), sbW, e("isl:status:h", statusH, "standard", false, geo)};
        for (Frame::StatusCell &c : cells) c.y += f.status.y;
        f.statusCells = std::move(cells);
        if (split >= 0) f.statusSplit = f.status.y + split;
    } else {
    // The status block: the icons two to a row, a divider, the shortcuts and the square.
    const float cellSize = (f.full - kCellSpacing) / 2;
    const size_t n1 = model_.status.size(), n2 = model_.shortcuts.size() + 1;
    // A pill (the privacy monitor's glyphs) takes a row of its own: its slot, two to a row.
    std::vector<size_t> slot1(n1);
    size_t slots1 = 0;
    for (size_t i = 0; i < n1; ++i) {
        const bool wide = !model_.status[i].glyphs.empty();
        if (wide && slots1 % 2) ++slots1;
        slot1[i] = slots1;
        slots1 += wide ? 2 : 1;
    }
    const size_t rows1 = (slots1 + 1) / 2, rows2 = (n2 + 1) / 2;
    auto secH = [&](size_t rows) { return rows > 0 ? float(rows) * cellSize + float(rows - 1) * kCellSpacing : 0.f; };
    const float statusContent = secH(rows1) + (rows1 > 0 ? kDividerH : 0.f) + secH(rows2);
    statusTop = clockBottom + kIslandGap, statusH = statusContent + 2 * f.ring;
    f.status = {f.left, e("isl:status:y", statusTop, "standard", false, geo), bw, e("isl:status:h", statusH, "standard", false, geo)};
    {
        const float ix = f.status.x + f.ring, iy = f.status.y + f.ring, w = f.full, cellW = (w - 4) / 2;
        auto place = [&](size_t n, size_t rows, float top, auto item) {
            const float h = secH(rows), cellH = (h - 4) / float(std::max<size_t>(1, rows));
            for (size_t i = 0; i < n; ++i) {
                const size_t row = i / 2, inRow = i % 2, rowCount = std::min<size_t>(2, n - row * 2);
                const float x = 2 + (w - 4 - float(rowCount) * cellW) / 2 + float(inRow) * cellW, y = top + 2 + float(row) * cellH;
                Frame::StatusCell c = item(i);
                c.x = ix + e("st:x:" + c.key, x, "standard", false, geo);
                c.y = iy + e("st:y:" + c.key, y, "standard", false, geo);
                c.w = cellW, c.h = cellH;
                c.opacity = e("st:o:" + c.key, 1.f, "fade");
                f.statusCells.push_back(std::move(c));
            }
        };
        {
            const float h = secH(rows1), cellH = (h - 4) / float(std::max<size_t>(1, rows1));
            for (size_t i = 0; i < n1; ++i) {
                const bool wide = !model_.status[i].glyphs.empty();
                const size_t row = slot1[i] / 2, inRow = slot1[i] % 2;
                // A row's last slot alone (an odd count): centred, as place() does.
                const bool alone = !wide && inRow == 0 && (i + 1 == n1 || !model_.status[i + 1].glyphs.empty());
                const float x = wide ? 2.f : alone ? 2 + (w - 4 - cellW) / 2 : 2 + float(inRow) * cellW, y = 2 + float(row) * cellH;
                Frame::StatusCell c;
                c.key = "status:" + model_.status[i].key;
                c.status = &model_.status[i];
                c.x = ix + e("st:x:" + c.key, x, "standard", false, geo);
                c.y = iy + e("st:y:" + c.key, y, "standard", false, geo);
                c.w = wide ? w - 4 : cellW, c.h = cellH;
                c.opacity = e("st:o:" + c.key, 1.f, "fade");
                f.statusCells.push_back(std::move(c));
            }
        }
        const float top2 = secH(rows1) + (rows1 > 0 ? kDividerH : 0.f);
        if (rows1 > 0) f.statusSplit = iy + secH(rows1) + kDividerH / 2;
        place(n2, rows2, top2, [&](size_t i) {
            Frame::StatusCell c;
            if (i < model_.shortcuts.size()) c.key = "sc:" + model_.shortcuts[i].id, c.glyph = model_.shortcuts[i].glyph;
            else c.key = "square", c.glyph = model_.quickOpen ? "close" : "tune";
            return c;
        });
    }
    }
    const float statusBottom = statusTop + statusH;

    // The audio card, clock-sized, while a player exists: it grows in.
    // Along the bottom bar there is room for a wide card: the art, the artist over the album, the
    // controls (drawMediaWide).
    const bool mediaShown = model_.media.shown;
    const float mediaTop = statusBottom + sectionGap, mediaLen = edge() == 2 ? kWideMedia : islandH;
    const float mediaX = bareMedia() ? colX() + f.slide : f.left, mediaW = bareMedia() ? dbw : islandW;
    f.media = {mediaX, e("isl:media:y", mediaTop, "standard", false, geo), mediaW, e("isl:media:h", mediaShown ? mediaLen : 0.f, "standard", false, geo)};
    f.mediaOpacity = e("media:o", mediaShown ? 1.f : 0.f, "fade");
    const float mediaBottom = mediaShown ? mediaTop + mediaLen : statusBottom;

    // The start island, hugging the bottom.
    const float startTop = H - endGap - islandH;
    f.start = {f.left, e("isl:start:y", startTop, "standard", false, geo), islandW, islandH};

    // ---- the dock ----
    const bool still = f.progress <= 0;
    // The side bar (not the bottom one): the dock stands on the start tile, a rule over it (room
    // for the rule kept under the islands above, for when the dock fills its slot).
    const float slotLead = side ? kDividerH : kIslandGap;
    const float slotTop = e("dock:slotTop", mediaBottom + slotLead, "standard", false, geo && still);
    const float slotH = std::max(1.f, e("dock:slotH", startTop - sectionGap - (mediaBottom + slotLead), "standard", false, geo && still));
    // The pins (every one, so a slot eases open and shut); they step aside in the overview and
    // once the window icons alone fill the dock.
    size_t activeIcons = 0;
    for (const BarGroup &g : model_.groups) activeIcons += g.cells.size();
    const bool showPins = !model_.overview && activeIcons <= kMaxIconsWithPins;
    float pinsH = 0;
    bool anyPin = false;
    for (const std::string &id : model_.dockPins) {
        const bool shown = showPins && contains(model_.pins, id);
        anyPin = anyPin || shown;
        Frame::Pin p;
        p.id = id;
        p.h = e("pin:h:" + id, shown ? iconSize : 0.f, "standard", true, still);
        p.opacity = e("pin:o:" + id, shown ? 1.f : 0.f, "fade");
        p.scale = e("pin:s:" + id, shown ? 1.f : 0.6f, "standard");
        p.y = pinsH;
        pinsH += p.h;
        f.pins.push_back(p);
    }
    const float pinSepH = groupGap() + sepLine() + groupGap() - kIconInset;
    f.sepH = e("pin:sep", anyPin ? pinSepH : 0.f, "standard", true, still);
    const float topGroupH = pinsH + f.sepH;

    // The icon column: home, then each workspace's cells, each cell easing its own size.
    float acc = 0;
    for (Row &row : rows_) {
        Frame::RowAt ra;
        ra.row = &row;
        float groupH = row.ws == 0 && !row.leaving ? iconSize : 0.f;
        for (Cell &c : row.cells) {
            const float target = c.leaving ? 0.f : (e.live && c.fresh && !c.shown) ? 0.f : 1.f;
            Frame::CellAt ca;
            ca.cell = &c;
            ca.presence = e("cell:" + std::to_string(row.uid) + ":" + std::to_string(c.id), target, c.moved ? "minimize" : "standard", true);
            ca.h = iconSize * ca.presence;
            groupH += ca.h;
            ra.cells.push_back(ca);
        }
        // A numbered workspace's number: a strip over its cells (a cell tall when it has none,
        // being visited empty), easing in and out with the row.
        const float labelTo = row.fixed && !row.leaving ? (row.live ? kFixedStrip : iconSize) : 0.f;
        ra.labelH = e("fx:" + std::to_string(row.uid), labelTo, "standard", true);
        groupH += ra.labelH;
        const float lead = row.ws == 0 ? 0.f : groupGap() * std::min(1.f, groupH / iconSize);
        ra.cellsY = acc + lead;
        ra.cellsH = groupH;
        ra.active = !row.leaving && (row.ws == 0 ? model_.homeActive : [&] {
            for (const BarGroup &g : model_.groups)
                if (g.uid == row.uid) return g.active;
            return false;
        }());
        float cy = ra.cellsY + ra.labelH;
        if (row.ws == 0 && !row.leaving) ra.homeY = cy, cy += iconSize;
        for (Frame::CellAt &ca : ra.cells) ca.y = cy, cy += ca.h;
        acc += lead + groupH;
        f.rows.push_back(std::move(ra));
    }
    f.contentH = acc;

    // The minimized tray: its extent on the minimize box's curve.
    const size_t count = tray_.size();
    const float trayNatural = count > 0 ? std::min(kTrayMax, float(count) * (iconSize + kTileGap) - kTileGap) : 0.f;
    const float listTop = (groupGap() - kIconInset) + sepLine() + groupGap();
    f.trayExtent = e("tray", count > 0 ? listTop + trayNatural : 0.f, "minimize", true, traySynced_);
    f.trayListH = trayNatural;
    for (size_t i = 0; i < count; ++i)
        f.tiles.push_back({&tray_[i], e("tile:y:" + std::to_string(tray_[i].id), float(i) * (iconSize + kTileGap), "minimize", true)});

    // The box at rest: as tall as its content up to the slot, at the slot's middle.
    const float contentLive = topGroupH + f.contentH + 2 * kIconInset + f.trayExtent;
    const float natural = gut + contentLive + gut;
    // The thin bottom bar's dock sits against the start tile (its icons by the apps button); else
    // in the middle of its room.
    const float restH = std::max(1.f, std::min(slotH, natural));
    // The side bar's, like the thin bottom bar's, stands on the start tile, its rule over it.
    const float restTop = thinBar || side ? slotTop + slotH - restH : slotTop + (slotH - restH) / 2;
    if (side) f.barRule = restTop - kDividerH / 2;
    const float room = restH - 2 * gut;
    f.colH = std::max(0.f, std::min(contentLive, room));
    const float centerShift = std::max(0.f, (room - f.colH) / 2);
    const float dockLeft = dockX() + f.slide;
    f.rest = {dockLeft, restTop, dbw, restH};
    f.mid = restTop + restH / 2;

    // The menu's panel, laid out once as it opens (FloatingDock.layoutPanel).
    if (e.live && layoutDue_) {
        layoutDue_ = false;
        const DockMenu::Info d = dock_.info(menuCfg_);
        if (edge() == 2) {
            // The bottom bar: the panel grows up out of the dock (across the column, canonically),
            // the header over the pane over the dock's own row, at least the menu's width along it.
            const float room = std::max(120.f, cw_ - dbw - headerH - 8);
            const float paneH = std::clamp(dock_.wantedHeight(ui_, d, kMenuW), 120.f, room);
            const float T = dbw + headerH + paneH, len = std::max(restH, kMenuW + 16);
            const float u0 = std::clamp(restTop + (restH - len) / 2, 5.f, std::max(5.f, H - 5 - len));
            panel_ = {dockX() + dbw - T, std::round(u0), std::round(T), std::round(len)};
        } else {
            const float need = headerH + gut + dock_.wantedHeight(ui_, d, kMenuW);
            const float bottom = restTop + restH;
            float h = std::max(bottom - (restTop + gut + centerShift - headerH - gut), need);
            h = std::min(h, H - 10);
            const float top = std::max(5.f, std::min(H - 5 - h, bottom - h));
            panel_ = {dockX() - kMenuW, std::round(top), dbw + kMenuW, std::round(h)};
        }
    }
    const float p = f.progress;
    f.box = {lerp(f.rest.x, panel_.x, p), lerp(f.rest.y, panel_.y, p), lerp(dbw, panel_.w, p), lerp(restH, panel_.h, p)};
    // The column makes room for the header across the panel's top; at the bottom the header is
    // over the pane (across the column), so the dock's row stays where it is.
    f.colTop = edge() == 2 ? f.rest.y + gut + centerShift : f.box.y + lerp(gut + centerShift, headerH + gut, f.raised);
    for (Frame::Pin &pin : f.pins) pin.y += f.colTop;
    f.sepY = f.colTop + pinsH;
    f.viewTop = f.colTop + topGroupH;
    f.viewH = std::max(0.f, f.colH - topGroupH - f.trayExtent);
    f.trayTop = f.colTop + f.colH - f.trayExtent;
    if (e.live) scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, f.contentH + 2 * kIconInset - f.viewH));

    // The active workspace's well: one box sliding to its cells, on the camera's curve.
    float wellY = 0, wellH = 0;
    for (const Frame::RowAt &ra : f.rows)
        if (ra.active) wellY = ra.cellsY, wellH = ra.cellsH;
    f.wellY = e("well:y", wellY, "workspace", true);
    f.wellH = e("well:h", wellH, "workspace", true);
    return f;
}

// ---- input and state ---------------------------------------------------------------------------

void SideBar::update(const BarModel &model, const Theme &theme) {
    const bool geometry = !placed_ || model.width != model_.width || model.height != model_.height || model.dockWidth != model_.dockWidth ||
                          model.inset != model_.inset || model.scale != model_.scale || model.z != model_.z || model.bar != model_.bar ||
                          model.edge != model_.edge;
    const bool overviewOpened = model.overview && !model_.overview;
    // The glue sends the model on every timer and event; only a different one repaints.
    const bool changed = geometry || !(model == model_) || !(theme == theme_);
    theme_ = theme;
    gpu_.setUiFamily(theme.font);
    model_ = model;
    if (model.width <= 0 || model.height <= 0) return;
    syncRows(model_);
    syncTray(model_);
    // The overview takes the screen: the menu folds back first.
    if (overviewOpened && menuOpen_) closeMenu();
    // The canvas along its edge: the column and the menu's room beside it (over it, at the bottom).
    const float W = model.dockWidth > 0 ? model.dockWidth : 42;
    cw_ = W + (edge() == 2 ? kBottomMenu : kMenuW);
    L_ = float(edge() == 2 ? model.width : model.height);
    if (edge() == 2) x0_ = 0, y0_ = float(model.height) - cw_, sw_ = float(model.width), sh_ = cw_;
    else x0_ = edge() == 1 ? 0.f : float(model.width) - cw_, y0_ = 0, sw_ = cw_, sh_ = float(model.height);
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    if (geometry) {
        host_.nodeSet(canvas_, Node().screen().rect(int32_t(x0_), int32_t(y0_), int32_t(sw_), int32_t(sh_)).z(model.z).shadow(true).rim(rimSent_).material(material_).instant());
        // The bar style's strip runs edge to edge: its sides along the screen's edges are no
        // edges (the screen carries on past them), so the lens runs straight off the screen there.
        if (model.bar) {
            const float big = 1.0e5f;
            const uint32_t outer = edge() == 2 ? MS_SIDE_BOTTOM : edge() == 1 ? MS_SIDE_LEFT : MS_SIDE_RIGHT;
            const uint32_t a = edge() == 2 ? MS_SIDE_LEFT : MS_SIDE_TOP, b = edge() == 2 ? MS_SIDE_RIGHT : MS_SIDE_BOTTOM;
            const ms_fused_span spans[3] = {{outer, -big, big, 0.f}, {a, -big, big, 0.f}, {b, -big, big, 0.f}};
            host_.nodeFusedEdges(canvas_, spans, 3);
        } else {
            host_.nodeFusedEdges(canvas_, nullptr, 0);
        }
        texW_ = int32_t(std::lround(sw_ * model.scale));
        texH_ = int32_t(std::lround(sh_ * model.scale));
        host_.canvasSize(canvas_, texW_, texH_, false);
        if (!placed_) placedAt_ = host_.timeMs();
        placed_ = true;
        sentAny_ = false;  // the shapes and catch again
    }
    // Album art by URL (decoded once, kept while shown).
    if (const std::string &u = model_.media.artUrl; !u.empty() && !art_.count(u)) art_[u] = loadArt(u, 256);
    std::erase_if(art_, [&](auto &kv) { return kv.first != model_.media.artUrl; });
    // Over a maximized or fullscreen window it slides away (not while the menu is out).
    pointer(px_, py_);
    reportTiles();
    if (changed) damageAll();
}

void SideBar::setDockMenu(const DockMenuConfig &cfg) {
    if (cfg == menuCfg_) return;
    menuCfg_ = cfg;
    // The target went away (its window closed, the pin was removed, its app started): the menu goes.
    if (menuOpen_) {
        const DockMenu::Info d = dock_.info(menuCfg_);
        bool gone = d.gone;
        if (dock_.kind() == "pin" && d.app && !contains(model_.pins, d.app->key())) gone = true;
        if (gone) closeMenu();
        else damageAll();
    }
}

void SideBar::tick() {
    if (revealed_ && keepUntil_) pointer(px_, py_);  // the grace may have run out
    damageAll();
}

void SideBar::pointer(double x, double y) {
    px_ = x, py_ = y;
    // The kit's regions are the canvas's own px; the layout's tests are canonical.
    float lx = 0, ly = 0;
    toCanon(float(x) - x0_, float(y) - y0_, lx, ly);
    ui_.pointerMove(float(x) - x0_, float(y) - y0_);
    hovered_ = ui_.over();
    // FloatingDock.revealed: away over a maximized or fullscreen window (never with the menu
    // out); back for the pointer at the screen's right edge or on an island's resting place (not
    // over a fullscreen window).
    bool overIsland = false;
    const float left = colX() + model_.inset, bw = boxW();
    if (revealed_ && lx >= left && lx < left + bw && (model_.fullscreenActive || model_.maximizedActive)) {
        Easer e{*this, false};
        const Frame f = frame(e);
        for (const Box &b : {f.clock, f.status, f.media, f.start, f.rest})
            if (b.h > 0.5f && ly >= b.y && ly < b.y + b.h) overIsland = true;
    }
    keepOut_ = lx >= cw_ - 2 || overIsland;  // at the screen's edge (the bar's)
    const bool menuShown = menuOpen_ || spring_.value > 0;
    const bool hide = !menuShown && (model_.fullscreenActive || model_.maximizedActive);
    // Leaving the edge or the island is forgiven for a moment, so the dock can be reached.
    const uint64_t now = host_.timeMs();
    if (!model_.fullscreenActive && hide && revealed_ && !keepOut_ && ly >= 0) {
        const bool inColumn = lx >= left - 24 && lx < left + bw + 24;
        if (inColumn) keepUntil_ = now + 700;
    }
    if (keepOut_) keepUntil_ = now + 700;
    const bool graceful = !model_.fullscreenActive && revealed_ && now < keepUntil_;
    const bool revealed = !hide || (!model_.fullscreenActive && keepOut_) || graceful;
    if (revealed != revealed_) {
        revealed_ = revealed;
        damageAll();
    }
    if (ui_.takeDirty()) damageAll();
}

std::string SideBar::menuKeyOf(const std::string &key, std::string &kind, std::string &id) const {
    if (key == "home") return kind = "home", id = "0", key;
    if (key.rfind("win:", 0) == 0 || key.rfind("min:", 0) == 0) return kind = "window", id = key.substr(4), key;
    if (key.rfind("pin:", 0) == 0) {
        // The pin as the dock has it (with or without ".desktop").
        const std::string raw = key.substr(4);
        kind = "pin", id = raw + ".desktop";
        if (menuCfg_.catalog)
            for (const std::string &p : menuCfg_.catalog->dock)
                if (p == raw || p == raw + ".desktop") id = p;
        return key;
    }
    return {};
}

bool SideBar::takeButton(uint32_t button, bool pressed) {
    if (!model_.catchInput || !revealed_) return false;
    float lx = 0, ly = 0;
    toCanon(float(px_) - x0_, float(py_) - y0_, lx, ly);
    const bool inPanel = menuOpen_ && lx >= panel_.x && lx < panel_.x + panel_.w && ly >= panel_.y && ly < panel_.y + panel_.h;
    if (pressed) {
        // A press outside closes the menu (and goes on).
        if (menuOpen_ && !inPanel) closeMenu();
        ui_.press(button);
        if (ui_.takeDirty()) damageAll();
        const std::string over = ui_.over();
        // The menu's own, and a right press on an icon (its menu): nothing else sees them.
        std::string kind, id;
        return over.rfind("dk:", 0) == 0 || over == "dmclose" || over == "nudge" || (button == kit::Ui::kRightButton && !thin() && !menuKeyOf(over, kind, id).empty());
    }
    const std::string over = ui_.over();
    const kit::Event e = ui_.release(button);
    if (ui_.takeDirty()) damageAll();
    if (e.kind != kit::Event::Click) return over.rfind("dk:", 0) == 0 || over == "dmclose" || over == "nudge";
    if (e.id == "dmclose") {
        closeMenu();
        return true;
    }
    if (e.id == "nudge") {
        // The active workspace scrolled out of view: the view goes there.
        Easer ez{*this, false};
        const Frame f = frame(ez);
        for (const Frame::RowAt &ra : f.rows)
            if (ra.active) scroll_ = ra.cellsY + kIconInset - (f.viewH - ra.cellsH) / 2;
        damageAll();
        return true;
    }
    if (e.under("dk:")) {
        const DockMenu::Click c = dock_.click(e, dock_.info(menuCfg_), menuCfg_, handler_);
        if (c == DockMenu::Click::Done) closeMenu();
        damageAll();
        return true;
    }
    std::string kind, id;
    if (!menuKeyOf(e.id, kind, id).empty()) {
        if (button == kit::Ui::kRightButton) {
            // The thin bottom bar: the start panel's Dock tab instead (the glue's, as the top bar's).
            if (thin()) return false;
            dockMenuRequested(kind, id);
            return true;
        }
        // A click on an icon: what it does is the shell's; the menu is done.
        if (menuOpen_) closeMenu();
    }
    return false;
}

bool SideBar::axis(double dy, int32_t v120y, uint32_t source) {
    if (!model_.catchInput || !revealed_) return false;
    const float d = float(kit::scrollDelta(dy, v120y, source));
    float lx = 0, ly = 0;
    toCanon(float(px_) - x0_, float(py_) - y0_, lx, ly);
    Easer ez{*this, false};
    const Frame f = frame(ez);
    // The menu's pane.
    if (menuOpen_ && lx >= panel_.x && lx < panel_.x + kMenuW && ly >= panel_.y && ly < panel_.y + panel_.h) {
        dock_.scroll(d);
        damageAll();
        return true;
    }
    const float right = f.box.x + f.box.w, left = right - dockW();
    if (lx < left || lx >= right) return false;
    ly = dockU(f, ly);  // the column's contents are mirrored along the bottom bar
    if (ly >= f.viewTop && ly < f.viewTop + f.viewH) {
        scroll_ = std::clamp(scroll_ + d, 0.f, std::max(0.f, f.contentH + 2 * kIconInset - f.viewH));
        reportTiles();
        damageAll();
        return true;
    }
    if (ly >= f.trayTop && ly < f.trayTop + f.trayExtent) {
        const float iconSize = dockW() - 2 * dockGutter();
        const float all = float(tray_.size()) * (iconSize + kTileGap) - kTileGap;
        trayScroll_ = std::clamp(trayScroll_ + d, 0.f, std::max(0.f, all - f.trayListH));
        reportTiles();
        damageAll();
        return true;
    }
    return false;
}

bool SideBar::key(uint32_t sym) {
    if (!menuOpen_ || sym != kEscape) return false;
    if (!dock_.escape()) closeMenu();
    damageAll();
    return true;
}

// ---- the menu (FloatingDock: openDockMenu, showDockMenu, closeLauncherAnimated) ---------------

void SideBar::dockMenuRequested(const std::string &kind, const std::string &id) {
    if (!menuOpen_) {
        if (opening_) opening_();
        dock_.setTarget(kind, id);
        menuOpen_ = true;
        landed_ = false;
        layoutDue_ = true;
        spring_.target = 1;
        if (!spring_.running) spring_.running = true, spring_.last = host_.timeMs();
        spawnMenu();
    } else if (dock_.kind() == kind && dock_.id() == id) {
        closeMenu();
    } else {
        dock_.setTarget(kind, id);
        spawnMenu();
    }
    damageAll();
}

void SideBar::closeMenu() {
    if (!menuOpen_) return;
    menuOpen_ = false;
    landed_ = false;
    spring_.target = 0;
    if (!spring_.running) spring_.running = true, spring_.last = host_.timeMs();
    damageAll();
}

// The menu grows out of its icon as a window spawns (SpawnGrow.qml).
void SideBar::spawnMenu() {
    const uint64_t now = host_.timeMs();
    growScale_ = Anim(0.92f);
    growScale_.set(1, theme_.curve("windowOpen"), false, now);
    growOpacity_ = Anim(0);
    growOpacity_.set(1, theme_.curve("windowOpen"), true, now);
}

// ---- the node: shapes, catch, glass, minimize targets -------------------------------------------

void SideBar::syncNode(const Frame &f) {
    if (!canvas_) return;
    const float R = model_.windowRadius;
    std::vector<ms_shape> shapes;
    std::vector<ms_rect> rects;
    auto add = [&](const Box &cb, float radius) {
        if (cb.h < 0.5f || cb.w < 0.5f) return;
        const kit::Box b = M(cb);
        const ms_rect r{int32_t(std::floor(b.x)), int32_t(std::floor(b.y)), int32_t(std::ceil(b.w)), int32_t(std::ceil(b.h))};
        if (shapes.size() < 8) shapes.push_back({r, radius, 0});
        rects.push_back(r);
    };
    if (model_.bar) {
        // One bar, square, edge to edge; the dock's box over it while its menu is out.
        add({colX() + f.slide, 0, cw_ - colX(), L_}, 0);
        if (f.progress > 0) add(f.box, std::min(R, f.box.h / 2));
    } else {
        for (const Box &b : {f.clock, f.status, f.media, f.start, f.box}) add(b, std::min(R, b.h / 2));
    }
    auto same = [](const std::vector<ms_shape> &a, const std::vector<ms_shape> &b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (std::memcmp(&a[i].rect, &b[i].rect, sizeof(ms_rect)) != 0 || a[i].radius != b[i].radius) return false;
        return true;
    };
    if (!sentAny_ || !same(shapes, sentShapes_)) {
        host_.nodeSet(canvas_, Node().shapes(shapes.data(), uint32_t(shapes.size())));
        sentShapes_ = shapes;
    }
    // Slid all the way off: nothing (its shadows) left at the edge.
    const bool away = f.slide >= boxW() + 19;
    const bool catchOff = !model_.catchInput || !revealed_ || away;
    auto sameRects = [](const std::vector<ms_rect> &a, const std::vector<ms_rect> &b) {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(ms_rect)) == 0);
    };
    if (!sentAny_ || catchOff != sentCatchOff_ || (!catchOff && !sameRects(rects, sentCatch_))) {
        if (catchOff) host_.nodeSet(canvas_, Node().catchPointer(false));
        else host_.nodeSet(canvas_, Node().catchRects(rects.data(), uint32_t(rects.size())));
        sentCatch_ = rects;
        sentCatchOff_ = catchOff;
    }
    if (!sentAny_ || away != awaySent_) {
        host_.nodeSet(canvas_, Node().opacity(away ? 0.f : 1.f).instant());
        awaySent_ = away;
    }
    sentAny_ = true;
}

// At rest the dock is a window on the desktop: with Settings > Blur > Dock its glass is the
// cached desktop picture, whatever sits beside it (a live blur would be redone by every window
// commit within the blur's reach; the sheet is tall, so that is most of them). Zoomed out too:
// the core reads the picture back through the camera, so it stays exact over the overview's
// backdrop. Live only when something really is behind it: the menu raised over the windows, a
// sheet hanging from the bar, a maximized or fullscreen window it is revealed over, or a window
// moved under its column (hero::backdropMaterial over BarModel::windows, the rule every bar style
// and popout shares). The core fades between the two.
void SideBar::applyMaterial() {
    if (!canvas_ || !placed_) return;
    const bool raised = menuOpen_ || spring_.value > 0.001f;
    const bool cover = model_.fullscreenActive || model_.maximizedActive;
    // The column the dock's glass is drawn in, along its edge (not the menu's room beside it).
    const int32_t W = int32_t(model_.dockWidth > 0 ? model_.dockWidth : 42), sw = model_.width, sh = model_.height;
    const ms_rect column = edge() == 2 ? ms_rect{0, sh - W, sw, W} : edge() == 1 ? ms_rect{0, 0, W, sh} : ms_rect{sw - W, 0, W, sh};
    // A window under it at rest (a covering one only counts while the bar is revealed over it:
    // hidden, it has slid away).
    const uint32_t behind = cover ? uint32_t(MS_MATERIAL_DESKTOP) : hero::backdropMaterial(model_.windows, column);
    uint32_t m = MS_MATERIAL_NONE;
    bool rim = true;
    if (model_.bar) {
        // The top bar's rules (TopBar::targetMaterial): glass only as a translucent bar, live while
        // a sheet hangs from it (the sheet is live glass and the two are one surface: the cached
        // picture beside a live one would show a seam along the join), and a rim only on glass
        // (the core leaves it out along a sheet hanging from the bar).
        if (hero::translucentBar(theme_))
            m = (model_.held || raised || (cover && revealed_)) ? uint32_t(MS_MATERIAL_LIVE) : behind;
        else if (raised && theme_.glass) m = MS_MATERIAL_LIVE;
        rim = m != MS_MATERIAL_NONE;
    } else if (raised && theme_.glass) {
        m = MS_MATERIAL_LIVE;
    } else if (restGlass()) {
        m = behind;
    }
    if (m == material_ && rim == rimSent_) return;
    material_ = m;
    rimSent_ = rim;
    host_.nodeSet(canvas_, Node().material(m).rim(rim));
}

void SideBar::setGlass(const World &) {
    if (!canvas_ || !placed_) return;
    applyMaterial();
}

// Every window's cell and tray tile where it is going (FloatingDock's reportPos: SET_DOCK_ICON,
// SET_MINIMIZED_TILE), so a minimize or restore flies to and from the dock.
void SideBar::reportTiles() {
    if (!tiles_ || !placed_) return;
    Easer e{*this, false};
    const Frame f = frame(e);
    const float iconSize = dockW() - 2 * dockGutter();
    const float x = dockX() + dockGutter();  // canonical; screenRect() puts each on its edge
    const kit::Palette P = kit::Palette::from(theme_);
    auto at = [&](float y) { return screenRect({x, dockU(f, y, iconSize), iconSize, iconSize}); };
    std::map<uint64_t, ms_rect> now;
    std::set<uint64_t> trayNow;
    const float contentTop = f.viewTop + kIconInset - scroll_;
    // Home (window 0): a tile drag held over it goes to the desktop.
    for (const Frame::RowAt &ra : f.rows)
        if (ra.homeY >= 0) {
            const float y = contentTop + ra.homeY;
            const bool seen = y + iconSize >= f.viewTop && y <= f.viewTop + f.viewH;
            now[0] = seen ? at(y) : ms_rect{0, 0, 0, 0};
        }
    for (const Frame::RowAt &ra : f.rows)
        for (const Frame::CellAt &ca : ra.cells) {
            if (ca.cell->leaving) continue;
            const float y = contentTop + ca.y;
            if (y + iconSize < f.viewTop || y > f.viewTop + f.viewH) continue;  // scrolled out of view
            now[ca.cell->id] = at(y);
        }
    const float listTop = f.trayTop + (groupGap() - kIconInset) + sepLine() + groupGap();
    for (const Frame::TileAt &ta : f.tiles) {
        const float y = std::clamp(listTop + ta.y - trayScroll_, listTop, listTop + std::max(0.f, f.trayListH - iconSize));
        now[ta.tile->id] = at(y);
        trayNow.insert(ta.tile->id);
    }
    for (auto &[id, r] : now) {
        auto it = reported_.find(id);
        const bool tray = trayNow.count(id) > 0;
        if (it != reported_.end() && std::memcmp(&it->second, &r, sizeof r) == 0 && reportedTray_.count(id) == size_t(tray)) continue;
        Tile t;
        t.window = id, t.rect = r, t.tray = tray;
        t.radius = int(std::lround(kit::shapeRadius(model_.windowRadius, iconSize)));
        t.iconPx = int(std::lround(dockGlyph(iconSize)));  // the icon as drawn (bigger along the bottom bar)
        t.fill = P.surfaceContainerHighest;
        tiles_(t);
    }
    reported_ = std::move(now);
    reportedTray_ = std::move(trayNow);
}

bool SideBar::targetRect(const std::string &key, ms_rect &out) const {
    // The island a popout grows out of (its hero origin), output px.
    auto *self = const_cast<SideBar *>(this);
    Easer e{*self, false};
    const Frame f = self->frame(e);
    const float x = colX() + (sideBar() ? kBarMargin : model_.inset);  // where it rests (not slid away)
    const Box *b = key == "clock" ? &f.clock : key == "media" ? &f.media : key == "start" ? &f.start : nullptr;
    Box cell;
    if (!b)
        for (const Frame::StatusCell &c : f.statusCells)
            if (c.key == key) cell = {c.x, c.y, c.w, c.h}, b = &cell;
    if (!b || b->h <= 0) return false;
    out = screenRect(b == &cell ? *b : Box{x, b->y, b->w, b->h});
    return true;
}

// An island's own corners (the theme's window radius, the popouts' too: the card keeps them as it
// morphs); a status cell's.
float SideBar::targetRadius(const std::string &key) const {
    if (key == "clock" || key == "media" || key == "start") return std::min(model_.windowRadius, boxW() / 2);
    return kit::radiusSm;
}

PopoutAnchor SideBar::anchor(const char *kind, float height) const {
    PopoutAnchor a;
    auto *self = const_cast<SideBar *>(this);
    Easer e{*self, false};
    const Frame f = self->frame(e);
    const std::string k = kind;
    // Beside its island: the media popout beside the media card (while there is one).
    // ("dock": the dock's island, what a minimized window's tile sits in.)
    const Box &i = k == "start" ? f.start : k == "status" ? f.status : k == "media" && f.media.h > 0.5f ? f.media : k == "dock" ? f.box : f.clock;
    // What a sheet emerges from: the body as syncNode() hands it to the core (canvas px, out to
    // whole px, on the node's whole-px place), on the screen.
    auto attach = [&](const Box &cb, float radius) {
        if (!canvas_ || cb.w < 0.5f || cb.h < 0.5f) return;
        const kit::Box b = M(cb);
        const float nx = float(int32_t(x0_)), ny = float(int32_t(y0_));
        a.attach.node = canvas_;
        a.attach.nodeX = nx, a.attach.nodeY = ny;
        a.attach.x = nx + std::floor(b.x), a.attach.y = ny + std::floor(b.y);
        a.attach.w = std::ceil(b.w), a.attach.h = std::ceil(b.h);
        a.attach.radius = radius;
    };
    if (model_.bar) {
        attach({colX() + f.slide, 0, cw_ - colX(), L_}, 0);
        // Out of the bar's inner edge, level with its island (the start panel's bottom on the
        // start tile's); along the bottom bar, centred on it.
        const float W = cw_ - colX();
        a.bar.thickness = W;
        if (edge() == 2) {
            a.bar.edge = hero::kEdgeBottom;
            a.bar.line = float(model_.height) - W;
            a.bar.along = x0_ + M(i).cx();
        } else {
            a.bar.edge = edge() == 1 ? hero::kEdgeLeft : hero::kEdgeRight;
            a.bar.line = edge() == 1 ? W : float(model_.width) - W;
            a.bar.along = k == "start" ? i.y + i.h - height : i.y;
        }
        return a;
    }
    a.side = true;
    a.leftEdge = edge() == 1;
    attach(i, std::min(model_.windowRadius, i.h / 2));
    a.right = x0_ + colX() + model_.inset - kPopoutGap;
    a.left = (cw_ - colX()) - model_.inset + kPopoutGap;
    const float H = float(model_.height);
    const float top = k == "start" ? i.y + i.h - height : i.y;
    a.top = std::clamp(top, 8.f, std::max(8.f, H - height - 8));
    return a;
}

void SideBar::damageAll() {
    if (canvas_) host_.canvasDamage(canvas_);
}

// ---- drawing ------------------------------------------------------------------------------------

sk_sp<SkImage> SideBar::icon(const std::string &key) {
    sk_sp<SkImage> img = icons_.image(key, 128);
    if (!img && !icons_.known(key)) ui_.wake();  // a few a frame; the paint asks again
    return img;
}

// An app's icon with the dock's soft shadow under it, cast down from the light above (IconShadow).
void SideBar::drawIcon(const std::string &key, float cx, float cy, float size, float opacity) {
    AppIcons::Fx fx;
    fx.opacity = opacity;
    fx.shadow = theme_.dark ? 0.55f : 0.32f;
    drawIcon(key, cx, cy, size, fx);
}

void SideBar::drawIcon(const std::string &key, float cx, float cy, float size, const AppIcons::Fx &fx) {
    if (size <= 0.5f) return;
    icons_.draw(ui_, key, SkRect::MakeXYWH(cx - size / 2, cy - size / 2, size, size), fx);
}

// The bar style's bar background colour.
Rgba barStripFill(const Theme &theme, const kit::Palette &P) {
    return hero::translucentBar(theme) ? alpha(theme.windowShelf(), hero::barOpacity(theme))
                                       : alpha(P.windowCard, P.windowCard.a * (theme.glass ? hero::cardAlpha(theme) : 1.f));
}

// The bar style's bar: one square strip along the edge, the column's width, in the colour its
// popouts drop out in (hero's: the top bar's tint over the glass, else the window card).
void SideBar::drawBarStrip(const Frame &f) {
    if (!model_.bar) return;
    kit::fill(ui_, M(kb(colX() + f.slide, 0, cw_ - colX(), L_)), 0, barStripFill(theme_, ui_.pal()));
}

void SideBar::drawIslands(const Frame &f) {
    using namespace kit;
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const bool bar = model_.bar;
    const float R = model_.windowRadius, partR = std::max(0.f, R - f.ring);
    // An island's card: the window card, inside the glass ring on glass (the ring is the glass's,
    // and the rim's); opaque, a 1 px outline over it. On the bar: none (the bar is the ground).
    auto inner = [&](const Box &b) { return M(kb(b.x + f.ring, b.y + f.ring, b.w - 2 * f.ring, b.h - 2 * f.ring)); };
    auto cardAlways = [&](const Box &b, Rgba color) {
        const kit::Box m = inner(b);
        fill(ui_, m, std::min(partR, (b.h - 2 * f.ring) / 2), color);
    };
    auto card = [&](const Box &b, Rgba color) {
        if (!bar) cardAlways(b, color);
    };
    auto outline = [&](const Box &b) {
        if (bar || restGlass() || b.h < 1) return;
        const kit::Box m = M(b);
        stroke(ui_, kb(m.x + 0.5f, m.y + 0.5f, m.w - 1, m.h - 1), std::min(R, b.h / 2) - 0.5f, 1, P.outlineVariant);
    };
    Layer zoom;
    zoom.zoomHover = true;

    // The clock: the time over the day (ClockFace.qml).
    {
        kit::Box b = inner(f.clock);
        float clockR = partR;
        card(f.clock, P.windowCard);
        if (bar && !thin()) {
            // On the bar the clock is an island of its own: a raised tile on the strip, the start
            // tile's shape at the other end, a hairline round it.
            if (!sideBar()) b = {b.x + 1, b.y + 1, b.w - 2, b.h - 2};
            clockR = std::min(partR, b.h / 3);
            fill(ui_, b, clockR, alpha(P.surfaceContainerHighest, theme_.glass ? (P.dark ? 0.55f : 0.70f) : 1.f));
            stroke(ui_, kb(b.x + 0.5f, b.y + 0.5f, b.w - 1, b.h - 1), clockR - 0.5f, 1, alpha(P.outlineVariant, P.outlineVariant.a * 0.6f));
        }
        stateLayer(ui_, "clock", b, clockR, P.colorOnSurface, zoom);
        const std::string t = stillwater::timefmt::formatTimeNow(), d = now("%a %-d");
        // A timer running: a short pill under the day, the dock's focus mark; the text lifts for it.
        const float timer = ui_.ease("clock:timer", model_.timerRunning ? 1.f : 0.f, "standard");
        if (thin()) {
            // One line: the time, then the day.
            // The day and date the time's size, lighter.
            const Font tf1{14, 700}, df1{14, 400};
            const float tw = textWidth(ui_, t, tf1), dw = textWidth(ui_, d, df1), gap = 6;
            const float x0 = b.cx() - (tw + gap + dw) / 2, lh = lineHeight(ui_, tf1), top = b.cy() - lh / 2;
            label(ui_, t, {x0, top, tw + 1, lh}, tf1, P.colorOnSurface, Align::Left);
            label(ui_, d, {x0 + tw + gap, top, dw + 1, lh}, df1, P.colorOnSurfaceVariant, Align::Left);
            if (timer > 0.01f) fill(ui_, kb(x0 + tw + gap + dw + 5, b.cy() - 2.5f, 5, 5), 2.5f, fade(P.primary, timer));
            outline(f.clock);
        } else {
        Font tf{16, 700};
        // A narrow dock: the time shrinks to fit.
        // On the side bar the text keeps kBarTextPad clear of the island's sides.
        const float room = sideBar() ? b.w - 2 * kBarTextPad : b.w - 4;
        while (tf.size > 9 && textWidth(ui_, t, tf) > room) tf.size -= 1;
        const Font df{std::clamp(tf.size * 0.7f, 8.f, 10.f), 400};  // the day stays readable as the time shrinks
        const float l1 = lineHeight(ui_, tf), l2 = lineHeight(ui_, df), top = b.cy() - (l1 + 1 + l2) / 2 - 3 * timer;
        label(ui_, t, {b.x, top, b.w, l1}, tf, P.colorOnSurface, Align::Center);
        label(ui_, d, {b.x, top + l1 + 1, b.w, l2}, df, P.colorOnSurfaceVariant, Align::Center);
        if (timer > 0.01f) {
            const float pw = 4 + 8 * timer, py = std::min(top + l1 + 1 + l2 + 3, b.y + b.h - 6);
            fill(ui_, kb(b.cx() - pw / 2, py, pw, 3), 1.5f, fade(P.primary, timer));
        }
        outline(f.clock);
        }
    }

    // The status block: each icon its own wash, zooming up from 75 %.
    if (f.status.h > 0.5f) {
        const kit::Box b = inner(f.status);
        const kit::Box bc{f.status.x + f.ring, f.status.y + f.ring, f.status.w - 2 * f.ring, f.status.h - 2 * f.ring};  // canonical
        card(f.status, P.windowCard);
        Ui::Scope clip(ui_, b);
        if (f.statusSplit > 0 && sideBar())
            fill(ui_, M(kb(bc.x + kBarMargin, std::round(f.statusSplit) - 0.5f, bc.w - 2 * kBarMargin, 1)), 0.5f, barDivider(P));
        else if (f.statusSplit > 0)
            fill(ui_, M(kb(bc.x + kIconInset + 2, f.statusSplit - 0.5f, bc.w - 2 * kIconInset - 4, 1)), 0.5f, P.outlineVariant);
        Layer cellLayer = zoom;
        const Rgba cardGround = P.windowCard;
        for (const Frame::StatusCell &sc : f.statusCells) {
            const kit::Box cb = M(kb(sc.x, sc.y, sc.w, sc.h));
            const bool open = sc.status ? sc.status->key == model_.statusOpen : sc.key == "square" && model_.quickOpen;
            const Rgba ground = open ? (sc.key == "square" ? P.secondaryContainer : tint(cardGround, alpha(P.primary, P.dark ? 0.30f : 0.22f))) : cardGround;
            if (open) fill(ui_, cb, radiusSm, ground);
            stateLayer(ui_, sc.key, cb, radiusSm, P.colorOnSurface, cellLayer);
            const float cx = cb.cx(), cy = cb.cy();
            if (!sc.status && sc.key == "square" && thin()) {
                // The top bar's settings gear, turning as the quick panel opens.
                if (!gearAnim_) gearObserver_ = std::make_unique<ColorObserver>(), gearAnim_ = gearAnimation(*gearObserver_);
                const float prog = ui_.ease("prog:square_gear", model_.quickOpen ? 1.f : 0.f, "emphasized");
                if (gearAnim_) {
                    gearObserver_->setColor(sk(fade(model_.quickOpen ? P.colorOnSecondaryContainer : P.colorOnSurface, sc.opacity)).toSkColor());
                    gearAnim_->seek(std::clamp(prog, 0.f, 1.f));
                    const SkRect dst = SkRect::MakeXYWH(cx - 10, cy - 10, 20, 20);
                    gearAnim_->render(c, &dst);
                    continue;
                }
            }
            if (!sc.status) {
                glyph(ui_, sc.glyph, cx, cy, 20, fade(sc.key == "square" && model_.quickOpen ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant, sc.opacity));
                continue;
            }
            const BarStatus &st = *sc.status;
            constexpr float glyphPx = 18;
            if (!st.glyphs.empty()) {
                // The pill across the row: its glyphs side by side, shrunk to fit; down the cell
                // when the cell stands (the bottom bar's).
                const float n = float(st.glyphs.size());
                const bool tall = cb.h > cb.w;
                const float across = tall ? cb.h : cb.w, thick = tall ? cb.w : cb.h;
                const float ph = std::min(thick - 6, 24.f);
                const float g = std::max(6.f, std::min(16.f, (across - 16 - (n - 1) * 3) / n)), pw = std::min(across - 4, 18 + n * g + (n - 1) * 3);
                fill(ui_, tall ? kb(cx - ph / 2, cy - pw / 2, ph, pw) : kb(cx - pw / 2, cy - ph / 2, pw, ph), ph / 2, fade(st.pill, sc.opacity));
                float gp = (tall ? cy : cx) - (n * g + (n - 1) * 3) / 2 + g / 2;
                if (tall) gp = cy + (n * g + (n - 1) * 3) / 2 - g / 2;  // right to left on the canvas: read left to right
                for (const std::string &name : st.glyphs) {
                    if (tall) glyph(ui_, name, cx, gp, g, fade(st.color, sc.opacity));
                    else glyph(ui_, name, gp, cy, g, fade(st.color, sc.opacity));
                    gp += tall ? -(g + 3) : g + 3;
                }
                continue;
            }
            if (!st.textLabel.empty()) {
                const float ph = std::min(cb.h - 6, 22.f);
                const float pw = std::min(cb.w - 4, std::max(24.f, textWidth(ui_, st.textLabel, {11.f, 600}) + 10.f));
                fill(ui_, kb(cx - pw / 2, cy - ph / 2, pw, ph), ph / 2, fade(st.pill, sc.opacity));
                label(ui_, st.textLabel, cb, {11.f, 600}, fade(st.color, sc.opacity), Align::Center);
                continue;
            }
            if (st.dots) {
                constexpr float size = 15, dot = size * 0.24f, gap = (size - 3 * dot) / 2;
                static const bool on[9] = {false, false, false, true, true, true, false, true, false};
                for (int k = 0; k < 9; ++k)
                    fill(ui_, kb(cx - size / 2 + float(k % 3) * (dot + gap), cy - size / 2 + float(k / 3) * (dot + gap), dot, dot), dot / 2,
                         alpha(st.color, st.color.a * st.faceOpacity * (on[k] ? 1.f : 0.3f) * sc.opacity));
            } else if (st.isTray) {
                sk_sp<SkImage> img = trayIconImage(st.trayIcon, st.trayThemePath, st.trayPixmap.get(), int(glyphPx * 2));
                if (img) {
                    c->save();
                    if (sc.opacity < 0.999f) {
                        SkPaint paint;
                        paint.setAlphaf(sc.opacity);
                        c->drawImageRect(img, SkRect::MakeXYWH(cx - glyphPx / 2, cy - glyphPx / 2, glyphPx, glyphPx),
                                         SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &paint);
                    } else {
                        c->drawImageRect(img, SkRect::MakeXYWH(cx - glyphPx / 2, cy - glyphPx / 2, glyphPx, glyphPx),
                                         SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
                    }
                    c->restore();
                } else {
                    glyph(ui_, "apps", cx, cy, glyphPx, fade(st.color, sc.opacity));
                }
            } else {
                glyph(ui_, st.icon, cx, cy, glyphPx, fade(st.color, sc.opacity));
            }
            // Corner badges, on a disc of the block's own colour (cut out of the icon).
            auto corner = [&](const std::string &g, float x, float y, Rgba col) {
                if (g.empty()) return;
                fill(ui_, kb(x, y, 12, 12), 6, ground);
                glyph(ui_, g, x + 6, y + 6, 10, fade(col, sc.opacity));
            };
            const float bx = cx - glyphPx / 2;
            corner(st.badge, bx + glyphPx - 8, cy + 1, st.badgeColor);
            corner(st.badgeLeft, bx - 4, cy - 13, st.badgeLeftColor);
        }
    }
    if (f.status.h > 0.5f) outline(f.status);

    // The audio card (AudioCardFace.qml): the art under a scrim, the player's glyph, the artist.
    // A card on the bar too (the art's frame).
    if (edge() == 2 && f.media.h > 0.5f && f.mediaOpacity > 0.002f) {
        drawMediaWide(f);
    } else if (f.media.h > 0.5f && f.mediaOpacity > 0.002f) {
        const kit::Box b = inner(f.media);
        const SkRect lay = M(f.media).sk();
        c->saveLayerAlphaf(&lay, f.mediaOpacity);
        {
            Ui::Scope clip(ui_, b);
            const float side = sideBar() ? f.media.w : f.full;  // the face at its full size, revealed as the island grows
            const kit::Box face = M(kb(f.media.x + f.ring, f.media.y + f.ring, side, side));
            const SkRRect rr = SkRRect::MakeRectXY(face.sk(), partR, partR);
            cardAlways(f.media, P.surfaceContainerHigh);
            const bool hovered = ui_.hovered("media");
            auto art = art_.find(model_.media.artUrl);
            if (art != art_.end() && art->second) {
                c->save();
                c->clipRRect(rr, true);
                // PreserveAspectCrop.
                const float iw = float(art->second->width()), ih = float(art->second->height()), k = std::max(side / iw, side / ih);
                const float dw = iw * k, dh = ih * k;
                c->drawImageRect(art->second, SkRect::MakeXYWH(face.x + (side - dw) / 2, face.y + (side - dh) / 2, dw, dh), kSampling);
                const float scrim = hovered ? 0.30f : 0.45f;
                fill(ui_, face, partR, P.dark ? Rgba{0, 0, 0, scrim} : Rgba{1, 1, 1, scrim});
                c->restore();
            } else {
                glyph(ui_, "album", face.cx(), face.cy(), std::round(side * 0.55f), fade(P.colorOnSurfaceVariant, 0.18f));
            }
            const float qs = std::max(12.f, std::round(side * 0.26f)), qx = std::round(face.x + side / 4), qy = std::round(face.y + side / 4);
            if (!model_.media.appId.empty() && icon(iconKeyFor(model_.media.appId))) drawIcon(iconKeyFor(model_.media.appId), qx, qy, qs);
            else glyph(ui_, "music_note", qx, qy, qs, P.colorOnSurface);
            const std::string text = !model_.media.artist.empty() ? model_.media.artist : model_.media.title;
            if (!text.empty()) {
                const Font lf{8, 400};
                const float lw = side - 6, lh = lineHeight(ui_, lf) * 0.85f;
                const auto ls = text.find(' ') != std::string::npos ? wrap(ui_, text, lf, lw, 3) : std::vector<std::string>{elided(ui_, text, lf, lw)};
                const float boxY = std::round(face.y + side / 2) - 1, boxH = std::round(side / 2);
                float y = boxY + (boxH - float(ls.size()) * lh) / 2;
                for (const std::string &l : ls) {
                    label(ui_, l, {face.x + 3, y, lw, lh}, lf, P.colorOnSurface, Align::Center);
                    y += lh;
                }
            }
            stateLayer(ui_, "media", face, partR, P.colorOnSurface, zoom);
        }
        c->restore();
        outline(f.media);
    }

    // The side bar's rule between the islands above and the dock.
    if (f.barRule > 0) {
        const float x = colX() + f.slide, w = cw_ - colX();
        fill(ui_, M(kb(x + kBarMargin, std::round(f.barRule) - 0.5f, w - 2 * kBarMargin, 1)), 0.5f, barDivider(P));
    }

    // The start tile (QuickPreviewTile.qml): the first four quick apps in a 2x2.
    {
        const kit::Box b = inner(f.start);
        card(f.start, P.windowCard);
        const kit::Box tile = sideBar() ? b : kit::Box{b.x + 1, b.y + 1, b.w - 2, b.h - 2};
        const float tr = std::min(partR, tile.h / 3);
        fill(ui_, tile, tr, P.secondaryContainer);
        Layer l = zoom;
        stateLayer(ui_, "start", tile, tr, P.colorOnSecondaryContainer, l);
        // The top bar's glyph: the dots turning into a close as the panel opens, following the
        // finger while a gesture holds it and easing on from there when it lets go.
        if (!appsCloseAnim_) appsCloseObserver_ = std::make_unique<ColorObserver>(), appsCloseAnim_ = appsCloseAnimation(*appsCloseObserver_);
        const bool held = model_.startProgress >= 0.f;
        const float target = held ? model_.startProgress : (model_.startOpen ? 1.f : 0.f);
        float prog = target;
        if (held) ui_.snap("prog:start_apps_close", target);
        else prog = ui_.ease("prog:start_apps_close", target, "emphasized");
        if (appsCloseAnim_) {
            appsCloseObserver_->setColor(sk(P.colorOnSecondaryContainer).toSkColor());
            appsCloseAnim_->seek(std::clamp(prog, 0.f, 1.f));
            const float size = std::min(20.f, std::round(tile.w * 0.6f));
            const SkRect dst = SkRect::MakeXYWH(tile.cx() - size / 2, tile.cy() - size / 2, size, size);
            appsCloseAnim_->render(c, &dst);
        } else {
            glyph(ui_, prog > 0.5f ? "close" : "apps", tile.cx(), tile.cy(), 20, P.colorOnSecondaryContainer);
        }
        outline(f.start);
    }
}

void SideBar::drawDock(const Frame &f) {
    using namespace kit;
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const float R = model_.windowRadius, bw = dockW(), iconSize = bw - 2 * dockGutter(), glyphSize = dockGlyph(iconSize);
    const float cellR = ui_.shapeRadius(iconSize), raised = f.raised, p = f.progress;
    const bool raisedGlass = theme_.glass, bar = model_.bar;
    // The box's tint: the dock's at rest (its opacity over the glass), the popout sheet raised; the
    // window body when opaque; on the bar nothing at rest (the bar is its ground). A two-window
    // workspace's well; the active workspace's well.
    const Rgba raisedFill = raisedGlass ? alpha(theme_.windowShelf(), theme_.sheetOpacity >= 0 ? theme_.sheetOpacity : 0.6f) : P.windowBody;
    const Rgba restFill = bar ? alpha(raisedFill, 0.f) : restGlass() ? alpha(theme_.windowShelf(), theme_.dockOpacity) : P.windowBody;
    const Rgba boxFill = mix(restFill, raisedFill, raised);
    const Rgba baseGround = bar ? mix(barStripFill(theme_, P), raisedFill, raised) : boxFill;
    const Rgba wellColor = alpha(P.colorOnSecondaryContainer, 0.09f);
    const Rgba activeWell = P.primaryContainer;
    const kit::Box cbox{f.box.x, f.box.y, f.box.w, f.box.h};  // canonical
    if (cbox.h < 1) return;
    const kit::Box box = M(cbox);  // on the canvas
    const float boxR = std::min(R, cbox.h / 2);
    const SkRRect boxRR = SkRRect::MakeRectXY(box.sk(), boxR, boxR);
    const bool shown = menuOpen_ || p > 0;

    c->save();
    c->clipRRect(boxRR, true);
    {
        Ui::Scope clipBox(ui_, box, 0, 0, false);
        // The tint, inset on glass so the rim shows clear of it.
        const float ti = lerp(restGlass() && !bar ? kRing : 0.f, raisedGlass ? 1.f : 0.f, raised);
        fill(ui_, box.inset(ti), std::max(0.f, boxR - ti), boxFill);
        // The open menu's header and body: opaque, the title-bar tone over the header; on glass
        // the header is the sheet alone and the body under it opaque. The header runs across the
        // panel's top (over the pane, at the bottom).
        const float headerH = kGutter + iconSize + kLauncherGap / 2, launcherFade = clamp01(p * 1.5f);
        if (shown && launcherFade > 0.002f) {
            const kit::Box hdr = edge() == 2 ? kit::Box{box.x, box.y, box.w, headerH} : M(kb(cbox.x, cbox.y, cbox.w, headerH));
            if (!raisedGlass) {
                c->save();
                c->clipRect(hdr.sk());
                fill(ui_, box, R, fade(P.windowBar, launcherFade));
                c->restore();
                if (!P.dark) fill(ui_, kb(hdr.x, hdr.bottom() - 1, hdr.w, 1), 0, fade(P.outlineVariant, launcherFade));
            } else {
                const float ep = 1;
                const kit::Box body{box.x + ep, hdr.bottom(), box.w - 2 * ep, std::max(0.f, box.bottom() - hdr.bottom() - ep)};
                SkRRect rr;
                const float br = std::max(0.f, R - ep);
                const SkVector radii[4] = {{0, 0}, {0, 0}, {br, br}, {br, br}};
                rr.setRectRadii(body.sk(), radii);
                SkPaint pt;
                pt.setAntiAlias(true);
                pt.setColor4f(sk(fade(P.windowBody, launcherFade)));
                c->drawRRect(rr, pt);
            }
        }

        // The dock's own column, held to the box's top-right corner (canonical: on the edge's side).
        const float colLeft = cbox.x + cbox.w - bw, cellX = colLeft + dockGutter();
        // The column's contents: mapped, reflected first along the bottom bar (dockU).
        auto D = [&](const kit::Box &b) { return M(kb(b.x, dockU(f, b.y, b.h), b.w, b.h)); };
        auto DP = [&](float x, float y) { return MP(x, dockU(f, y)); };
        auto selection = [&](const std::string &key, const kit::Box &b, bool on) {
            const float o = ui_.ease("sel:" + key, on ? 1.f : 0.f, "fade");
            if (o > 0.002f) fill(ui_, b, cellR, fade(alpha(P.primary, 0.3f), o));
        };
        auto isTarget = [&](const std::string &kind, const std::string &id) { return menuOpen_ && dock_.kind() == kind && dock_.id() == id; };
        Layer iconLayer;
        iconLayer.zoomHover = true;
        iconLayer.flags = kClick | kRightClick;
        const float shadowA = theme_.dark ? 0.55f : 0.32f;
        // A dock icon pushed into view. `p` is its presence (0 out, 1 in). It is displaced by
        // (1 - p) of its own size along `dirY` (along the column: -1 from above, +1 from below) or
        // `dirX` (across it: -1 from the left), canonically, so arriving it slides in from that
        // side and leaving it slides out toward the side it is going. Cut by the box, a sheen
        // crossing it once. `cib`: its box, canonical.
        auto dockIcon = [&](const std::string &key, const std::string &iconKey, const kit::Box &cib, float size, float p, bool leaving, float dirY, float dirX = 0) {
            p = clamp01(p);
            AppIcons::Fx fx;
            fx.opacity = leaving ? p * p * (3 - 2 * p) : std::min(1.f, p * 1.25f);
            fx.shadow = shadowA * p;
            fx.sheen = icon_fx::sheen(ui_.easeLinear("sh:" + key, 1.f, 900));
            const float d = (1 - p) * iconSize;
            const SkPoint at = DP(cib.cx() + dirX * d, cib.cy() + dirY * d);
            drawIcon(iconKey, at.x(), at.y(), size * (0.92f + 0.08f * p), fx);
        };
        // The pins: each slot top-aligned, cut by its own height as it eases.
        for (const Frame::Pin &pin : f.pins) {
            if (pin.h < 0.5f) continue;
            Ui::Scope slot(ui_, D(kb(colLeft, pin.y, bw, pin.h)));
            const kit::Box cib{cellX, pin.y, iconSize, iconSize};
            const kit::Box ib = D(cib);
            std::string kind, id;
            menuKeyOf("pin:" + pin.id, kind, id);
            selection("pin:" + pin.id, ib.scaled(pin.scale), isTarget(kind, id));
            stateLayer(ui_, "pin:" + pin.id, ib, cellR, P.colorOnSurface, iconLayer);
            dockIcon("pin:" + pin.id, pin.id, cib, glyphSize, pin.opacity, !contains(model_.pins, pin.id), +1);
        }
        if (f.sepH > 0.5f) {
            Ui::Scope sep(ui_, D(kb(colLeft, f.sepY, bw, f.sepH)));
            const float len = sideBar() ? bw - 2 * kBarMargin : glyphSize - 4;
            fill(ui_, D(kb(colLeft + (bw - len) / 2, f.sepY + groupGap(), len, sepLine())), sepLine() / 2, sideBar() ? barDivider(P) : P.outlineVariant);
        }

        // The icon area: scrolls past its height, the edges fading rather than cutting.
        if (f.viewH > 0.5f) {
            const kit::Box viewBox = D(kb(colLeft, f.viewTop, bw, f.viewH));
            const SkRect view = viewBox.sk();
            const float top = f.viewTop + kIconInset - scroll_;
            const bool above = scroll_ > 0.5f, below = scroll_ + f.viewH < f.contentH + 2 * kIconInset - 0.5f;
            const bool layered = above || below;
            if (layered) c->saveLayer(&view, nullptr);
            {
                Ui::Scope area(ui_, viewBox);
                // The active workspace's well, sliding between workspaces.
                if (f.wellH > 0.5f) fill(ui_, D(kb(cellX, top + f.wellY, iconSize, f.wellH)), cellR, activeWell);
                for (const Frame::RowAt &ra : f.rows) {
                    const Row &row = *ra.row;
                    const bool active = ra.active;
                    // A workspace holding two windows sits in a well of its own.
                    // A numbered one always does, its number in the strip at its top.
                    const bool welled = row.live > 1 || row.fixed;
                    if (welled && !active && ra.cellsH > 0.5f) fill(ui_, D(kb(cellX, top + ra.cellsY, iconSize, ra.cellsH)), cellR, wellColor);
                    const Rgba ground = active ? activeWell : welled ? tint(baseGround, wellColor) : baseGround;
                    if (row.fixed && ra.labelH > 0.5f) {
                        const kit::Box lb = D(kb(cellX, top + ra.cellsY, iconSize, ra.labelH));
                        Ui::Scope strip(ui_, lb);
                        const Rgba on = active ? P.colorOnPrimaryContainer : P.colorOnSurfaceVariant;
                        if (row.fixed == stillwater::util::kGameWorkspace)  // the game workspace: a gamepad
                            glyph(ui_, "sports_esports", lb.cx(), lb.cy(), std::min(lb.h, kFixedFont + 4.f), on, 1, 600);
                        else
                            label(ui_, std::to_string(row.fixed), lb, Font{kFixedFont, 700}, on, Align::Center);
                    }
                    if (ra.homeY >= 0) {
                        // Home: a tonal tile carrying the filled glyph, as an app icon of its own.
                        const kit::Box ib = D(kb(cellX, top + ra.homeY, iconSize, iconSize));
                        selection("home", ib, isTarget("home", "0"));
                        stateLayer(ui_, "home", ib, cellR, P.colorOnSurface, iconLayer);
                        const kit::Box tile{ib.cx() - glyphSize / 2, ib.cy() - glyphSize / 2, glyphSize, glyphSize};
                        fill(ui_, tile, ui_.shapeRadius(glyphSize), P.secondaryContainer);
                        glyph(ui_, "home", tile.cx(), tile.cy(), std::round(glyphSize * 0.62f), P.colorOnSecondaryContainer, 1, 500);
                    }
                    for (const Frame::CellAt &ca : ra.cells) {
                        if (ca.h < 0.25f) continue;
                        const Cell &cell = *ca.cell;
                        const std::string key = "win:" + std::to_string(cell.id);
                        // The icon box, centred in its slot and cut by the slot's edge; the icon arrives
                        // and leaves with the slot (spawn, destroy), drifts to or from the tray, or
                        // glides from or to its pin.
                        Ui::Scope slot(ui_, D(kb(colLeft, top + ca.y, bw, ca.h)));
                        const kit::Box cib{cellX, top + ca.y + (ca.h - iconSize) / 2, iconSize, iconSize};
                        const kit::Box ib = D(cib);
                        const float o = cell.moved ? 1.f : ca.presence;  // the dot's
                        selection(key, ib, isTarget("window", std::to_string(cell.id)));
                        if (!cell.leaving) stateLayer(ui_, key, ib, cellR, P.colorOnSurface, iconLayer);
                        // Along the column: a window from the tray comes from below and goes back to it
                        // below; one from a pinned app comes from above (the pin moves down into the
                        // row) and goes back up; any other opens from and closes toward below.
                        const std::string appKey = iconKeyFor(cell.appId);
                        const bool pinnedApp = contains(model_.dockPins, appKey) && !contains(model_.pins, appKey);
                        // Minimized (leaving to the tray): the carried glyph lands on the tile, so it does not slide.
                        const float dirY = cell.moved && cell.leaving ? 0.f : !cell.moved && pinnedApp ? -1.f : +1.f;
                        dockIcon(key, appKey, cib, glyphSize, ca.presence, cell.leaving, dirY);
                        // The dot in the cell's bottom-left corner: the focused window stretches it into
                        // a pill (the left end stays put), cut out of the ground by a 2 px ring.
                        const std::string dk = std::to_string(cell.id);
                        const float dw = ui_.ease("dot:w:" + dk, cell.focused ? 14.f : 6.f, "standard", true);
                        const float dh = ui_.ease("dot:h:" + dk, cell.focused ? 5.f : 6.f, "standard", true);
                        const float fo = ui_.ease("dot:f:" + dk, cell.focused ? 1.f : 0.f, "fade");
                        const Rgba base = active ? alpha(P.colorOnPrimaryContainer, 0.6f) : P.outline;
                        const Rgba focus = active ? P.colorOnPrimaryContainer : P.primary;
                        const float dx = ib.x + 4, dy = ib.bottom() - 4 - dh;
                        fill(ui_, kb(dx - 2, dy - 2, dw + 4, dh + 4), (dh + 4) / 2, fade(ground, o));
                        fill(ui_, kb(dx, dy, dw, dh), dh / 2, fade(mix(base, focus, fo), o));
                        // Not responding: the red badge on the icon's top-right corner, sized to it.
                        const float hb = ui_.ease("hung:" + dk, cell.hung && !cell.leaving ? 1.f : 0.f, "fade");
                        const float br = std::clamp(glyphSize * 0.32f, 5.f, 8.f);
                        notRespondingBadge(ui_, ib.cx() + glyphSize / 2 - 1, ib.cy() - glyphSize / 2 + 1, br, ground, hb * ca.presence);
                    }
                }
            }
            if (layered) {
                // Fade the edges where there is more to scroll (canonical bands, mapped: the
                // gradient's ends go where its edges do).
                SkPaint fp;
                fp.setBlendMode(SkBlendMode::kDstIn);
                auto band = [&](float y0, float y1, bool down) {
                    const SkPoint pts[2] = {DP(colLeft, y0), DP(colLeft, y1)};
                    const SkColor4f cols[2] = {{0, 0, 0, down ? 0.f : 1.f}, {0, 0, 0, down ? 1.f : 0.f}};
                    const float pos[2] = {0, 1};
                    fp.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, pos, SkTileMode::kClamp), {})));
                    c->drawRect(D(kb(colLeft, std::min(y0, y1), bw, std::fabs(y1 - y0))).sk(), fp);
                };
                if (above) band(f.viewTop, f.viewTop + kFadeEdge, true);
                if (below) band(f.viewTop + f.viewH - kFadeEdge, f.viewTop + f.viewH, false);
                c->restore();
            }
            // The active workspace scrolled out of view: a chip on that edge points to it (only
            // while there is more than fits to scroll through, and the row has icons: an emptied
            // workspace's row collapsing, its last window minimized, is not out of view).
            for (const Frame::RowAt &ra : f.rows) {
                if (!ra.active || f.viewH <= iconSize || !layered || ra.cellsH < iconSize * 0.5f) continue;
                const float ry = top + ra.cellsY;
                const bool down = ry > f.viewTop + f.viewH - 12, up = ry + ra.cellsH < f.viewTop + 12;
                if (!down && !up) continue;
                const SkPoint cc = DP(colLeft + bw / 2, down ? f.viewTop + f.viewH - 12 : f.viewTop + 12);
                const kit::Box chip{cc.x() - 16, cc.y() - 8, 32, 16};
                rect(ui_, chip, 8, P.primaryContainer, 1, alpha(P.primary, 0.6f));
                stateLayer(ui_, "nudge", chip, 8, P.colorOnPrimaryContainer, Layer{true});
                // Along the bottom bar the dock reads left to right (mirrored, dockU).
                const char *arrow = edge() == 2 ? (down ? "keyboard_arrow_right" : "keyboard_arrow_left") : (down ? "keyboard_arrow_down" : "keyboard_arrow_up");
                glyph(ui_, arrow, chip.cx(), chip.cy(), 16, P.colorOnPrimaryContainer);
            }
        }

        // The minimized tray: a line, then the tiles (each hidden until its box has landed on it).
        if (f.trayExtent > 0.5f) {
            Ui::Scope tray(ui_, D(kb(colLeft, f.trayTop, bw, f.trayExtent)));
            const float len = sideBar() ? bw - 2 * kBarMargin : glyphSize - 4;
            fill(ui_, D(kb(colLeft + (bw - len) / 2, f.trayTop + groupGap() - kIconInset, len, sepLine())), sepLine() / 2, sideBar() ? barDivider(P) : P.outlineVariant);
            const float listTop = f.trayTop + (groupGap() - kIconInset) + sepLine() + groupGap();
            Ui::Scope list(ui_, D(kb(cellX, listTop, iconSize, f.trayListH)));
            const Rgba tileFill = P.surfaceContainerHighest;
            const uint64_t t = host_.timeMs();
            for (const Frame::TileAt &ta : f.tiles) {
                const TrayTile &tt = *ta.tile;
                // Without the core's word (a minimize that never ran), shown anyway.
                if (!tt.landed && t > tt.since + 1500) {
                    const_cast<TrayTile &>(tt).landed = true;
                    ui_.snap("tile:p:" + std::to_string(tt.id), 0.f);
                    ui_.snap("sh:min:" + std::to_string(tt.id), 0.f);
                }
                if (!tt.landed) {
                    ui_.wake();
                    continue;
                }
                const kit::Box cib{cellX, listTop + ta.y - trayScroll_, iconSize, iconSize};
                const kit::Box ib = D(cib);
                const std::string key = "min:" + std::to_string(tt.id);
                // Landed: the tile fades in, its icon pushed into view.
                const float tp = ui_.ease("tile:p:" + std::to_string(tt.id), 1.f, "standard", true);
                fill(ui_, ib, cellR, fade(tileFill, std::min(1.f, tp * 1.4f)));
                selection(key, ib, isTarget("window", std::to_string(tt.id)));
                stateLayer(ui_, key, ib, cellR, P.colorOnSurface, iconLayer);
                // In place: the carried glyph lands on it. Held while it is on its way (no word in
                // 4 s: shown), then there at once, the carried one's picture to the pixel.
                if (tt.iconHeld && t > tt.heldAt + 4000) const_cast<TrayTile &>(tt).iconHeld = false;
                if (tt.iconHeld) ui_.wake();
                else dockIcon(key, iconKeyFor(tt.appId), cib, glyphSize, tt.carried ? 1.f : tp, false, 0);
                // Minimized: a hollow ring where a running window's dot sits.
                const float dx = ib.x + 4, dy = ib.bottom() - 4 - 7;
                fill(ui_, kb(dx - 2, dy - 2, 11, 11), 5.5f, tileFill);
                fill(ui_, kb(dx, dy, 7, 7), 3.5f, P.outline);
                fill(ui_, kb(dx + 1.5f, dy + 1.5f, 4, 4), 2, tileFill);
            }
        }
        if (shown) {
            if (edge() == 2) drawMenuBottom(f);
            else drawMenu(f);
        }
    }
    c->restore();
    // Opaque: the outline over everything (on the bar only while raised).
    const float rimAlpha = (restGlass() || bar ? 0.f : 1 - raised) + (raisedGlass ? 0.f : raised);
    if (rimAlpha > 0.004f) stroke(ui_, kb(box.x + 0.5f, box.y + 0.5f, box.w - 1, box.h - 1), boxR - 0.5f, 1, fade(P.outlineVariant, rimAlpha));
}

// The bottom bar's media card, on the canvas's own terms: the art (no scrim: nothing over it), the
// artist over the album, and a thin row of controls (previous, the top bar's play/pause morph,
// next). The card opens the media popout; the controls act on the player.
void SideBar::drawMediaWide(const Frame &f) {
    using namespace kit;
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const bool bare = bareMedia();
    const float R = model_.windowRadius, partR = std::max(0.f, R - f.ring);
    const kit::Box card = bare ? M(f.media) : M(kb(f.media.x + f.ring, f.media.y + f.ring, f.media.w - 2 * f.ring, f.media.h - 2 * f.ring));
    const SkRect lay = M(f.media).sk();
    c->saveLayerAlphaf(&lay, f.mediaOpacity);
    {
        Ui::Scope clip(ui_, card);
        if (!bare) fill(ui_, card, std::min(partR, card.h / 2), P.surfaceContainerHigh);
        const kit::Box content = bare ? card.inset(2.f) : card;
        Layer zoom;
        zoom.zoomHover = true;
        // The art, square, at the card's left.
        const float side = content.h;
        const kit::Box face{content.x, content.y, side, side};
        const float ar = std::min(bare ? R : partR, side / 2);
        auto art = art_.find(model_.media.artUrl);
        if (art != art_.end() && art->second) {
            c->save();
            c->clipRRect(SkRRect::MakeRectXY(face.sk(), ar, ar), true);
            const float iw = float(art->second->width()), ih = float(art->second->height()), k = std::max(side / iw, side / ih);
            const float dw = iw * k, dh = ih * k;
            c->drawImageRect(art->second, SkRect::MakeXYWH(face.x + (side - dw) / 2, face.y + (side - dh) / 2, dw, dh), kSampling);
            c->restore();
        } else if (!model_.media.appId.empty() && icon(iconKeyFor(model_.media.appId))) {
            drawIcon(iconKeyFor(model_.media.appId), face.cx(), face.cy(), std::round(side * 0.6f));
        } else {
            glyph(ui_, "music_note", face.cx(), face.cy(), std::round(side * 0.5f), P.colorOnSurfaceVariant);
        }
        // The controls: thin, at the right.
        constexpr float cell = 24, glyphPx = 18;
        const float cy = content.cy(), cx0 = content.right() - (bare ? 0.f : 4.f) - 3 * cell;
        const char *keys[3] = {"previous", "play", "next"};
        for (int i = 0; i < 3; ++i) {
            const kit::Box b{cx0 + float(i) * cell, cy - cell / 2, cell, cell};
            stateLayer(ui_, keys[i], b, cell / 2, P.colorOnSurface, zoom);
            if (i == 1) {
                const float prog = ui_.ease("prog:side_play_pause", model_.media.playing ? 1.f : 0.f, "emphasized");
                drawMorph(ui_, Morph::PlayPauseLoading, {b.cx() - glyphPx / 2, b.cy() - glyphPx / 2, glyphPx, glyphPx}, prog, P.colorOnSurface);
            } else {
                glyph(ui_, i == 0 ? "skip_previous" : "skip_next", b.cx(), b.cy(), glyphPx, P.colorOnSurfaceVariant);
            }
        }
        // The artist over the album (the title stands in for a missing one).
        const float tx = face.right() + 8, tw = std::max(0.f, cx0 - 4 - tx);
        const std::string l1 = !model_.media.artist.empty() ? model_.media.artist : model_.media.title;
        const std::string l2 = !model_.media.album.empty() ? model_.media.album : (!model_.media.artist.empty() ? model_.media.title : std::string());
        const Font f1{11, 600}, f2{10, 400};
        const float h1 = lineHeight(ui_, f1), h2 = l2.empty() ? 0.f : lineHeight(ui_, f2), top = cy - (h1 + h2) / 2;
        if (tw > 8) {
            label(ui_, elided(ui_, l1, f1, tw), {tx, top, tw, h1}, f1, P.colorOnSurface, Align::Left);
            if (!l2.empty()) label(ui_, elided(ui_, l2, f2, tw), {tx, top + h1, tw, h2}, f2, P.colorOnSurfaceVariant, Align::Left);
        }
        // The card itself (the art and the text) opens the media popout.
        stateLayer(ui_, "media", {content.x, content.y, std::max(0.f, cx0 - content.x), content.h}, ar, P.colorOnSurface, zoom);
    }
    c->restore();
}

// The centre (canonical, along the column) of the icon the menu is for: a pin, home, a window's
// cell or tray tile.
float SideBar::menuOrigin(const Frame &f) const {
    const float iconSize = dockW() - 2 * dockGutter();
    float origin = -1;
    const float top = f.viewTop + kIconInset - scroll_;
    if (dock_.kind() == "home") {
        for (const Frame::RowAt &ra : f.rows)
            if (ra.homeY >= 0) origin = top + ra.homeY + iconSize / 2;
    } else if (dock_.kind() == "pin") {
        for (const Frame::Pin &pin : f.pins) {
            std::string kind, id;
            menuKeyOf("pin:" + pin.id, kind, id);
            if (id == dock_.id()) origin = pin.y + iconSize / 2;
        }
    } else {
        for (const Frame::RowAt &ra : f.rows)
            for (const Frame::CellAt &ca : ra.cells)
                if (std::to_string(ca.cell->id) == dock_.id()) origin = top + ca.y + ca.h / 2;
        const float listTop = f.trayTop + (groupGap() - kIconInset) + sepLine() + groupGap();
        for (const Frame::TileAt &ta : f.tiles)
            if (std::to_string(ta.tile->id) == dock_.id()) origin = listTop + ta.y - trayScroll_ + iconSize / 2;
    }
    return origin;
}

// The menu pane at its final place, revealed by the growing box; the header over it; a close
// button over the dock's column (FloatingDock's menuHeader, dockMenuLoader). Laid out on the
// right edge's terms and mapped (the left edge's is its mirror).
void SideBar::drawMenu(const Frame &f) {
    using namespace kit;
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const float p = f.progress, bw = dockW(), iconSize = bw - 2 * dockGutter(), glyphSize = dockGlyph(iconSize);
    const float headerH = kGutter + iconSize + kLauncherGap / 2;
    if (dock_.empty()) return;
    const DockMenu::Info d = dock_.info(menuCfg_);
    const uint64_t now = host_.timeMs();
    const float level = menuOpen_ || landed_ ? 1.f : ramp(p, 0.3f, 0.8f);
    const float headerO = landed_ ? 1.f : ramp(p, 0.3f, 0.8f);
    const kit::Box cpane{panel_.x, panel_.y + headerH, kMenuW, panel_.h - headerH};  // canonical
    const kit::Box pane = M(cpane);

    // The header: the app on the pane's side (with the box's top), the close button over the column.
    if (headerO > 0.002f) {
        const SkRect hr = M(kb(f.box.x, f.box.y, f.box.w, headerH)).sk();
        c->saveLayerAlphaf(&hr, headerO);
        dock_.drawHeader(ui_, d, M(kb(panel_.x, f.box.y, kMenuW + 8, headerH)), d.home ? nullptr : icon(d.iconKey), theme_.glass);
        const kit::Box close = M(kb(f.box.x + f.box.w - bw / 2 - glyphSize / 2, f.box.y + (headerH - glyphSize) / 2, glyphSize, glyphSize));
        const float cr = ui_.shapeRadius(glyphSize);
        fill(ui_, close, cr, P.secondaryContainer);
        stateLayer(ui_, "dmclose", close, cr, P.colorOnSurface, Layer{true});
        glyph(ui_, "close", close.cx(), close.cy(), std::round(glyphSize * 0.58f), P.colorOnSecondaryContainer);
        c->restore();
    }

    // The menu: it fades in and grows out of the icon it is for (from the column's side), with the
    // panel's progress on open and close, on its own clock when switched to.
    float originY = menuOrigin(f);
    if (originY < 0) originY = cpane.cy();
    originY = std::clamp(originY, cpane.y, cpane.bottom());
    const float growO = growOpacity_.at(now), growS = growScale_.at(now);
    if (growScale_.moving(now) || growOpacity_.moving(now)) ui_.wake();
    const float o = growO * level;
    if (o > 0.002f) {
        const float s = growS * (0.92f + 0.08f * (1 - std::pow(1 - level, 2.f)));
        const SkRect pr = pane.sk();
        const SkPoint at = MP(cpane.right(), originY);
        c->saveLayerAlphaf(&pr, o);
        c->save();
        c->translate(at.x(), at.y());
        c->scale(s, s);
        c->translate(-at.x(), -at.y());
        {
            Ui::Scope clipPane(ui_, pane);
            dock_.drawPane(ui_, d, menuCfg_, pane);
        }
        c->restore();
        c->restore();
    }
    // Between the pane and the dock's column.
    const float so = 0.6f * ramp(p, 0.5f, 0.9f);
    if (so > 0.002f) fill(ui_, M(kb(cpane.right(), cpane.y + 16, 1, std::max(0.f, cpane.h - 32))), 0, fade(P.outlineVariant, so));
}

// The bottom bar's menu, on the canvas's own terms: the panel grown up out of the dock, the header
// across its top (the app on the left, the close button on the right), the pane under it, the
// dock's own row along the bottom.
void SideBar::drawMenuBottom(const Frame &f) {
    using namespace kit;
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const float p = f.progress, bw = dockW(), iconSize = bw - 2 * dockGutter(), glyphSize = dockGlyph(iconSize);
    const float headerH = kGutter + iconSize + kLauncherGap / 2;
    if (dock_.empty()) return;
    const DockMenu::Info d = dock_.info(menuCfg_);
    const uint64_t now = host_.timeMs();
    const float level = menuOpen_ || landed_ ? 1.f : ramp(p, 0.3f, 0.8f);
    const float headerO = landed_ ? 1.f : ramp(p, 0.3f, 0.8f);
    const kit::Box box = M(f.box), panel = M(panel_);
    const kit::Box pane{panel.x, panel.y + headerH, panel.w, std::max(0.f, panel.h - headerH - dockW())};

    if (headerO > 0.002f) {
        const SkRect hr = SkRect::MakeXYWH(box.x, box.y, box.w, headerH);
        c->saveLayerAlphaf(&hr, headerO);
        const float cs = glyphSize, cx = panel.right() - 8 - cs;
        dock_.drawHeader(ui_, d, {panel.x, box.y, std::max(0.f, cx - panel.x - 4), headerH}, d.home ? nullptr : icon(d.iconKey), theme_.glass);
        const kit::Box close{cx, box.y + (headerH - cs) / 2, cs, cs};
        const float cr = ui_.shapeRadius(cs);
        fill(ui_, close, cr, P.secondaryContainer);
        stateLayer(ui_, "dmclose", close, cr, P.colorOnSurface, Layer{true});
        glyph(ui_, "close", close.cx(), close.cy(), std::round(cs * 0.58f), P.colorOnSecondaryContainer);
        c->restore();
    }

    // The menu grows up out of its icon.
    const float u = menuOrigin(f);
    const float ox = std::clamp(u < 0 ? pane.cx() : MP(0, dockU(f, u)).x(), pane.x, pane.right());
    const float growO = growOpacity_.at(now), growS = growScale_.at(now);
    if (growScale_.moving(now) || growOpacity_.moving(now)) ui_.wake();
    const float o = growO * level;
    if (o > 0.002f && pane.h > 1) {
        const float s = growS * (0.92f + 0.08f * (1 - std::pow(1 - level, 2.f)));
        const SkRect pr = pane.sk();
        c->saveLayerAlphaf(&pr, o);
        c->save();
        c->translate(ox, pane.bottom());
        c->scale(s, s);
        c->translate(-ox, -pane.bottom());
        {
            Ui::Scope clipPane(ui_, pane);
            dock_.drawPane(ui_, d, menuCfg_, pane);
        }
        c->restore();
        c->restore();
    }
    // Between the pane and the dock's row.
    const float so = 0.6f * ramp(p, 0.5f, 0.9f);
    if (so > 0.002f) fill(ui_, kb(pane.x + 16, pane.bottom(), std::max(0.f, pane.w - 32), 1), 0, fade(P.outlineVariant, so));
}

void SideBar::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas() || model_.width <= 0) return;
    SkCanvas *c = painting.canvas();
    const uint64_t now = host_.timeMs();
    icons_.frame(6);
    // The spring (DockSpring.qml): critically damped, at 0.6 of the hero curve's pace.
    if (spring_.running) {
        const auto &motion = theme_.motion();
        const auto hero = motion.find("hero");
        const float omega = hero != motion.end() && hero->second.omega > 0 ? hero->second.omega : std::sqrt(200.f);
        float left = std::min(float(now - spring_.last) / 1000.f, 0.05f) / 0.6f;
        spring_.last = now;
        float v = spring_.value, vel = spring_.velocity;
        while (left > 0) {
            const float h = std::min(left, 1.f / 240);
            const float acc = -omega * omega * (v - spring_.target) - 2 * omega * vel;
            vel += acc * h;
            v += vel * h;
            left -= h;
        }
        if (std::fabs(spring_.target - v) < 0.002f && std::fabs(vel) < 0.02f) {
            spring_.value = spring_.target, spring_.velocity = 0, spring_.running = false;
            if (spring_.value >= 1 && menuOpen_) landed_ = true;
            if (spring_.value <= 0 && !menuOpen_) dock_.setTarget("", "");
        } else {
            spring_.velocity = vel;
            spring_.value = std::clamp(v, 0.f, 1.f);
        }
    }
    const float s = float(t.width) / sw_;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    ui_.begin(c, gpu_, theme_, now, model_.windowRadius, sw_, sh_);
    Easer e{*this, true};
    const Frame f = frame(e);
    drawBarStrip(f);
    drawIslands(f);
    drawDock(f);
    ui_.end();
    c->restore();
    painting.done();
    hovered_ = ui_.over();
    // Cells seen once ease from here on; the ones that have eased out go.
    const bool hadLeaving = std::any_of(rows_.begin(), rows_.end(), [](const Row &r) { return r.leaving || std::any_of(r.cells.begin(), r.cells.end(), [](const Cell &c) { return c.leaving; }); });
    for (const Frame::RowAt &ra : f.rows)
        for (const Frame::CellAt &ca : ra.cells)
            if (ca.cell->leaving && (ca.presence <= 0.001f || now > ca.cell->since + 1500)) const_cast<Cell *>(ca.cell)->gone = true;
    for (Row &row : rows_) {
        for (Cell &cell : row.cells) {
            cell.shown = true;
        }
        std::erase_if(row.cells, [](const Cell &c) { return c.gone; });
    }
    std::erase_if(rows_, [](const Row &r) { return r.leaving && r.cells.empty(); });
    syncNode(f);
    applyMaterial();
    if (ui_.moving() || spring_.running || hadLeaving) damageAll();
}

}  // namespace stillwater::ui
