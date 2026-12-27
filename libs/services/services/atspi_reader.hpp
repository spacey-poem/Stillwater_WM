#pragma once
// Background AT-SPI2 accessibility tree reader for the focused window: the controls the command
// palette's "This App" lists. The same thread + eventfd snapshot pattern as DbusMenu: no D-Bus
// I/O on the compositor's thread.
//
// It reads only when asked (refresh(), as the palette opens), not on focus or title changes: a
// walk is some hundreds of calls into the app. Calls are in flight together and a walk has a
// deadline, so an app that hangs costs a second, not a timeout per node. Pages and documents are
// skipped (atspi_rules.hpp has what counts as a control).
//
// Chromium has no tree until a client asks an object for its attributes ("waking" it), and then
// keeps one up to date, which costs it: only where refresh(true) allows it. Electron apps may also
// switch to a screen reader mode, so they aren't woken unless the person chose AT-SPI for them.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct AtspiItem {
    std::string bus;
    std::string path;
    std::string name;      // as the app gives it: what a press checks
    std::string label;     // what to show: the name without its keys, or its label's
    std::string role;
    std::string shortcut;  // "Ctrl+S", or empty
    std::string within;    // the nearest named thing around it: the tab a Close button closes
    std::string description;  // Accessible::Description (tooltip / accessible help text)
    std::string valueText;    // short current text for non-password UI controls (capped)
    std::vector<std::string> actions;  // non-empty action names from GetActions
    bool hasBounds = false;
    int x = 0, y = 0, w = 0, h = 0;    // window-relative bounds (Component::GetExtents)
    bool hasValue = false;
    double val = 0, valMin = 0, valMax = 0, valStep = 0;  // org.a11y.atspi.Value
    bool enabled = true;
    bool checked = false;
    bool selected = false;
    bool expanded = false;
    bool pressed = false;
    bool editable = false;
    bool focused = false;
    bool popup = false;    // says that a press opens a menu (open() it)
    bool title = false;    // in a menu bar whose menus are empty until they open (Electron's)
    // Names this control in this state of the app: a pick of an older list finds nothing.
    std::string key() const { return bus + path + ' ' + role + ' ' + label; }
    bool operator==(const AtspiItem &) const = default;
};

// The app's menu bar where its toolkit lists the menus without opening them (GTK3, Qt, LibreOffice):
// an item can be pressed with its menu closed.
struct AtspiMenuNode {
    AtspiItem item;
    bool separator = false, enabled = true;
    int toggle = -1;  // 0 off, 1 on, -1 none
    std::vector<AtspiMenuNode> items;
    bool operator==(const AtspiMenuNode &) const = default;
};

// A menu that open() opened in the app: the items to press next.
struct AtspiLevel {
    enum State {
        Opening,
        Menu,
        Unreadable,  // something opened, with nothing in it that can be named
        Nothing,     // nothing did
    } state = Opening;
    std::string opener;  // the item's key()
    std::vector<AtspiItem> items;
    bool operator==(const AtspiLevel &) const = default;
};

// What a press brought up without having said so: known for the next time.
struct AtspiOutcome {
    enum Kind { None, Menu, Dialog } kind = None;
    std::string role, label;
    bool operator==(const AtspiOutcome &) const = default;
};

struct AtspiTree {
    bool available = false;  // the app is on the accessibility bus
    bool reading = false;    // the first read of this window is on its way
    bool asleep = false;     // Chromium with no tree, and not to be woken
    bool ambiguous = false;  // several windows of the app have this title: none is read
    uint32_t pid = 0;
    std::vector<AtspiItem> items;
    std::vector<AtspiMenuNode> menuBar;
    std::vector<AtspiLevel> levels;  // the menus open() opened, until a press or forget()
    AtspiOutcome outcome;            // the last press's
    const AtspiLevel *level(const std::string &opener) const {
        for (const AtspiLevel &l : levels)
            if (l.opener == opener) return &l;
        return nullptr;
    }
    bool operator==(const AtspiTree &) const = default;
};

class AtspiReader {
public:
    AtspiReader() = default;
    ~AtspiReader() { stop(); }
    AtspiReader(const AtspiReader &) = delete;
    AtspiReader &operator=(const AtspiReader &) = delete;

    bool start();
    void stop();
    int fd() const { return notify_; }

    // Target the focused window by PID (0 clears). Optional windowTitle
    // helps disambiguate when a multi-window process exposes multiple frames.
    void target(uint32_t pid, const std::string &windowTitle = "");

    // Read the target now. `mayWake`: Chromium may be made to build its tree. `browser`: its pages are
    // content; in any other Chromium app (Electron) the outermost page is the app's own controls.
    void refresh(bool mayWake = false, bool browser = true);

    // On the compositor thread when fd() is readable: returns true if changed.
    bool take(AtspiTree &out);

    // Press it, on the background thread, if it is still the same control (name, role) and enabled.
    void activate(const AtspiItem &item);
    // Press it for the menu it opens, and list that: a level of the tree, Opening at once. The app
    // shows the menu too; closing it is the caller's (the compositor's popup_done), then forget().
    void open(const AtspiItem &item);
    void forget();
    // Why the last press didn't happen, once ("" none). After take().
    std::string takeError();

private:
    struct Cmd {
        enum Kind { Target, Refresh, Activate, Open, Forget } kind = Target;
        uint32_t pid = 0;
        bool mayWake = false, browser = true;
        std::string title;
        AtspiItem item;
    };

    void run();
    void poke();
    void post(Cmd c);

    std::thread thread_;
    std::mutex mu_;
    std::vector<Cmd> cmds_;
    AtspiTree shared_;
    std::string error_;
    bool changed_ = false;
    std::atomic<bool> quit_{false};
    int notify_ = -1;
    int wake_ = -1;
};

}  // namespace stillwater::svc
