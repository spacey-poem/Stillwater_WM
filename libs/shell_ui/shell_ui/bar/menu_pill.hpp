// The app-menu pill drawn by the plugin with Skia: the menu pill of the
// sidebar and top-bar layouts (it replaced the QML one). A row of titles (the app's
// name, then the app's own menus read over com.canonical.dbusmenu) hangs
// from the screen's top edge at the top left; a title opens its menu as a
// card under the row, a submenu replaces the list in place with a back row
// on top (no menu floats over another).
//
//   reveal   resting the pointer in the top-left corner (EVENT:EDGE TOP)
//            brings the pill down after a short dwell; it goes back up once
//            the pointer has left it and its menu has closed. Never over a
//            fullscreen window.
//   effects  all the compositor's: the node sits at a popout's height (its
//            shadow), its row and its card are two shapes with their own
//            glass (the cached desktop picture, or live blur once a window
//            is under it), rim and edge bloom (pulsed on reveal and on open
//            with node_bloom). The shine is Skia's: a band that sweeps the
//            row as it comes down and the card as it opens.
//   keys     while a menu is open: Up/Down move, Right enters a submenu,
//            Left or Escape leaves one (then closes), Return picks.
//
// The app name's menu is the shell's own (new window, minimize, close,
// quit; with no app focused: Overview, Settings), ids below zero; what the
// others do is the app's (dbusmenu Event "clicked", sent by the glue).
#pragma once

#include "stillwater/plugin.hpp"
#include "services/dbusmenu.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"

#include <functional>
#include <string>
#include <vector>

namespace stillwater::ui {

class Gpu;

struct MenuConfig {
    Theme theme;
    int32_t screenWidth = 0, screenHeight = 0;
    double scale = 1.0;
    float z = 2.0f;        // the popout height
    float radius = 18.0f;  // the window radius
    float left = 12.0f, top = 10.0f;  // where the row rests
    bool suppressed = false;          // a fullscreen window: never shown
    // The focused window (windowId 0: none).
    uint64_t windowId = 0;
    std::string appName;
    bool canNewWindow = false, isShell = false;
    svc::MenuTree tree;
    bool operator==(const MenuConfig &) const = default;
};

struct MenuAction {
    // Revealed: the row came down, or is down over another window (id 0).
    enum Kind { AboutToShow, Opened, Closed, Activate, Builtin, Revealed } kind = Activate;
    int id = 0;
    bool picked = false;  // Closed: because something in it was picked
};

class MenuPill {
public:
    MenuPill(const Host &host, Gpu &gpu);
    ~MenuPill();
    void setHandler(std::function<void(const MenuAction &)> h) { handler_ = std::move(h); }

    void update(const MenuConfig &cfg);
    void setGlass(uint32_t material);
    // The pointer reached (true) or left (false) the top-left corner.
    void edge(bool in);
    // The app asked for one of its menus to be shown (a mnemonic).
    void requested(int id);
    bool isOpen() const { return open_; }
    bool shown() const { return shown_; }
    void close();

    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);  // true: taken
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym);
    bool timer(ms_handle t);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }
    std::string layout() const;  // a line per title and shown row with its middle, output px (tests)
    ms_rect box() const;  // where it is now (output px; the row and the card)

private:
    void rebuildEntries();
    void apply();
    void evaluate();
    void place(bool animate);
    void syncShapes();
    void pulse();
    void damageAll();
    void destroyNode();
    float canvasW() const;
    float canvasH() const;
    float nodeY() const;

    void openMenu(int index);
    void closeMenu(bool picked = false);
    void pick(const svc::MenuItem &it);
    bool back();
    void step(int delta);
    const svc::MenuItem *findItem(const std::vector<svc::MenuItem> &items, int id) const;
    const svc::MenuItem *shownMenu() const;
    std::vector<const svc::MenuItem *> shownItems() const;
    void send(MenuAction::Kind k, int id, bool picked = false);
    void onEvent(const kit::Event &e);
    void draw();
    float listHeight(const std::vector<const svc::MenuItem *> &items, bool withBack) const;
    float listWidth(const std::vector<const svc::MenuItem *> &items, const std::string &title);

    const Host &host_;
    Gpu &gpu_;
    MenuConfig cfg_;
    ms_handle canvas_ = 0, dwellTimer_ = 0, graceTimer_ = 0, bloomTimer_ = 0;
    bool placed_ = false, atRest_ = false;  // atRest_: the node is at its shown place
    uint32_t material_ = MS_MATERIAL_NONE;
    int32_t texW_ = 0, texH_ = 0;

    // Reveal state.
    bool edgeIn_ = false, called_ = false, shown_ = false, hover_ = false;
    // Menu state.
    bool open_ = false;
    int currentId_ = -1000;        // the open title's id (-1000: none)
    std::vector<int> stack_;       // submenus drilled into, outermost first
    int highlighted_ = -1;
    float scroll_ = 0, contentH_ = 0, viewH_ = 0;
    std::vector<svc::MenuItem> entries_;
    kit::Box lastRow_, lastCard_;  // as last laid out (the pointer's)
    std::vector<ms_shape> shapesSent_;
    std::vector<ms_rect> catchSent_;
    double px_ = -1e4, py_ = -1e4;
    std::vector<kit::Box> titleBoxes_;
    float listW_ = 0, listH_ = 0, listX_ = 0;  // the open list at rest
    uint64_t shineRow_ = 0, shineCard_ = 0;     // when each sweep started
    kit::Ui ui_;
    std::function<void(const MenuAction &)> handler_;
};

}  // namespace stillwater::ui
