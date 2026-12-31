// The islands sidebar drawn by the plugin with Skia: shell/UI/SideDock.qml
// and FloatingDock.qml (shellLayout "sidebar") on one canvas along the
// screen's right edge. Each island is a rounded card with a gap between (the
// canvas's shapes, MS_NODE_SET_SHAPES: the core casts each one's shadow and
// glass and rim); the canvas takes the pointer on the islands only.
//
//   clock      ClockFace.qml: the time over the day (opens the calendar)
//   status     the status icons two to a row, a divider, the pinned quick
//              actions (the top bar's quick row: TopBar/quickPins) and the
//              control sheet's square
//   media      AudioCardFace.qml, the one card of the active player (only
//              while a player exists; it grows in, pushing the dock down);
//              it opens the same media popout as the top bar's
//   dock       FloatingDock.qml: translucent (Settings > Blur > Dock: the
//              dock's tint over the glass), centred in the room between the
//              islands above and the start island, as tall as its content up
//              to that room (past it the icons scroll, the edges fading):
//              the pins not running, a line, home, each workspace's windows
//              (the active one in a well that slides between workspaces, a
//              two-window one in a well of its own), a line and the
//              minimized tray
//   start      the start tile (the first four quick apps in a 2x2)
//
// Motion is the QML's, on the user's motion style (ui_.ease: a Behavior per
// value): the islands ease to where they are going, a status icon glides to
// its slot, a pin's slot eases open and shut (its icon fading and zooming
// from 0.6), a window's cell eases in and out with its icon (one going to
// the tray, or back out of it, runs on the minimize box's curve, cut by its
// edge, not faded), a window's dot stretches into the focus pill and back,
// the tray eases on the minimize curve. A minimized tile shows once the
// minimize box has landed on it (minimizeLanded). The whole sidebar slides
// off the screen's edge over a maximized or fullscreen window, back for the
// pointer at the edge or on an island (not over a fullscreen one).
//
// Minimizing aims at the dock: every window's cell and every tray tile is
// reported (setTiles) where it is going, as the shell's SET_DOCK_ICON and
// SET_MINIMIZED_TILE were, so the core's box flies there and lands on it.
//
// A right click on a dock icon opens its menu (shell_ui/bar/dock_menu.hpp) the QML way:
// the dock's own box grows left and up into one panel (a critically damped
// spring, DockSpring.qml), a header across the top (the app's icon and what
// it is, a close button over the dock's column) and, under it, the menu on
// the left and the dock's column on the right; the icons stay where they
// were. The menu fades in place and grows out of its icon. It closes on any
// action, a click on an icon, Esc, the close button, a click outside, or
// another popout opening; a right click on another icon moves it there.
//
// Bar style (BarModel::bar): the same column as one edge-to-edge bar of the dock's width, the
// islands' contents where they were, on the bar instead of on cards; its popouts drop out of the
// bar's inner edge, fused to it (hero::BarEdge). The bar may sit on the right edge, the left
// (mirrored: the clock still at the top) or the bottom (the column turned: the start tile at the
// left end, the clock at the right). Everything is laid out once in the right edge's terms (the
// canonical space: x across the column, y along it) and mapped onto the edge it is on (M()), so
// text and icons stay upright.
//
// Targets carry the bar's keys ("start", "clock", "media", "status:<key>",
// "square", "pin:<app>", "home", "win:<id>", "min:<id>") plus "sc:<action>"
// for a shortcut; what they do is the glue's and the shell's.
#pragma once

#include "shell_ui/bar/dock_menu.hpp"
#include "shell_ui/bar/topbar.hpp"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

class SkImage;

namespace stillwater::ui {

class Gpu;

class SideBar final : public BarView {
public:
    using IconPath = std::function<std::string(const std::string &)>;
    using Tile = DockTile;

    SideBar(const Host &host, Gpu &gpu, IconPath iconPath);
    ~SideBar() override;

