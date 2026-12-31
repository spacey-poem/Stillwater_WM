// The installed apps, for the plugin's own launcher: the shell's AppManager
// (apps/appmanager.cpp) read-only, without Qt. The same scan (the user's and
// the system's applications folders, flatpak exports, XDG_DATA_DIRS; the
// first .desktop of an id wins, hidden and NoDisplay ones dropped, Actions=
// kept in order), the same sort (by name), and the shell's own settings for
// what is launched most and what is pinned (~/.config/MyShell/
// TelemetryService.conf: [AppLaunchCounts], [Dock] pinnedApps, [Launcher]
// quickPins). Launching, pinning and the details window are the plugin's
// (services/launcher.hpp, ui/shell_actions.cpp), writing the same keys.
//
// The scan runs on a thread of its own, started by poll() when a folder or
// the settings changed (a stat of each), never on the compositor thread.
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct AppAction {
    std::string id, name;
    std::string exec;  // its Exec=, field codes dropped (AppManager::cleanExec)
};

struct AppEntry {
    std::string id;       // the desktop id: "org.mozilla.firefox.desktop"
    std::string name, genericName, comment, iconName, type;  // type: regular | flatpak | chrome-pwa | firefox-pwa
    std::vector<AppAction> actions;
    std::string exec;       // Exec=, field codes dropped (AppManager::cleanExec): run with /bin/sh -c
    bool terminal = false;  // Terminal=true: run inside a terminal
    bool game = false;      // Categories= has Game (sticky keys stand aside for it: policy/game_keys.cpp)
    bool hasIcon = true;    // an icon was found for it (its lookup is done: iconPathFor answers at once)
    bool gameStore = false; // Categories= has PackageManager too (Lutris...): a launcher, not a game
    bool shells = false;    // Categories= has TerminalEmulator or IDE: what runs in it may be meant to outlive its window
    std::string categories; // Categories= as it stands, ";" before and after
    // The shell's icon key (the id without ".desktop").
    std::string key() const { return id.size() > 8 && id.compare(id.size() - 8, 8, ".desktop") == 0 ? id.substr(0, id.size() - 8) : id; }
};

struct AppCatalog {
    std::vector<AppEntry> apps;          // by name
    std::map<std::string, int> byId;     // id -> index in apps
    std::map<std::string, int> counts;   // launch counts
    std::vector<std::string> quick;      // nine slots, "" empty (ids with ".desktop")
    std::vector<std::string> dock;       // the dock's pins
    std::map<std::string, std::string> placements;  // [Dock] pinPlacements: pin id -> "new" | "offscreen"
    bool showWidgets = true;             // [DesktopDisplay] showWidgets
    // What the launcher's nine slots and the bar's start tile show (arrangeShown): the person's
    // pins first, in order, then the most launched apps, then up to three new installs. Each
    // app once. A new install (first seen less than 48 h ago, launched fewer than 5 times)
    // takes room before a most-launched one, though it is shown after it.
    enum class Slot : uint8_t { Empty, Pinned, Auto, New };
    std::vector<std::string> shown;      // nine, "" empty
    std::vector<Slot> shownKind;         // nine, beside shown
    std::set<std::string> running;       // app ids with a window open (Apps::setRunning), lowered
    std::map<std::string, int64_t> installed;  // id -> first seen (unix s; 0: there before we kept count)
    int64_t rearrangeAt = 0;             // unix s when a new install ages out (0: never)
    Slot slotOf(const std::string &id) const {
        for (size_t i = 0; i < shown.size() && i < shownKind.size(); ++i)
            if (shown[i] == id) return shownKind[i];
        return Slot::Empty;
    }
    const AppEntry *find(const std::string &id) const {
        auto it = byId.find(id);
        return it == byId.end() ? nullptr : &apps[size_t(it->second)];
    }
    // AppManager::findAppById, for a window's app id or a pin: the id with
    // ".desktop" added (case-blind), else an app of that name; null if none.
    const AppEntry *findLoose(const std::string &id) const;
    std::string placement(const std::string &desktopId) const {
        auto it = placements.find(desktopId);
        return it == placements.end() ? std::string() : it->second;
    }
};

class Apps {
public:
    Apps();
    ~Apps();
    Apps(const Apps &) = delete;
    Apps &operator=(const Apps &) = delete;

    // Starts a rescan if a folder or the settings changed since the last one.
    void poll();
    bool scanning() const { return running_; }
    std::vector<std::string> folders() const;  // those poll() goes by
    // The scan's apps and the session's own (util/session_apps.hpp: plugin apps, never on disk).
    std::shared_ptr<const AppCatalog> get() const;
    uint64_t version() const;
    // The app ids with a window open (any case): the automatic slots leave them out.
    void setRunning(const std::set<std::string> &appIds);

private:
    int64_t stamp() const;
    void scan();

    mutable std::mutex mu_;
    std::shared_ptr<const AppCatalog> base_;             // the scan's
    mutable std::shared_ptr<const AppCatalog> catalog_;  // with the session's apps
    mutable uint64_t sessionVersion_ = 0;
    std::set<std::string> running_ids_;
    mutable std::atomic<uint64_t> version_{0};
    std::atomic<bool> running_{false};
    int64_t stamp_ = -1;
    std::thread worker_;
};

}  // namespace stillwater::svc
