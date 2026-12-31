// Third-party plugins in the interface layer (docs/plugins.md, phase 3): the packages' shell.wasm
// run by libstillwater_wasm (crates/plugin-runtime), and what they contribute here:
//
//   commands      the palette's Plugins group, `msg plugin pkg run`, default keys when free
//   window rules  the manifest's and those added at run time, applied as a window first maps
//   wm-events     window, focus and workspace changes, for the events the manifest lists
//   desktop       desktop widgets (desktop::DesktopWidgetPlugin adapters, drawn on the kit)
//   bar widgets   a button on the bar (its face) and a popout (ext/ext_popout.hpp)
//
// The interface layer reaches the rest of the system through Env (glue/ext_glue.cpp); nothing in
// ext/ knows the Interface class. Permissions are enforced by the runtime; this side only decides
// which plugins run (the enabled list) and with which grants.
//
// Without the runtime library (or Skia) at build time, Host is a stub that loads nothing
// (ext_stub.cpp), so the interface layer builds either way.
#pragma once

#include "stillwater/plugin.h"

#include "include/core/SkPicture.h"
#include "include/core/SkRefCnt.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater {
class Host;
struct World;
struct Window;
namespace ui {
struct Theme;
class Gpu;
class Dnd;
class BarView;
struct PopoutFrame;
namespace hero {
struct Launch;
}
namespace kit {
class Ui;
struct Box;
struct Event;
}  // namespace kit
}  // namespace ui
namespace bar {
class BarStylePlugin;
}
namespace desktop {
class DesktopWidgetPlugin;
}
}  // namespace stillwater

namespace stillwater::ext {

// Glass of a bar's own making for its popouts (WIT window-motion.popout-look), within limits.
struct PopoutLook {
    ms_glass_look glass{};
    float tint = 1;  // how much of the card's colour lies over it
};

// What a menu holds, for its height.
struct MenuShape {
    int rows = 0, separators = 0;
    bool strip = false;
};

// A window on its way into the bar (or out of it), for a bar style that draws it (WIT window-motion).
struct WindowFlight {
    uint64_t window = 0;
    ms_handle surface = 0;
    std::string appId;  // whose icon it is
    uint64_t iconOf = 0;  // the window whose icon on the bar it goes to (a dialog: its owner's)
    bool minimizing = true;
    ms_rect box{}, tile{};  // the window at rest and its slot on the bar (screen px)
    float radius = 0, tileRadius = 0, iconPx = 0;
    float body[4] = {0, 0, 0, 0};  // under a see-through window
    bool translucent = false;
    float opacity = 1;  // the window's own look
    float z = 0, order = 0;
    // A popout instead of a window (no surface, window or app id): what it shows now, box's size.
    std::function<sk_sp<SkPicture>()> popout;
    uint32_t glass = 0;  // ms_material: what is behind it on the way, in the outline the plugin gives (draw-glass)
    // A window that is a popout (an app's opened from a bar button): its picture, told and timed as a popout's
    // (no app id, popoutMotion). `snapshot`: closing, the core's SNAPSHOT node of it, used and never destroyed.
    bool asPopout = false;
    ms_handle snapshot = 0;
    std::optional<PopoutLook> look;  // the bar's own popout: its glass at rest, and it may say another on the way
};

// Something the host draws itself coming out of its bar button and going back, drawn by the bar in force
// (Host::pour): a card of the host's (the clipboard), or a window (an app's popout window).
struct PourSource {
    ms_rect origin{};                           // its button (screen px)
    std::string key;                            // and its key on the bar: opening, the bar comes out first (ui::hero::Gate)
    std::function<ms_rect()> box;               // where it is (screen px)
    std::function<sk_sp<SkPicture>()> picture;  // a card's picture, box's size; none: a window's, below
    ms_handle surface = 0;                      // a window opening: its live picture
    ms_handle snapshot = 0;                     // a window closing: the core's SNAPSHOT node of it
    uint32_t glass = 0;                         // ms_material
    std::optional<PopoutLook> look;             // a popout of the bar's own
    std::function<uint32_t()> glassOf;          // opening: as it is now (else `glass` throughout)
    float radius = 0, z = 0, order = 0;         // order 0: just over z
    std::function<bool()> there;                // opening: still open (else the flight just goes)
    std::function<void()> landed;               // opening: shown where it is now (also if cut short)
    std::function<void()> done;                 // closing: its picture may go
};

// One thing in a part of the system's state (sdk/wit/system.wit item).
struct SystemItem {
    std::string id;
    std::vector<std::pair<std::string, std::string>> fields;
};

// What a plugin can do through the interface layer. Results are swr_wm_result values
// (0 ok, 1 no such window, 2 no such workspace, 3 not allowed, 4 unsupported).
class Env {
public:
    virtual ~Env() = default;
    virtual const World &world() const = 0;
    virtual uint64_t nowMs() const = 0;
    virtual ms_handle timerStart(uint32_t ms, bool repeat) = 0;
    virtual void timerCancel(ms_handle t) = 0;
    virtual void log(int severity, const std::string &line) = 0;  // 0 debug, 1 info, 2 warn, 3 error

