// The bar's right-end popout drawn by the plugin with Skia: one sheet for
// what were two, the status strip's (StatusStrip.qml, status/*Panel.qml) and
// the square's quick actions (QuickPanel.qml, QuickActions.js). It hangs
// under the bar's right end, 380 wide, its height following the tab shown
// (it grows or shrinks to the new tab on the standard curve, up to the
// screen's room; past that the pane scrolls).
//
//   tab rail   Overview, then one per status icon the ui_service has
//   Overview   quick toggles (Wi-Fi, Bluetooth, Tailscale, power mode: the
//              body flips it, the chevron opens its tab), the output and
//              microphone levels, the shortcuts (QuickActions.js) in rows of
//              three: a click runs one, a long press its "hold", a right
//              click pins it to the bar or unpins it (a pin badge shows)
//   Sound      the output's and microphone's level (to 150 %, with mute), the
//              output devices, each app's stream
//   Wi-Fi      the radio, the link, the networks in range (a saved or open
//              one connects; a new secured one opens the Settings page)
//   Bluetooth  the radio, the paired devices (a click connects or drops one)
//   Battery    the charge and its estimate, the power mode, the charge limit
//   Tailscale  the switch, the tailnet's state, and its machines (copyable IPs)
//
// The square opens it on Overview, a status icon on its tab; the same
// trigger again, Escape, the close button or a press outside close it.
//
// Every status value is the ui_service's snapshot (services/ui_service.hpp)
// and every change one of its Commands. What a shortcut does stays the
// shell's (EVENT:SHELL_OPEN qa run|hold|pin <id>), as does what the plugin
// cannot do (a Wi-Fi password, pairing: the Settings page).
//
// Not here: Health and Intelligence (their icons still click through to the
// shell), the battery's energy history, Tailscale's sign-in link,
// the Wi-Fi captive-portal button, the shortcuts' live glyphs
// (notifications paused, a screencast to stop: the shell's state).
#pragma once

#include "ui/popout_frame.hpp"
#include "stillwater/plugin.hpp"
#include "services/ui_service.hpp"
#include "ui/bar_theme.hpp"
#include "ui/hero.hpp"
#include "ui/motion.hpp"
#include "ui/kit/ui.hpp"
#include "ui/xp/host.hpp"

#include <functional>
#include <map>
#include <string>
#include <vector>

class SkCanvas;

