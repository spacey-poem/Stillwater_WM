// A plugin's bar style (docs/plugins.md, phase 4): the manifest's `barStyles` entry as a registry
// entry (bar::BarStylePlugin, styles/bar_style_registry.hpp) whose bar is a WasmBarView, the
// plugin's `bar-style.bar` resource behind ui::BarView. The rest of the interface layer treats it
// as any style: SET_BAR_STYLE, the popout frames (anchor()), the target keys (hovered(),
// targetRect()).
//
//   ids        "ext-<package id, dots as dashes>-<style id>" (styleIdFor), what shell_layout.conf
//              keeps as style=...
//   input      bar-state, made from BarModel and sent only when it differs from the last sent
//   drawing    each paint is recorded to a picture; the canvas replays it until the plugin
//              invalidates, asks for frames (surface.request-frame), or the state, size, theme or a
//              control's hover changes
//   placement  the manifest's edge (a mirrorable side style: Settings' bar edge) and thickness;
//              the popouts drop out of its inner edge (fused) or are cards beside it (island)
//   failure    a trap, a disable or a reload takes the style out of the registry; the interface
//              layer then builds its family's built-in bar until the plugin is back (ext_glue.cpp)
//   sealed     every third party's style (and a system one that asks: "sealed" in the manifest):
//              the plugin paints only the bar's look and is told only its size, scale, edge and the
//              overview/fullscreen states; it gets no pointer, no targets. The host lays out and
//              draws, over the plugin's picture and in the person's theme: start | the apps (pins,
//              running, minimized) | status icons, shortcuts, clock | notifications. The manifest's
//              hints (icon size, spacing, radius, padding, indicator) shape that layout. A bottom bar,
//              43-64 px (the built-in bottom bar is 42 at most).
#pragma once

#include "shell_ui/base/frame_style.hpp"
#include "ext/ext_internal.hpp"
#include "ext/ext_host.hpp"
#include "stillwater/bar_style.hpp"

#include "include/core/SkPicture.h"
#include "shell_ui/base/app_icons.hpp"
#include "shell_ui/base/glass_still.hpp"

#include <memory>

namespace stillwater::ext {

std::string styleIdFor(const std::string &packageId, const std::string &styleId);

// The registry's entry for one of a plugin's styles (owned by its Instance).
class BarStyle final : public bar::BarStylePlugin {
public:
    BarStyle(Instance &inst, const plugins::BarStyleDecl &d) : inst_(inst), decl_(d) {}
    std::string version() const override { return inst_.pkg.manifest.version; }
    bar::BarStyleSpec spec() const override;
    // Null when the plugin isn't running (the host falls back to the built-in).
    ui::BarView *create(const bar::BarStyleContext &ctx) override;

private:
    Instance &inst_;
    plugins::BarStyleDecl decl_;
};

class WasmBarView final : public ui::BarView, public ui::FramePainter {
public:
    WasmBarView(const bar::BarStyleContext &ctx, Instance &inst, const plugins::BarStyleDecl &d, const bar::BarStyleSpec &spec);
    ~WasmBarView() override;

    void update(const ui::BarModel &model, const ui::Theme &theme) override;
    void tick() override;
    void pointer(double x, double y) override;
    void button(bool pressed) override;
    bool axis(double dy, int32_t v120y, uint32_t source) override;
    void paint(const ms_canvas_target &t) override { paintNode(canvas_, t); }
    bool paintNode(ms_handle node, const ms_canvas_target &t) override;
    ms_handle canvas() const override { return canvas_; }
    ms_handle stripCanvas() const override { return stripCanvas_; }
    bool away() const override { return !revealed_; }
    bool out(const std::string &key) const override;
    // (The core moves this one: it comes out once the finger went far enough, not with it.)
    uint32_t touchEdge() const override;
    void touchDrag(uint32_t phase, float inward) override;
    uint32_t glass() const override { return material_; }
    // The focused app's menu titles: whether it is to be told them (it draws its content, "menus.read"), and has them up.
    bool wantsMenus() const { return drawsContent() && (inst_->perms & plugins::PermMenusRead); }
    bool showsMenus() const;
    const std::string &hovered() const override { return hovered_; }
    bool full() const override { return model_.full; }
    bool catchesInput() const override { return canvas_ && model_.catchInput && (revealed_ || (strip() && stripShown_)); }
    // "wasm <canvas> <the plugin bar's stash, hex>"
    std::string stash() const override;
    void adopt(std::string_view stash) override;
    void release() override { canvas_ = stripCanvas_ = dockGlass_ = 0, material_ = 0; }
    void setGlass(const World &) override;
    bool targetRect(const std::string &key, ms_rect &out) const override;
    float targetRadius(const std::string &key) const override;
    ui::PopoutAnchor anchor(const char *kind, float height) const override;
    bool settled(ms_handle node) override;
    bool timer(ms_handle t);  // its grace before it hides