    // wm: action is an swr_wm_action; `arg` the flag or the workspace index.
    virtual uint32_t wmAction(uint32_t action, uint64_t window, uint64_t arg) = 0;
    virtual uint32_t wmSetGeometry(uint64_t window, int32_t x, int32_t y, int32_t w, int32_t h) = 0;
    virtual uint32_t wmActivateWorkspace(uint32_t index) = 0;
    virtual uint32_t wmSetOverview(bool on) = 0;

    // notify: the id the notification centre gave it (0: not shown).
    virtual uint32_t notify(const std::string &app, const std::string &title, const std::string &body, const std::string &icon) = 0;
    virtual void notifyWithdraw(uint32_t id) = 0;
    virtual void osd(const std::string &icon, const std::string &text, float level /* < 0: none */) = 0;
    // "" when started, else why not.
    virtual std::string launch(const std::string &desktopId) = 0;
    virtual std::string openUrl(const std::string &url) = 0;
    // Starts `stillwater-app <package id> <app id> [args]` (a running one takes it over): "" or why not.
    virtual std::string startApp(const std::string &packageId, const std::string &appId, const std::vector<std::string> &args) = 0;
    // The app part with no window (`stillwater-app --service <package id>`), as a process the core keeps over
    // a reload (tag "plugin-app <package id>"): Host::processExit tells its end. 0: not started.
    virtual ms_handle appServiceStart(const std::string &packageId) = 0;
    virtual void appServiceSignal(ms_handle process, int sig) = 0;
    // The bar style chosen, or asked for and not here yet ("" a built-in): its plugin runs, other bars' sleep.
    virtual std::string barStyleWanted() const = 0;
    // This is a process of its own, not the compositor's: compiled plugins may be read from the compile service's folder.
    virtual bool ownProcess() const = 0;
    // Has the compile service prepare the enabled packages (`stillwater-app --precompile`), if it's there.
    virtual void precompileApps() = 0;
    // Where a bar key's button is now (the popouts' hero launch), false if it isn't on the bar.
    virtual bool barLaunch(const std::string &key, ui::hero::Launch &out) const = 0;
    // The same for a launch's own key, as the bar names it; no origin if it isn't there.
    virtual ui::hero::Launch launchAt(const std::string &key) const = 0;
    // A key the user (shortcuts.conf) or a built-in binding already has.
    virtual bool keyTaken(uint32_t mods, uint32_t sym) const = 0;
    // An app's icon file ("" none), for icons named "app:<app id>".
    virtual std::string appIconPath(const std::string &appId) const = 0;

    // The look the plugin draws with.
    virtual ui::Gpu *gpu() = 0;  // null until the UI is up
    virtual const ui::Theme &theme() const = 0;
    virtual float windowRadius() const = 0;
    virtual float scale() const = 0;

    // The system's state by part, and its panels' actions (sdk/wit/system.wit; glue/system_glue.cpp). Who may
    // is ext_system.cpp's to say; ids are opaque, this session's.
    virtual std::vector<SystemItem> systemRead(const std::string &part) = 0;
    virtual std::string systemCover(const std::string &player) = 0;  // its picture's URL, "" none
    virtual void systemAct(const std::string &action, const std::string &target, double value) = 0;

