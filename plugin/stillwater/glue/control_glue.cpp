// The built-in bars' right end: what its Control menu, its shortcuts' popout and its bell need of the
// rest of the interface (shell_ui/bar/control_popout.hpp, parts/shortcuts_part.hpp, parts/bar_right.hpp).
#include "interface.hpp"

#ifdef MYSHELL_HAVE_SKIA

#include "ext/ext_host.hpp"
#include "services/color_scheme.hpp"
#include "services/launcher.hpp"
#include "services/settingsd_client.hpp"
#include "display/monitor_brightness.hpp"
#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/prompts/notify_ui.hpp"
#include "shell_ui/launcher/start_panel.hpp"
#include "ui/skia_gpu.hpp"
#include "shell_ui/bar/topbar.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>

namespace stillwater::iface {

namespace {
ui::hero::Launch from(const ui::BarView *bar, const std::string &key) {
    return bar ? bar->launch(key) : ui::hero::Launch{};
}
}  // namespace

bool Interface::builtinBar() const { return !(skiaBar_ && ext::Host::ownsBar(skiaBar_)); }

// Where something with no button of its own on the bar opens from.
std::string Interface::overflowKey() const { return builtinBar() ? "more" : "square"; }

std::string Interface::shortcutKey(const std::string &id) const {
    const std::vector<std::string> shown = shownBarActions();
    for (size_t i = 0; i < shown.size(); ++i)
        if (shown[i] == id) return topBarLayout() ? "quick:" + std::to_string(i) : "sc:" + id;
    return overflowKey();
}

// One of the palette's settings (ipc/palette_settings.cpp), read or set as it does.
int Interface::settingNow(const char *key, int fallback) {
    paletteSettingsInit();
    for (const PaletteSetting &s : paletteSettings_)
        if (s.key == key && s.get) return s.get().value_or(fallback);
    return fallback;
}

void Interface::settingSet(const char *key, int value) {
    paletteSettingsInit();
    for (const PaletteSetting &s : paletteSettings_)
        if (s.key == key && s.set) return s.set(value);
}

void Interface::controlAct(const ui::ControlAction &a) {
    using K = ui::ControlAction;
    switch (a.kind) {
    case K::Settings: openSettingsApp(a.page); break;
    case K::OldSettings:
        if (shellPresent()) broadcast("EVENT:SHELL_OPEN settings " + a.page);
        else openSettingsApp(a.page);
        break;
    case K::Copy: clipboard_.copyText(a.text, "stillwater.control"); return;
    case K::Brightness:
        if (a.text.empty() || !setMonitorBrightness(a.text, a.value)) setControlBrightness(a.value);
        break;
    case K::KbdBacklight: setControlKbdBacklight(a.value); break;
    case K::Warmth: settingSet("warmth", a.value); break;
    case K::Dark: settingSet("darkMode", a.value); break;
    case K::StayAwake:
        for (const settingsd::TimerRun &t : timers_ ? timers_->timers().timers : std::vector<settingsd::TimerRun>{})
            if (t.key == "stayAwake") timersAct("cancel", t.id);
        if (a.value > 0) timersAct("start", "stayAwake 1 +" + std::to_string(a.value * 60));
        break;
    case K::Run:
        if (a.text == "lock") lockSession(0);
        else if (a.text == "switch") {  // as the power menu's
            if (canSwitchScreen()) switchScreen();
        }
        else if (a.text == "shortcuts") shortcutsOpen("square");
        else runQuickAction(a.text, false, "square");
        break;
    case K::Command:
        if (uiService_) uiService_->send(a.command);
        break;
    }
    skiaBarSync();  // the open tab's icon follows
}

void Interface::controlFill(ui::ControlConfig &cc) {
    cc.shortcuts = !builtinBar();
    cc.canSwitch = canSwitchScreen();
    cc.warmthK = warmthK_;
    cc.dark = scheme_ && scheme_->dark();
    // The rest is read while it is seen: closing too, or its rows are gone from it on the way out.
    if (!skiaControl_->isOpen() && !skiaControl_->canvas()) return;
    for (const auto &o : world.outputs)
        if (const int p = brightness_ ? brightness_->percent(o.name) : -1; p >= 0) cc.monitors.push_back({o.name, panelConnector(o.name) ? "Built-in display" : o.name, p});
    if (cc.monitors.empty()) {
        std::string name;
        if (const int p = controlBrightness(name); p >= 0) cc.monitors.push_back({"", name, p});
    }
    cc.kbdBacklight = controlKbdBacklight(cc.kbdName);
    if (timers_) {
        const settingsd::TimersState &st = timers_->timers();
        cc.canStayAwake = st.connected;
        for (const settingsd::TimerRun &t : st.timers)
            if (t.key == "stayAwake" && t.value) {
                cc.stayAwakeMin = int(std::lround(double(t.endMs - t.startMs) / 60000.0));
                cc.stayAwakeUntil = t.endLabel;
            }
    }
}

BarRight Interface::barRightNow(const std::map<std::string, std::string> &modes) {
    BarRight r;
    r.modes = modes;
    r.warmthK = warmthK_;
    if (castRecording()) r.recordingSec = int64_t((host.timeMs() - castStart_) / 1000);
    notifyBell(r.unread, r.dnd);
    r.rings = notifyRings_;
    r.clips = clips_;
    r.moreOpen = shortcutsUi_ && shortcutsUi_->isOpen();
    r.bellOpen = notifyCenter_ && notifyCenter_->isOpen();
    return r;
}

// The recording pill counts the seconds.
void Interface::recordTick() {
    if (castRecording() == (recordTimer_ != 0)) return;
    if (recordTimer_) host.timerCancel(recordTimer_), recordTimer_ = 0;
    else recordTimer_ = host.timerStart(1000, true);
}

void Interface::shortcutsEnsure() {
    if (shortcutsUi_ || !gpu_) return;
    shortcutsUi_ = new ShortcutsPart(host, *gpu_, [this](const std::string &what, const std::string &id) {
        if (what == "pin") {
            if (svc::launcher::toggleBarAction(storedPin(id))) launcherSettingsChanged();
            return;
        }
        // Out of its own button where it has one, else the more button.
        runQuickAction(id, what == "hold", shortcutKey(id));
        skiaBarSync();
    });
}

void Interface::shortcutsSync(const ui::PopoutFrame &frame, const std::vector<std::string> &shown) {
    if (!shortcutsUi_) return;
    ui::ShortcutsConfig c;
    c.frame() = frame;
    // What the Control menu's last row and the bell are for isn't here again.
    const auto elsewhere = [this](const std::string &id) { return id == "settings" || (id == "accounts" && canSwitchScreen()) || id == "power" || (builtinBar() && id == "notifications"); };
    const auto pinned = [&](const std::string &id) { return std::find(shown.begin(), shown.end(), id) != shown.end(); };
    for (const auto &a : svc::launcher::builtinShortcuts()) {
        if (elsewhere(a.id)) continue;
        const bool stop = std::string(a.id) == "screenshot" && castRecording();
        const bool away = std::string(a.id) == "keyboard" && osk_.isOpen();
        if (std::string(a.id) == "rotation") {
            // What a click does.
            const char *text = rotationOn() ? rotationLocked() ? "Unlock rotation" : "Lock rotation" : rotationHand() ? "Turn back" : a.label;
            c.tiles.push_back({a.id, rotationOn() && !rotationLocked() ? "screen_lock_rotation" : a.icon, text, a.hold, pinned(a.id)});
            continue;
        }
        c.tiles.push_back({a.id, stop ? "stop" : away ? "keyboard_hide" : a.icon, stop ? "Stop recording" : away ? "Hide keyboard" : a.label, a.hold, pinned(a.id)});
    }
    if (ext_)
        for (const ext::BarButton &b : ext_->shortcuts()) c.tiles.push_back({b.key, quickIcon(b.key), b.title, false, pinned(b.key)});
    shortcutsUi_->update(c);
    shortcutsUi_->setGlass(popoutGlass(frame.theme, shortcutsUi_->box()));
}

bool Interface::popoutByKey(const std::string &what) {
    if (!skiaBar_ || fullscreenShown()) return false;
    if (paletteUiOpen()) paletteUiClose();
    const bool notes = what == "notifications";
    // The one in the way of the other goes; its own key again shuts it.
    if (notifyCenter_ && notifyCenter_->isOpen() && !notes) notifyCenter_->close();
    if (what == "control") {
        if (!skiaControl_) return false;
        if (skiaControl_->isOpen()) skiaControl_->close();
        else if (ext_ && ext_->barPopout().rfind("control", 0) == 0) ext_->closePopout();  // the bar's own
        else skiaControlOpen("square", true);
    } else if (what == "shortcuts") {
        shortcutsEnsure();
        if (!shortcutsUi_) return false;
        if (shortcutsUi_->isOpen()) shortcutsUi_->close();
        else shortcutsOpen(overflowKey(), true);
    } else {
        if (!notifyCenter_ || !notifyFlag_) return false;
        if (!notifyCenter_->isOpen()) {
            broadcast("EVENT:SHELL_OPEN close panels");
            skiaBar_->closeMenu();
            barCardsClose();
            if (skiaControl_) skiaControl_->close();
        }
        popoutKeyed_ = true;
        notifyCommand("toggle");
        popoutKeyed_ = false;
    }
    skiaBarSync();
    return true;
}

void Interface::shortcutsOpen(const std::string &key, bool byKey) {
    if (!shortcutsUi_ || !skiaBar_ || shortcutsUi_->isOpen()) return;
    broadcast("EVENT:SHELL_OPEN close panels");
    skiaBar_->closeMenu();
    barCardsClose();
    if (skiaControl_) skiaControl_->close();
    shortcutsUi_->open(from(skiaBar_, key), byKey);
    skiaBarSync();
}

void Interface::shortcutsClicked() {
    if (!shortcutsUi_ || !skiaBar_) return;
    broadcast("EVENT:SHELL_OPEN close panels");
    skiaBar_->closeMenu();
    shortcutsUi_->clicked(from(skiaBar_, "more"));
    skiaBarSync();
}

// The cards that hang from the bar: the shortcuts, an icon's menu.
void Interface::barCardsClose() {
    if (shortcutsUi_) shortcutsUi_->close();
    if (iconMenu_) iconMenu_->close();
}

std::string Interface::shortcutsMsg(const std::string &verb) {
    if (!shortcutsUi_) return "no shortcuts popout";
    if (verb == "close") barCardsClose(), skiaBarSync();
    else shortcutsOpen(overflowKey());
    const ms_rect b = shortcutsUi_->box();
    return shortcutsUi_->isOpen() ? "shortcuts open at " + std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h) : "shortcuts closed";
}

