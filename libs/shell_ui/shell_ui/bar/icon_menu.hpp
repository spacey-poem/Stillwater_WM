// The menu of a bar's app icon (a window, a pin, home), drawn by the plugin with Skia: a card over the
// icon that was right-clicked (under it on the top bar, beside it on a side bar), what is in it the
// dock menu's (shell_ui/bar/dock_menu.hpp). The islands have the same menu grown out of the dock (shell_ui/bar/sidebar.cpp).
#pragma once

#include "stillwater/plugin.hpp"
#include "shell_ui/base/app_icons.hpp"
#include "shell_ui/bar/dock_menu.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/ui.hpp"
#include "shell_ui/base/popout_frame.hpp"

#include <functional>
#include <string>

namespace stillwater::ui {

class Gpu;

struct IconMenuConfig : PopoutFrame {
    DockMenuConfig menu;
    bool desktopGlyph = false;  // home's picture is the desktop glyph, as on the bottom bar
    bool operator==(const IconMenuConfig &) const = default;
};

class IconMenu {
public:
    IconMenu(const Host &host, Gpu &gpu, AppIcons::IconPath iconPath);
    ~IconMenu();
    // It has closed before an action is handed on.
    void setHandler(std::function<void(const ShellAction &)> h) { handler_ = std::move(h); }

    bool isOpen() const { return open_; }
    const std::string &key() const { return key_; }  // the bar's icon it is for ("win:12")
    // Out of the bar's icon `key`; `kind` and `id` as DockMenu::setTarget has them.
    void open(const std::string &key, const std::string &kind, const std::string &id, const hero::Launch &l);
    void close();
    void update(const IconMenuConfig &cfg);
    ms_rect box() const;
    void setGlass(uint32_t material);
    bool confirming() const { return menu_.confirming(); }

    void pointer(double x, double y);
    // True when the press or release is its own; a press outside closes it (and isn't).
    bool button(uint32_t button, bool pressed);
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym);
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

private:
    void destroyNode();
    float height();
    void place();
    void replace();  // its height may have changed
    bool contains(double x, double y) const;

    const Host &host_;
    Gpu &gpu_;
    IconMenuConfig cfg_;
    hero::Sheet heroSheet_;
    hero::Launch launch_;
    kit::Ui ui_, measure_;
    AppIcons icons_;
    DockMenu menu_;
    std::function<void(const ShellAction &)> handler_;
    ms_handle canvas_ = 0, closeTimer_ = 0;
    std::string key_;
    bool open_ = false, closing_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;
    float x_ = 0, y_ = 0, h_ = 0;
    double px_ = -1e4, py_ = -1e4;
};

}  // namespace stillwater::ui