    const std::string &styleId() const { return spec_.id; }
    // The system's popout `kind`, if this style draws it and may now (its size), else null.
    const std::pair<float, float> *drawsPopout(const std::string &kind) const;
    const auto &hints() const { return decl_.hints; }
    // Windows on their way into the bar and back (window-motion; Host's are these, ext_host.hpp).
    uint32_t flightMs(bool minimizing) const;
    void flightGlass(ms_handle flight, uint32_t material);
    const std::optional<PopoutLook> &popoutLook() const { return popoutLook_; }
    uint32_t popoutMs(bool closing) const;  // a popout's, 0: the host's own way
    // What a popout from the bar's button at `r` comes out of: a window's icon, not its title too.
    ms_rect launchTile(const ms_rect &r) const;
    ms_handle flightOpen(const WindowFlight &f);
    bool flightStep(ms_handle flight, float t);
    void flightAim(ms_handle flight, const ms_rect &box, const ms_rect &tile);
    void flightClose(ms_handle flight);
    bool flightPaint(ms_handle node, const ms_canvas_target &t);
    Instance &instance() const { return *inst_; }
    // bar-layout (swr_host.bar_layout): SLOTS, PLACE, SCROLL for this bar's surface. < 0 refused.
    int32_t layoutOp(uint32_t op, const uint8_t *in, size_t len, swr_out *out);

private:
    struct Cell;
    enum class Edge { Top, Bottom, Left, Right };
    Edge edge() const;
    ms_rect rect() const;  // the bar on the output (logical px), where it rests when it is out
    // A bar in two parts (manifest sealed.strip): one surface, strip() + the bar high. Its first strip() px are
    // shown along the screen's top, on a canvas of their own with nothing behind them; the rest, at rect(), is
    // the dock, whose glass is only where the plugin's outline is (window-motion.draw-glass while it paints the
    // bar). All that is kept of the slots is in the surface's own coordinates; these go between them and the screen.
    int strip() const { return layout() && spec_.edge == bar::StyleEdge::Bottom ? decl_.hints.strip : 0; }
    // Between the two: room for the dock's icons to grow into, at the top of the dock's canvas.
    int headroom() const { return strip() ? decl_.hints.headroom : 0; }
    float barW() const { return float(rect().w); }
    float barH() const { return float(rect().h + strip()); }
    ms_rect origin(float y) const;                                  // where on the screen the surface's 0,0 is, for what is at `y`
    ms_rect onScreen(const kit::Box &b) const;
    bool toBar(double x, double y, float &lx, float &ly) const;     // false: on neither part, or that part is away
    void placeStrip(bool fresh);
    void updateStrip();
    void setDockGlass();
    void glassInside(ms_handle node, std::vector<swr_point> &o, float radius, uint32_t material, float alpha);
    ms_handle stripCanvas_ = 0, dockGlass_ = 0;
    bool stripShown_ = true;
    uint64_t revealedAt_ = 0, stripAt_ = 0;  // on their way out since (0: there)
    bool dockGlassDirty_ = false;
    ms_rect dockGlassAt_{};  // where it was sent last (it may be on its way there)
    std::vector<swr_point> dockOutline_, dockOutlineNew_;  // in the dock's canvas
    // Away over a maximized or full-screen window, back for the pointer at its edge (not over a full-screen
    // one), while it is on the bar and while something is open from it: as the built-in bars (ui::TopBar).
    bool covered() const { return model_.fullscreenActive || model_.maximizedActive; }
    ms_rect shownRect() const;  // rect(), or past its edge while away
    // What keeps it away: a covering window, or being one that floats. Its popouts hold it out; a floating one only
    // if it was out already, or the start panel comes (a popout of the strip's is no reason, nor for the dock of a bar
    // in two parts).
    bool hides() const {
        if (model_.floats) return !model_.startOpen && !(model_.held && revealed_);
        if (strip()) return covered() && !model_.startOpen && !(model_.held && revealed_);
        return covered() && !model_.held;
    }
    ms_rect dockBox() const;  // where the bar is, in its canvas: a dock's pill, else all of it
    // A cell without what it has over the dock (an icon grown out of it): where things come from and land.
    kit::Box restBox(const Cell &c) const;
    std::vector<ms_rect> dockRects() const;  // what takes the pointer, in its canvas: the dock, and the cells that stick out of it
    void updateReveal();
    void reveal(bool on);
    void syncCatch();
    bool revealed_ = true;
    ms_handle hideTimer_ = 0;   // the grace after the pointer left
    bool wasSummoned_ = false;  // out for a swipe, a drag...: it stays a little longer after
    uint64_t liveUntil_ = 0;    // live glass until the slide away lands
    // A drag brings a floating bar out for its icons; held on for long with no other workspace come to, it is what's
    // under the bar that is wanted: the bar goes, until the pointer comes to its edge anew.
    ms_handle dragTimer_ = 0;
    bool dragTired_ = false, dragEdge_ = false;  // dragEdge_: the pointer is still at the edge from before
    bool wasDragging_ = false;
    uint64_t dragWorkspace_ = 0;
    void dragSync();
    bool atEdge() const;
    void ensureObject();
    void send(bool force);
    std::string clockText() const;
    void damage();
    void invalidate() {
        dirty_ = true;
        damage();
    }
    void applyMaterial();
    void pointerEvent(uint32_t kind, float x, float y, uint32_t button = 0, float dy = 0);

