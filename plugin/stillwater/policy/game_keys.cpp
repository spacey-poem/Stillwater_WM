// Sticky modifiers stand aside for games. A tapped Ctrl that toggles crouch, Shift tapped twice to
// sprint: in a game those must stay plain keys. While the focused window is a game, the core gets
// key_modes with sticky modifiers and Shift's double tap off, and the Caps Lock key as Caps Lock
// where it was the launcher's (a remap to Escape, Ctrl... stays: that is the keyboard's layout).
// Back on any other window, the settings as they are. Off with input.conf games_keys_off=0.
//
// A game, first match wins (gameReason; the reason shows in Settings and `msg plugin modhint`):
//   1. the person's own list (game_apps.conf, an app id per line; Settings > Keyboard > Typing)
//   2. it holds the keyboard (keyboard-shortcuts-inhibit; the core also skips sticky keys itself)
//   3. it locked the pointer (mouse look) since it got the focus: a game until the focus leaves
//   4. Steam's: an X11 class steam_app_<id> (Proton), or SteamAppId / SteamGameId in its
//      process's environment; Proton's STEAM_COMPAT_DATA_PATH; gamescope
//   5. started through gamemoderun (libgamemodeauto in LD_PRELOAD)
//   6. its desktop entry's Categories has Game
// Wine alone is no game (Notepad++, an installer). An X11 window's pid is its own process's
// (glue/x11_glue.cpp sets it at the top of onWindow), so Proton and Wine games are read the same.
// Game stores and launchers are no games (Steam, Lutris, Heroic...: by app id, or a desktop entry
// with PackageManager beside Game), unless on the person's list. A process's environment counts
// only for an app with no desktop entry or a Game one (a browser opened from a game inherits it).
//
// gamePlaceReason: the signals that hold from a window's first commit and say "game" alone
// (1, 4, 5, 6): they send it to the game workspace (roles/game_workspace.cpp) and decide game
// mode. 2 and 3 (a VM, a remote desktop, Blender do those too) only turn sticky keys off.
#include "interface.hpp"
#include "util/config.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr const char *kAppsFile = "game_apps.conf";

bool isSettings(const std::string &appId) { return appId == "stillwater-settings" || appId == "myshell-settings"; }

// Game stores and launchers: their desktop entries say Game, their windows are none.
bool isGameStore(const std::string &appId) {
    static const char *const kIds[] = {
        "steam", "Steam", "steamwebhelper", "com.valvesoftware.Steam",
        "lutris", "net.lutris.Lutris",
        "heroic", "com.heroicgameslauncher.hgl",
        "itch", "io.itch.itch",
        "minigalaxy", "io.github.sharkwouter.Minigalaxy",
        "bottles", "com.usebottles.bottles",
        "org.prismlauncher.PrismLauncher", "prismlauncher",
        "net.davidotek.pupgui2", "page.kramo.Cartridges",
        "com.github.Matoking.protontricks", "protontricks",
    };
    for (const char *id : kIds)
        if (appId == id) return true;
    return false;
}

bool steamAppClass(const std::string &appId) {
    constexpr std::string_view p = "steam_app_";
    if (appId.size() <= p.size() || appId.compare(0, p.size(), p) != 0) return false;
    return std::all_of(appId.begin() + long(p.size()), appId.end(), [](unsigned char c) { return std::isdigit(c); });
}

// What a process's environment says, read once: "" none.
std::string environReason(uint32_t pid) {
    std::ifstream in("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
    if (!in) return {};
    std::string why;
    for (std::string var; std::getline(in, var, '\0');) {
        const size_t eq = var.find('=');
        if (eq == std::string::npos) continue;
        const std::string_view k(var.data(), eq), v(var.data() + eq + 1, var.size() - eq - 1);
        if ((k == "SteamAppId" || k == "SteamGameId") && !v.empty() && v != "0") return "Steam";
        if (k == "STEAM_COMPAT_DATA_PATH" && !v.empty()) why = "Proton";
        else if (k == "LD_PRELOAD" && v.find("libgamemodeauto") != std::string_view::npos && why.empty()) why = "GameMode";
    }
    return why;
}
}  // namespace

void Interface::gameAppsLoad() {
    gameApps_.clear();
    if (std::ifstream in(configPath(kAppsFile)); in)
        for (std::string line; std::getline(in, line);) {
            while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
            if (!line.empty() && line[0] != '#') gameApps_.insert(line);
        }
}

void Interface::gameAppsSave() const {
    if (std::ofstream out(configPath(kAppsFile), std::ios::trunc); out) {
        out << "# Apps where sticky modifiers and Shift's double tap are off (Settings > Keyboard > Typing)\n";
        for (const auto &a : gameApps_) out << a << "\n";
    }
}

