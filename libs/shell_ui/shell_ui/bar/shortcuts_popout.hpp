// The shortcuts, drawn by the plugin with Skia: a card at the bar's more button, a tile each, three
// to a row. A click runs one; a long press or a right click does its second thing (Screenshot: the
// menu of captures); the pin at a tile's top right puts it on the bar beside the more button, or
// takes it off. Settings, Accounts, Lock and Power are the Control menu's (shell_ui/bar/control_popout.hpp),
// the notifications the bell's.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"
#include "shell_ui/base/popout_keys.hpp"
#include "ui/kit/ui.hpp"
#include "shell_ui/base/popout_frame.hpp"

#include <functional>
#include <string>
#include <vector>

namespace stillwater::ui {

class Gpu;

struct ShortcutsConfig : PopoutFrame {
    struct Tile {
        std::string id, icon, label;
        bool hold = false;    // it has a second thing to do
        bool pinned = false;  // on the bar
        bool operator==(const Tile &) const = default;
    };
    std::vector<Tile> tiles;
    bool operator==(const ShortcutsConfig &) const = default;
};

class ShortcutsPopout {
public:
    ShortcutsPopout(const Host &host, Gpu &gpu);
    ~ShortcutsPopout();
    // "run", "hold" or "pin" and the shortcut's id; it has closed before a run or a hold.
    void setHandler(std::function<void(const std::string &what, const std::string &id)> h) { handler_ = std::move(h); }

    bool isOpen() const { return open_; }
    void open(const hero::Launch &l, bool byKey = false);
    void close();
    void update(const ShortcutsConfig &cfg);
    ms_rect box() const;
    void setGlass(uint32_t material);

    void pointer(double x, double y);
    // True when the press or release is its own; a press outside closes it (and isn't).
    bool button(uint32_t button, bool pressed);
    bool key(uint32_t sym, uint32_t mods = 0);
    // The keyboard in it (base/popout_keys.hpp).
    PopoutKeys &keys() { return keys_; }
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

private:
    void destroyNode();
    void stopHold();
    void place();
    float height() const;
    void onEvent(const kit::Event &e);
    bool contains(double x, double y) const;

    const Host &host_;
    Gpu &gpu_;
    ShortcutsConfig cfg_;
    hero::Sheet heroSheet_;
    hero::Launch launch_;
    kit::Ui ui_;
    PopoutKeys keys_;
    std::function<void(const std::string &, const std::string &)> handler_;
    ms_handle canvas_ = 0, closeTimer_ = 0, holdTimer_ = 0;
    bool open_ = false, closing_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;
    float x_ = 0, y_ = 0, h_ = 0;
    double px_ = -1e4, py_ = -1e4;
};

}  // namespace stillwater::ui
