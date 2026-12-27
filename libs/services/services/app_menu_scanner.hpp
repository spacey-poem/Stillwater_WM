#pragma once
// AT-SPI menu & shortcuts map builder (for lazy-filled apps like VS Code / Electron).
// Walks an app's top-level menu titles (and optional submenus up to maxDepth) one at a time,
// harvests valid keyboard shortcuts (canonicalized via app_menu_keys.hpp), closes each popup
// cleanly, and hands the deduplicated shortcut map back to be saved in the app's JSON config.
//
// Triggered explicitly (e.g., `msg plugin appmenu scan [deep]` or "Scan Menu Shortcuts…" in
// This App), never silently on focus. Pure C++20, no D-Bus: tests/app_menu_test.cpp.

#include "services/app_menu_config.hpp"
#include "services/atspi_reader.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace stillwater::svc {

struct AppMenuScannerOps {
    std::function<bool(const AtspiItem &target)> open;
    std::function<void()> closePopup;
    std::function<void()> armTimeout;
    std::function<void()> cancelTimeout;
    // Called once when the scan completes (error == "") or aborts/cancels.
    std::function<void(std::vector<AppMenuShortcutItem> found, std::string error)> onDone;
};

class AppMenuScanner {
public:
    bool active() const { return active_; }
    uint64_t windowId() const { return windowId_; }
    size_t visited() const { return visited_; }
    size_t foundCount() const { return found_.size(); }
    const std::string &statusText() const;

    // Starts scanning `atspi`'s menu titles (or popup app-menu buttons if no titles exist).
    // `maxDepth = 1` scans top-level menus; `maxDepth = 2` recurses into their submenus too.
    // Returns "" if started, or a reason why scanning couldn't begin.
    std::string start(uint64_t windowId, const AtspiTree *atspi, const AppMenuScannerOps &ops,
                      int maxDepth = 1, int maxMenus = 40);

    // Called from atspiBusReady(). Returns true if the scanner consumed the update.
    bool onTreeUpdated(uint64_t windowId, const AtspiTree *atspi);

    // Called when the per-menu timeout fires (advances past the stalled menu).
    void onTimeout();

    // Cancels an active scan and closes any open popup.
    void cancel();

private:
    struct Pending {
        AtspiItem item;
        std::string path;
        int depth = 1;
    };

    void stepNext();
    void recordItems(const Pending &cur, const std::vector<AtspiItem> &items);
    void finish(std::string error);

    bool active_ = false;
    uint64_t windowId_ = 0;
    int maxDepth_ = 1;
    int maxMenus_ = 40;
    size_t visited_ = 0;
    std::deque<Pending> queue_;
    Pending current_;
    bool waiting_ = false;
    std::set<std::string> seenOpeners_;
    std::set<std::string> seenKeys_;
    std::vector<AppMenuShortcutItem> found_;
    std::string lastStatus_ = "idle";
    mutable std::string statusCache_;
    AppMenuScannerOps ops_;
};

}  // namespace stillwater::svc