std::string Interface::barRightMsg() const {
    auto at = [](const ms_rect &b) { return std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h); };
    std::string o = skiaControl_ && skiaControl_->isOpen() ? "control " + skiaControl_->tab() + " " + at(skiaControl_->box()) : "control shut";
    o += shortcutsUi_ && shortcutsUi_->isOpen() ? "\nshortcuts " + at(shortcutsUi_->box()) : "\nshortcuts shut";
    o += "\n" + iconMenuMsg();
    if (skiaStart_) o += "\n" + skiaStart_->layoutText();
    bool unread = false, dnd = false;
    notifyBell(unread, dnd);
    o += std::string("\nbell") + (unread ? " unread" : "") + (dnd ? " dnd" : "") + (notifyCenter_ && notifyCenter_->isOpen() ? " open " + at(notifyCenter_->box()) : "");
    o += shotMenuOpen() ? "\nshotmenu open" : "\nshotmenu shut";
    o += osk_.menuOpen() ? "\noskmenu " + at(osk_.menuBox()) : "\noskmenu shut";
    o += rotationMenu_ && rotationMenu_->isOpen() ? "\nrotationmenu " + at(rotationMenu_->box()) : "\nrotationmenu shut";
    // The control the keyboard is on in one of these.
    std::string held = "none";
    const auto in = [&](auto *p) {
        if (!p || !p->isOpen()) return;
        if (const auto n = p->keys().held()) held = controlWords(n->is);
    };
    in(skiaControl_), in(shortcutsUi_), in(notifyCenter_);
    o += "\nheld " + held;
    o += "\nicons";
    for (const std::string &k : statusShown_) o += " " + k;
    return o;
}

}  // namespace stillwater::iface

#endif
