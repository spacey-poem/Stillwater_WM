// The compact top bar drawn by the plugin with Skia (the first canvas of
// the Qt shell's migration; docs/canvas.md): shell/UI/TopBar.qml's compact
// layout (shellLayout "topbar", shellCompact), its measures and colours.
//
//   strip   full width, flush with the top, Theme.windowCard, 34 px; the
//           shadow is its only edge (TopBarBackdrop.qml)
//   left    the start tile (the first four quick-access apps in a 2x2,
//           QuickPreviewTile.qml; the apps glyph while there are none), the
//           dock's pins not running, a divider, home (its tile, the active
//           well when the desktop is up), each workspace's windows on a well
//           (tonal when active) with a dot per window (a pill for focus),
//           then the minimized ones past a divider
//   middle  the clock and date, centred on the screen
//
// Hover and press are the SDK's StateLayer with zoomHover (README "Hover
// and motion"): the wash grows from 75 % of the cell while it fades in to
// Theme.stateHover on the standard curve (firm), and back on leave; a
// press washes the cell at statePressed on the quick curve. The curves are
// the user's motion style (app_theme.json), sampled at each frame's time:
// while a wash moves, each paint damages its cell again, so it runs at the
// compositor's frame rate and stops costing anything when it settles.
//
// right   the status icons (Wi-Fi, Bluetooth, battery: StatusIcons.qml's
//         glyphs, colours and corner badges), from the plugin's own
//         ui_service (D-Bus), ending where the Qt status segment ends
//
// Full (the ui_service up): every segment is drawn here and the canvas
// catches the pointer, so the shell's TopBar under it (drawing no row:
// EVENT:SHELL_FLAG skia_bar) never animates; clicks, long presses, the
// status block's hover and scrolls over a status icon go to the shell as
// EVENT:SHELL_OPEN lines naming the target, and it runs that item's own
// handler (launching, menus, popouts stay the shell's).
//
// App icons are drawn on the canvas too (shell_ui/base/app_icons.hpp: the theme's SVG
// through Skia's svg module), with the effects shared with the sidebar's
// dock: spawn and destroy, and one icon gliding when a window changes role
// (pinned <-> running, running <-> minimized). The canvas is painted only
// where something changed.
#pragma once

#include "stillwater/plugin.hpp"
#include "services/sni_watcher.hpp"
#include "shell_ui/base/app_icons.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/bar/bar_slide.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/motion.hpp"
#include "ui/kit/state_glyph.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkRefCnt.h"

#include <algorithm>
#include <cstdint>
#include <array>
#include <functional>
#include <map>
#include <optional>
#include "shell_ui/bar/color_observer.hpp"

#include <string>
#include <vector>

class SkCanvas;
class SkImage;

namespace skottie {
class Animation;
}

