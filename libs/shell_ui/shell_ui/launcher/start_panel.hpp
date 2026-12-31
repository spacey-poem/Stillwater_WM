// The launcher, drawn by the plugin with Skia: a sheet out of the bar's start
// button (it began as the shell's, shell/UI/launcher/LauncherMenu.qml):
//
//   pinned    nine places, 3x3: the person's pins on tiles, then what the launcher
//             picked, bare, with why under its name ("Frequent", "New"); an empty
//             place a dot
//   search    typing swaps them for the results: the top hit (Enter's app) and
//             a grid of three
//   all apps  the footer's button swaps them for every app, A-Z or most launched
//   pin       in a cell's top right corner while the pointer is over it, always and
//             filled in the grid of all apps once the app is pinned to start
//   menu      an app's own menu (right click, long press, the Menu key): a card out of
//             the pointer, as the desktop's own (kit/menu_motion.hpp)
//   footer    the search field (a hint until typed into) and the all-apps button
//
// Keys come from the compositor while it's open (key()): printable keysyms
// are the text, Escape peels a layer (the app menu, the query, all apps),
// Enter launches, the arrows move the selection. No compose or IME yet.
//
// What an app is, and the pins and launch counts, come from services/apps.hpp
// (the shell's own settings, read only). Launching, pinning and the details
// window stay the shell's: the panel reports what was asked (StartAction).
// Icons are the core's rasterizer's (Host::iconRgba), decoded a few a frame.
//
// Drawn with the kit (ui/kit: the SDK's StateLayer, CenterFill, SwapButton,
// PillButton): the drawing places the pointer's targets too.
#pragma once

#include "shell_ui/base/popout_frame.hpp"
#include "stillwater/plugin.hpp"
#include "services/apps.hpp"
#include "shell_ui/bar/dock_menu.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/motion.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkRefCnt.h"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

class SkCanvas;
class SkImage;

namespace stillwater::ui {

class Gpu;

struct StartConfig : PopoutFrame {
    std::shared_ptr<const svc::AppCatalog> catalog;
    bool operator==(const StartConfig &) const = default;
};

using StartAction = ShellAction;

class StartPanel {
public:
    StartPanel(const Host &host, Gpu &gpu, std::function<std::string(const std::string &)> iconPath);
    ~StartPanel();

    void setHandler(std::function<void(const StartAction &)> h) { handler_ = std::move(h); }
    bool isOpen() const { return open_; }
    // Its search field was pressed, so somebody means to type (0: not since it opened). For the on-screen keyboard.
    uint32_t fieldPresses() const { return open_ ? fieldPresses_ : 0; }
    float progress() const { return heroSheet_.progress(); }
    bool isScrubbing() const { return heroSheet_.isScrubbing(); }
    void open();
    void close();
    // A finger swipe holds the sheet at `progress` (0 shut, 1 open); scrubEnd() runs it on.
    void scrubBegin() { open(); heroSheet_.scrub(0.f); }
    void scrub(float progress) { heroSheet_.scrub(progress); }
    void scrubEnd(bool keepOpen) { keepOpen ? heroSheet_.settleOpen() : close(); }
    void toggle() { isOpen() ? close() : open(); }
    void update(const StartConfig &cfg);
    bool timer(ms_handle t);
    // The core's box for this panel landed or shut (Interface::onSettled).
    bool settled(ms_handle node);
    // How the next open() is reached: the button it grows out of, a sheet it takes over.
    void setLaunch(const hero::Launch &l) { launch_ = l; }
    // A sheet closing in this click, where it has got to (see hero::Sheet::shape).
    bool closingShape(hero::Taken &t) const { return heroSheet_.shape(t); }
    // Gone at once (another sheet took it over).
    void dismiss();
    // Where the sheet is (output px; empty while shut), and what shows through its card.
    ms_rect box() const;
    void setGlass(uint32_t material);

    bool contains(double x, double y) const;
    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym, uint32_t mods);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }
    std::string layoutText() const;  // where it is, what its places hold and its open menu (tests)

    std::string stash() const;
    void adopt(std::string_view stash);
    void release() { canvas_ = 0; }

