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

#include "ui/frame_style.hpp"
#include "ext/ext_internal.hpp"
#include "stillwater/bar_style.hpp"

#include "include/core/SkPicture.h"
#include "ui/app_icons.hpp"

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
    void paint(const ms_canvas_target &t) override;
    ms_handle canvas() const override { return canvas_; }
    const std::string &hovered() const override { return hovered_; }
    bool full() const override { return model_.full; }
    bool catchesInput() const override { return canvas_ && model_.catchInput; }
    // "wasm <canvas> <the plugin bar's stash, hex>"
    std::string stash() const override;
    void adopt(std::string_view stash) override;
    void release() override { canvas_ = 0, material_ = 0; }
    void setGlass(const World &) override;
    bool targetRect(const std::string &key, ms_rect &out) const override;
    float targetRadius(const std::string &key) const override;
    ui::PopoutAnchor anchor(const char *kind, float height) const override;
    bool settled(ms_handle node) override { return node && node == canvas_; }

    const std::string &styleId() const { return spec_.id; }
    // bar-layout (swr_host.bar_layout): SLOTS, PLACE, SCROLL for this bar's surface. < 0 refused.
    int32_t layoutOp(uint32_t op, const uint8_t *in, size_t len, swr_out *out);

private:
    enum class Edge { Top, Bottom, Left, Right };
    Edge edge() const;
    ms_rect rect() const;  // the bar on the output (logical px)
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
    // Frames (ui/frame_style.hpp; manifest sealed.frames): recorded with the bar's own picture, never
    // on demand. painting_ is what bar-layout.painting answers during a paint (0 the bar).
    bool drawFrame(SkCanvas *c, ui::FrameKind kind, const SkRect &box) const override;
    void recordFrames();
    bool paintsFrames() const;
    uint32_t painting_ = 0;
    sk_sp<SkPicture> launcherFrame_;
    sk_sp<SkImage> popoutFrame_, cardFrame_;  // canonical size, 2x, nine-sliced
    bool dirty_ = true;
    std::string sent_;       // the last bar-state sent, flattened (the diff)
    std::string clock_;      // the clock in the last state
    std::string stashBytes_; // the plugin bar's stash, for its constructor
    std::string hovered_;
    bool inside_ = false;
    double px_ = -1e4, py_ = -1e4;

    // ---- sealed: the host's own layout over the plugin's look ----
    struct Cell {
        enum Kind { Start, App, Status, Shortcut, Clock, Notify } kind = App;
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
        float defX = 0;          // the host's own place: the slots' order
        bool shown = true, scrolls = false;
        float iconSize = 0, opacity = 1;
        // A plugin's bar widget ("<package>/<widget>") and its snapshot: an offline bar's to read.
        // Its size is the host's (fixW x fixH): a placement only moves it.
        std::string widget;
        std::vector<std::pair<std::string, std::string>> data;
        float fixW = 0, fixH = 0;
    };
    bool sealed_ = false;
    std::vector<Cell> cells_;
    float cellY_ = 0, cellH_ = 0;
    std::unique_ptr<ui::AppIcons> icons_;
    kit::Ui hostUi_;
    sk_sp<SkPicture> hostPicture_;
    bool hostDirty_ = true;
    std::map<uint64_t, ms_rect> tilesSent_;
    void layoutSealed();
    void applyPlacements();
    void sendTiles();
    kit::Box boxOf(const Cell &c) const;  // where it is now (a scrolling one moved by scroll_)
    bool layout() const { return sealed_ && decl_.hints.layout; }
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