namespace stillwater::ui {

class Gpu;

struct BarCell {
    uint64_t window = 0;
    std::string appId;
    bool focused = false;
    bool hung = false;  // not answering pings (policy/heartbeat.cpp): the red badge
    bool hidden = false;  // a floating container's window, minimized (its icon brings it back)
    bool operator==(const BarCell &) const = default;
};
struct BarGroup {
    uint32_t workspace = 0;
    uint64_t uid = 0;  // stable across workspaces coming and going (the sidebar's rows follow it)
    bool active = false;
    std::vector<BarCell> cells;
    // A numbered workspace's number (Super+N), 0: a dynamic one. Always in a well, the number in
    // it; an empty one (being visited) comes with no cells.
    uint32_t fixed = 0;
    bool operator==(const BarGroup &) const = default;
};
// A status icon (StatusIcon.qml): a glyph, its colour, and the small
// glyphs tucked into its corners (CornerBadges.qml).
struct BarStatus {
    std::string key;  // "health", "intel", "audio", "wifi", "tailscale", "bluetooth", "battery"
    std::string icon, badge, badgeLeft;
    Rgba color, badgeColor, badgeLeftColor;
    bool dots = false;      // drawn, not a glyph: Tailscale's 3x3 (TailscaleIcon.qml)
    float faceOpacity = 1;  // the drawn face's (Tailscale off or signed out: 0.4)
    // A pill of glyphs side by side on `pill` instead of `icon` (the privacy monitor's camera /
    // microphone / screen, PrivacyIndicator.qml's pill): one button, as wide as it needs; a full
    // row on the sidebar. `color` is the glyphs'.
    std::vector<std::string> glyphs = {};
    std::string textLabel;  // optional short badge text (e.g. input source "EN", "FR", "あ")
    Rgba pill = {};
    bool isTray = false;
    bool attention = false;  // a tray icon whose program asks for the person
    std::string trayIcon;
    std::string trayThemePath;
    std::shared_ptr<const svc::SniPixmap> trayPixmap;
    // System telemetry in words ("percent=72 plugged=1 ..."): what a sealed bar is told about this
    // item (docs/plugins.md "Sealed bars"). Empty for tray items and anything not the system's.
    std::string telemetry;
    // A plugin's bar widget that shares with bars: its last snapshot (only confined bars are told it).
    std::vector<std::pair<std::string, std::string>> published = {};
    // The built-in bars draw these: a glyph that shows its state by itself (else `icon`, no badges),
    // words beside it (the battery's percent once it is low), and whether it stands outside the
    // status group (tray icons, the privacy pill, a recording...).
    kit::StateGlyph state = {};
    std::string label = {};
    Rgba labelColor = {};
    bool outside = false;
    bool operator==(const BarStatus &) const = default;
};
// What's playing (the middle segment's media button; MPRIS's active player).
struct BarMedia {
    bool shown = false;  // a player exists
    std::string title, artist, artUrl;
    std::string album;  // the bottom bar's wide card: the artist over the album
    std::string appId;  // the playing app's window (by the player's pid), for its icon on the sidebar's card
    bool playing = false;
    // How far it is, for the bottom bar's line: at `atMs` when the host's clock read `stampMs`,
    // going on at `rate` (0: standing). No length: no line.
    int64_t lengthMs = 0, atMs = 0, stampMs = 0;
    double rate = 0;
    int64_t positionAt(int64_t nowMs) const { return std::clamp<int64_t>(atMs + int64_t(double(nowMs - stampMs) * rate), 0, std::max<int64_t>(0, lengthMs)); }
    bool operator==(const BarMedia &) const = default;
};
// A shortcut the sidebar keeps beside its status icons: a pinned quick action (QuickActions.js
// id and glyph: settings, screenshot, ...), the top bar's quick row's.
struct BarShortcut {
    std::string id, glyph;
    bool operator==(const BarShortcut &) const = default;
};
struct BarModel {
    // The sidebar's (shell_ui/bar/sidebar.cpp): the screen's height, the dock's width (the column the islands
    // sit in) and the gap from the screen's edge; the bar ignores them.
    int32_t height = 0;
    float dockWidth = 0, inset = 6;
    // The sidebar as one edge-to-edge bar (else its islands), on `edge`: 0 right, 1 left
    // (mirrored), 2 bottom (the clock at the right end, the start tile at the left).
    bool bar = false;
    int edge = 0;
    float dockIcon = 0;  // an app icon's size (px; 0 unset): the bottom bar's, the islands' (Settings > Desktop > Bar > App icon size)
    std::vector<BarShortcut> shortcuts;
    std::vector<BarGroup> groups;     // workspaces with windows, in order
    std::vector<BarCell> minimized;
    // Floating containers (plugin roles/float_containers.cpp): one icon each, "flt:<id>", between
    // the running windows and the minimized tray, behind dividers that go when it's empty.
    std::vector<BarCell> containers;
    std::vector<std::string> pins;    // the dock's pinned apps not running (icon keys)
    std::vector<std::string> dockPins;  // every pin, in order (the sidebar eases a pin's slot open and shut)
    uint64_t homeUid = 0;             // workspace 0's uid (the sidebar's home row)
    // The sidebar's dock: the active workspace holds a fullscreen / maximized window (it slides
    // away: FloatingDock.shouldHide), the overview is up (the pins step aside).
    bool fullscreenActive = false, maximizedActive = false, overview = false;
    bool timerRunning = false;  // a settings timer is counting down: a dot by the clock
    bool held = false;  // a sheet is out: the top bar stays
    bool hanging = false;  // one that opens out of the bar, till it has gone back in (held: also the palette and the menu pill)
    // A plugin's bar that floats (bar::BarStyleSpec::floats, the person's choice): away until the pointer is at
    // its edge, or it is summoned: windows on the move (a swipe, Alt+Tab, a drag of anything, the overview).
    bool floats = false, summoned = false;
    bool dragging = false;  // something is carried by the pointer (a window, a drag and drop): see WasmBarView::dragTired_
    // The focused app's menu titles, for a plugin's bar that shows them (glue/strip_menu_glue.cpp): the app's name first,
    // "more" last. Its target key is "menu:" + key.
    struct MenuTitle {
        enum Kind { App, Menu, More } kind = Menu;
        std::string key, label;
        bool operator==(const MenuTitle &) const = default;
    };
    std::vector<MenuTitle> menus;
    std::string menuOpen;  // the open one's key
    // The overview is open or still zooming shut: the desktop isn't where it was behind the dock
    // (the dock's glass stays live until the zoom has finished).
    bool overviewHeld = false;
    bool gestureActive = false;
    std::vector<std::string> quick;   // the first four quick-access apps (the start tile's face)
    bool homeActive = false;          // workspace 0 (the desktop) is up
    double scale = 1.0;
    int32_t width = 0;                // logical px
    float z = 2.0f;
    float order = -1.f;  // >= 0: where it is drawn (z is then its shadow's height only)
    float windowRadius = 18.0f;       // the theme's frame radius (cells' shapeRadius)
    // Logical x from which the canvas is left clear: the Qt bar's status
    // and quick segments show through until the canvas draws them.
    float clearFrom = 1e9f;
    // The whole bar is the canvas's (the ui_service is up): the status
    // icons, now-playing and the quick row drawn here, nothing clear. Off,
    // only the left and the clock are, and from clearFrom the Qt bar shows.
    bool full = false;
    // The canvas takes the pointer (a full bar, and a shell that runs its
    // handlers on EVENT:SHELL_OPEN); else input reaches the Qt bar under it.
    bool catchInput = false;
    std::vector<BarStatus> status;          // in StatusIcons.qml's order
    BarMedia media;
    std::vector<std::string> quickPins;     // the pinned quick actions' glyphs (QuickActions.js), in order
    bool startOpen = false, quickOpen = false;  // the Qt panels out of the left and quick segments
    float startProgress = -1.f;  // >= 0: interactive scrub progress from gesture; < 0: eased from startOpen
    std::string statusOpen;  // the status icon whose tab the control sheet shows (its key; "" none)
    // Every drawn window's box on screen as the view will settle (the overview's zoom and the
    // camera included): what a bar's glass asks of hero::backdropMaterial for its own boxes, the
    // same rule the host applies to the popouts. Last, so a style built against an older model
    // still reads every field before it where it was.
    std::vector<ms_rect> windows;
    // The built-in bars' right end: the bell at the very end, and whose popout is up.
    kit::StateGlyph bell;
    bool bellOff = false;  // do not disturb
    bool moreOpen = false, bellOpen = false;
    std::string iconMenu;  // the app icon whose menu is up over it (shell_ui/bar/icon_menu.hpp): its key
    uint32_t clips = 0;    // counts up with each copy (the pinned clipboard's glyph plays)
    // The control menu is up and none of the icons shown is its tab's: its own button is lit.
    bool controlLit() const {
        if (!quickOpen) return false;
        for (const BarStatus &s : status)
            if (s.key == statusOpen) return false;
        return true;
    }
    std::string extOpen;  // the bar plugin's own popout is up: its button ("clock", "media"; the rest as statusOpen)
    // Full UI mode's button before the home icon, key "arrange": how the workspace in view is arranged (a click: the
    // other way). None: no button. `arrangeFixed`: one with no choice (the desktop, a maximized window's, the game's).
    enum Arrange { None, Tiled, Floating } arrange = None;
    bool arrangeFixed = false;
    bool operator==(const BarModel &) const = default;
};

// Where a popout opens: under the bar (side false, the popouts' own place), or a detached card
// at `top` whose right edge is `right` (the sidebar's, beside the islands). The sidebar's bar
// (`bar.edge` set) drops it out of its inner edge instead, fused to the bar (hero::BarEdge).
struct PopoutAnchor {
    bool side = false;
    bool leftEdge = false;
    float top = 34, right = -1, left = -1;
    hero::BarEdge bar;
    hero::Attach attach;  // the body a sheet emerges from (the bar, its island)
};

// Where a window minimizes into, output-local: its dock cell, or its tray tile (with the tile's
// look, which the minimize box is drawn to match). Window 0: the home icon (w 0: none). The bar
// knows best: each bar reports these itself whenever one moves (setTiles), so a minimize already
// in flight retargets onto the tile as the bar lays it out.
struct DockTile {
    uint64_t window = 0;
    ms_rect rect{};
    bool tray = false;
    int radius = 0, iconPx = 0;
    Rgba fill{0, 0, 0, 0};
};

// The start tile's glyph (the 9 dots turning into a close), shared by the top bar and the sidebar.
sk_sp<skottie::Animation> appsCloseAnimation(ColorObserver &observer);

// A bar the core slides back over a covering window (a plugin's) is there (to a pixel or two) by then.
inline constexpr uint64_t kRevealMs = 360;

// What the plugin's glue needs of a bar: the compact top bar and the sidebar's islands.
class BarView {
public:
    virtual ~BarView() = default;
    // Each window's minimize target (DockTile), reported when it changes.
    void setTiles(std::function<void(const DockTile &)> f) { tiles_ = std::move(f); }
    virtual void update(const BarModel &model, const Theme &theme) = 0;
    virtual void tick() = 0;
    // The grace before it slides away is over: true if `t` was its timer.
    virtual bool graceOver(ms_handle) { return false; }
    virtual void pointer(double x, double y) = 0;
    virtual void button(bool pressed) = 0;
    virtual void paint(const ms_canvas_target &t) = 0;
    virtual ms_handle canvas() const = 0;
    virtual ms_handle stripCanvas() const { return 0; }  // a bar in two parts: its other one
    virtual uint32_t glass() const { return 0; }        // what shows behind it now (ms_material; tests)
    virtual bool away() const { return false; }          // past its edge: its icons are where nobody sees them
    virtual bool out(const std::string & /*key*/) const { return true; }  // the part with that button is all there: a popout may come (hero::Gate)
    // A bar that slides by its own frames (BarSlide): one step, before the sheets take theirs (Interface::onFrame);
    // and how far off its place it is now (screen px). False: the core moves it, or it never goes.
    virtual void slideFrame() {}
    virtual bool slid(float & /*dx*/, float & /*dy*/) const { return false; }
    // The edge (ms_side) a finger may draw it out of now, 0: none, or it is out. And such a finger: `phase` as
    // ms_gesture_phase, `inward` px off the edge since the last. Drawn out it stays until something else is touched.
    virtual uint32_t touchEdge() const { return 0; }
    virtual void touchDrag(uint32_t /*phase*/, float /*inward*/) {}
    // The button `key` as a popout opens out of it (no such button: only that it waits for the bar).
    hero::Launch launch(const std::string &key) const {
        hero::Launch l;
        ms_rect r{};
        if (!key.empty() && targetRect(key, r)) l.origin = r, l.hasOrigin = true, l.originRadius = targetRadius(key);
        l.key = key;
        return l;
    }
    // Paints `node` if it is one of the bar's canvases (a bar in two parts has more than canvas()).
    virtual bool paintNode(ms_handle node, const ms_canvas_target &t) {
        if (!node || node != canvas()) return false;
        paint(t);
        return true;
    }
    virtual const std::string &hovered() const = 0;
    virtual bool full() const = 0;
    virtual bool catchesInput() const = 0;
    virtual std::string stash() const = 0;
    virtual void adopt(std::string_view stash) = 0;
    virtual void release() = 0;
    // The glass behind the islands (hero::glassMaterial over their boxes); the bar has none.
    virtual void setGlass(const World &) {}
    // A button's box (output px) by its target key, for the popout that grows out of it; false if
    // the bar has no such button (a sidebar's, say).
    virtual bool targetRect(const std::string &, ms_rect &) const { return false; }
    // That button's corner radius (< 0: unknown).
    virtual float targetRadius(const std::string &) const { return -1; }
    // Where the popout for `kind` ("clock", "status", "start", "media") opens, `height` tall.
    virtual PopoutAnchor anchor(const char *, float) const { return {}; }
    // Input the view handles itself (the sidebar's dock menu): true when taken, nothing else
    // sees it. Called before button(), for every press and release.
    virtual bool takeButton(uint32_t /*button*/, bool /*pressed*/) { return false; }
    virtual bool axis(double /*dy*/, int32_t /*v120y*/, uint32_t /*source*/) { return false; }
    virtual bool key(uint32_t /*sym*/) { return false; }
    // A menu of its own is out (the sidebar's dock grown into a panel), and its close (folded
    // back into the dock: another popout is opening).
    virtual bool menuOpen() const { return false; }
    // An icon that drew the fallback may have a file now (another account's agent answered): repaint.
    virtual void iconsChanged() {}
    virtual void closeMenu() {}
    // A minimize's box landed on its dock tile (EVENT:MINIMIZE_LANDED): the tile shows.
    virtual void minimizeLanded(uint64_t /*window*/) {}
    // A minimize's drop touched the tile (the tile shows, its icon not yet: the drop's own icon is
    // on its way into it), and that icon arrived (the tile's own drawn there now, at once).
    virtual void minimizeTouched(uint64_t window) { minimizeLanded(window); }
    virtual void minimizeIconLanded(uint64_t /*window*/) {}
    // A minimize's drop is carrying the window's icon to its tile (from the start): a bar that lays
    // the tile out at once holds that icon back until minimizeIconLanded (the side bar shows the
    // tile only once the drop touches it, and holds it from there).
    virtual void minimizeIconComing(uint64_t /*window*/) {}
    // The core's settled(node): true when it was this view's (its slide came to rest).
    virtual bool settled(ms_handle) { return false; }

protected:
    std::function<void(const DockTile &)> tiles_;
};

class TopBar final : public BarView {
public:
    TopBar(const Host &host, Gpu &gpu, AppIcons::IconPath iconPath);
    ~TopBar();  // its canvas goes