    void update(const BarModel &model, const Theme &theme) override;
    void tick() override;
    bool graceOver(ms_handle t) override;
    void pointer(double x, double y) override;
    void button(bool) override {}  // takeButton() has it
    bool takeButton(uint32_t button, bool pressed) override;
    bool axis(double dy, int32_t v120y, uint32_t source) override;
    bool key(uint32_t sym) override;
    void paint(const ms_canvas_target &t) override;
    ms_handle canvas() const override { return canvas_; }
    const std::string &hovered() const override { return hovered_; }
    bool full() const override { return true; }
    bool catchesInput() const override { return model_.catchInput; }
    bool away() const override { return canvas_ && !revealed_; }
    bool out(const std::string &) const override { return !canvas_ || (revealed_ && !sliding_); }
    void slideFrame() override;
    bool slid(float &dx, float &dy) const override { return dx = slidX(), dy = slidY(), canvas_ != 0; }
    uint32_t touchEdge() const override {
        if (!canvas_ || !model_.catchInput || revealed_ || model_.fullscreenActive) return 0;
        return edge() == 2 ? MS_SIDE_BOTTOM : edge() == 1 ? MS_SIDE_LEFT : MS_SIDE_RIGHT;
    }
    void touchDrag(uint32_t phase, float inward) override;
    std::string stash() const override;
    void adopt(std::string_view stash) override;
    void release() override { canvas_ = 0; }
    void setGlass(const World &world) override;
    bool targetRect(const std::string &key, ms_rect &out) const override;
    float targetRadius(const std::string &key) const override;
    PopoutAnchor anchor(const char *kind, float height) const override;
    bool menuOpen() const override { return menuOpen_; }
    void closeMenu() override;
    void minimizeLanded(uint64_t window) override;
    void minimizeTouched(uint64_t window) override;
    void minimizeIconLanded(uint64_t window) override;

    // The dock menu's world (the windows, the app catalog) and where its actions go.
    void setDockMenu(const DockMenuConfig &cfg);
    void setHandler(std::function<void(const ShellAction &)> h) { handler_ = std::move(h); }
    // The menu is opening: the other popouts close (FloatingDock.launcherOpening).
    void setOpening(std::function<void()> f) { opening_ = std::move(f); }
    // A dock icon's menu by its key ("win:12", "pin:org.x", "home"), as its right click (for tests).
    bool openMenuFor(const std::string &key) {
        std::string kind, id;
        if (menuKeyOf(key, kind, id).empty()) return false;
        dockMenuRequested(kind, id);
        return true;
    }

private:
    // A window's cell in a workspace's row, kept while it eases out (FloatingDock's dockModel).
    struct Cell {
        uint64_t id = 0;
        std::string appId;
        bool focused = false;
        bool hung = false;
        bool leaving = false, fresh = false, moved = false, shown = false, gone = false;
        uint64_t since = 0;  // when it began leaving (the reap's fallback)
    };
    struct Row {
        uint64_t uid = 0;
        uint32_t ws = 0;
        size_t live = 0;  // windows it has now (its leaving ones not counted)
        uint32_t fixed = 0;  // a numbered workspace's number (BarGroup::fixed): a strip over its cells shows it
        bool leaving = false;
        std::vector<Cell> cells;
    };
    // A minimized window's tile (the tray's minimizedModel): shown once its box has landed.
    struct TrayTile {
        uint64_t id = 0;
        std::string appId;
        bool landed = false;
        // Its icon held back while a minimize's carried icon is on its way to it (from heldAt),
        // then drawn there at once (carried), not faded in.
        bool iconHeld = false, carried = false;
        uint64_t since = 0, heldAt = 0;
    };
    struct Box {
        float x = 0, y = 0, w = 0, h = 0;
    };
    // Everything placed, at one moment: the eased values (paint) or where they are going (update).
    struct Frame {
        float left = 0, ring = 0, full = 0;
        Box clock, status, media, start;
        Box face;       // the clock's own part of its island (the islands: the bell is under it)
        Box shortcuts;  // the shortcuts and the button of them all, over the start tile (not the bottom bar's)
        float cellFace = 22;  // a status glyph's size in its cell
        Box bell;   // the thin bottom bar's, at its very end; elsewhere under the clock
        Box group;  // the thin bottom bar's status group: the ground its icons share
        float mediaOpacity = 0;
        float statusSplit = 0;  // the divider's y (0: none)
        float barRule = 0;      // the side bar's rule between the islands and the dock (0: none)
        struct StatusCell {
            std::string key, glyph;
            const BarStatus *status = nullptr;
            float x = 0, y = 0, w = 0, h = 0, opacity = 1;
            bool below = false;  // in the shortcuts' island
        };
        std::vector<StatusCell> statusCells;
        // The dock.
        float progress = 0, raised = 0;
        Box rest, box;
        float colTop = 0, colH = 0, viewTop = 0, viewH = 0, contentH = 0, trayTop = 0, trayExtent = 0, trayListH = 0;
        float floatTop = 0, floatExtent = 0;  // the floating containers' block, over the tray
        struct Pin {
            std::string id;
            float y = 0, h = 0, opacity = 0, scale = 1;
        };
        std::vector<Pin> pins;
        float sepY = 0, sepH = 0;
        struct CellAt {
            const Cell *cell = nullptr;
            float y = 0, h = 0, presence = 1;
        };
        struct RowAt {
            const Row *row = nullptr;
            float cellsY = 0, cellsH = 0;  // in the icon area's content (unscrolled); the number's strip included
            float labelH = 0;              // the number's strip at the top of cellsY (a numbered workspace)
            bool active = false;
            std::vector<CellAt> cells;
            float homeY = -1;
        };
        std::vector<RowAt> rows;
        float arrangeH = 0;  // full UI mode's button, first in the icon area (BarModel::arrange)
        float wellY = 0, wellH = 0;
        float mid = 0;  // the dock's resting middle along the column: the bottom bar mirrors its contents about it
        struct TileAt {
            const TrayTile *tile = nullptr;
            float y = 0;  // in the tray list (unscrolled)
        };
        std::vector<TileAt> tiles;
    };
    // A value easing (paint) or its target (update).
    struct Easer {
        SideBar &bar;
        bool live;
        float operator()(const std::string &key, float target, const char *curve = "standard", bool firm = false, bool enabled = true);
    };