std::string Interface::gamePlaceReason(const Window &w) {
    if (w.appId.empty() || isSettings(w.appId)) return {};
    if (gameApps_.count(w.appId)) return "on your list";
    if (isGameStore(w.appId)) return {};
    if (steamAppClass(w.appId)) return "Steam (Proton)";
    if (w.appId == "gamescope") return "gamescope";
    const svc::AppEntry *entry = nullptr;
    if (apps_)
        if (auto cat = apps_->get()) entry = cat->findLoose(w.appId);
    if (entry && entry->gameStore) return {};
    if (w.pid && (!entry || entry->game)) {
        auto it = gamePidWhy_.find(w.pid);
        if (it == gamePidWhy_.end()) it = gamePidWhy_.emplace(w.pid, environReason(w.pid)).first;
        if (!it->second.empty()) return it->second;
    }
    if (entry && entry->game) return "a game (its desktop entry)";
    return {};
}

std::string Interface::gameReason(const Window &w) {
    if (w.appId.empty() || isSettings(w.appId)) return {};
    if (gameApps_.count(w.appId)) return "on your list";
    if (!isGameStore(w.appId)) {
        if (w.keysInhibit()) return "it holds the keyboard";
        if (w.id == gameLockWin_) return "it locked the pointer";
    }
    return gamePlaceReason(w);
}

bool Interface::gameKeysOff() const {
    auto it = settings_.input.find("games_keys_off");
    return !gameWhy_.empty() && (it == settings_.input.end() || it->second != "0");
}

// A monitor's refresh may vary with a game's frames (the core's vrr.rs): it asks which full-screen windows are games.
void Interface::gameTell(const Window &w) {
    if (!w.fullscreen()) return;
    const bool game = !gamePlaceReason(w).empty();
    if (auto [it, fresh] = gameTold_.try_emplace(w.id, game); !fresh) {
        if (it->second == game) return;
        it->second = game;
    }
    host.windowGame(w.id, game);
}

// After each window event: the focused window decides.
void Interface::gameKeysCheck(uint32_t what, const Window &changed) {
    if (what == MS_REMOVED) {
        // Its process's answer goes with its last window (pids come back).
        bool other = false;
        for (const auto &[id, w] : world.windows) other = other || (id != changed.id && w.pid == changed.pid);
        if (!other) gamePidWhy_.erase(changed.pid);
        gameTold_.erase(changed.id);
    } else {
        gameTell(changed);
    }
    const Window *f = world.focused();
    const uint64_t id = f ? f->id : 0;
    if (id != gameFocusId_) {
        gameFocusId_ = id;
        gameLockWin_ = 0;  // a lock counts until the focus leaves
    }
    if (f && f->pointerLocked()) gameLockWin_ = id;
    if (f && !f->appId.empty() && !isSettings(f->appId)) gameLastApp_ = f->appId;
    const std::string why = f ? gameReason(*f) : std::string();
    // Game mode (roles/game_workspace.cpp): the focused window a game by the reliable signals.
    const bool mode = f && gameWorkspaceOn() && !gamePlaceReason(*f).empty();
    if (why == gameWhy_ && mode == gameMode_) return;
    gameWhy_ = why;
    gameMode_ = mode;
    keyModesPush();
}

// GET_GAME_KEYS -> EVENT:GAME_KEYS {"on":1,"apps":[...],"last":"<app id>","detected":[{"app":..,"why":..}]}
// SET_GAME_APPS add|remove <app id>, SET_GAME_APPS reload: the list (game_apps.conf), saved here.
void Interface::gameKeysCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    if (cmd == "SET_GAME_APPS") {
        std::string verb, app;
        args >> verb >> app;
        if (verb == "add" && !app.empty()) gameApps_.insert(app), gameAppsSave();
        else if (verb == "remove" && !app.empty()) gameApps_.erase(app), gameAppsSave();
        else if (verb == "reload") gameAppsLoad();
        gameWhy_ = "\x01";  // look again
        for (const auto &[id, w] : world.windows) gameTell(w);
        // A window of the app just added goes to the game workspace now.
        if (verb == "add") gameCheckAll();
        if (const Window *f = world.focused()) gameKeysCheck(MS_CHANGED, *f);
        else gameWhy_.clear(), keyModesPush();
    }
    std::string s = "EVENT:GAME_KEYS {\"on\":";
    auto it = settings_.input.find("games_keys_off");
    s += (it == settings_.input.end() || it->second != "0") ? "1" : "0";
    s += ",\"apps\":[";
    bool first = true;
    for (const auto &a : gameApps_) s += (first ? "\"" : ",\"") + jsonEscape(a) + "\"", first = false;
    s += "],\"last\":\"" + jsonEscape(gameLastApp_) + "\",\"detected\":[";
    first = true;
    std::set<std::string> seen;
    for (const auto &[wid, w] : world.windows) {
        if (!w.mapped() || gameApps_.count(w.appId) || !seen.insert(w.appId).second) continue;
        const std::string why = gameReason(w);
        if (why.empty()) continue;
        s += std::string(first ? "" : ",") + "{\"app\":\"" + jsonEscape(w.appId) + "\",\"why\":\"" + jsonEscape(why) + "\"}";
        first = false;
    }
    s += "]}";
    if (cmd == "SET_GAME_APPS") broadcast(s);
    else reply(conn, s);
}

}  // namespace stillwater::iface