    // The world or the theme changed: lays the bar out again and damages
    // what moved. Creates the canvas on the first call.
    void update(const BarModel &model, const Theme &theme) override;
    // The minute may have turned: damages the clock if it reads differently.
    void tick() override;
    bool graceOver(ms_handle t) override;
    // The pointer (output-local logical px) and buttons, for hover and press.
    void pointer(double x, double y) override;
    void button(bool pressed) override;
    void paint(const ms_canvas_target &t) override;
    ms_handle canvas() const override { return canvas_; }
    // Under the strip; its canvas what sheets emerge from while it shows.
    PopoutAnchor anchor(const char *kind, float height) const override;
    bool settled(ms_handle node) override { return canvas_ && node == canvas_; }
    // The target under the pointer ("" none), and whether the whole bar is
    // drawn here (then the canvas catches the pointer: the shell's bar under
    // it gets no input, and the plugin tells it what was clicked).
    const std::string &hovered() const override { return hovered_; }
    bool targetRect(const std::string &key, ms_rect &out) const override {
        const Target *t = find(key);
        if (!t) return false;
        out = {int32_t(std::lround(t->x)), int32_t(std::lround(t->y)), int32_t(std::lround(t->w)), int32_t(std::lround(t->h))};
        return true;
    }
    // The right edge (logical px) of the status icons; 0 with none.
    void updateReveal();
    bool revealed_ = true;
    void show(bool on);
    bool covered() const { return model_.fullscreenActive || model_.maximizedActive; }
    BarSlide slide_;
    float slidPx_ = 0;      // how far it is up past its place, as last sent
    bool sliding_ = false;  // on its way (or under a finger): its glass is live until it is there
    bool pinned_ = false;   // drawn out by a finger, or tapped: out until something else is touched
    double py_ = 1e9;
    uint64_t hideAt_ = 0;
    ms_handle hideTimer_ = 0;
    float statusRight() const {
        float r = 0;
        for (const Target &t : layout_.targets)
            if (t.key.rfind("status:", 0) == 0) r = std::max(r, t.x + t.w);
        return r;
    }
    bool full() const override { return model_.full; }
    bool catchesInput() const override { return model_.catchInput && revealed_; }
    bool away() const override { return canvas_ && !revealed_; }
    bool out(const std::string &) const override { return !canvas_ || (revealed_ && !sliding_); }
    void slideFrame() override;
    bool slid(float &dx, float &dy) const override { return dx = 0, dy = -slidPx_, canvas_ != 0; }
    uint32_t touchEdge() const override { return canvas_ && model_.catchInput && !revealed_ && !model_.fullscreenActive ? uint32_t(MS_SIDE_TOP) : 0; }
    void touchDrag(uint32_t phase, float inward) override;
    // Milliseconds to the next minute (for the clock's timer).
    static uint32_t msToNextMinute();

