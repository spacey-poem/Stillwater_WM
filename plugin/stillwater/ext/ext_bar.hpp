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
#pragma once

#include "ext/ext_internal.hpp"
#include "stillwater/bar_style.hpp"

#include "include/core/SkPicture.h"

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

class WasmBarView final : public ui::BarView {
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
    ui::PopoutAnchor anchor(const char *kind, float height) const override;
    bool settled(ms_handle node) override { return node && node == canvas_; }

    const std::string &styleId() const { return spec_.id; }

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
    bool dirty_ = true;
    std::string sent_;       // the last bar-state sent, flattened (the diff)
    std::string clock_;      // the clock in the last state
    std::string stashBytes_; // the plugin bar's stash, for its constructor
    std::string hovered_;
    bool inside_ = false;
    double px_ = -1e4, py_ = -1e4;
};

}  // namespace stillwater::ext