namespace stillwater::ui {

class Gpu;

struct ControlConfig : PopoutFrame {
    float edge = 0;                   // the bar's right inset: the sheet ends there
    svc::Status status;
    std::vector<std::string> pinned;  // the shortcuts on the bar
    // Plugins' shortcuts (enabled plugins only), after the built-in ones: id ext:<pkg>/<widget>.
    struct Tile {
        std::string id, icon, label;
        bool operator==(const Tile &) const = default;
    };
    std::vector<Tile> extra;
    // Screen brightness and keyboard backlight (when available: percent >= 0).
    int screenBrightness = -1;     // 0..100 (set clamps 1..100); -1 unavailable
    std::string screenName;        // e.g. "eDP-1" or "Built-in display"
    int kbdBacklight = -1;         // 0..100; -1 unavailable
    std::string kbdName;           // e.g. "Built-in keyboard" or "External keyboard"
    bool operator==(const ControlConfig &) const = default;
};

struct ControlAction {
    enum Kind { Command, Settings, Shortcut, Copy, OldSettings, Brightness, KbdBacklight } kind = Command;
    svc::Command command;  // Command
    std::string page;      // Settings: the shell's page
    std::string what, id;  // Shortcut: "run" | "hold" | "pin", the action's id
    std::string text;      // Copy: text to copy to the clipboard
    int value = 0;         // Brightness / KbdBacklight: 0..100 (-1: restore last non-zero)
};

class ControlPopout {
public:
    ControlPopout(const Host &host, Gpu &gpu);
    ~ControlPopout();
    void setHandler(std::function<void(const ControlAction &)> h) { handler_ = std::move(h); }
    bool isOpen() const { return open_; }
    const std::string &tab() const { return tab_; }
    // Opens on a tab ("overview", "audio", "wifi", "bluetooth", "battery",
    // "tailscale"); open already: switches to it (the caller closes on the
    // same trigger).
    void open(const std::string &tab);
    void close();
    void update(const ControlConfig &cfg);
    bool timer(ms_handle t);
    // The core's box for this sheet landed or shut (Interface::onSettled).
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
    bool key(uint32_t sym);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }
    // The experimental Stage owns the one canvas (ui/xp/stage.hpp): this sheet keeps its tabs,
    // layout, hover and drawing, and the Stage its node and grow. Null: the sheet's own canvas.
    void setStage(xp::SheetHost *s) {
        if (s == stage_) return;
        if (open_ || canvas_) dismiss();
        stage_ = s;
    }
    // Draws the sheet into `c`, already in the sheet's own logical px (origin at its top-left).
    void record(SkCanvas *c, uint64_t now);
    // The Stage's box landed (open) or shut (closing).
    void stageSettled(bool open);

private:
    struct Tab {
        std::string key, icon, name, page;
    };
    std::vector<Tab> tabs() const;
    float left() const;
    float topY() const;  // the canvas\'s top: the config\'s, or off the sidebar\'s bar
    float maxHeight() const;
    void retarget(float h, uint64_t now);
    void setTab(const std::string &t);
    void send(const svc::Command &c);
    void shortcut(const std::string &what, const std::string &id);
    void copyIp(const std::string &ip);
    void place();
    hero::Spec heroSpec() const;
    bool fit();
    float barH() const;  // the height placed off the sidebar's bar
    float yOff() const;  // the content's offset in the canvas (over the bottom bar: at its bottom)
    void damageAll();
    void destroyNode();
    void draw(float sheetH);
    void drawOverview(float x, float w, float &y);
    void drawAudio(float x, float w, float &y);
    void drawWifi(float x, float w, float &y);
    void drawBluetooth(float x, float w, float &y);
    void drawBattery(float x, float w, float &y);
    void drawTailscale(float x, float w, float &y);
    void onEvent(const kit::Event &e);
    void level(const std::string &id, const std::string &title, const std::string &device, const char *icon, const char *offIcon, int value, bool muted,
               int maxLevel, float x, float w, float &y, int minLevel = 0, bool canToggle = true, const char *toggleTip = nullptr);
    void switchRow(const std::string &id, const char *icon, const std::string &text, const std::string &sup, bool on, float x, float w, float &y);
    void tile(const std::string &key, const char *icon, const std::string &name, const std::string &sub, bool on, kit::Box b);
    void swapGlyph(const std::string &id, const std::string &name, float cx, float cy, float size, Rgba color, float fillAxis);
    float drawPane(const std::string &key, float y);  // returns its content's height

    const Host &host_;
    Gpu &gpu_;
    ControlConfig cfg_;
    ms_handle canvas_ = 0, closeTimer_ = 0, holdTimer_ = 0, copiedTimer_ = 0;
    int32_t canvasH_ = 0;  // the canvas's height (logical px): the tallest the sheet gets
    int32_t boxH_ = 0;     // the box shown of it (the core's reveal target): the content is laid out to it
    bool open_ = false, placed_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;
    hero::Sheet heroSheet_;
    hero::Launch launch_;
    float h1_ = 0;         // the height the tab's content asks for
    std::map<std::string, float> knownH_;  // each tab's last height: the next open starts there
    double px_ = 0, py_ = 0;
    std::string tab_ = "overview";
    std::string prevTab_;      // the pane fading out after a tab switch ("" none)
    float prevScroll_ = 0, tabDir_ = 1;  // its scroll; +1: the new pane comes from the right
    float scroll_ = 0, contentH_ = 0;
    std::string dragId_;  // a slider being dragged: its value shows, not the snapshot's
    int dragValue_ = 0;
    std::string copiedIp_;  // IP whose copy button shows "Copied" confirmation
    std::vector<std::string> pinned_;  // as shown: flips at once, follows the file when it changes
    kit::Ui ui_;
    xp::SheetHost *stage_ = nullptr;
    std::function<void(const ControlAction &)> handler_;
};

}  // namespace stillwater::ui