    // Handles that outlive a reload (the core keeps nodes): stash and take
    // back, so the next version reuses the canvas and its texture.
    std::string stash() const override;
    void adopt(std::string_view stash) override;
    // Forgets its nodes without destroying them (they were stashed).
    void release() override { canvas_ = 0; material_ = 0; }
    void setGlass(const World &) override;

private:
    uint32_t material_ = 0;
    uint32_t targetMaterial() const;
    void applyMaterial();
    struct Prim {
        enum Kind : uint8_t { Rect, Glyph, Text, Image, Lottie, TrayIcon, State } kind = Rect;  // Image: text is the URL
        float x = 0, y = 0, w = 0, h = 0, radius = 0;
        Rgba color;
        std::string text;
        float size = 0, fill = 0;
        int weight = 400;
        float rotation = 0;
        std::string fadeKey;  // non-empty: the same shape from layout to layout (moves, stretches, fades)
        std::shared_ptr<const svc::SniPixmap> pixmap;
        bool over = false;    // drawn over the app icons (a window's dot, a minimized tile's ring)
        kit::StateGlyph state = {};  // State: `color` is the ground behind it, `fadeKey` its target, `size` opacity (0 -> 1)
        std::optional<Rgba> ink;     // State: optional body colour override
        bool operator==(const Prim &) const = default;
    };
    struct IconPlace {
        std::string appId;
        float x = 0, y = 0, s = 0;
        bool tray = false;  // in the minimized tray (a move between tray and dock runs on the minimize curve)
        bool operator==(const IconPlace &) const = default;
    };
    // Something the pointer can be over: a StateLayer's box.
    struct Target {
        std::string key;  // "start", "pin:<app>", "arrange", "home", "win:<id>", "min:<id>", "clock"
        float x = 0, y = 0, w = 0, h = 0, radius = 0;
        Rgba wash;        // the state layer's colour
        float level = 0;  // the hover wash's alpha (0: Theme.stateHover)
        bool operator==(const Target &) const = default;
    };
    struct Layout {
        std::vector<Prim> left, middle, right;  // right: the status icons, over their washes
        std::map<std::string, IconPlace> icons;  // icon key -> where it goes
        std::vector<Target> targets;             // the left, status and quick segments'
        std::vector<Target> middleTargets;       // the clock, the media button, play
        float leftRight = 0;                     // logical px: the left segment's end
        // A window icon's not-responding badge (key as in `icons`): on or not, and the ground
        // its ring is cut out of.
        struct Badge {
            bool on = false;
            Rgba ground;
            bool operator==(const Badge &) const = default;
        };
        std::map<std::string, Badge> badges;
        bool operator==(const Layout &) const = default;
    };
    // The media button's track: the elided texts, their widths and the button's (the art,
    // the gaps and the text). Kept for the one pushed out when the track changes or the
    // player goes.
    struct TrackInfo {
        std::string title, artist, artUrl;
        float titleW = 0, artistW = 0, w = 0;
        bool playing = false;
    };

