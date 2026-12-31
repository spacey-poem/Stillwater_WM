#include "shell_ui/bar/sidebar.hpp"
#include "util/time_format.hpp"
#include "util/workspace_assignments.hpp"

#include "ui/draw_util.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"
#include "shell_ui/bar/status_glyphs.hpp"
#include "shell_ui/bar/tray_icon.hpp"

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
constexpr float kWideFixedStrip = 18, kWideFixedFont = 12, kIslandFixedStrip = 16, kIslandFixedFont = 12;
// The bottom bar's minimized icons, to a running one's size and strength.
constexpr float kMinScale = 17.f / 22.f, kMinOpacity = 0.5f;
// The bottom bar's room over it (canonical: across the column) for the dock menu's header and pane.
constexpr float kBottomMenu = 480;
// The bottom bar's line of what plays: its length along it, at most and at least.
constexpr float kWideMedia = 300, kLeastMedia = 170;
// The thin bottom bar's clock (its time and day in one line): its length along the bar.
constexpr float kThinClock = 110;
// The side bar's measures (bar style on the left or right edge): its one margin (everything on it,
// islands, icons, dividers, dock, keeps to a column this far in from the bar's sides and the
// screen's ends), the room inside the clock island round its text, the room between sections, the
// room between the dock's groups and round its separators. Its status cells tile the column; its
// dividers take the islands' kDividerH.
constexpr float kBarMargin = 4, kBarTextPad = 4, kBarGap = 10, kBarGroupGap = 10;
// The islands (docs/modes.md): a status icon, the control menu's button, the bell, a shortcut, one to a row of this height; two
// to a row and lower on a screen too short for the dock (fold()). A cell of the dock is its icon and this much round it.
constexpr float kIslandRow = 30, kFoldedRow = 26, kIslandPad = 2, kIslandCellPad = 6, kIslandIcon = 32;
// The side bar's rows: two buttons across while each keeps kSideCell of width, else one; its clock's height.
constexpr float kSideRow = 26, kSideCell = 20, kSideClock = 44, kSideGap = 5;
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

SideBar::SideBar(const Host &host, Gpu &gpu, IconPath iconPath) : host_(host), gpu_(gpu), iconPath_(std::move(iconPath)), icons_(host, gpu, iconPath_) {}