private:
    using App = svc::AppEntry;
    struct Item {
        std::string kind, id, label, icon;
        bool disabled = false, rule = false;  // rule: a line over it
    };
    struct Row {                 // one grid row
        float y = 0, h = 0;      // in the scrolled content
        int first = 0;           // index of its first app
    };
    struct Layout {
        std::vector<Row> rows;
        float contentH = 0, headerH = 0;
    };
    std::string mode() const { return !edit_.text.empty() ? "search" : allMode_ ? "all" : "pinned"; }
    void rebuildList();
    void rebuild();
    const App *appAt(const std::string &area, int index) const;
    std::vector<Item> buildMenu(const App &a) const;
    void openMenu(const std::string &area, int index, bool byPointer = true);
    kit::Box cellBox(const std::string &area, int index) const;  // panel px, as it lies now
    bool started(const App &a) const;  // pinned to start
    bool startFull() const;
    void togglePin(const App *a);
    void closeMenu();
    float menuItemsH() const;
    void activateItem(const App &a, const Item &it);
    void launch(const App *a, bool inNew);
    void launchSelected(bool inNew);
    void moveSelection(int delta);
    bool handleEscape();
    void typeText(const std::string &utf8);
    Layout layout(uint64_t now) const;
    sk_sp<SkImage> icon(const App &a);
    void place();
    hero::Spec heroSpec() const;
    void damageAll();
    void destroyNode();
    bool animating(uint64_t now) const;
    void draw();
    void drawPinned(float x0);
    void drawResults(float x0);
    void drawCell(const std::string &area, int index, kit::Box cell);
    void drawMenu();
    void drawFooter();
    void onEvent(const kit::Event &e);
    void pointerSelects();
    float scrollMax(uint64_t now) const;
    // Under the bar the sheet starts 1px in from the screen's left edge: the core drops the glass's
    // lens on a side flush with the screen, so a flush sheet loses its edge once open.
    float left() const;
    float topY() const;  // the canvas's top: the config's, or off the sidebar's bar

    const Host &host_;
    Gpu &gpu_;
    std::function<std::string(const std::string &)> iconPath_;
    StartConfig cfg_;
    ms_handle canvas_ = 0, closeTimer_ = 0, tickTimer_ = 0, holdTimer_ = 0;
    bool open_ = false, placed_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;
    hero::Sheet heroSheet_;
    hero::Launch launch_;
    bool adoptedOpen_ = false;  // reloaded while open: the core's reveal is this sheet's, once placed
    Anim shift_{0}, topReveal_{0};
    float texW_ = 0, texH_ = 0;
    // The caret's box (panel units) as last drawn: its blink repaints only
    // that (w 0: not drawn yet, so the whole panel).
    kit::Box caretBox_{0, 0, 0, 0};

    // Launcher state (LauncherMenu.qml).
    kit::LineEdit edit_;                 // the query
    kit::Box fieldBox_;
    uint32_t fieldPresses_ = 0;
    bool allMode_ = false, sortAz_ = false;
    std::vector<const App *> filtered_;  // search results, or all apps
    int selected_ = -1, pinnedSelected_ = 0;
    std::string menuArea_;               // "" | "grid" | "quick" | "top"
    int menuIndex_ = -1;
    std::vector<Item> menuItems_;        // (kept while it closes)
    std::string pinnedNow_;              // pinned or unpinned here, the catalog not read again yet
    bool pinnedNowOn_ = false;
    std::string menuApp_;                // whose menu it is
    kit::Box menuBox_{0, 0, 0, 0};       // the card, panel px
    float menuFromX_ = 0, menuFromY_ = 0, menuScroll_ = 0;  // the point it grows out of
    int menuSel_ = -1;                   // the row the keyboard is on
    bool selectionByPointer_ = false;
    bool iconFailed_ = false;
    float scroll_ = 0;

    double px_ = 0, py_ = 0;
    std::string lastOver_;
    kit::Ui ui_;
    std::map<std::string, sk_sp<SkImage>> icons_;
    std::set<std::string> iconMissing_;
    int iconBudget_ = 0;
    std::function<void(const StartAction &)> handler_;
};

}  // namespace stillwater::ui