    Frame frame(Easer &e);
    // How the islands' and the side bar's buttons stand: one or two to a row, a row's height, the room round them in their block.
    struct Rows {
        bool two = false;
        float row = 0, pad = 0, startGap = 0;
    };
    Rows rowsOf(float ring) const;
    // What they take on this screen: the pinned shortcuts shown, or everything in one block, two to a row.
    struct Fold {
        size_t pins = 0;
        bool one = false;
        float statusH = 0, shortH = 0;
    };
    Fold foldFor(float startTop, float statusTop, float islandH, const Rows &rows) const;
    void syncRows(const BarModel &m);
    void syncTray(const BarModel &m);
    void reportTiles();
    void syncNode(const Frame &f);
    void applyMaterial();
    void damageAll();

public:
    void iconsChanged() override { damageAll(); }

private:
    sk_sp<SkImage> icon(const std::string &key);
    void drawIcon(const std::string &key, float cx, float cy, float size, float opacity = 1);
    void drawIcon(const std::string &key, float cx, float cy, float size, const AppIcons::Fx &fx);
    void drawIslands(const Frame &f);
    void drawDock(const Frame &f);
    void drawMenu(const Frame &f);
    // The menu (FloatingDock.openDockMenu, showDockMenu, closeLauncherAnimated).
    void dockMenuRequested(const std::string &kind, const std::string &id);
    void spawnMenu();
    bool restGlass() const { return theme_.glassDock; }
    float boxW() const;
    float colX() const;  // the canvas x where the dock-wide column starts
    // The dock's own column: along the bottom bar it sheds the islands' inset and its cells' gutter,
    // its cells the bar's whole thickness (the icons get the room); elsewhere the islands' column.
    float dockW() const;
    float dockGutter() const;
    float dockX() const;  // where it rests, canonical (not slid away)
    float dockGlyph(float cell) const;  // a dock icon's size in its cell
    // The side bar (bar style on the left or right edge): its own measures (kBar* in the .cpp);
    // the room between the dock's groups and round its separators, the separators' thickness.
    bool sideBar() const;
    bool islands() const { return !model_.bar; }
    float islandIcon() const;  // an app icon's size in the islands
    float groupGap() const;
    float sepLine() const;
    // The edge mapping (the class comment): canonical to canvas-local px and back, and to the screen.
    int edge() const { return model_.edge; }
    // The thin bottom bar (its breadth 42 px or less): its items in one line, the dock by the apps
    // button, a dock icon's menu the start panel's Dock tab (the top bar's).
    bool thin() const { return edge() == 2 && (model_.dockWidth > 0 ? model_.dockWidth : 42) <= 42; }
    // Under 36 px in bottom bar mode, the media widget sheds its card background and edge margins
    // so it sits directly on the bar with a 2 px content margin.
    float mediaLength();  // the bottom bar's line of what plays, as long as its words need
    bool bareMedia() const { return edge() == 2 && (model_.dockWidth > 0 ? model_.dockWidth : 42) < 36; }
    kit::Box M(const kit::Box &b) const;
    kit::Box M(const Box &b) const { return M(kit::Box{b.x, b.y, b.w, b.h}); }
    SkPoint MP(float x, float y) const;
    void toCanon(float sx, float sy, float &cx, float &cy) const;  // canvas-local to canonical
    ms_rect screenRect(const Box &b) const;
    // Along the bottom bar the column runs right to left; the dock's own contents read left to right
    // (the pins at the left): reflected about the dock's middle before the mapping. Identity elsewhere.
    float dockU(const Frame &f, float u, float len = 0) const { return edge() == 2 ? 2 * f.mid - u - len : u; }
    void drawBarStrip(const Frame &f);
    void drawMenuBottom(const Frame &f);
    void drawMediaWide(const Frame &f);
    void drawMediaCover(const Frame &f);
    float iconCentre(const Frame &f, const std::string &kind, const std::string &id) const;  // along the column (canonical)
    std::string menuKeyOf(const std::string &key, std::string &kind, std::string &id) const;

