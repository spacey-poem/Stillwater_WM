// The menu of a bar's app icon (shell_ui/bar/icon_menu.hpp) as a part of its own: a right click on an icon opens
// it, on the same icon again shuts it, on another moves it there. It is handed the windows and the app
// list and tells what was picked.
#ifndef STILLWATER_PARTS_ICON_MENU_PART_HPP
#define STILLWATER_PARTS_ICON_MENU_PART_HPP

#ifdef MYSHELL_HAVE_SKIA

#include "shell_ui/bar/icon_menu.hpp"

#include <functional>
#include <string>

namespace stillwater::iface {

class IconMenuPart {
public:
    IconMenuPart(const Host &host, ui::Gpu &gpu, ui::AppIcons::IconPath icons, std::function<void(const ui::ShellAction &)> act) : menu_(host, gpu, std::move(icons)) {
        menu_.setHandler(std::move(act));
    }
    bool isOpen() const { return menu_.isOpen(); }
    bool held() const { return menu_.isOpen() || menu_.canvas(); }  // it hangs from the bar still
    const std::string &key() const { return menu_.key(); }
    ms_rect box() const { return menu_.box(); }
    bool confirming() const { return menu_.confirming(); }
    void close() { menu_.close(); }
    void open(const std::string &key, const std::string &kind, const std::string &id, const ui::hero::Launch &from) { menu_.open(key, kind, id, from); }
    // The icon was clicked: the press shut an open one already (a press outside), its own icon's stays shut.
    void clicked(const std::string &key, const std::string &kind, const std::string &id, const ui::hero::Launch &from) {
        if (was_ != key) open(key, kind, id, from);
    }
    // `overview`: opening it shuts the menu.
    void update(const ui::IconMenuConfig &cfg, bool overview) {
        if (overview && !overview_) menu_.close();
        overview_ = overview;
        menu_.update(cfg);
    }
    void setGlass(uint32_t material) { menu_.setGlass(material); }
    void pointer(double x, double y) { menu_.pointer(x, y); }
    bool button(uint32_t button, bool pressed) {
        if (pressed) was_ = menu_.key();
        return menu_.button(button, pressed);
    }
    bool axis(double dy, int32_t v120y, uint32_t source) { return menu_.axis(dy, v120y, source); }
    bool key(uint32_t sym) { return menu_.key(sym); }
    bool timer(ms_handle t) { return menu_.timer(t); }
    bool settled(ms_handle node) { return menu_.settled(node); }
    bool paint(ms_handle node, const ms_canvas_target &t) {
        if (!node || node != menu_.canvas()) return false;
        menu_.paint(t);
        return true;
    }

private:
    ui::IconMenu menu_;
    std::string was_;  // whose menu was open as the button went down
    bool overview_ = false;
};

}  // namespace stillwater::iface

#endif
#endif
