// The Control menu, drawn by the plugin with Skia: one sheet at the bar's right end, 380 wide, for
// everything the status icons stand for. It always opens in the same place; its height follows the
// tab shown (up to the screen's room; past that the pane scrolls).
//
//   tab rail   Control, then one tab per item (sound, network, Bluetooth, battery, Tailscale,
//              display), each with the glyph the bar shows
//   Control    a large button per item (the body switches it, the arrow opens its tab), the levels
//              (volume, brightness, keyboard backlight), and a row: Settings, Switch user (where the power menu has it), Lock, Power
//   Sound      the output's and microphone's level, the output devices, each app's stream
//   Network    the wired link, Wi-Fi and the networks in range, VPNs
//   Bluetooth  the radio, the paired devices (a click connects or drops one)
//   Battery    the charge and its estimate, the power mode, the charge limit, stay awake
//   Tailscale  the switch, the tailnet's state, and its machines (copyable IPs)
//   Display    every monitor's brightness, warm light, dark mode, the keyboard's light
//
// An item keeps its button and tab whether or not its icon is on the bar (Settings > Desktop > Bar).
// The sliders icon opens the first tab, a status icon its own; the same one again, Escape, the close
// button or a press outside close it.
//
// Every status value is the ui_service's snapshot (services/ui_service.hpp) and every change one of
// its Commands; the rest are ControlActions for the glue. The shortcuts are a popout of their own
// (shell_ui/bar/shortcuts_popout.hpp).
#pragma once

#include "shell_ui/base/popout_frame.hpp"
#include "stillwater/plugin.hpp"
#include "services/ui_service.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/motion.hpp"
#include "ui/kit/state_glyph.hpp"
#include "shell_ui/base/popout_keys.hpp"
#include "ui/kit/ui.hpp"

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
    struct Monitor {
        std::string name, label;      // the connector, what to call it
        int percent = 0;
        bool operator==(const Monitor &) const = default;
    };
    std::vector<Monitor> monitors;    // those whose brightness can be set, the main one first
    int kbdBacklight = -1;            // 0..100; -1 unavailable
    std::string kbdName;
    int warmthK = 6500;               // the screen's colour temperature (6500: none)
    bool dark = false;
    bool canStayAwake = false;        // settingsd's timers answer
    int stayAwakeMin = 0;             // how long it was asked for (0: off)
    std::string stayAwakeUntil;       // "15:40"
    bool canSwitch = false;           // others can be switched to: the last row has "Switch user"
    bool shortcuts = false;           // a button for them in the header (a bar with no more button)
    bool operator==(const ControlConfig &) const = default;
};

struct ControlAction {
    enum Kind { Command, Settings, OldSettings, Copy, Brightness, KbdBacklight, Warmth, Dark, StayAwake, Run } kind = Command;
    svc::Command command;  // Command
    std::string page;      // Settings: the page
    std::string text;      // Copy: the text; Brightness: the monitor; Run: "settings" | "switch" | "lock" | "power" | "shortcuts"
    int value = 0;         // Brightness, KbdBacklight: 0..100 (-1: the last level again); Warmth: K; Dark: 0 | 1; StayAwake: minutes (0: off)
};

class ControlPopout {
public:
    ControlPopout(const Host &host, Gpu &gpu);
    ~ControlPopout();
    void setHandler(std::function<void(const ControlAction &)> h) { handler_ = std::move(h); }
    bool isOpen() const { return open_; }
    const std::string &tab() const { return tab_; }
    // Opens on a tab ("overview", "audio", "wifi", "bluetooth", "battery",
    // "tailscale", "display"); open already: switches to it (the caller closes on the
    // same trigger).
    void open(const std::string &tab, bool byKey = false);
    std::string tabName() const;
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
    bool key(uint32_t sym, uint32_t mods = 0);
    // The keyboard in it (base/popout_keys.hpp).
    PopoutKeys &keys() { return keys_; }
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

private:
    struct Tab {
        std::string key, icon, name, page;
        kit::StateGlyph state;  // in the icon's place when it has one
    };
    std::vector<Tab> tabs() const;
    float left() const;
    float topY() const;  // the canvas\'s top: the config\'s, or off the sidebar\'s bar
    float maxHeight() const;
    void retarget(float h, uint64_t now);
    void setTab(const std::string &t);
    void send(const svc::Command &c);
    void act(ControlAction::Kind kind, int value, const std::string &text = {});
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
    void drawDisplay(float x, float w, float &y);
    void section(const char *title, float x, float &y);
    void divider(float x, float w, float &y);
    void warmthRow(float x, float w, float &y);
    void onEvent(const kit::Event &e);
    void reveal(const kit::AccessNode &n);
    void level(const std::string &id, const std::string &title, const std::string &device, const char *icon, const char *offIcon, int value, bool muted,
               int maxLevel, float x, float w, float &y, int minLevel = 0, bool canToggle = true, const char *toggleTip = nullptr);
    void switchRow(const std::string &id, const char *icon, const std::string &text, const std::string &sup, bool on, float x, float w, float &y, const kit::StateGlyph &state = {});
    void tile(const Tab &t, const std::string &sub, bool on, kit::Box b);
    // A tab's glyph, centred: its state glyph, or its icon swapping as it changes.
    void tabGlyph(const std::string &id, const Tab &t, float cx, float cy, float size, Rgba color, Rgba ground, float fillAxis);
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
    int warmK_ = 4500;      // what the warm light's switch turns on: the last one set
    kit::Ui ui_;
    PopoutKeys keys_;
    std::function<void(const ControlAction &)> handler_;
};

}  // namespace stillwater::ui