SideBar::~SideBar() {
    if (keepTimer_) host_.timerCancel(keepTimer_);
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
    const float W = dockW();
    if (islands()) return std::max(0.f, (W - (islandIcon() + kIslandCellPad)) / 2);
    if (edge() != 2) return kBarMargin;  // the side bar: its cells the column's width, as its islands
    const float cell = model_.dockIcon > 0 ? std::clamp(model_.dockIcon + 10, 16.f, W - 2) : W - 8;
    return (W - cell) / 2;
}
// A dock icon's size in its cell: along the bottom bar Settings > Dock > Icon size, centred in the
// bar-thick cell (kept 2 px inside it); along the side bar the cell (the column's width) less 4 px;
// in the islands the size Settings gives (BarModel::dockIcon).
float SideBar::dockGlyph(float cell) const {
    if (edge() == 2 && model_.dockIcon > 0) return std::round(std::min(model_.dockIcon, cell - 2));
    if (model_.bar) return std::round(cell - (edge() != 2 ? 4 : 6));
    return std::round(cell - kIslandCellPad);
}
float SideBar::islandIcon() const { return model_.dockIcon > 0 ? model_.dockIcon : kIslandIcon; }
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
    f.left = side ? colX() + kBarMargin : colX() + inset;
    const float islandW = side ? sbW - 2 * kBarMargin : bw;
    const float islandH = side ? islandW : f.full + 2 * f.ring;
    const float endGap = side ? kBarMargin : kEdgeGap, sectionGap = side ? kBarGap : kIslandGap;

    // The clock, flush with the top: the thin bottom bar's in one line, as long as it needs.
    const bool thinBar = thin();
    const float clockLen = thinBar ? kThinClock : side ? kSideClock : islandH;  // the islands': square, as the start tile (an icon's shape)
    // The bottom bar ends in the bell, the clock before it.
    const float bellLen = thinBar ? std::max(32.f, islandW) + kIslandGap : 0;
    if (thinBar) f.bell = {f.left, endGap, islandW, bellLen - kIslandGap};
    f.face = {f.left, endGap + bellLen, islandW, clockLen};
    f.clock = f.face;
    // The bell under the clock (the islands: in its island).
    if (!thinBar) {
        f.clock.h += side ? kSideRow : kIslandRow;
        f.bell = {f.left, f.face.y + clockLen - f.ring, islandW, side ? kSideRow : kIslandRow + f.ring};
    }
    const float clockBottom = f.clock.y + f.clock.h;
    // What follows the status icons: the shortcuts, the button of them all, the bell, the control menu's.
    const size_t extras = model_.shortcuts.size() + 3;
    auto extra = [&](size_t i) {
        Frame::StatusCell c;
        const size_t n = model_.shortcuts.size();
        if (i < n) c.key = "sc:" + model_.shortcuts[i].id, c.glyph = model_.shortcuts[i].glyph;
        else if (i == n) c.key = "more", c.glyph = "more_horiz";
        else if (i == n + 1) c.key = "bell";
        else c.key = "square", c.glyph = "tune";
        return c;
    };

    float statusTop = 0, statusH = 0, shortH = 0;
    if (thinBar) {
        // The thin bottom bar: everything in one row along the bar, each cell the bar's breadth
        // across; a pill as long as its glyphs; a divider's gap between the icons and the shortcuts.
        statusTop = clockBottom + kIslandGap;
        const float ix = f.left + f.ring, w = f.full, cellLen = std::min(f.full, 28.f);
        // Canonical y runs right to left on the bottom bar: lay the cells out in reading order (the
        // pinned shortcuts, the button of them all, what stands beside the status group, the group)
        // and flip them across the block.
        struct Placed {
            Frame::StatusCell c;
            float at, len;
        };
        std::vector<Placed> row;
        float at = 2;
        auto put = [&](Frame::StatusCell c, float len) {
            row.push_back({std::move(c), at, len});
            at += len + kCellSpacing;
        };
        auto statusLen = [&](const BarStatus &st) {
            const auto words = [&](const std::string &t) { return t.empty() ? 0.f : std::ceil(gpu_.shapeText(t, SkFont(gpu_.ui(SkFontStyle::kSemiBold_Weight), 11)).advance); };
            if (!st.glyphs.empty()) {
                const float n = float(st.glyphs.size());
                return std::max(cellLen, 18 + n * 16 + (n - 1) * 3 + 8 + (st.textLabel.empty() ? 0.f : words(st.textLabel) + 4));
            }
            return std::max(cellLen + (st.label.empty() ? 0.f : words(st.label) + 2), words(st.textLabel) + (st.textLabel.empty() ? 0.f : 14.f));
        };
        for (size_t i = 0; i <= model_.shortcuts.size(); ++i) put(extra(i), cellLen);
        at += kGroupGap - kCellSpacing;
        bool beside = false;
        for (int group = 0; group < 2; ++group) {
            if (group && beside) at += kGroupGap - kCellSpacing;
            const float from = at;
            for (const BarStatus &st : model_.status) {
                if (st.outside == bool(group)) continue;
                Frame::StatusCell c;
                c.key = "status:" + st.key;
                c.status = &st;
                put(std::move(c), statusLen(st));
                beside |= !group;
            }
            if (!group) continue;
            put(extra(extras - 1), cellLen);
            f.group = {ix + 2, from, w - 4, at - kCellSpacing - from};
        }
        const float total = at - kCellSpacing + 2;  // the block's inner length
        for (Placed &p : row) {
            p.c.x = ix + 2;
            p.c.y = e("st:y:" + p.c.key, total - p.at - p.len, "standard", false, geo);
            p.c.w = w - 4, p.c.h = p.len;
            p.c.opacity = e("st:o:" + p.c.key, 1.f, "fade");
            f.statusCells.push_back(std::move(p.c));
        }
        statusH = total + 2 * f.ring;
        f.status = {f.left, e("isl:status:y", statusTop, "standard", false, geo), bw, e("isl:status:h", statusH, "standard", false, geo)};
        for (Frame::StatusCell &c : f.statusCells) c.y += f.status.y + f.ring;
        f.group.y = f.status.y + f.ring + e("st:group:y", total - f.group.y - f.group.h, "standard", false, geo);
        f.group.h = e("st:group:h", f.group.h, "standard", false, geo);
    } else {
        // The islands and the side bar: what the computer says, a divider, the control menu's button; what one tells it (the
        // shortcuts, the button of them all) by the start tile. An icon to a row in the islands, two on the side bar's one
        // surface. On a screen too short for the dock the pinned shortcuts go into that button first, then all of it is one
        // block, two to a row.
        const Rows rows = rowsOf(f.ring);
        statusTop = clockBottom + (side ? 0.f : kIslandGap);
        const size_t pinned = model_.shortcuts.size();
        const Fold fold = foldFor(H - endGap - islandH, statusTop, islandH, rows);
        const float w = islandW - 2 * rows.pad, pad = rows.pad;
        const float blockX = side ? colX() : f.left, blockW = side ? sbW : bw;
        f.cellFace = side ? (rows.two || fold.one ? std::min(22.f, std::floor(w / 2) - 1) : 22.f) : fold.one ? 18.f : 22.f;
        auto put = [&](Frame::StatusCell c, float x, float y, float cw, float ch, const char *block) {
            c.x = f.left + pad + e(std::string(block) + ":x:" + c.key, x, "standard", false, geo);
            c.y = pad + e(std::string(block) + ":y:" + c.key, y, "standard", false, geo);  // in its block; placed below
            c.w = cw, c.h = ch;
            c.opacity = e("st:o:" + c.key, 1.f, "fade");
            f.statusCells.push_back(std::move(c));
        };
        // Buttons from `y` on, one or two to a row: a pill takes a row, a row's last button alone sits in the middle. Where they end.
        auto lay = [&](const std::vector<Frame::StatusCell> &cells, float y, bool two, float row, const char *block) {
            const auto wide = [&](size_t i) { return !two || (cells[i].status && !cells[i].status->glyphs.empty()); };
            int col = 0;  // (the left edge is mirrored: a pair still reads left to right there)
            for (size_t i = 0; i < cells.size(); ++i) {
                const bool whole = wide(i);
                if (whole && col) y += row, col = 0;
                const bool alone = !whole && col == 0 && (i + 1 == cells.size() || wide(i + 1));
                put(cells[i], whole ? 0.f : alone ? w / 4 : float(edge() == 1 ? 1 - col : col) * w / 2, y, whole ? w : w / 2, row, block);
                if (whole || alone || col == 1) y += row, col = 0;
                else col = 1;
            }
            return y;
        };
        std::vector<Frame::StatusCell> all;
        for (const BarStatus &st : model_.status) {
            Frame::StatusCell c;
            c.key = "status:" + st.key;
            c.status = &st;
            all.push_back(std::move(c));
        }
        float split = -1;
        if (fold.one) {
            all.push_back(extra(extras - 1));
            all.push_back(extra(pinned));
            lay(all, 0, true, side ? kSideRow : kFoldedRow, "st");
        } else {
            float y = lay(all, 0, rows.two, rows.row, "st");
            if (y > 0) split = y + kDividerH / 2, y += kDividerH;
            put(extra(extras - 1), 0, y, w, rows.row, "st");
        }
        statusH = fold.statusH;
        f.status = {blockX, e("isl:status:y", statusTop, "standard", false, geo), blockW, e("isl:status:h", statusH, "standard", false, geo)};
        for (Frame::StatusCell &c : f.statusCells) c.y += f.status.y;
        if (split >= 0) f.statusSplit = f.status.y + pad + split;
        // The shortcuts there is room for, then the button of them all.
        shortH = fold.shortH;
        const float top = H - endGap - islandH - rows.startGap - shortH;
        f.shortcuts = {blockX, e("isl:short:y", top, "standard", false, geo), blockW, e("isl:short:h", shortH, "standard", false, geo)};
        if (!fold.one) {
            const size_t from = f.statusCells.size();
            std::vector<Frame::StatusCell> some;
            for (size_t i = 0; i < fold.pins; ++i) some.push_back(extra(i));
            some.push_back(extra(pinned));
            lay(some, 0, rows.two, rows.row, "sc");
            for (size_t i = from; i < f.statusCells.size(); ++i) f.statusCells[i].y += f.shortcuts.y, f.statusCells[i].below = true;
        }
    }
    const float statusBottom = statusTop + statusH;

    // The audio card, clock-sized, while a player exists: it grows in.
    // Along the bottom bar there is room for a wide card: the art, the artist over the album, the
    // controls (drawMediaWide).
    const bool mediaShown = model_.media.shown;
    const float mediaTop = statusBottom + sectionGap, mediaLen = edge() == 2 ? mediaLength() : islandH;
    const float mediaX = bareMedia() ? colX() : f.left, mediaW = bareMedia() ? dbw : islandW;
    f.media = {mediaX, e("isl:media:y", mediaTop, "standard", false, geo), mediaW, e("isl:media:h", mediaShown ? mediaLen : 0.f, "standard", false, geo)};
    f.mediaOpacity = e("media:o", mediaShown ? 1.f : 0.f, "fade");
    const float mediaBottom = mediaShown ? mediaTop + mediaLen : statusBottom;

    // The start island, hugging the bottom.
    const float startTop = H - endGap - islandH;
    f.start = {f.left, e("isl:start:y", startTop, "standard", false, geo), islandW, islandH};

    // ---- the dock ----
    const bool still = f.progress <= 0;
    // The side bar: a rule under the dock, over the shortcuts (or the start tile).
    const float slotLead = sectionGap;
    const float slotTop = e("dock:slotTop", mediaBottom + slotLead, "standard", false, geo && still);
    const float slotEnd = startTop - (side ? kSideGap : sectionGap) - (shortH > 0 ? shortH + (side ? 0.f : kIslandGap) : 0.f) - (side ? kDividerH : 0.f);
    const float slotH = std::max(1.f, e("dock:slotH", slotEnd - (mediaBottom + slotLead), "standard", false, geo && still));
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
    // Before them full UI mode's button.
    f.arrangeH = e("arrange:h", model_.arrange ? iconSize : 0.f, "standard", true, still);
    float acc = f.arrangeH;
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
        const float labelTo = row.fixed && !row.leaving ? (row.live ? (edge() == 2 ? kWideFixedStrip : kIslandFixedStrip) : iconSize) : 0.f;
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
    // Floating containers (plugin roles/float_containers.cpp): a line, then one tile each, over the
    // tray; the block (its line too) eases shut with the last of them.
    const size_t floats = model_.containers.size();
    f.floatExtent = e("floats", floats > 0 ? listTop + float(floats) * (iconSize + kTileGap) - kTileGap : 0.f, "minimize", true, traySynced_);
    for (size_t i = 0; i < count; ++i)
        f.tiles.push_back({&tray_[i], e("tile:y:" + std::to_string(tray_[i].id), float(i) * (iconSize + kTileGap), "minimize", true)});

    // The box at rest: as tall as its content up to the slot, at the slot's middle.
    const float contentLive = topGroupH + f.contentH + 2 * kIconInset + f.trayExtent + f.floatExtent;
    const float natural = gut + contentLive + gut;
    // The thin bottom bar's dock sits against the start tile (its icons by the apps button); else
    // in the middle of its room.
    const float restH = std::max(1.f, std::min(slotH, natural));
    const float restTop = thinBar ? slotTop + slotH - restH : slotTop + (slotH - restH) / 2;
    if (side) f.barRule = slotTop + slotH + kDividerH / 2;
    const float room = restH - 2 * gut;
    f.colH = std::max(0.f, std::min(contentLive, room));
    const float centerShift = std::max(0.f, (room - f.colH) / 2);
    const float dockLeft = dockX();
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
    f.viewH = std::max(0.f, f.colH - topGroupH - f.trayExtent - f.floatExtent);
    f.trayTop = f.colTop + f.colH - f.trayExtent;
    f.floatTop = f.trayTop - f.floatExtent;
    if (e.live) scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, f.contentH + 2 * kIconInset - f.viewH));

    // The active workspace's well: one box sliding to its cells, on the camera's curve.
    float wellY = 0, wellH = 0;
    for (const Frame::RowAt &ra : f.rows)
        if (ra.active) wellY = ra.cellsY, wellH = ra.cellsH;
    f.wellY = e("well:y", wellY, "workspace", true);
    f.wellH = e("well:h", wellH, "workspace", true);
    return f;
}

