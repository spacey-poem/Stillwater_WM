// The focused app's menus over com.canonical.dbusmenu (what the shell's
// core/appmenu.cpp does in Qt), read by the plugin itself for the Skia menu
// pill (ui/app_menu.hpp).
//
// One thread with its own session-bus connection, so an app that is slow to
// answer never stalls the compositor. The tree is fetched whole
// (GetLayout(0, -1)) when the target changes, and again when the app says it
// changed (LayoutUpdated, ItemsPropertiesUpdated) or an AboutToShow() asks
// for it. The thread publishes the latest tree under a mutex and writes an
// eventfd; the plugin watches that (Host::fdWatch) and calls take().
//
// Actions (aboutToShow, opened, closed, activate) are queued to the thread.
// stop() (or the destructor) wakes and joins it, so unload() never leaves
// one running.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct MenuItem {
    int id = 0;
    std::string label;            // mnemonic underscores removed
    std::string type = "standard";  // "standard" | "separator"
    std::string toggleType;       // "" | "checkmark" | "radio"
    std::string icon;             // freedesktop icon name
    std::string shortcut;         // "Ctrl+S"
    bool enabled = true, visible = true, submenu = false;
    int toggleState = -1;         // 0 off, 1 on, -1 none
    std::vector<MenuItem> items;
    bool operator==(const MenuItem &) const = default;
};

struct MenuTree {
    bool available = false;       // the focused window has a menu
    std::vector<MenuItem> menus;  // the menu bar's items
    bool operator==(const MenuTree &) const = default;
};

class DbusMenu {
public:
    DbusMenu() = default;
    ~DbusMenu() { stop(); }
    DbusMenu(const DbusMenu &) = delete;
    DbusMenu &operator=(const DbusMenu &) = delete;

    bool start();
    void stop();
    int fd() const { return notify_; }

    // Where the focused window's menu lives; empty service: none.
    void target(const std::string &service, const std::string &path);
    // On the compositor thread when fd() is readable: the latest tree if it
    // changed (and `requested`: a title the app asked to be shown, -1 none).
    bool take(MenuTree &out, int &requested);

    // A menu is about to open / was opened / closed (its id); an item picked.
    void aboutToShow(int id) { post(Cmd::About, id); }
    void opened(int id) { post(Cmd::Opened, id); }
    void closed(int id) { post(Cmd::Closed, id); }
    void activate(int id) { post(Cmd::Clicked, id); }

private:
    struct Cmd {
        enum Kind { Target, About, Opened, Closed, Clicked } kind = Target;
        int id = 0;
        std::string service, path;
    };
    void post(Cmd::Kind k, int id);
    void run();
    void poke();

    std::thread thread_;
    std::mutex mu_;
    std::vector<Cmd> cmds_;
    MenuTree shared_;
    bool changed_ = false;
    int requested_ = -1;
    std::atomic<bool> quit_{false};
    int notify_ = -1;  // thread -> compositor
    int wake_ = -1;    // compositor -> thread
};

}  // namespace stillwater::svc