    // What plugins contribute changed (one loaded, unloaded, crashed): the desktop's widget list,
    // the bar's buttons and the palette's rows are rebuilt.
    virtual void contributionsChanged() = 0;
    // A bar widget's face changed (refresh-face): the bar repaints.
    virtual void barChanged() = 0;
    // A bar widget's popout opened or closed: the bar is told (it holds while one is open).
    virtual void popoutsChanged() = 0;
    // For the popout's card: the compositor.
    virtual const stillwater::Host &msHost() const = 0;
    virtual ui::Dnd *dnd() = 0;  // its text drags
};

// A window rule's effect, merged from every rule that matches (later rules win).
struct RuleEffect {
    std::optional<uint32_t> workspace;  // an index
    std::optional<std::string> output;
    std::optional<bool> floating, maximized;
    std::optional<std::pair<float, float>> size;
    std::optional<std::pair<float, float>> position;  // top-left, with size (an app's popout beside its button)
    bool any() const { return workspace || output || floating || maximized || size; }
};

struct Command {
    std::string qualified;  // "<package id>/<command id>"
    std::string title, plugin;
    std::string keys;       // as the manifest suggests ("" none)
    bool bound = false;     // the keys are in force (free, parsed)
    std::string unbound;    // why not, when keys is set but bound is false
};

// A bar widget's button, for the bar to draw (target key "ext:<package>/<widget>"). `icon` is a
// glyph name or the absolute path of a checked picture in the package (kit::glyph draws both).
struct BarButton {
    std::string key, title, icon, label, badge;
    // Its published snapshot (a widget that shares with bars): what a confined bar is told.
    std::vector<std::pair<std::string, std::string>> published;
};

// An enabled package's app (manifest apps[]): the session's app list (util/session_apps.hpp).
struct AppInfo {
    std::string package, app, title, icon, description, packageDir;
};

// A plugin's row in the command palette (sdk/wit/palette.wit), icons already resolved for the
// palette ("symbol:<glyph>" or "thumb:<file>").
struct PaletteRow {
    std::string id, title, detail, icon, parent;
    bool query = false;
};
// One plugin's palette group as asked just now.
struct PaletteGroup {
    std::string pkg, group, abbr;
    std::vector<PaletteRow> rows;
    uint32_t micros = 0;  // how long the call took
};

// Where an app's first window goes (manifest apps[].windows[0]: layer, place), screen px.
struct AppPlace {
    std::string appId;  // the xdg app id, sw.<package>.<app>
    bool pip = false;   // the picture-in-picture layer
    bool video = false; // the system's video player's (layer "video" of a system package): the PiP role's videos, no app's place
    ms_rect rect{};     // remembered (place "last"), else beside its opener, else centred
    int32_t minW = 0, minH = 0;
    bool resizable = true;
    bool remember = false;  // place "last": rememberPlace() when it moves or closes
    // The bar button that started it (screen px, its corner radius; < 0 unknown): it opens out of
    // that button and closes back into it (the popout morph).
    bool hasOrigin = false;
    ms_rect origin{};
    float originRadius = -1;
    std::string motion = "bar";  // its opener's (BarWidgetDecl::motion)
};

class Popout;

class Host {
public:
    explicit Host(Env &env);
    ~Host();
    Host(const Host &) = delete;
    Host &operator=(const Host &) = delete;

    // True when this build can run plugins (the runtime library was there at build time).
    static bool available();
    static std::string unavailableReason();

    // Reads the packages and loads the enabled ones; `stash` from a previous version's stash().
    void start(std::string_view stash);
    // Every plugin's own stash (plugin.stash), for the next version of the interface layer. Also
    // drops every plugin: call it once, on unload.
    std::string unload();

    bool timer(ms_handle t);
    // As they change, and every second while busy(): settings files edited by someone else, the enabled list.
    void poll(bool wait = false);  // wait: compile what changed here, now, instead of ahead of time
    bool busy() const;  // poll() has more to do in a second
    // What poll() reads: files, and folders anything may come into.
    void watched(const std::function<void(const std::string &)> &file, const std::function<void(const std::string &)> &folder) const;
    // The app parts' background processes (ext_background.hpp): back after a reload, and ended (false: not one).
    void processOpen(ms_handle process, const std::string &package);
    bool processExit(ms_handle process, int32_t status);
    // Broadcasts a synthetic host setting change (such as "locale") to every running plugin.
    void notifySettingChanged(std::string_view key, std::string_view value);

