#pragma once

#include "services/apps.hpp"
#include "services/palette_native.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::svc {

struct BrowserTab {
    int id = 0;
    int windowId = 0;
    std::string title;
    std::string url;
    std::string favIconUrl;
    bool active = false;
    bool operator==(const BrowserTab &) const = default;
};

struct BrowserWindow {
    int windowId = 0;
    bool focused = false;
    std::string activeTabTitle;
    std::vector<BrowserTab> tabs;
    bool operator==(const BrowserWindow &) const = default;
};

struct BrowserSession {
    uint64_t conn = 0;
    std::vector<BrowserWindow> windows;
    bool operator==(const BrowserSession &) const = default;
};

class BrowserTabs {
public:
    using SendFn = std::function<void(uint64_t conn, std::string_view line)>;

    explicit BrowserTabs(SendFn send) : send_(std::move(send)) {}

    void onConnected(uint64_t conn);
    void onDisconnected(uint64_t conn);
    void onLine(uint64_t conn, std::string_view line);

    bool connected() const { return !sessions_.empty(); }
    const std::vector<BrowserSession> &sessions() const { return sessions_; }

    std::vector<BrowserWindow> windows() const;
    std::vector<BrowserTab> allTabs() const;

    // Checks if the window/app is a Chrome/Chromium/Brave browser and NOT an installed PWA.
    static bool isBrowser(std::string_view appId, const AppEntry *app = nullptr);
    static bool isPwa(std::string_view appId, const AppEntry *app = nullptr);

    // Matches Wayland window title (and focus) to browser windows to return only this window's tabs.
    std::vector<BrowserTab> tabsForWindow(const std::string &windowTitle, bool focused) const;

    // Actions sent to the extension bridge.
    void activateTab(int tabId, int windowId = 0);
    void newTab(int windowId = 0, const std::string &url = "");

    void setChangedCallback(std::function<void()> cb) { onChanged_ = std::move(cb); }

    // The command palette's "Chrome Tabs" rows (a native provider: ipc/palette_native.cpp).
    static constexpr const char *kPalettePid = "plugin.chrometabs";
    NativeRows paletteRows() const;

private:
    SendFn send_;
    std::function<void()> onChanged_;
    std::vector<BrowserSession> sessions_;

    BrowserSession *findSession(uint64_t conn);
    void sendTo(int windowId, std::string_view payload);
};

}  // namespace stillwater::svc
