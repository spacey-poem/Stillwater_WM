// A bar widget's popout: a card out of its bar button (ui/popout_frame.hpp, as the tray menu's),
// holding the plugin's popout surface (bar-widget.popout). Only one is open at a time
// (Host::Impl::popout). The interface layer routes the canvas's paint, the pointer, the buttons
// and the keys to it (glue/topbar_glue.cpp, through Host::popout()).
//
//   open     a click on the button; the surface's object is made at the first paint
//   keys     every key while it is open: a text field's, else the plugin's; Escape closes
//   close    the button again, a press outside, Escape, the plugin (surface.close) or its end;
//            the plugin's object is dropped at once, the card fades out on its own
#pragma once

#include "ext/ext_internal.hpp"
#include "ui/hero.hpp"
#include "ui/popout_frame.hpp"

namespace stillwater::ext {

class Popout {
public:
    Popout(const stillwater::Host &host, ui::Gpu &gpu, Instance &inst, const plugins::BarWidgetDecl &d);
    ~Popout();
    Popout(const Popout &) = delete;
    Popout &operator=(const Popout &) = delete;

    // "ext:<package>/<widget>", the bar button's key.
    const std::string &key() const { return key_; }
    Instance *instance() const { return inst_; }
    bool isOpen() const { return open_; }
    ms_handle canvas() const { return canvas_; }
    ms_rect box() const;
    // The plugin asked to close (surface.close).
    bool closeAsked() const { return surface_ && surface_->closeAsked; }

    void open(const ui::PopoutFrame &cfg, const ui::hero::Launch &l);
    // Drops the plugin's object (not from inside one of its calls: Host defers it).
    void close();
    // The plugin is gone: nothing of it is touched again.
    void orphan();
    void update(const ui::PopoutFrame &cfg);
    void setGlass(uint32_t material);

    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool key(uint32_t sym, uint32_t mods);
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void paint(const ms_canvas_target &t);

private:
    void destroyNode();
    void dropSurface();
    void damage();
    bool contains(double x, double y) const;

    const stillwater::Host &host_;
    ui::Gpu &gpu_;
    Instance *inst_;
    plugins::BarWidgetDecl decl_;
    std::string key_;
    Surface *surface_ = nullptr;  // in inst_->surfaces while open
    ui::PopoutFrame cfg_;
    ui::hero::Sheet sheet_;
    ui::hero::Launch launch_{};
    kit::Ui ui_;
    ms_handle canvas_ = 0, closeTimer_ = 0;
    bool open_ = false, closing_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;
    float x_ = 0, y_ = 0, w_ = 360, h_ = 440;
    double px_ = -1e4, py_ = -1e4;
};

}  // namespace stillwater::ext
