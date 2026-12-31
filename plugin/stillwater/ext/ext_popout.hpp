// A bar widget's popout: a card out of its bar button (shell_ui/base/popout_frame.hpp, as the tray menu's),
// holding the plugin's popout surface (bar-widget.popout). Only one is open at a time
// (Host::Impl::popout). The interface layer routes the canvas's paint, the pointer, the buttons
// and the keys to it (glue/topbar_glue.cpp, through Host::popout()).
//
//   open     a click on the button; the surface's object is made at the first paint
//   keys     every key while it is open: a text field's, else the plugin's; Escape closes
//   close    the button again, a press outside, Escape, the plugin (surface.close) or its end;
//            the plugin's object is dropped at once, the card fades out on its own
//   text drags  in and out of it (plugins/draw.hpp): a drag held over its bar button opens it
//            (glue/drag_hover_glue.cpp)
#pragma once

#include "ext/ext_internal.hpp"
#include "shell_ui/base/dnd.hpp"
#include "shell_ui/base/hero.hpp"
#include "shell_ui/base/popout_frame.hpp"

#include "include/core/SkPicture.h"

#include <functional>

namespace stillwater::ext {

class Popout final : public ui::DropTarget, public ui::DragSource {
public:
    // `dnd` may be null (no drag and drop).
    Popout(const stillwater::Host &host, ui::Gpu &gpu, ui::Dnd *dnd, Instance &inst, const plugins::BarWidgetDecl &d);
    ~Popout() override;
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

    // `hidden`: a bar draws it coming out (Host::Impl::Pour); it is there for the pointer already, seen from landed().
    // `still`: there at once (the menu of the title beside).
    void open(const ui::PopoutFrame &cfg, const ui::hero::Launch &l, bool hidden = false, bool still = false);
    void landed();
    void dress(const std::optional<PopoutLook> &look) { look_ = look; }  // before open()
    const std::optional<PopoutLook> &look() const { return look_; }
    // Of glass of its own: also where cards are opaque, but not where glass is off.
    bool dressed() const { return look_ && cfg_.theme.glass; }
    // An app's menu taking the place of the one of the title beside it (or changing its size): its glass moves from where
    // that was to its own box, one's content fading into the other's. `ms` 0: at once.
    struct Glide {
        ui::kit::Box box;             // as it shows now, screen px
        sk_sp<SkPicture> content;     // without its ground
        uint32_t glass = MS_MATERIAL_NONE;
    };
    Glide glideFrom() const;
    void glide(uint32_t ms, const Glide *from);
    // Asked as it closes: true when a bar draws it going, and the card is gone at once.
    std::function<bool()> poursAway;
    // What it shows, painted anew if something changed; as last painted.
    sk_sp<SkPicture> picture();
    const sk_sp<SkPicture> &lastPicture() const { return picture_; }
    const ui::PopoutFrame &frame() const { return cfg_; }
    const ui::hero::Launch &launch() const { return launch_; }
    // Drops the plugin's object (not from inside one of its calls: Host defers it).
    void close();
    // The plugin is gone: nothing of it is touched again.
    void orphan();
    void update(const ui::PopoutFrame &cfg);
    // The room for it changed (the on-screen keyboard, a monitor turned): by its button again, where that is now.
    void again(const ui::hero::Launch &l);
    void setGlass(uint32_t material);
    uint32_t glass() const { return material_; }
    // The text field in it that has the keyboard (for the on-screen keyboard).
    plugins::draw::Typed typed() const { return open_ && surface_ ? plugins::draw::typed(*surface_) : plugins::draw::Typed{}; }
    void resize(float width, float height);  // it stays at the bar
    // bar-layout.fit-popout: a bar's own popout as large as what is in it, once no call runs (fit()).
    bool wantSize(const Surface &s, float width, float height);
    void fit();

    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym, uint32_t mods);
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void paint(const ms_canvas_target &t);

    uint32_t dndOver(double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime) override;
    void dndLeave() override;
    void dndDrop(double x, double y, std::string_view mime, std::string_view data, uint32_t action, bool own) override;
    void dndEnd(bool dropped, uint32_t action) override;
    // A press in surface `s` became a text drag (Owner::startTextDrag); false if `s` isn't this popout's.
    bool startTextDrag(const Surface &s, const std::string &text, const kit::Box &box, float hotX, float hotY);

private:
    ms_rect place();  // w_, h_ and where that goes
    void put(const ms_rect &r);
    void destroyNode();
    void dropSurface();
    void damage();  // the plugin draws it again
    void show();    // the canvas alone
    bool contains(double x, double y) const;
    void allowAct();  // the person's own input reached it: system.act may answer (Instance::allowAct)
    void tell(uint32_t kind, float dy = 0);  // swr_pointer_kind, at the pointer

    const stillwater::Host &host_;
    ui::Gpu &gpu_;
    ui::Dnd *dnd_;
    Instance *inst_;
    plugins::BarWidgetDecl decl_;
    std::string key_;
    Surface *surface_ = nullptr;  // in inst_->surfaces while open
    ui::PopoutFrame cfg_;
    ui::hero::Sheet sheet_;
    ui::hero::Launch launch_{};
    float mostW_ = 0, most_ = 0, wantW_ = 0, want_ = 0;  // the manifest's size, the one asked for (0: none)
    void glideTo(const kit::Box &from, const ms_rect &to);
    void glideStep();
    void glideEnd();
    uint32_t glideMs_ = 0;
    ms_handle glideTimer_ = 0;       // while it is under way
    uint64_t glideAt_ = 0, fadeAt_ = 0;
    kit::Box glideFrom_, glideBox_;  // where it began, where it is; screen px
    ms_rect glideArea_{};            // the canvas meanwhile: both ends
    sk_sp<SkPicture> glideOld_, content_;
    SkColor4f ground_{};
    void ground(SkCanvas *c, float w, float h) const;
    bool appMenu_ = false;       // the focused app's menu, under its title
    kit::Ui ui_;
    ms_handle canvas_ = 0, closeTimer_ = 0;
    bool open_ = false, closing_ = false, hidden_ = false;
    sk_sp<SkPicture> picture_;
    bool stale_ = true;
    uint32_t material_ = MS_MATERIAL_NONE;
    std::optional<PopoutLook> look_;
    float x_ = 0, y_ = 0, w_ = 360, h_ = 440;
    double px_ = -1e4, py_ = -1e4;
    bool inside_ = false;  // the plugin was told the pointer is over it
    uint32_t held_ = 0;    // buttons pressed on it: it hears the motion until they are let go
};

}  // namespace stillwater::ext
