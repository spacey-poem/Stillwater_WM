// Context menu popout for StatusNotifierItem tray icons, anchored to the
// clicked tray icon on any bar edge (top, bottom, left, right, or sidebar
// islands) via hero::Sheet and com.canonical.dbusmenu (svc::MenuTree). A second one is the menus of a
// plugin bar's titles (asMenuBar; glue/strip_menu_glue.cpp).
#pragma once

#include "shell_ui/base/popout_frame.hpp"
#include "services/dbusmenu.hpp"
#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/ui.hpp"

#include <functional>
#include <string>
#include <vector>

namespace stillwater::ui {

class Gpu;

struct TrayMenuConfig : PopoutFrame {
    bool operator==(const TrayMenuConfig &) const = default;
};

struct TrayMenuAction {
    enum Kind { AboutToShow, Opened, Closed, Activate, Left } kind = Activate;  // Left: back out of submenu `id`
    int id = 0;
};

class TrayMenu {
public:
    TrayMenu(const Host &host, Gpu &gpu);
    ~TrayMenu();
    void setHandler(std::function<void(const TrayMenuAction &)> h) { handler_ = std::move(h); }

    // Under a menu bar's title: from its left edge, denser rows, as high as the screen lets it.
    void asMenuBar() { menuBar_ = true; }
    void setEmptyText(const std::string &t);  // what an empty one says
    std::string layout() const;               // a line per row shown with its middle, output px (tests)

    bool isOpen() const { return open_; }
    void open(const std::string &key, const std::string &title, const hero::Launch &l);
    void close();
    const std::string &itemKey() const { return itemKey_; }

    void setTree(const svc::MenuTree &tree);
    void update(const TrayMenuConfig &cfg);
    ms_rect box() const;
    void setGlass(uint32_t material);

    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym);
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

private:
    void destroyNode();
    void place(bool animate);
    void computeGeometry(float &outX, float &outY, float &outW, float &outH);
    bool contains(double x, double y) const;
    void damage();
    void emit(TrayMenuAction::Kind k, int id) {
        if (handler_) handler_({k, id});
    }
    const svc::MenuItem *findItem(const std::vector<svc::MenuItem> &items, int id) const;
    std::vector<const svc::MenuItem *> currentItems() const;
    std::string currentTitle() const;
    void activateItem(const svc::MenuItem &it);
    void step(int delta);
    void leave();  // back out of the submenu
    float rowH() const { return menuBar_ ? 28.f : 34.f; }

    const Host &host_;
    Gpu &gpu_;
    TrayMenuConfig cfg_;
    hero::Sheet heroSheet_;
    hero::Launch launch_{};
    kit::Ui ui_;
    std::function<void(const TrayMenuAction &)> handler_;
    std::string itemKey_, title_;
    svc::MenuTree tree_;
    std::vector<int> stack_;
    int selected_ = -1;
    ms_handle canvas_ = 0, closeTimer_ = 0;
    bool open_ = false, closing_ = false, menuBar_ = false;
    std::string empty_ = "No menu items";
    uint32_t material_ = MS_MATERIAL_NONE;
    float x_ = 0, y_ = 0, w_ = 220, h_ = 120, scroll_ = 0, content_ = 0;
    double px_ = -1e4, py_ = -1e4;
};

}  // namespace stillwater::ui