    // The world changed (Interface::onWindow / onWorkspaces), for the wm-events plugins asked for.
    void windowEvent(uint32_t what, const Window &w);
    void workspaceEvent(uint32_t active);

    // The rules for a window that has just appeared (MS_ADDED, not yet mapped).
    RuleEffect rulesFor(const Window &w) const;
    // Windows a rule or a plugin floated: the tiling leaves them floating.
    bool keepsFloating(uint64_t window) const;
    void windowGone(uint64_t window);

    std::vector<Command> commands() const;
    // "" when it ran (the plugin's reply in *reply), else why not.
    std::string run(const std::string &qualified, const std::vector<std::string> &args, std::string *reply = nullptr);
    // A plugin command's default keys (after every built-in binding passed).
    bool key(uint32_t sym, uint32_t mods);
    // Those keys, as {mods, keysym}, for Interface::keyRulesSync().
    std::vector<std::pair<uint32_t, uint32_t>> boundKeys() const;
    uint32_t keysGen() const;  // another number whenever they may have changed

    std::vector<desktop::DesktopWidgetPlugin *> desktopWidgets();

    // The running plugins' bar styles, for the registry (styles/bar_style_registry.hpp).
    std::vector<bar::BarStylePlugin *> barStyles() const;
    // A bar built from one of them (a WasmBarView, ext/ext_bar.hpp).
    static bool ownsBar(const ui::BarView *v);
    static std::string barStyleOf(const ui::BarView *v);  // its style's registry id ("" not one)

    std::vector<BarButton> barButtons() const;
    // The enabled plugins' "shortcut" slot openers (key ext:<pkg>/<widget>, manifest icon and
    // title): the bar's quick row and the control centre's tiles list them while the plugin is on.
    std::vector<BarButton> shortcuts() const;
    // The enabled packages' apps (a package whose parts failed to load is left out).
    std::vector<AppInfo> apps() const;
    // A click on a bar button: its popout opens out of `from` (or closes, if it was the open
    // one), or the plugin's widget is told (no popout declared). True if the key was a plugin's.
    bool barClick(const std::string &key, const ui::hero::Launch &from);
    void closePopout();
    // The bar style draws windows folding away and coming back (manifest sealed.windowMotion, windows.animate):
    // how long one takes, ms; 0: it doesn't (or its frames took too long: the host's own flights then).
    uint32_t flightMs(const ui::BarView *bar, bool minimizing) const;
    ms_handle flightOpen(ui::BarView *bar, const WindowFlight &f);  // its canvas, over everything the way crosses; 0: refused
    // At `t` (0..1) now. False: it's gone or failed; land the window.
    bool flightStep(ui::BarView *bar, ms_handle flight, float t);
    void flightAim(ui::BarView *bar, ms_handle flight, const ms_rect &box, const ms_rect &tile);
    void flightClose(ui::BarView *bar, ms_handle flight);
    bool flightPaint(ui::BarView *bar, ms_handle node, const ms_canvas_target &t);
    // The popout's share of the bar's drawing and input (glue/topbar_glue.cpp), as the tray menu's.
    bool popoutHeld() const;  // open, or fading out
    // The bar in force pours it out of its button (opening) or back in: false, its own way. `key`: what it is (a
    // pour of the same key still opening turns round from where it got to).
    bool pour(uint64_t key, const PourSource &src, bool opening);
    uint32_t pourMs(bool closing) const;  // 0: no bar in force pours
    // The system's popout `kind` ("control", "calendar", "media", "launcher", "notifications", "menu") drawn by the bar style in force (manifest
    // sealed.popouts): only while the plugin draws the bar's content and has what that popout needs. The
    // built-in one opens otherwise.
    bool drawsPopout(const ui::BarView *bar, const std::string &kind) const;
    // The bar shows the focused app's menu titles: 0 no, 1 it is to be told them, 2 and has them up.
    int menuTitles(const ui::BarView *bar) const;
    // An "app-menu" not `pressed` for takes the place of the one of the title beside it, at once.
    void openPopout(const ui::BarView *bar, const std::string &kind, const std::string &tab, const ui::hero::Launch &from, bool pressed = true,
                    const MenuShape &menu = {});
    // The open menu's items are others now: as high as they need.
    void menuShape(const ui::BarView *bar, const MenuShape &menu);
    // `pressed`: from its button (a press outside that just closed it isn't undone by its click).
    // Which is open: "control:<tab>", "calendar", "media", "" none.
    std::string barPopout() const;
    // Parts of the system changed: plugins that may read them are told (setting-changed "system:<part>").
    void systemChanged(const std::vector<std::string> &parts);
    bool popoutOpen() const;
    // A text field in it has the keyboard; `presses` as in plugins::draw::Typed.
    struct Typed { const void *popout = nullptr; bool secret = false; uint32_t presses = 0; };
    Typed popoutTyped() const;
    // A click on this bar button would open a popout (not an app; not the one open now).
    bool opensPopout(const std::string &key) const;
    // Opens it for a drag held over the button.
    void dragOpen(const std::string &key, const ui::hero::Launch &from);
    ms_rect popoutBox() const;
    void popoutFrame(const ui::PopoutFrame &f);  // where popouts hang now (each bar sync)
    void popoutGlass(uint32_t material);
    bool popoutDressed() const;  // it has glass whatever the cards have
    void popoutPointer(double x, double y);
    bool popoutButton(uint32_t button, bool pressed);
    bool popoutAxis(double dy, int32_t v120y, uint32_t source);  // the wheel over it
    bool popoutKey(uint32_t sym, uint32_t mods, uint32_t keyChar);  // keyChar: what it types (host.keyChar())
    bool popoutSettled(ms_handle node);
    bool popoutPaint(ms_handle node, const ms_canvas_target &t);