    const stillwater::Host &host_;
    ui::Gpu &gpu_;
    Instance *inst_;
    plugins::BarStyleDecl decl_;
    bar::BarStyleSpec spec_;
    Surface *surface_ = nullptr;
    ms_handle canvas_ = 0;
    uint32_t material_ = 0;
    bool placed_ = false;
    ms_rect placedRect_{};
    ui::BarModel model_;
    ui::Theme theme_;
    bool themed_ = false;
    kit::Ui ui_;
    sk_sp<SkPicture> picture_;
    // Frames (shell_ui/base/frame_style.hpp; manifest sealed.frames): recorded with the bar's own picture, never
    // on demand. painting_ is what bar-layout.painting answers during a paint (0 the bar).
    bool drawFrame(SkCanvas *c, ui::FrameKind kind, const SkRect &box) const override;
    void recordFrames();
    bool paintsFrames() const;
    uint32_t painting_ = 0;
    // The flights, each a canvas of its own. The window's picture is the core's (a SNAPSHOT node never shown);
    // its corners rounded in a copy on the GPU. The plugin never holds either: draw-window draws from it.
    struct Flying {
        WindowFlight f;
        ms_handle snap = 0;
        bool borrowed = false;  // snap is the core's closing node (WindowFlight::snapshot): never destroyed here
        ms_rect area{};  // the canvas on the screen
        kit::Box tile{};  // where its icon is on the bar now (screen px): followed as the bar moves it
        float t = 0;
        uint32_t steps = 0;
        bool fresh = true;   // the copy is to be made (again)
        bool failed = false;
        sk_sp<SkImage> picture;
        // Its glass, rim and shadow, in outline (draw-glass): a canvas as large as the flight's, under it. What
        // draw-window draws goes in there, so the edge's light lies over it, as on a window or a card at rest.
        ms_handle body = 0;
        std::vector<swr_point> outline;        // of this paint, canvas px; empty: none drawn
        std::optional<ms_glass_look> look;     // of this paint: the popout's glass on the way (flight-look)
        float bodyAlpha = 1, glassAlpha = 1;   // with the window's own opacity; as the plugin gave it
        bool square = false;                   // the picture's corners are whole: the outline cuts them
        // This step's paint, recorded once by whichever canvas is painted first.
        bool due = true;
        sk_sp<SkPicture> over, inside;
        SkCanvas *in = nullptr;                // recording `inside`
        const SkPicture *shows = nullptr;  // a popout's, copied into picture
        // It in the bars' own glass, for one flying over them at a window's height (a popout is over them for
        // good): the picture as this step's draw-window calls bend it, canvas px.
        struct Bent {
            std::vector<ui::StillVertex> v;
            std::vector<uint16_t> i;
            float alpha = 1;
        };
        std::unique_ptr<ui::GlassStill> still;
        std::vector<Bent> bent;
    };
    std::optional<PopoutLook> popoutLook_;
    int32_t lookOp(const uint8_t *in, size_t len);
    void flightBody(Flying &fl);
    void homeTile(kit::Ui &ui, float cx, float cy, float px) const;
    void arrangeTile(kit::Ui &ui, float cx, float cy, float px) const;
    void flightRecord(SkCanvas *gpu, Flying &fl);
    void flightDamage(ms_handle node, Flying &fl);
    uint32_t lengthOf(const WindowFlight &f) const { return f.popout || f.asPopout ? popoutMs(f.minimizing) : flightMs(f.minimizing); }
    std::map<ms_handle, Flying> flights_;
    Flying *flying_ = nullptr;  // the one being painted
    bool glassFlights_ = false;  // the style gives outlines
    int slowFlights_ = 0;       // its paints over the limit in a row
    bool flightsOff_ = false;   // too slow: the host's own until the style is built again
    void placeFlight(ms_handle node, Flying &fl);
    // A window's icon on the bar now, on the screen: a square round it, its size, and its cell's place.
    bool iconOf(uint64_t window, kit::Box &out, float &px, kit::Box *cell = nullptr) const;
    std::map<uint32_t, SkRect> drawnIcons_;  // by handle: where the last paint drew each app's icon (in the bar)
    void flightPicture(SkCanvas *c, Flying &fl);
    void flightDrop(ms_handle node, Flying &fl);
    int32_t flightOp(uint32_t op, const uint8_t *in, size_t len, swr_out *out);
    sk_sp<SkPicture> launcherFrame_;
    sk_sp<SkImage> popoutFrame_, cardFrame_;  // canonical size, 2x, nine-sliced
    bool dirty_ = true;
    std::string sent_;       // the last bar-state sent, flattened (the diff)
    std::string clock_;      // the clock in the last state
    std::string stashBytes_; // the plugin bar's stash, for its constructor
    std::string hovered_;
    bool inside_ = false;
    double px_ = -1e4, py_ = -1e4;
    float drawn_ = 0;      // how far a finger has drawn at its edge
    bool pinned_ = false;  // out by one: until something else is touched

