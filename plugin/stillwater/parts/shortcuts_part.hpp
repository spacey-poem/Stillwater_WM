// The shortcuts' popout (shell_ui/bar/shortcuts_popout.hpp) at the bar's more button, as a part of its own: it
// is handed the tiles and asks for what was picked.
#ifndef STILLWATER_PARTS_SHORTCUTS_PART_HPP
#define STILLWATER_PARTS_SHORTCUTS_PART_HPP

#ifdef MYSHELL_HAVE_SKIA

#include "shell_ui/bar/shortcuts_popout.hpp"

#include <functional>
#include <string>

namespace stillwater::iface {

class ShortcutsPart {
public:
    // act: "run" | "hold" | "pin", the shortcut's id.
    ShortcutsPart(const Host &host, ui::Gpu &gpu, std::function<void(const std::string &, const std::string &)> act) : popout_(host, gpu) {
        popout_.setHandler(std::move(act));
    }
    bool isOpen() const { return popout_.isOpen(); }
    bool held() const { return popout_.isOpen() || popout_.canvas(); }  // it hangs from the bar still
    ms_rect box() const { return popout_.box(); }
    void open(const ui::hero::Launch &from, bool byKey = false) { popout_.open(from, byKey); }
    void close() { popout_.close(); }
    // The button was clicked: the press closed an open one already (a press outside), so it stays shut.
    void clicked(const ui::hero::Launch &from) {
        if (!wasOpen_) popout_.open(from);
    }
    void update(const ui::ShortcutsConfig &cfg) { popout_.update(cfg); }
    void setGlass(uint32_t material) { popout_.setGlass(material); }
    void pointer(double x, double y) { popout_.pointer(x, y); }
    bool button(uint32_t button, bool pressed) {
        if (pressed) wasOpen_ = popout_.isOpen();
        return popout_.button(button, pressed);
    }
    bool key(uint32_t sym, uint32_t mods) { return popout_.key(sym, mods); }
    ui::PopoutKeys &keys() { return popout_.keys(); }
    bool timer(ms_handle t) { return popout_.timer(t); }
    bool settled(ms_handle node) { return popout_.settled(node); }
    bool paint(ms_handle node, const ms_canvas_target &t) {
        if (!node || node != popout_.canvas()) return false;
        popout_.paint(t);
        return true;
    }

private:
    ui::ShortcutsPopout popout_;
    bool wasOpen_ = false;
};

}  // namespace stillwater::iface

#endif
#endif