    // The command palette (sdk/wit/palette.wit): every enabled plugin's group, each asked now and
    // timed. One past the ceiling (kPaletteCeilingMs) is left out; at the third it stays out until
    // it is reloaded. `reservedTitles`/`reservedWords`: the system's groups and words (a plugin's
    // that clash are left out and say so in its log).
    std::vector<PaletteGroup> paletteGroups(const std::vector<std::string> &reservedTitles, const std::vector<std::string> &reservedWords);
    // A plugin's row was chosen: "" or why not. It may start one of the package's apps.
    std::string paletteActivate(const std::string &pkg, const std::string &rowId, const std::string &query);
    static constexpr uint32_t kPaletteCeilingMs = 16, kPaletteDeadlineMs = 100;

    // Starts one of a package's apps with args (or hands them to the running one and raises its
    // window), out of its bar button if it has one on the bar. "" or why not.
    std::string startApp(const std::string &pkg, const std::string &appId, const std::vector<std::string> &args);
    // Toggles one of a package's apps out of `from` as its bar button does: closes it if focused,
    // raises it if open, else starts it.
    void toggleApp(const std::string &pkg, const std::string &appId, const ui::hero::Launch &from);
    // A bar key that opens an app ("ext:<pkg>/<widget>"), or the first opener of `pkg`'s app.
    std::string openerKey(const std::string &pkg, const std::string &appId) const;
    // The app a package id + app id name exists, its package is enabled and sound.
    bool hasApp(const std::string &pkg, const std::string &appId) const;

    // Where an app's window goes, for one of a plugin's apps (its xdg app id), nullopt otherwise.
    // `consume`: the opener's position is used up (the window is being placed now).
    std::optional<AppPlace> appPlace(const Window &w, bool consume) const;
    // Where an app window with place "last" was when it moved or closed (screen px).
    void rememberPlace(const std::string &xdgAppId, const ms_rect &r);

    // `msg plugin pkg ...`
    std::string msg(std::string_view args);

    struct Impl;

private:
    void openApp(struct Instance &inst, const std::string &appId, const ui::hero::Launch &from, const std::vector<std::string> &args = {},
                 bool toggle = true);
    std::unique_ptr<Impl> d;
};

}  // namespace stillwater::ext