    Layout layOut(const BarModel &m) const;
    // The middle segment (the clock, and what's playing), centred.
    std::vector<Prim> middlePrims(const BarModel &m, std::vector<Target> &targets) const;
    TrackInfo measureTrack(const BarMedia &m) const;
    // The middle segment drawn with its motion: the block pushes open and shut, a track
    // change pushes the old info out to the right, and the button's width eases.
    void drawMiddle();
    const Target *find(const std::string &key) const;
    void damage(const std::vector<Prim> &a, const std::vector<Prim> &b);
    void damageMiddle(const std::vector<Prim> &nextMiddle, const std::vector<Target> &nextTargets);
    void damageBox(float x0, float x1);
    void damageMoving();
    void syncCatch(bool force);
    void damageAll();
    // Every window's cell and minimized tile as laid out, to tiles_ (those that moved).
    void reportTiles();
    std::map<uint64_t, DockTile> reported_;

public:
    void iconsChanged() override { damageAll(); }
    void minimizeIconComing(uint64_t window) override;
    void minimizeIconLanded(uint64_t window) override;

private:
    // The icons' motion after a new layout (`before`: the last one's icons).
    void syncIcons(const std::map<std::string, IconPlace> &before);
    void drawIcons();
    // The left segment's shapes (and their ghosts) under the icons, or the ones over them.
    void drawLeft(bool over);
    void draw(const Prim &p, bool ghost = false);