    const Host &host_;
    Gpu &gpu_;
    IconPath iconPath_;
    BarModel model_;
    Theme theme_;
    ms_handle canvas_ = 0;
    int32_t texW_ = 0, texH_ = 0;
    float x0_ = 0, cw_ = 0;  // the canvas on the screen (logical px); cw_: the column's canonical thickness
    float y0_ = 0, L_ = 0;   // ...its top, and the column's length (the screen's height; its width at the bottom)
    float sw_ = 0, sh_ = 0;  // the canvas's own size (logical px)
    bool placed_ = false;
    uint64_t placedAt_ = 0;   // geometry eases only once the first real geometry is in
    uint32_t material_ = MS_MATERIAL_NONE;
    bool rimSent_ = true;  // the node's rim as last sent (the bar style's: only on glass)
    std::string hovered_;
    kit::Ui ui_;
    std::map<std::string, sk_sp<SkImage>> art_;
    AppIcons icons_;
    std::vector<ms_shape> sentShapes_;
    std::vector<ms_rect> sentCatch_;
    bool sentCatchOff_ = false, sentAny_ = false;

    // The dock's rows and tray.
    std::vector<Row> rows_;
    bool synced_ = false;
    std::vector<TrayTile> tray_;
    bool traySynced_ = false;
    std::set<uint64_t> lastMinimized_;
    float scroll_ = 0, trayScroll_ = 0;
    std::map<uint64_t, ms_rect> reported_;  // tiles as last reported (window -> rect)
    std::set<uint64_t> reportedTray_;

    // The reveal (FloatingDock.revealed).
    double px_ = -1e4, py_ = -1e4;
    bool revealed_ = true, keepOut_ = false;
    // The whole node goes, past its edge (nothing is painted for it).
    BarSlide slide_;
    float slidPx_ = 0;      // how far, as last sent
    bool sliding_ = false;  // on its way, or under a finger
    bool pinned_ = false;   // drawn out by a finger, or tapped: out until something else is touched
    float awayPx() const { return std::max(boxW(), cw_ - colX()) + 20; }
    float slidX() const { return edge() == 2 ? 0.f : edge() == 1 ? -slidPx_ : slidPx_; }
    float slidY() const { return edge() == 2 ? slidPx_ : 0.f; }
    void show(bool on);
    void syncAway();
    uint64_t keepUntil_ = 0;
    ms_handle keepTimer_ = 0;  // looks again then: the pointer may lie still

    // The menu.
    DockMenu dock_;
    DockMenuConfig menuCfg_;
    std::function<void(const ShellAction &)> handler_;
    std::function<void()> opening_;
    bool menuOpen_ = false, landed_ = false, layoutDue_ = false;
    Box panel_;
    struct Spring {
        float value = 0, velocity = 0, target = 0;
        uint64_t last = 0;
        bool running = false;
    } spring_;
    Anim growScale_{1}, growOpacity_{1};
    float originY_ = 0;
    bool awaySent_ = false;  // the node faded out, slid all the way off
    // The start tile's glyph (appsCloseAnimation: the top bar's).
    std::unique_ptr<ColorObserver> appsCloseObserver_;
    sk_sp<skottie::Animation> appsCloseAnim_;
};

}  // namespace stillwater::ui
