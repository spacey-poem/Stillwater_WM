// The menu of a dock icon right-clicked (shell/UI/launcher/DockMenu.qml),
// drawn with the kit into whatever pane its owner gives it: the sidebar's
// islands grow into a panel around it (shell_ui/bar/sidebar.cpp, FloatingDock.qml's
// openDockMenu), every other bar has it as a card over the icon
// (shell_ui/bar/icon_menu.cpp).
//
//   header    the app's icon and what it is (its window's title, where it is)
//   window    one row of action tiles (minimize or restore, maximize, a new
//             window unless the app's own actions offer one, close); the
//             app's own actions as pills; Details and Force stop in a footer
//             (Force stop asks first, in the pane)
//   pin       Open, by the pin's placement
//   home      a desktop menu: widgets on/off
//   app       its pins (start, the bar) and where the bar's opens the app, as switches
//
//   browser   open tabs from the Chrome/Chromium extension bridge, with New tab
//
// Not here: the "not responding" banner (the core doesn't ping windows).
//
// What is done is the shell's (its AppManager, windowManager): the menu
// reports it as a ShellAction and is then done.
#pragma once

#include "services/apps.hpp"
#include "services/browser_tabs.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkRefCnt.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class SkImage;

namespace stillwater::ui {

// A window the menu can be about.
struct DockWindow {
    uint64_t id = 0;
    std::string appId, title;
    uint32_t workspace = 0;
    bool minimized = false, maximized = false;
    bool focused = false;
    bool hung = false;  // not answering pings (policy/heartbeat.cpp)
    int container = 0;  // floating containers: 0 can't go in, 1 can, 2 is in one (the Float / Back tile)
    int capture = 0;    // screen captures: 0 the core can't hide it, 1 they show it, 2 hidden from them
    bool operator==(const DockWindow &) const = default;
};

// What the menu reads: the windows and the shell's app catalog (pins, placements, actions).
struct DockMenuConfig {
    bool glass = true;  // Theme.glass: the subtitle on the sheet reads onSurface
    std::vector<DockWindow> windows;
    std::shared_ptr<const svc::AppCatalog> catalog;
    std::shared_ptr<const svc::BrowserTabs> browserTabs;
    bool operator==(const DockMenuConfig &) const = default;
};

// What a menu (or a launcher) asks of the shell.
struct ShellAction {
    std::string kind;   // "launch", "action", "details", "pin", "quick", "dock"
    std::string id;     // the app's desktop id (dock: the verb)
    std::string what;   // launch: "" | "here" | "new"; action: the action's id; quick: "add" | "remove";
                        // dock: minimize|restore|maximize|close|forcequit <window>, new <app>,
                        // pinned <app> on|off, placement <app> none|new|offscreen, launchpin <app>,
                        // widgets on|off
};

// A window that isn't responding: a red disc with "!" on its dock icon's top-right corner,
// cut out of `ground` by a ring (FloatingDock.qml's NotRespondingBadge). (cx, cy) its centre,
// `r` its radius; faded by `opacity`.
void notRespondingBadge(kit::Ui &ui, float cx, float cy, float r, Rgba ground, float opacity = 1);

class DockMenu {
public:
    // What the menu is about, resolved from the config.
    struct Info {
        const DockWindow *win = nullptr;
        const svc::AppEntry *app = nullptr;
        bool home = false, gone = false, pinned = false;
        bool started = false, startFull = false;  // among the launcher's pins; every place there is taken
        std::string name, subtitle, placement, iconKey;
        bool isBrowser = false;
        std::vector<svc::BrowserTab> tabs;
        bool hung = false;  // the window isn't responding and "Keep waiting" wasn't picked
    };
    enum class Click { NotMine, Stay, Done };

    // kind "window" (id = the window's), "pin" (the desktop id) or "home"; "" none.
    void setTarget(const std::string &kind, const std::string &id);
    const std::string &kind() const { return kind_; }
    const std::string &id() const { return id_; }
    bool empty() const { return kind_.empty(); }
    // "window:12", "pin:org.x.desktop", "home:0" (a change of target restarts the menu's spawn).
    std::string key() const { return kind_ + ":" + id_; }

    Info info(const DockMenuConfig &cfg) const;
    // The app's icon and what it is, centred down `b` (FloatingDock.qml's menuHeader row).
    // `desktopGlyph`: home as the bottom bar shows it.
    void drawHeader(kit::Ui &ui, const Info &d, kit::Box b, const sk_sp<SkImage> &icon, bool glass, bool desktopGlyph = false) const;
    // The menu (or Force stop's question) filling `pane`, its footer along the bottom.
    void drawPane(kit::Ui &ui, const Info &d, const DockMenuConfig &cfg, kit::Box pane);
    // DockMenu.wantedHeight: the content and the footer, at most 560 (inside a frame: text is measured).
    float wantedHeight(kit::Ui &ui, const Info &d, float width) const;
    // A click from the frame: an action goes to `send`, and the menu is Done.
    Click click(const kit::Event &e, const Info &d, const DockMenuConfig &cfg, const std::function<void(const ShellAction &)> &send);
    // Esc: Force stop's question first; false when there was nothing to peel.
    bool escape();
    // A wheel over the pane.
    void scroll(float dy) { scroll_ += dy; }
    bool confirming() const { return confirming_; }

private:
    std::string kind_, id_;
    bool confirming_ = false;
    // "Keep waiting" on the not-responding banner: hidden until the window answers again.
    mutable bool waited_ = false;
    float scroll_ = 0, contentH_ = 0;
};

}  // namespace stillwater::ui