    // ---- sealed: the host's own layout over the plugin's look ----
    struct Cell {
        enum Kind { Start, App, Status, Shortcut, Clock, Notify, Menu } kind = App;
        std::string key;    // its target key: start, win:<id>, min:<id>, pin:<app>, status:<key>, sc:<id>, clock
        std::string icon;   // an app id (App), a glyph or picture (the rest)
        uint64_t window = 0;
        bool focused = false, minimized = false, open = false, running = false;
        ui::Rgba color{};   // a status icon's own
        float x = 0, y = 0, w = 0, h = 0;  // in the bar (logical px)
        // bar-layout: what the plugin is told (handle, group, pinned) and where it put the cell.
        uint32_t handle = 0, group = 0;
        bool pinned = false;
        std::string status;      // a status cell's key
        // A tray icon's picture: its name, its theme's folder, or its own pixels.
        bool tray = false, attention = false;  // (attention: its program asks for the person)
        std::string trayName, trayTheme;
        std::shared_ptr<const svc::SniPixmap> trayPixels;
        std::string label;       // the clock's text, an input source's letters (looks)
        bool active = false;     // an app on the workspace shown
        bool home = false;       // the desktop's tile (an App slot with no window, key "home")
        bool arrange = false;    // full UI mode's button (an App slot too, key "arrange": ui::BarModel::arrange)
        float defX = 0;          // the host's own place: the slots' order
        bool shown = true, scrolls = false;
        float iconSize = 0, opacity = 1;
        // A plugin's bar widget ("<package>/<widget>") and its snapshot: a confined bar's to read.
        // Its size is the host's (fixW x fixH): a placement only moves it.
        std::string widget;
        std::vector<std::pair<std::string, std::string>> data;
        float fixW = 0, fixH = 0;
        int menu = 0;  // a Menu's kind (ui::BarModel::MenuTitle)
    };
    void drawTray(ui::kit::Ui &ui, const Cell &c, float cx, float cy, float px, float platePx, ui::Rgba ink);
    bool sealed_ = false;
    std::vector<Cell> cells_;
    float cellY_ = 0, cellH_ = 0;
    std::unique_ptr<ui::AppIcons> icons_;
    kit::Ui hostUi_;
    sk_sp<SkPicture> hostPicture_;
    bool hostDirty_ = true;
    std::map<uint64_t, std::pair<ms_rect, bool>> tilesSent_;  // (minimized or a floating container)
    void layoutSealed();
    void applyPlacements();
    void sendTiles();
    kit::Box boxOf(const Cell &c) const;  // where it is now (a scrolling one moved by scroll_)
    bool layout() const { return sealed_ && decl_.hints.layout; }
    // The plugin draws what is in the slots (bar-layout.draws-content), once it has placed them.
    bool drawsContent() const;
    int32_t drawSlot(const uint8_t *in, size_t len);
    std::string pressed_;        // the target the button went down on
    bool iconsWaiting_ = false;  // draw-slot met an icon still loading: paint again
    bool framesDirty_ = true;
    // bar-layout state
    struct Placement {
        float x = 0, y = 0, w = 0, h = 0, icon = 0, opacity = 1;
        bool scrolls = false;
    };
    std::map<std::string, uint32_t> handles_;  // a cell's identity -> its handle
    uint32_t nextHandle_ = 1;
    std::map<uint32_t, Placement> placements_;
    bool placedOnce_ = false;
    bool flowVertical_ = false, flowScroll_ = false;
    kit::Box scrollArea_{};
    float scroll_ = 0, scrollMax_ = 0;
    bool pointerToPlugin_ = false;  // a laid-out bar that can't reach the network: told where the pointer is
    std::string packIcon(const std::string &glyph) const;
    void recordSealed(float w, float h);
    const Cell *cellAt(float x, float y) const;
    const Cell *cellFor(const std::string &key) const;
    float cellRadius() const;
};

}  // namespace stillwater::ext