    const Host &host_;
    Gpu &gpu_;
    BarModel model_;
    Theme theme_;
    Layout layout_;
    ms_handle canvas_ = 0;
    void canvasDamage(const ms_rect *r);
    // The icons. A window's key is "w:<id>" in the dock and in the tray alike, so minimizing
    // glides one icon from its cell to its tile; a pin handing over to its first window (and
    // back) glides too, from the other key's place.
    AppIcons icons_;
    struct Drawn {
        SkPoint c{0, 0};  // its centre and size as last drawn
        float s = 0;
    };
    struct Glide {
        SkPoint from{0, 0};
        float fromS = 0, bow = 0;
        const char *curve = "standard";
    };
    std::map<std::string, Drawn> drawn_;
    std::map<std::string, Glide> glides_;
    // An icon that left: fading out where it was, sliding (dx, dy: by its size, as it fades)
    // toward where it went, or shrinking in place (0, 0).
    struct IconGhost {
        IconPlace place;
        float dx = 0, dy = 0;
    };
    std::map<std::string, IconGhost> iconGhosts_;
    std::map<std::string, uint64_t> heldIcons_;    // tray icons ("w:<id>") held back while a drop carries them in (since, ms)
    std::map<std::string, SkPoint> enters_;        // arriving icons: the side they slide in from
    std::map<std::string, Prim> ghosts_;           // keyed shapes that left the layout, fading out
    bool iconsSeen_ = false;                       // the first placement (or a reload's) doesn't animate
    int32_t texW_ = 0, texH_ = 0;
    bool placed_ = false;
    // Hover and press are the kit's (a Ui frame's regions): the target under the pointer.
    std::string hovered_;
    kit::Ui ui_;
    std::vector<std::array<int, 4>> catch_;  // where the canvas takes the pointer (what is drawn)
    // Album art by URL (file:// only; decoded once, kept while shown).
    std::map<std::string, sk_sp<SkImage>> art_;
    std::optional<TrackInfo> trackOut_;  // the track pushed out (a change), or the last one while the block closes
    float midX0_ = 0.f, midX1_ = 0.f;
    float prevMidX0_ = 0.f, prevMidX1_ = 0.f;
    // Skottie Lottie animations: launcher apps/close morph.
    std::unique_ptr<ColorObserver> appsCloseObserver_;
    sk_sp<skottie::Animation> appsCloseAnim_;
};

}  // namespace stillwater::ui