SideBar::Rows SideBar::rowsOf(float ring) const {
    Rows r;
    if (islands()) return r.row = kIslandRow, r.pad = ring + kIslandPad, r.startGap = kIslandGap, r;
    r.two = (cw_ - colX() - 2 * kBarMargin) / 2 >= kSideCell;
    return r.row = kSideRow, r.startGap = kSideGap, r;
}

// How much of the buttons (the islands', the side bar's) a screen this long has room for beside the whole dock, by where
// things are going (nothing eased): every pinned shortcut, fewer, none; then all in one block, two to a row, and the dock scrolls.
SideBar::Fold SideBar::foldFor(float startTop, float statusTop, float islandH, const Rows &rows) const {
    const float cell = dockW() - 2 * dockGutter(), line = (groupGap() - kIconInset) + sepLine() + groupGap(), pad = 2 * rows.pad;
    float need = 2 * dockGutter() + 2 * kIconInset;
    size_t icons = 0, pins = 0;
    for (const BarGroup &g : model_.groups) icons += g.cells.size();
    for (const std::string &id : model_.dockPins) pins += icons <= kMaxIconsWithPins && contains(model_.pins, id);  // (the overview's leaving them out moves nothing)
    if (pins) need += float(pins) * cell + groupGap() + sepLine() + groupGap() - kIconInset;
    if (model_.arrange) need += cell;
    for (const Row &row : rows_) {
        if (row.leaving) continue;
        float h = (row.ws == 0 ? cell : 0.f) + float(row.live) * cell;
        if (row.fixed) h += row.live ? kIslandFixedStrip : cell;
        need += h + (row.ws == 0 ? 0.f : groupGap());
    }
    if (const size_t n = tray_.size()) need += line + std::min(kTrayMax, float(n) * (cell + kTileGap) - kTileGap);
    if (const size_t n = model_.containers.size()) need += line + float(n) * (cell + kTileGap) - kTileGap;

    const bool side = sideBar();
    const float gap = side ? kBarGap : kIslandGap, media = model_.media.shown ? islandH + gap : 0.f;
    // What stands between the status icons and the start tile: the dock's room each side, the rule or the gap, the start tile's.
    const float gaps = side ? gap + kDividerH + kSideGap : 3 * kIslandGap;
    size_t slots = 0;  // the status icons two to a row: a pill takes both
    for (const BarStatus &st : model_.status) {
        if (!st.glyphs.empty()) slots += slots % 2 + 2;
        else ++slots;
    }
    Fold f;
    const float said = rows.two ? float((slots + 1) / 2) : float(model_.status.size());
    f.statusH = pad + rows.row + (said > 0 ? said * rows.row + kDividerH : 0.f);
    for (f.pins = model_.shortcuts.size();; --f.pins) {
        f.shortH = pad + float(rows.two ? (f.pins + 2) / 2 : f.pins + 1) * rows.row;
        if (startTop - statusTop - f.statusH - f.shortH - media - gaps >= need) return f;
        if (!f.pins) break;
    }
    f.one = true, f.shortH = 0;
    f.statusH = pad + float((slots + 2 + 1) / 2) * (side ? kSideRow : kFoldedRow);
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
        if (!revealed_ && !sliding_) slidPx_ = awayPx();  // (past its edge at its new thickness too)
        host_.nodeSet(canvas_, Node().screen().rectF(float(int32_t(x0_)) + slidX(), float(int32_t(y0_)) + slidY(), float(int32_t(sw_)), float(int32_t(sh_))).z(model.z).shadow(true).rim(rimSent_).material(material_).instant());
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

bool SideBar::graceOver(ms_handle t) {
    if (!t || t != keepTimer_) return false;
    keepTimer_ = 0;
    pointer(px_, py_);
    return true;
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
    ui_.pointerMove(float(x) - x0_ - slidX(), float(y) - y0_ - slidY());
    hovered_ = ui_.over();
    // FloatingDock.revealed: away over a maximized or fullscreen window (never with the menu
    // out); back for the pointer at the screen's right edge or on an island's resting place (not
    // over a fullscreen window).
    const bool lifted = x <= -9000, wasOn = keepOut_;  // (a finger, the last one: the pointer is far out then)
    bool overIsland = false;
    const float left = colX() + model_.inset, bw = boxW();
    if (revealed_ && lx >= left && lx < left + bw && (model_.fullscreenActive || model_.maximizedActive)) {
        Easer e{*this, false};
        const Frame f = frame(e);
        for (const Box &b : {f.bell, f.clock, f.status, f.media, f.shortcuts, f.start, f.rest})
            if (b.h > 0.5f && ly >= b.y && ly < b.y + b.h) overIsland = true;
    }
    keepOut_ = !lifted && (lx >= cw_ - 2 || overIsland);  // at the screen's edge (the bar's)
    const bool menuShown = menuOpen_ || spring_.value > 0;
    // Nor with a popout of its out: that goes back into it first.
    const bool hide = !menuShown && !model_.hanging && (model_.fullscreenActive || model_.maximizedActive);
    // Drawn out by a finger, or tapped: it stays until something else is touched.
    const bool covered = model_.maximizedActive && !model_.fullscreenActive;
    pinned_ = covered && (lifted ? pinned_ || (revealed_ && wasOn) : pinned_ && keepOut_);
    if (slide_.held()) {
        if (hide) return;
        show(true);  // a popout opens: all the way out, from where the finger had it
    }
    // Leaving the edge or the island is forgiven for a moment, so the dock can be reached.
    const uint64_t now = host_.timeMs();
    if (!model_.fullscreenActive && hide && revealed_ && !keepOut_ && ly >= 0) {
        const bool inColumn = lx >= left - 24 && lx < left + bw + 24;
        if (inColumn) keepUntil_ = now + 700;
    }
    if (keepOut_) keepUntil_ = now + 700;
    const bool graceful = !model_.fullscreenActive && revealed_ && now < keepUntil_;
    const bool revealed = !hide || (!model_.fullscreenActive && keepOut_) || pinned_ || graceful;
    if (hide && revealed && graceful && !keepOut_ && !keepTimer_) keepTimer_ = host_.timerStart(uint32_t(keepUntil_ - now) + 10, false);
    if (revealed != revealed_) show(revealed);
    if (ui_.takeDirty()) damageAll();
}

std::string SideBar::menuKeyOf(const std::string &key, std::string &kind, std::string &id) const {
    if (key == "home") return kind = "home", id = "0", key;
    if (key.rfind("win:", 0) == 0 || key.rfind("min:", 0) == 0 || key.rfind("flt:", 0) == 0) return kind = "window", id = key.substr(4), key;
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
        return over.rfind("dk:", 0) == 0 || over == "dmclose" || over == "nudge" || (button == kit::Ui::kRightButton && !model_.bar && !menuKeyOf(over, kind, id).empty());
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
            // A bar's icons have theirs over them (the glue's: shell_ui/bar/icon_menu.hpp).
            if (model_.bar) return false;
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
        add({colX(), 0, cw_ - colX(), L_}, 0);
        if (f.progress > 0) add(f.box, std::min(R, f.box.h / 2));
    } else {
        for (const Box &b : {f.clock, f.status, f.media, f.shortcuts, f.start, f.box}) add(b, std::min(R, b.h / 2));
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
    const bool catchOff = !model_.catchInput || !revealed_;
    auto sameRects = [](const std::vector<ms_rect> &a, const std::vector<ms_rect> &b) {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(ms_rect)) == 0);
    };
    if (!sentAny_ || catchOff != sentCatchOff_ || (!catchOff && !sameRects(rects, sentCatch_))) {
        if (catchOff) host_.nodeSet(canvas_, Node().catchPointer(false));
        else host_.nodeSet(canvas_, Node().catchRects(rects.data(), uint32_t(rects.size())));
        sentCatch_ = rects;
        sentCatchOff_ = catchOff;
    }
    sentAny_ = true;
}

