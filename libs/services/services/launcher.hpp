#pragma once
// Launching apps and keeping the launcher's settings: the shell's AppManager
// (MyShell repo apps/appmanager.cpp) without Qt, so the Skia bar, dock and
// start panel no longer ask telemetry-service to do it.
//
// Commands are strings for host.spawn (the core runs them with /bin/sh -c in
// its own environment, WAYLAND_DISPLAY set, DISPLAY removed). As AppManager:
//   - each launch in a scope of its own under the user manager's app.slice
//     (app-myshell-<program>-<random>.scope), oom_score_adj 200, so an app
//     neither shares the session's protected memory nor is spared by the OOM
//     killer before it; without a user manager, a plain start;
//   - Terminal=true apps inside the first terminal found (ptyxis, kitty, foot,
//     alacritty, gnome-terminal, xterm);
//   - the environment: GTK_THEME removed (it would pin GTK to the login's
//     light/dark), GSK_RENDERER=gl, QT_QPA_PLATFORMTHEME=kde when the Plasma
//     platform theme is installed. The core doesn't inherit what
//     myshell-autostart.sh sets up after it starts, so SSH_AUTH_SOCK is
//     pointed at gcr's (or gnome-keyring's) SSH agent when the core has none.
//
// The settings are the shell's own keys in TelemetryService.conf, in its
// encoding (util/qsettings_ini.hpp): [AppLaunchCounts] <id>, [Dock]
// pinnedApps and pinPlacements, [Launcher] quickPins (nine slots, "" empty),
// [TopBar] quickPins (a JSON array of action ids), [DesktopDisplay]
// showWidgets. Each write reads the key fresh from the file first.

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::svc::launcher {

// `s` quoted for /bin/sh.
std::string shellQuote(const std::string &s);

// The command for host.spawn that runs `command` (a /bin/sh command line, an
// app's Exec= with the field codes dropped) as AppManager::launch does.
// `scope`, when given, gets the systemd scope unit the command will run in ("" without a user
// manager): every process it starts stays in it, so a window's pid finds its launch (appScopeOf).
// `token`, when given, is an xdg-activation token for it (XDG_ACTIVATION_TOKEN, DESKTOP_STARTUP_ID).
std::string appCommand(const std::string &command, std::string *scope = nullptr, const std::string &token = "");
// A terminal running `command` (Terminal=true entries), for appCommand.
std::string inTerminal(const std::string &command);
// Whether `scope` was made by appCommand for this command line (behind the go-between or not).
bool isScopeOf(const std::string &scope, const std::string &exec);
// The same for a program and its arguments (no shell parsing of them).
std::string programCommand(const std::string &program, const std::vector<std::string> &args, std::string *scope = nullptr);
// The app-*.scope `pid` runs in ("" if none), from /proc/<pid>/cgroup: the launch it belongs to,
// whatever it forked or setsid'd since.
std::string appScopeOf(uint32_t pid);
// `name` on PATH (its full path), or "".
std::string findExecutable(const std::string &name);

// [AppLaunchCounts] <id> += 1.
bool recordLaunch(const std::string &desktopId);
// [Dock] pinnedApps: add or remove `desktopId` (added at the end).
bool setPinned(const std::string &desktopId, bool pinned);
bool isPinned(const std::string &desktopId);
// [Dock] pinPlacements: "new" | "offscreen", anything else removes it.
bool setPinPlacement(const std::string &desktopId, const std::string &placement);
std::string pinPlacement(const std::string &desktopId);
// [Launcher] quickPins: after the others (false when full or there), or out of its slot.
bool addQuickPin(const std::string &desktopId);
bool removeQuickPin(const std::string &desktopId);
// [TopBar] quickPins: a quick action pinned to the bar or taken off it.
bool toggleBarAction(const std::string &action);
// The items of the control menu that have an icon on the bar, and when that icon shows: "always",
// "needed" (`when` says when) or "hidden". [TopBar] statusIcon_<id>. The menu keeps every item.
struct StatusItem {
    const char *id, *name, *icon, *when, *shipped;
};
const std::vector<StatusItem> &statusItems();
std::string statusIconMode(const std::string &id);
bool setStatusIconMode(const std::string &id, const std::string &mode);
// [TopBar] quickPins as stored (the default {"settings", "clipboard"} until set), in bar order.
std::vector<std::string> barActions();
// Is `action` pinned (the old built-in scratchpad's "scratchpad" counts as the plugin's shortcut)?
bool barActionPinned(const std::string &action);
// Pinned at the end, or taken off (with its legacy alias). False when nothing changed.
bool setBarAction(const std::string &action, bool pinned);

// The shell's own shortcuts (the control centre's tiles, pinnable to the bar), in their order.
// Plugins' come after them as "ext:<package>/<bar widget>" (a widget with slot "shortcut").
struct BarShortcut {
    const char *id, *icon, *label;
    bool hold;  // holding the tile does something more (Settings: its last page; Screenshot: a window)
};
const std::vector<BarShortcut> &builtinShortcuts();
// A stored pin under the id it has now: the ids of built-in shortcuts that became plugins'
// ("scratchpad" -> its package's "ext:..." shortcut), else itself. The only place they're named.
std::string currentAction(const std::string &stored);
// The stored pins that stand for `action` (itself and its old ids).
bool sameAction(const std::string &stored, const std::string &action);
// [DesktopDisplay] showWidgets.
bool setShowWidgets(bool on);

}  // namespace stillwater::svc::launcher
