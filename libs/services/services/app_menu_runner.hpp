#pragma once
// Sequential pass-1 macro runner for curated app menus (services/app_menu_config.hpp).
// Executes chained steps using existing primitives only:
//   - Press  (dbusmenu click or verified AT-SPI Action)
//   - Open   (async AT-SPI submenu open, waiting for the level to populate; last step leaves it open)
//   - Shell  (window / capture / media / browser-tabs action)
//   - Scroll (window_scroll step)
//
// Pure C++20, no D-Bus or host dependencies: tests/app_menu_test.cpp.

#include "services/app_menu.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::svc {

struct AppMenuRunnerOps {
    // Resolves a step matcher against live sources (and `openLevel`, if an earlier Open step ran).
    // Returns false if no matching target is currently available.
    std::function<bool(const AppMenuMatcher &match, bool preferOpen, const MenuTree *dbus,
                       const AtspiTree *atspi, const std::string &openLevel, AppMenuHow &out)>
        find;
    // Executes a Press or Dbus target. Returns "" on success or an error message.
    std::function<std::string(const AppMenuHow &target)> press;
    // Begins opening an AT-SPI popup/submenu. Returns true if started.
    std::function<bool(const AppMenuHow &target)> open;
    // Dismisses any popup that an earlier Open step opened (on cancel, error, or timeout).
    std::function<void()> closePopup;
    // Runs a shell action ("window.minimize", "capture.hide", ...). "" on success or error.
    std::function<std::string(std::string_view action)> shell;
    // Runs a scroll action ("top", "bottom", "up", "down", "left", "right"). "" on success or error.
    std::function<std::string(std::string_view action)> scroll;
    // Sends a keyboard shortcut sequence ("Ctrl+K Ctrl+O"). "" on success or error.
    std::function<std::string(std::string_view keys)> keys;
    // Single-shot timeout management for WaitingOpen states.
    std::function<void()> armTimeout;
    std::function<void()> cancelTimeout;
};

// Default matcher resolver: prefers items inside `openLevel` (if non-empty), then dbusmenu /
// AT-SPI menuBar / AT-SPI controls.
bool resolveMacroTarget(const AppMenuMatcher &match, bool preferOpen, const MenuTree *dbus,
                        const AtspiTree *atspi, const std::string &openLevel, AppMenuHow &out);

class AppMenuRunner {
public:
    enum State {
        Idle,
        WaitingOpen,
    };

    State state() const { return state_; }
    bool active() const { return state_ != Idle; }
    uint64_t windowId() const { return windowId_; }
    size_t stepIndex() const { return index_; }
    size_t stepCount() const { return steps_.size(); }
    const std::string &lastError() const { return lastError_; }
    const std::string &statusText() const;

    // Starts a macro on `windowId`. Returns "" when accepted (either finished synchronously or
    // waiting on an async Open), or an error string if refused/failed immediately.
    // Macros with `safety == Confirm` are refused unless `allowConfirm` is true.
    std::string start(const std::vector<AppMenuStep> &steps, AppMenuSafety safety, uint64_t windowId,
                      const MenuTree *dbus, const AtspiTree *atspi, const AppMenuRunnerOps &ops,
                      bool allowConfirm = false);

    // Called whenever AT-SPI updates (atspiBusReady). Returns true if the runner progressed or finished.
    bool onTreeUpdated(uint64_t windowId, const MenuTree *dbus, const AtspiTree *atspi);

    // Called when the WaitingOpen timeout fires.
    void onTimeout();

    // Cancels any active macro (dismissing a popup we opened if still open).
    void cancel();

private:
    std::string advance(const MenuTree *dbus, const AtspiTree *atspi);
    void finish(std::string error, bool closePopup);

    State state_ = Idle;
    uint64_t windowId_ = 0;
    std::vector<AppMenuStep> steps_;
    size_t index_ = 0;
    std::string waitingOpener_;
    std::string openLevel_;
    bool popupOpened_ = false;
    std::string lastError_;
    mutable std::string statusCache_;
    AppMenuRunnerOps ops_;
};

}  // namespace stillwater::svc