// Slid all the way off: nothing (its shadows) left at the edge.
void SideBar::syncAway() {
    const bool away = !revealed_ && !sliding_;
    if (away == awaySent_) return;
    host_.nodeSet(canvas_, Node().opacity(away ? 0.f : 1.f).instant());
    awaySent_ = away;
}

void SideBar::show(bool on) {
    revealed_ = on;
    slide_.go(on, host_.timeMs(), hero::slowdown());
    sliding_ = true;
    syncAway();
    applyMaterial();
    damageAll();
    host_.frameRequest();
}

void SideBar::slideFrame() {
    if (!canvas_ || !placed_ || !sliding_) return;
    const uint64_t now = host_.timeMs();
    const float px = slide_.share(now) * awayPx();
    if (px != slidPx_) {
        slidPx_ = px;
        host_.nodeSet(canvas_, Node().rectF(float(int32_t(x0_)) + slidX(), float(int32_t(y0_)) + slidY(), float(int32_t(sw_)), float(int32_t(sh_))).instant());
    }
    if (slide_.busy(now)) {
        if (!slide_.held()) host_.frameRequest();
        return;
    }
    sliding_ = false;
    syncAway();
    applyMaterial();
}

void SideBar::touchDrag(uint32_t phase, float inward) {
    const uint64_t now = host_.timeMs();
    if (phase == MS_GESTURE_BEGIN) {
        if (!touchEdge()) return;
        slide_.hold(awayPx(), now);
        revealed_ = sliding_ = true;
        syncAway();
        applyMaterial();
        damageAll();
        return;
    }
    if (!slide_.held()) return;
    if (phase == MS_GESTURE_UPDATE) {
        slide_.pull(inward, now);
        host_.frameRequest();
        return;
    }
    pinned_ = phase == MS_GESTURE_END && slide_.stays(now);
    px_ = py_ = -1e4;  // (the finger was on the bar's place)
    keepOut_ = false, keepUntil_ = 0;
    show(pinned_);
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
            m = (model_.held || raised || (cover && (revealed_ || sliding_))) ? uint32_t(MS_MATERIAL_LIVE) : behind;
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
    // Floating containers: a minimize lands on its container's tile.
    const float floatList = f.floatTop + (groupGap() - kIconInset) + sepLine() + groupGap();
    for (size_t i = 0; i < model_.containers.size(); ++i) {
        const float y = floatList + float(i) * (iconSize + kTileGap);
        if (y + iconSize > f.floatTop + f.floatExtent + 0.5f) continue;  // still easing open
        now[model_.containers[i].window] = at(y);
        trayNow.insert(model_.containers[i].window);
    }
    for (auto &[id, r] : now) {
        auto it = reported_.find(id);
        const bool tray = trayNow.count(id) > 0;
        if (it != reported_.end() && std::memcmp(&it->second, &r, sizeof r) == 0 && reportedTray_.count(id) == size_t(tray)) continue;
        Tile t;
        t.window = id, t.rect = r, t.tray = tray;
        t.radius = int(std::lround(kit::shapeRadius(model_.windowRadius, iconSize)));
        t.iconPx = int(std::lround(dockGlyph(iconSize) * (tray ? kMinScale : 1.f)));  // the icon as drawn (bigger along the bottom bar)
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
    const Box *b = key == "clock" ? &f.face : key == "media" ? &f.media : key == "start" ? &f.start : key == "bell" && f.bell.h > 0 ? &f.bell : nullptr;
    Box cell;
    if (!b)
        for (const Frame::StatusCell &c : f.statusCells)
            if (c.key == key) cell = {c.x, c.y, c.w, c.h}, b = &cell;
    // A pinned shortcut there is no room for: the button it went into.
    if (!b && !thin() && key.rfind("sc:", 0) == 0) return std::any_of(model_.shortcuts.begin(), model_.shortcuts.end(), [&](const BarShortcut &x) { return "sc:" + x.id == key; }) && targetRect("more", out);
    if (!b) {
        // An app's icon: its cell in the dock.
        std::string kind, id;
        if (menuKeyOf(key, kind, id).empty()) return false;
        const float centre = iconCentre(f, kind, id), size = dockW() - 2 * dockGutter();
        if (centre < 0) return false;
        out = screenRect({dockX() + dockGutter(), dockU(f, centre - size / 2, size), size, size});
        return true;
    }
    if (!b || b->h <= 0) return false;
    out = screenRect(b == &cell ? *b : Box{x, b->y, b->w, b->h});
    return true;
}

// An island's own corners (the theme's window radius, the popouts' too: the card keeps them as it
// morphs); a status cell's.
float SideBar::targetRadius(const std::string &key) const {
    if (key == "home" || key.rfind("win:", 0) == 0 || key.rfind("min:", 0) == 0 || key.rfind("flt:", 0) == 0 || key.rfind("pin:", 0) == 0)
        return kit::shapeRadius(model_.windowRadius, dockW() - 2 * dockGutter());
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
    const Box &i = k == "start" ? f.start : k == "status" ? f.status : k == "media" && f.media.h > 0.5f ? f.media : k == "dock" ? f.box : k == "shortcuts" ? (f.shortcuts.h > 0.5f ? f.shortcuts : f.status)
                 : k == "bell" && edge() == 2 ? f.status : f.clock;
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
        attach({colX(), 0, cw_ - colX(), L_}, 0);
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
    kit::fill(ui_, M(kb(colX(), 0, cw_ - colX(), L_)), 0, barStripFill(theme_, ui_.pal()));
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
        const kit::Box b = inner(f.face);
        const float clockR = bar ? radiusSm : partR;
        card(f.clock, P.windowCard);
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

    // The bell: unread is its own dot, do not disturb crosses it out.
    auto drawBell = [&](const kit::Box &cb, float opacity) {
        const bool open = model_.bellOpen;
        if (open) fill(ui_, cb, radiusSm, P.secondaryContainer);
        stateLayer(ui_, "bell", cb, radiusSm, P.colorOnSurface, zoom);
        if (model_.bellOff) glyph(ui_, "notifications_off", cb.cx(), cb.cy(), 20, fade(open ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant, opacity));
        else {
            StateGlyph bg = model_.bell;
            const char *dir = barPopoutDir(edge());
            if (dir[0]) bg.on = bg.on.empty() ? dir : bg.on + " " + dir;
            drawStateGlyph(ui_, "bell", kb(cb.cx() - 11, cb.cy() - 11, 22, 22), bg, open ? P.secondaryContainer : P.windowCard, opacity);
        }
    };
    if (f.bell.h > 0.5f) {
        const kit::Box b = inner(f.bell);
        drawBell(sideBar() ? b : kit::Box{b.x + 2, b.y + (islands() ? 0.f : 2.f), b.w - 4, b.h - (islands() ? 2.f : 4.f)}, 1);
    }

    // The status block: each icon its own wash, zooming up from 75 %.
    auto statusBlock = [&](const Box &block, bool below) {
        if (block.h < 0.5f) return;
        const kit::Box b = inner(block);
        const kit::Box bc{block.x + f.ring, block.y + f.ring, block.w - 2 * f.ring, block.h - 2 * f.ring};  // canonical
        card(block, P.windowCard);
        Ui::Scope clip(ui_, b);
        if (f.statusSplit > 0 && !below && sideBar())
            fill(ui_, M(kb(bc.x + kBarMargin, std::round(f.statusSplit) - 0.5f, bc.w - 2 * kBarMargin, 1)), 0.5f, barDivider(P));
        else if (f.statusSplit > 0 && !below)
            fill(ui_, M(kb(bc.x + kIconInset + 2, f.statusSplit - 0.5f, bc.w - 2 * kIconInset - 4, 1)), 0.5f, P.outlineVariant);
        Layer cellLayer = zoom;
        const float facePx = f.cellFace;
        const Rgba groupFill = alpha(P.colorOnSecondaryContainer, 0.09f);
        if (f.group.h > 0.5f) fill(ui_, M(kb(f.group.x, f.group.y, f.group.w, f.group.h)), radiusSm, groupFill);
        for (const Frame::StatusCell &sc : f.statusCells) {
            if (sc.below != below) continue;
            const bool grouped = f.group.h > 0.5f && (sc.status ? !sc.status->outside : sc.key == "square");
            const Rgba cardGround = grouped ? tint(P.windowCard, groupFill) : P.windowCard;
            const kit::Box cb = M(kb(sc.x, sc.y, sc.w, sc.h));
            if (sc.key == "bell") {
                drawBell(cb, sc.opacity);
                continue;
            }
            const bool open = sc.status ? model_.quickOpen && sc.status->key == model_.statusOpen
                                        : (sc.key == "square" && model_.controlLit()) || (sc.key == "more" && model_.moreOpen);
            const Rgba ground = open ? (!sc.status ? P.secondaryContainer : tint(cardGround, alpha(P.primary, P.dark ? 0.30f : 0.22f))) : cardGround;
            if (open) fill(ui_, cb, radiusSm, ground);
            stateLayer(ui_, sc.key, cb, radiusSm, P.colorOnSurface, cellLayer);
            const float cx = cb.cx(), cy = cb.cy();
            if (!sc.status) {
                if (sc.key == "sc:clipboard") drawStateGlyph(ui_, sc.key, kb(cx - facePx / 2, cy - facePx / 2, facePx, facePx), {StateGlyph::Clipboard, 0, "", false, model_.clips}, ground, sc.opacity);
                else if (sc.key == "more" || sc.key == "square") {
                    const Rgba ink = open ? P.colorOnSecondaryContainer : sc.key == "square" ? P.colorOnSurface : P.colorOnSurfaceVariant;
                    drawStateGlyph(ui_, sc.key, kb(cx - facePx / 2, cy - facePx / 2, facePx, facePx),
                                   {sc.key == "more" ? StateGlyph::More : StateGlyph::Control, open ? 100.f : 0.f, barPopoutDir(edge()), false, 0},
                                   ground, sc.opacity, &ink);
                }
                else if (const StateGlyph g = sc.key.rfind("sc:", 0) == 0 ? shortcutGlyph(sc.key.substr(3)) : StateGlyph{}) drawStateGlyph(ui_, sc.key, kb(cx - facePx / 2, cy - facePx / 2, facePx, facePx), g, ground, sc.opacity);
                else glyph(ui_, sc.glyph, cx, cy, std::min(20.f, facePx), fade(open ? P.colorOnSecondaryContainer : sc.key == "square" ? P.colorOnSurface : P.colorOnSurfaceVariant, sc.opacity));
                continue;
            }
            const BarStatus &st = *sc.status;
            const float glyphPx = std::min(18.f, facePx - 2);
            if (!st.glyphs.empty()) {
                // The pill across the row: its glyphs side by side, shrunk to fit; down the cell
                // when the cell stands (the bottom bar's).
                const float n = float(st.glyphs.size());
                const bool tall = cb.h > cb.w;
                const float words = st.textLabel.empty() ? 0.f : textWidth(ui_, st.textLabel, {11.f, 600}) + 4;
                const float across = tall ? cb.h : cb.w, thick = tall ? cb.w : cb.h;
                const float ph = std::min(thick - 6, 24.f);
                const float g = std::max(6.f, std::min(16.f, (across - 16 - words - (n - 1) * 3) / n)), pw = std::min(across - 4, 18 + n * g + (n - 1) * 3 + words);
                fill(ui_, tall ? kb(cx - ph / 2, cy - pw / 2, ph, pw) : kb(cx - pw / 2, cy - ph / 2, pw, ph), ph / 2, fade(st.pill, sc.opacity));
                float gp = (tall ? cy : cx) - (n * g + (n - 1) * 3 + words) / 2 + g / 2;
                if (words > 0 && !tall) label(ui_, st.textLabel, kb(gp - g / 2 + n * (g + 3), cy - 10, words + 4, 20), {11.f, 600}, fade(st.color, sc.opacity), Align::Left);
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
            if (st.state) {
                // Its words beside it only where the cell has the room (the bottom bar's).
                const bool said = !st.label.empty() && cb.w > 40 && thin();
                const float tw = said ? textWidth(ui_, st.label, {11.f, 600}) : 0.f, gx = said ? cb.x + 3 : cx - facePx / 2;
                drawStateGlyph(ui_, sc.key, kb(gx, cy - facePx / 2, facePx, facePx), st.state, ground, sc.opacity);
                if (said) label(ui_, st.label, kb(gx + 23, cy - 10, tw + 2, 20), {11.f, 600}, fade(st.labelColor, sc.opacity), Align::Left);
                continue;
            }
            if (st.dots) {
                constexpr float size = 15, dot = size * 0.24f, gap = (size - 3 * dot) / 2;
                static const bool on[9] = {false, false, false, true, true, true, false, true, false};
                for (int k = 0; k < 9; ++k)
                    fill(ui_, kb(cx - size / 2 + float(k % 3) * (dot + gap), cy - size / 2 + float(k / 3) * (dot + gap), dot, dot), dot / 2,
                         alpha(st.color, st.color.a * st.faceOpacity * (on[k] ? 1.f : 0.3f) * sc.opacity));
            } else if (st.isTray) {
                if (!drawTrayIcon(c, st.trayIcon, st.trayThemePath, st.trayPixmap.get(), theme_, darkBehind(P.colorOnSurface), cx, cy, glyphPx, glyphPx + 4, sc.opacity))
                    glyph(ui_, "apps", cx, cy, glyphPx, fade(st.color, sc.opacity));
            } else {
                glyph(ui_, st.icon, cx, cy, glyphPx, fade(st.color, sc.opacity));
            }
            // Corner badges, on a disc of the block's own colour (cut out of the icon).
            auto corner = [&](const std::string &g, float x, float y, Rgba col) {
                if (g.empty() || !st.outside) return;
                fill(ui_, kb(x, y, 12, 12), 6, ground);
                glyph(ui_, g, x + 6, y + 6, 10, fade(col, sc.opacity));
            };
            const float bx = cx - glyphPx / 2;
            corner(st.badge, bx + glyphPx - 8, cy + 1, st.badgeColor);
            corner(st.badgeLeft, bx - 4, cy - 13, st.badgeLeftColor);
        }
    };
    statusBlock(f.status, false);
    statusBlock(f.shortcuts, true);
    if (f.shortcuts.h > 0.5f) outline(f.shortcuts);
    if (f.status.h > 0.5f) outline(f.status);

    // What plays: one line along the bottom, elsewhere its cover.
    if (edge() == 2 && f.media.h > 0.5f && f.mediaOpacity > 0.002f) {
        drawMediaWide(f);
    } else if (f.media.h > 0.5f && f.mediaOpacity > 0.002f) {
        drawMediaCover(f);
    }

    // The side bar's rule under the dock.
    if (f.barRule > 0) {
        const float x = colX(), w = cw_ - colX();
        fill(ui_, M(kb(x + kBarMargin, std::round(f.barRule) - 0.5f, w - 2 * kBarMargin, 1)), 0.5f, barDivider(P));
    }

    // The start tile (QuickPreviewTile.qml): the first four quick apps in a 2x2.
    {
        const kit::Box b = inner(f.start);
        card(f.start, P.windowCard);
        const kit::Box tile = sideBar() ? b : kit::Box{b.x + 1, b.y + 1, b.w - 2, b.h - 2};
        const bool plain = edge() == 2;  // the bottom bar's: the glyph alone, on the open icons' ground while the panel is up
        const float tr = plain ? radiusSm : std::min(partR, tile.h / 3);
        // The top bar's glyph: the dots turning into a close as the panel opens, following the
        // finger while a gesture holds it and easing on from there when it lets go.
        const bool held = model_.startProgress >= 0.f;
        const float target = held ? model_.startProgress : (model_.startOpen ? 1.f : 0.f);
        float prog = target;
        if (held) ui_.snap("prog:start_apps_close", target);
        else prog = ui_.ease("prog:start_apps_close", target, "emphasized");
        fill(ui_, tile, tr, plain ? fade(P.secondaryContainer, std::clamp(prog, 0.f, 1.f)) : P.secondaryContainer);
        const Rgba ink = plain ? mix(P.colorOnSurface, P.colorOnSecondaryContainer, std::clamp(prog, 0.f, 1.f)) : P.colorOnSecondaryContainer;
        Layer l = zoom;
        stateLayer(ui_, "start", tile, tr, ink, l);
        const float size = std::min(20.f, std::round(tile.w * 0.6f));
        std::string on = barPopoutDir(edge());
        if (held) on += on.empty() ? "direct" : " direct";
        drawStateGlyph(ui_, "start", kb(tile.cx() - size / 2, tile.cy() - size / 2, size, size),
                       {StateGlyph::AppsClose, target * 100.f, on, false, 0},
                       plain ? tint(P.windowBody, fade(P.secondaryContainer, std::clamp(prog, 0.f, 1.f))) : P.secondaryContainer, 1, &ink);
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
    // The wells are the status icons' (the group's quiet ground, an open icon's), and the icons carry no dots: the app in
    // front stands on a raised tile, a minimized one is small and faint.
    const bool bottom = edge() == 2;
    // (On the islands' clear glass the stronger of the two: the quiet one is lost on it.)
    const Rgba activeWell = bottom ? P.secondaryContainer : P.primaryContainer;
    const Rgba onWell = bottom ? P.colorOnSecondaryContainer : P.colorOnPrimaryContainer;
    const Rgba frontTile = P.dark ? mix(P.secondaryContainer, P.colorOnSecondaryContainer, 0.26f) : Rgba{1, 1, 1, 1};
    auto front = [&](const std::string &key, const kit::Box &ib, bool on, float opacity) {
        const float o = ui_.ease("front:" + key, on ? 1.f : 0.f, "fade") * opacity;
        if (o < 0.004f) return;
        const float in = sideBar() ? 0.f : 2.f;  // (the side bar's icons fill their cells but for this)
        const kit::Box tile = ib.inset(in);
        const float r = std::max(0.f, cellR - in);
        for (int i = 1; i <= 2; ++i) fill(ui_, kb(tile.x - 0.5f * float(i), tile.y + 1, tile.w + float(i), tile.h - 1 + 0.5f * float(i)), r + 0.5f, Rgba{0, 0, 0, 0.09f * o});
        fill(ui_, tile, r, fade(frontTile, o));
    };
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
        auto menuUp = [&](const std::string &key) { return !model_.iconMenu.empty() && model_.iconMenu == key; };  // over the icon
        Layer iconLayer;
        iconLayer.zoomHover = true;
        iconLayer.flags = kClick | kRightClick;
        const float shadowA = theme_.dark ? 0.55f : 0.32f;
        // A dock icon pushed into view. `p` is its presence (0 out, 1 in). It is displaced by
        // (1 - p) of its own size along `dirY` (along the column: -1 from above, +1 from below) or
        // `dirX` (across it: -1 from the left), canonically, so arriving it slides in from that
        // side and leaving it slides out toward the side it is going. Cut by the box, a sheen
        // crossing it once. `cib`: its box, canonical.
        auto dockIcon = [&](const std::string &key, const std::string &iconKey, const kit::Box &cib, float size, float p, bool leaving, float dirY, float dirX = 0, float strength = 1) {
            p = clamp01(p);
            AppIcons::Fx fx;
            fx.opacity = leaving ? p * p * (3 - 2 * p) : std::min(1.f, p * 1.25f);
            fx.opacity *= strength;
            fx.shadow = shadowA * p * strength;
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
            selection("pin:" + pin.id, ib.scaled(pin.scale), isTarget(kind, id) || menuUp("pin:" + pin.id));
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
                if (f.arrangeH > 0.5f && model_.arrange) {
                    Ui::Scope slot(ui_, D(kb(colLeft, top, bw, f.arrangeH)));
                    const kit::Box ib = D(kb(cellX, top, iconSize, iconSize));
                    if (!model_.arrangeFixed) stateLayer(ui_, "arrange", ib, cellR, P.colorOnSurface, iconLayer);
                    const float g = std::min(std::round(glyphSize * 0.9f), 26.f);
                    drawStateGlyph(ui_, "arrange", kb(ib.cx() - g / 2, ib.cy() - g / 2, g, g),
                                   {StateGlyph::TileFloat, model_.arrange == BarModel::Floating ? 100.f : 0.f,
                                    tileFloatOn(theme_.windowButtons, model_.width, model_.height), false, 0},
                                   baseGround, model_.arrangeFixed ? 0.38f : 1.f);
                }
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
                        const Rgba on = !active ? P.colorOnSurfaceVariant : bottom ? P.primary : P.colorOnPrimaryContainer;
                        const float px = bottom ? kWideFixedFont : kIslandFixedFont;
                        if (row.fixed >= stillwater::util::kGameWorkspace)  // the game workspace: a gamepad; the agent's: its icon
                            glyph(ui_, row.fixed == stillwater::util::kAgentWorkspace ? "smart_toy" : "sports_esports", lb.cx(), lb.cy(), std::min(bottom ? lb.w : lb.h, px + 4.f), on, 1, 600);
                        else
                            label(ui_, std::to_string(row.fixed), lb, Font{px, 700}, on, Align::Center);
                    }
                    if (ra.homeY >= 0) {
                        // Home: a tonal tile carrying the filled glyph, as an app icon of its own.
                        const kit::Box ib = D(kb(cellX, top + ra.homeY, iconSize, iconSize));
                        selection("home", ib, isTarget("home", "0") || menuUp("home"));
                        stateLayer(ui_, "home", ib, cellR, P.colorOnSurface, iconLayer);
                        {
                            const float g = std::min(std::round(glyphSize * 0.95f), 26.f);  // (a big solid glyph outweighs the icons)
                            const Rgba ink = mix(P.colorOnSurface, onWell, ui_.ease("home:on", active ? 1.f : 0.f, "fade"));
                            drawStateGlyph(ui_, "home", kb(ib.cx() - g / 2, ib.cy() - g / 2, g, g), {StateGlyph::Desktop, 0, "", false, 0}, ground, 1, &ink);
                        }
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
                        front(key, ib, cell.focused && !cell.leaving, ca.presence);
                        selection(key, ib, isTarget("window", std::to_string(cell.id)) || menuUp(key));
                        if (!cell.leaving) stateLayer(ui_, key, ib, cellR, P.colorOnSurface, iconLayer);
                        // Along the column: a window from the tray comes from below and goes back to it
                        // below; one from a pinned app comes from above (the pin moves down into the
                        // row) and goes back up; any other opens from and closes toward below.
                        const std::string appKey = iconKeyFor(cell.appId);
                        const bool pinnedApp = contains(model_.dockPins, appKey) && !contains(model_.pins, appKey);
                        // Minimized (leaving to the tray): the carried glyph lands on the tile, so it does not slide.
                        const float dirY = cell.moved && cell.leaving ? 0.f : !cell.moved && pinnedApp ? -1.f : +1.f;
                        dockIcon(key, appKey, cib, glyphSize, ca.presence, cell.leaving, dirY);
                        const std::string dk = std::to_string(cell.id);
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
                // There is no tile: the drop sinks into the bar and its icon fades to a minimized one's.
                const float settled = ui_.ease("min:in:" + key, tt.iconHeld ? 0.f : 1.f, "fade");
                selection(key, ib, isTarget("window", std::to_string(tt.id)) || menuUp(key));
                stateLayer(ui_, key, ib, cellR, P.colorOnSurface, iconLayer);
                // In place: the carried glyph lands on it. Held while it is on its way (no word in
                // 4 s: shown), then there at once, the carried one's picture to the pixel.
                if (tt.iconHeld && t > tt.heldAt + 4000) const_cast<TrayTile &>(tt).iconHeld = false;
                if (tt.iconHeld) ui_.wake();
                else dockIcon(key, iconKeyFor(tt.appId), cib, glyphSize * kMinScale, tt.carried ? 1.f : tp, false, 0, 0, 1 - (1 - kMinOpacity) * settled);
            }
        }
        // Floating containers: a line, then their icons, a hidden one as a minimized window's.
        if (f.floatExtent > 0.5f) {
            Ui::Scope block(ui_, D(kb(colLeft, f.floatTop, bw, f.floatExtent)));
            const float len = sideBar() ? bw - 2 * kBarMargin : glyphSize - 4;
            fill(ui_, D(kb(colLeft + (bw - len) / 2, f.floatTop + groupGap() - kIconInset, len, sepLine())), sepLine() / 2, sideBar() ? barDivider(P) : P.outlineVariant);
            const float listTop = f.floatTop + (groupGap() - kIconInset) + sepLine() + groupGap();
            for (size_t i = 0; i < model_.containers.size(); ++i) {
                const BarCell &c = model_.containers[i];
                const std::string id = std::to_string(c.window), key = "flt:" + id;
                const kit::Box cib{cellX, listTop + float(i) * (iconSize + kTileGap), iconSize, iconSize};
                const kit::Box ib = D(cib);
                const float hid = ui_.ease("fhid:" + id, c.hidden ? 1.f : 0.f, "standard", true);
                front(key, ib, c.focused && !c.hidden, 1);
                selection(key, ib, isTarget("window", id) || menuUp(key));
                stateLayer(ui_, key, ib, cellR, P.colorOnSurface, iconLayer);
                dockIcon(key, iconKeyFor(c.appId), cib, glyphSize * (1 - (1 - kMinScale) * hid), 1.f, false, 0, 0, 1 - (1 - kMinOpacity) * hid);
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

// What plays, on the bottom bar: one line on the status group's quiet ground: the cover, the title and
// (room permitting) the artist, previous, the top bar's play/pause morph, next; how far it is along the
// bottom. A click opens the media popout; the controls act on the player.
namespace {
constexpr float kMediaArt = 24, kMediaCell = 24, kMediaPad = 5, kMediaGap = 8;
const kit::Font kTitleFont{12.5f, 600}, kArtistFont{12.5f, 400};
}  // namespace

float SideBar::mediaLength() {
    const auto words = [&](const std::string &t, SkFontStyle::Weight w) { return t.empty() ? 0.f : std::ceil(gpu_.shapeText(t, SkFont(gpu_.ui(w), kTitleFont.size)).advance); };
    const float artist = words(model_.media.artist, SkFontStyle::kNormal_Weight);
    const float text = words(model_.media.title, SkFontStyle::kSemiBold_Weight) + (artist > 0 ? artist + kMediaGap : 0.f);
    return std::clamp(2 * kMediaPad + kMediaArt + 2 * kMediaGap + text + 3 * kMediaCell + 4, kLeastMedia, kWideMedia);
}

// What plays, in the islands and on the side bar: its cover, all of the tile, and how far it is along the bottom (what it is called is in the popout).
void SideBar::drawMediaCover(const Frame &f) {
    using namespace kit;
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const BarMedia &m = model_.media;
    const float side = f.full, r = std::min(std::max(0.f, model_.windowRadius - f.ring), side / 2.8f), on = ui_.ease("media:on", m.playing ? 1.f : 0.f, "fade");
    const kit::Box all = M(f.media), b = all.inset(f.ring);
    const kit::Box face = M(kb(f.media.x + f.ring, f.media.y + f.ring, side, side));  // at its full size, revealed as the island grows
    const SkRect lay = all.sk();
    c->saveLayerAlphaf(&lay, f.mediaOpacity);
    {
        Ui::Scope clip(ui_, b);
        fill(ui_, b, std::min(r, b.h / 2), P.surfaceContainerHigh);
        auto art = art_.find(m.artUrl);
        const bool cover = art != art_.end() && art->second;
        c->save();
        c->clipRRect(SkRRect::MakeRectXY(face.sk(), r, r), true);
        if (cover) {
            const float iw = float(art->second->width()), ih = float(art->second->height()), k = std::max(side / iw, side / ih);
            SkPaint paint;
            paint.setAlphaf(0.5f + 0.5f * on);  // paused: it steps back
            c->drawImageRect(art->second, SkRect::MakeXYWH(face.cx() - iw * k / 2, face.cy() - ih * k / 2, iw * k, ih * k), kSampling, &paint);
        } else if (!m.appId.empty() && icon(iconKeyFor(m.appId))) {
            drawIcon(iconKeyFor(m.appId), face.cx(), face.cy() - 2, std::round(side * 0.62f), 0.5f + 0.5f * on);
        } else {
            glyph(ui_, "music_note", face.cx(), face.cy() - 2, std::round(side * 0.52f), fade(P.colorOnSurfaceVariant, 0.6f + 0.4f * on));
        }
        if (m.lengthMs > 0) {
            const float part = std::clamp(float(double(m.positionAt(int64_t(host_.timeMs()))) / double(m.lengthMs)), 0.f, 1.f);
            const kit::Box line{face.x + 7, face.bottom() - 8, side - 14, 3};
            if (cover) {  // a cover may be any colour: the line stands on a shade of its own
                const SkPoint pts[2] = {{face.x, face.bottom() - 20}, {face.x, face.bottom()}};
                const SkColor4f cols[2] = {{0, 0, 0, 0}, {0, 0, 0, 0.6f}};
                const float pos[2] = {0, 1};
                SkPaint shade;
                shade.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, pos, SkTileMode::kClamp), {})));
                c->drawRect(SkRect::MakeLTRB(face.x, face.bottom() - 20, face.right(), face.bottom()), shade);
            }
            fill(ui_, line, 1.5f, cover ? Rgba{1, 1, 1, 0.35f} : fade(P.colorOnSurfaceVariant, 0.3f));
            fill(ui_, {line.x, line.y, std::max(3.f, line.w * part), line.h}, 1.5f, cover ? Rgba{1, 1, 1, 0.7f + 0.3f * on} : mix(P.colorOnSurfaceVariant, P.primary, on));
        }
        c->restore();
        Layer zoom;
        zoom.zoomHover = true;
        stateLayer(ui_, "media", face, r, P.colorOnSurface, zoom);
    }
    c->restore();
    if (!restGlass() && !model_.bar && f.media.h >= 1) stroke(ui_, kb(all.x + 0.5f, all.y + 0.5f, all.w - 1, all.h - 1), std::min(model_.windowRadius, all.h / 2) - 0.5f, 1, P.outlineVariant);
}

void SideBar::drawMediaWide(const Frame &f) {
    using namespace kit;
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const kit::Box all = M(f.media);
    const float room = f.ring + 2;  // as the status group stands in its block
    const kit::Box card{all.x, all.y + room, all.w, all.h - 2 * room};
    const SkRect lay = all.sk();
    const BarMedia &m = model_.media;
    const float on = ui_.ease("media:on", m.playing ? 1.f : 0.f, "fade");
    c->saveLayerAlphaf(&lay, f.mediaOpacity);
    {
        Ui::Scope clip(ui_, card);
        c->save();
        c->clipRRect(SkRRect::MakeRectXY(card.sk(), radiusSm, radiusSm), true);
        fill(ui_, card, radiusSm, alpha(P.colorOnSecondaryContainer, 0.09f));
        Layer zoom;
        zoom.zoomHover = true;
        const float side = std::min(kMediaArt, card.h - 6), cy = card.cy();
        const kit::Box face{card.x + kMediaPad, cy - side / 2, side, side};
        const float cx0 = card.right() - kMediaPad + 1 - 3 * kMediaCell;
        // The cover and the words open the popout.
        stateLayer(ui_, "media", {card.x, card.y, std::max(0.f, cx0 - 2 - card.x), card.h}, radiusSm, P.colorOnSurface, Layer{});
        const float ar = std::min(7.f, side / 3);
        auto art = art_.find(m.artUrl);
        if (art != art_.end() && art->second) {
            c->save();
            c->clipRRect(SkRRect::MakeRectXY(face.sk(), ar, ar), true);
            const float iw = float(art->second->width()), ih = float(art->second->height()), k = std::max(side / iw, side / ih);
            const float dw = iw * k, dh = ih * k;
            SkPaint paint;
            paint.setAlphaf(0.55f + 0.45f * on);
            c->drawImageRect(art->second, SkRect::MakeXYWH(face.x + (side - dw) / 2, face.y + (side - dh) / 2, dw, dh), kSampling, &paint);
            c->restore();
        } else if (!m.appId.empty() && icon(iconKeyFor(m.appId))) {
            drawIcon(iconKeyFor(m.appId), face.cx(), face.cy(), std::round(side * 0.85f), 0.55f + 0.45f * on);
        } else {
            glyph(ui_, "music_note", face.cx(), face.cy(), std::round(side * 0.75f), P.colorOnSurfaceVariant);
        }
        constexpr float glyphPx = 18, playGlyphPx = 22;
        const Rgba cardGround = tint(P.windowBody, alpha(P.colorOnSecondaryContainer, 0.09f));
        const char *keys[3] = {"previous", "play", "next"};
        for (int i = 0; i < 3; ++i) {
            const kit::Box b{cx0 + float(i) * kMediaCell, cy - kMediaCell / 2, kMediaCell, kMediaCell};
            stateLayer(ui_, keys[i], b, kMediaCell / 2, P.colorOnSurface, zoom);
            if (i == 1) {
                const float prog = ui_.ease("prog:side_play_pause", m.playing ? 1.f : 0.f, "emphasized");
                drawMorph(ui_, Morph::PlayPauseLoading, {b.cx() - glyphPx / 2, b.cy() - glyphPx / 2, glyphPx, glyphPx}, prog, P.colorOnSurface);
            } else {
                const bool restart = i == 0 && m.positionAt(int64_t(host_.timeMs())) > 3000;
                drawStateGlyph(ui_, keys[i], kb(b.cx() - playGlyphPx / 2, b.cy() - playGlyphPx / 2, playGlyphPx, playGlyphPx),
                               {i == 0 ? StateGlyph::Previous : StateGlyph::Next, 0, restart ? "restart" : "", false, 0},
                               cardGround, 1, &P.colorOnSurfaceVariant);
            }
        }
        // The title, then the artist in what room it leaves (none worth having: no artist).
        const float tx = face.right() + kMediaGap, tw = std::max(0.f, cx0 - kMediaGap - tx), lh = lineHeight(ui_, kTitleFont);
        const std::string title = !m.title.empty() ? m.title : m.artist, artist = !m.title.empty() ? m.artist : std::string();
        const float titleW = std::min(tw, std::ceil(textWidth(ui_, title, kTitleFont)));
        label(ui_, elided(ui_, title, kTitleFont, tw), {tx, cy - lh / 2, tw, lh}, kTitleFont, mix(P.colorOnSurfaceVariant, P.colorOnSurface, on), Align::Left);
        const float ax = tx + titleW + kMediaGap, aw = tx + tw - ax;
        if (!artist.empty() && aw >= std::min(40.f, std::ceil(textWidth(ui_, artist, kArtistFont))))
            label(ui_, elided(ui_, artist, kArtistFont, aw), {ax, cy - lh / 2, aw, lh}, kArtistFont, fade(P.colorOnSurfaceVariant, 0.7f + 0.3f * on), Align::Left);
        if (m.lengthMs > 0) {
            const float part = float(double(m.positionAt(int64_t(host_.timeMs()))) / double(m.lengthMs));
            fill(ui_, kb(card.x, card.bottom() - 2, card.w * part, 2), 0, mix(fade(P.colorOnSurfaceVariant, 0.6f), P.primary, on));
        }
        c->restore();
    }
    c->restore();
}

// The centre (canonical, along the column) of an app icon: a pin, home, a window's cell, its floating
// container or tray tile; -1: there is none.
float SideBar::iconCentre(const Frame &f, const std::string &kind, const std::string &id) const {
    const float iconSize = dockW() - 2 * dockGutter(), lead = (groupGap() - kIconInset) + sepLine() + groupGap();
    const float top = f.viewTop + kIconInset - scroll_;
    if (kind == "home") {
        for (const Frame::RowAt &ra : f.rows)
            if (ra.homeY >= 0) return top + ra.homeY + iconSize / 2;
        return -1;
    }
    if (kind == "pin") {
        for (const Frame::Pin &pin : f.pins) {
            std::string k, i;
            menuKeyOf("pin:" + pin.id, k, i);
            if (i == id && contains(model_.pins, pin.id)) return pin.y + iconSize / 2;
        }
        return -1;
    }
    for (const Frame::TileAt &ta : f.tiles)
        if (std::to_string(ta.tile->id) == id) return f.trayTop + lead + ta.y - trayScroll_ + iconSize / 2;
    for (size_t i = 0; i < model_.containers.size(); ++i)
        if (std::to_string(model_.containers[i].window) == id) return f.floatTop + lead + float(i) * (iconSize + kTileGap) + iconSize / 2;
    for (const Frame::RowAt &ra : f.rows)
        for (const Frame::CellAt &ca : ra.cells)
            if (!ca.cell->leaving && std::to_string(ca.cell->id) == id) return top + ca.y + ca.h / 2;
    return -1;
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
    float originY = iconCentre(f, dock_.kind(), dock_.id());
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
    const float u = iconCentre(f, dock_.kind(), dock_.id());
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
