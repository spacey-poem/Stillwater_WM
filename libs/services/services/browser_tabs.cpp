#include "services/browser_tabs.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <sstream>

namespace stillwater::svc {

namespace {

std::string lowered(std::string_view s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) o += char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool strCaseEq(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

bool strCaseStartsWith(std::string_view a, std::string_view prefix) {
    if (a.size() < prefix.size()) return false;
    return strCaseEq(a.substr(0, prefix.size()), prefix);
}

// Chrome titles its Wayland windows "<active tab> - Google Chrome", with
// " - <profile>" after when several profiles exist. Strips brand suffix.
std::string pageTitle(const std::string &windowTitle) {
    static const std::vector<std::string> brands = {
        " - Google Chrome", " - Chromium", " - Brave"
    };
    std::string t = windowTitle;
    while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();

    for (const auto &b : brands) {
        auto it = std::search(t.begin(), t.end(), b.begin(), b.end(),
                              [](char c1, char c2) {
                                  return std::tolower(static_cast<unsigned char>(c1)) ==
                                         std::tolower(static_cast<unsigned char>(c2));
                              });
        if (it != t.end()) {
            t.erase(it, t.end());
            while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
            return t;
        }
    }
    return t;
}

}  // namespace

bool BrowserTabs::isPwa(std::string_view appId, const AppEntry *app) {
    if (app && app->type == "chrome-pwa") return true;
    std::string id = lowered(appId);
    if (id.find("--app-id=") != std::string::npos) return true;

    // Installed web app pattern: /^(chrome|chromium|brave)-[a-p]{32}/
    size_t dash = id.find('-');
    if (dash != std::string::npos && (id.rfind("chrome-", 0) == 0 ||
                                     id.rfind("chromium-", 0) == 0 ||
                                     id.rfind("brave-", 0) == 0)) {
        if (id.size() >= dash + 1 + 32) {
            bool hashOnly = true;
            for (size_t i = dash + 1; i < dash + 1 + 32; ++i) {
                char c = id[i];
                if (c < 'a' || c > 'p') { hashOnly = false; break; }
            }
            if (hashOnly && (id.size() == dash + 33 || id[dash + 33] == '-')) return true;
        }
    }
    return false;
}

bool BrowserTabs::isBrowser(std::string_view appId, const AppEntry *app) {
    if (isPwa(appId, app)) return false;
    std::string id = lowered(appId);
    if (app && !app->id.empty()) {
        std::string aid = lowered(app->id);
        if (aid.find("chrome") != std::string::npos || aid.find("chromium") != std::string::npos || aid.find("brave") != std::string::npos)
            return true;
    }
    return id.find("chrome") != std::string::npos ||
           id.find("chromium") != std::string::npos ||
           id.find("brave") != std::string::npos;
}

BrowserSession *BrowserTabs::findSession(uint64_t conn) {
    for (auto &s : sessions_) {
        if (s.conn == conn) return &s;
    }
    return nullptr;
}

void BrowserTabs::onConnected(uint64_t conn) {
    if (!findSession(conn)) {
        sessions_.push_back({conn, {}});
    }
    if (send_) {
        send_(conn, "{\"action\":\"requestTabs\"}");
    }
}

void BrowserTabs::onDisconnected(uint64_t conn) {
    std::erase_if(sessions_, [&](const BrowserSession &s) { return s.conn == conn; });
    if (onChanged_) onChanged_();
}

void BrowserTabs::onLine(uint64_t conn, std::string_view line) {
    BrowserSession *sess = findSession(conn);
    if (!sess) {
        if (conn == 0 && !sessions_.empty()) {
            sess = &sessions_.front();
        } else {
            sessions_.push_back({conn, {}});
            sess = &sessions_.back();
        }
    }

    json::Value root = json::parse(line);
    if (!root.isObject()) return;

    std::string type = root.str("type");
    bool changed = false;

    if (type == "windowsUpdate") {
        const json::Value *winArr = root.get("windows");
        if (winArr && winArr->isArray()) {
            std::vector<BrowserWindow> newWindows;
            for (const auto &wv : winArr->a) {
                if (!wv.isObject()) continue;
                BrowserWindow bw;
                bw.windowId = int(wv.num("windowId", 0));
                bw.focused = wv.get("focused") ? wv.get("focused")->b : false;
                bw.activeTabTitle = wv.str("activeTabTitle");

                const json::Value *tabArr = wv.get("tabs");
                if (tabArr && tabArr->isArray()) {
                    for (const auto &tv : tabArr->a) {
                        if (!tv.isObject()) continue;
                        BrowserTab bt;
                        bt.id = int(tv.num("id", 0));
                        bt.windowId = int(tv.num("windowId", bw.windowId));
                        bt.title = tv.str("title", "Untitled Tab");
                        bt.url = tv.str("url");
                        bt.favIconUrl = tv.str("favIconUrl");
                        bt.active = tv.get("active") ? tv.get("active")->b : false;
                        bw.tabs.push_back(std::move(bt));
                    }
                }
                newWindows.push_back(std::move(bw));
            }
            if (sess->windows != newWindows) {
                sess->windows = std::move(newWindows);
                changed = true;
            }
        }
    } else if (type == "tabsUpdate") {
        const json::Value *tabArr = root.get("tabs");
        if (tabArr && tabArr->isArray()) {
            std::map<int, std::vector<BrowserTab>> winTabs;
            std::map<int, std::string> winActiveTitles;

            for (const auto &tv : tabArr->a) {
                if (!tv.isObject()) continue;
                BrowserTab bt;
                bt.id = int(tv.num("id", 0));
                bt.windowId = int(tv.num("windowId", 0));
                bt.title = tv.str("title", "Untitled Tab");
                bt.url = tv.str("url");
                bt.favIconUrl = tv.str("favIconUrl");
                bt.active = tv.get("active") ? tv.get("active")->b : false;

                if (bt.active || !winActiveTitles.count(bt.windowId)) {
                    winActiveTitles[bt.windowId] = bt.title;
                }
                winTabs[bt.windowId].push_back(std::move(bt));
            }

            std::vector<BrowserWindow> newWindows;
            for (auto &[wid, tabs] : winTabs) {
                BrowserWindow bw;
                bw.windowId = wid;
                bw.activeTabTitle = winActiveTitles[wid];
                bw.tabs = std::move(tabs);
                newWindows.push_back(std::move(bw));
            }
            if (sess->windows != newWindows) {
                sess->windows = std::move(newWindows);
                changed = true;
            }
        }
    }

    if (changed && onChanged_) {
        onChanged_();
    }
}

std::vector<BrowserWindow> BrowserTabs::windows() const {
    std::vector<BrowserWindow> all;
    for (const auto &s : sessions_) {
        all.insert(all.end(), s.windows.begin(), s.windows.end());
    }
    return all;
}

std::vector<BrowserTab> BrowserTabs::allTabs() const {
    std::vector<BrowserTab> all;
    for (const auto &s : sessions_) {
        for (const auto &w : s.windows) {
            all.insert(all.end(), w.tabs.begin(), w.tabs.end());
        }
    }
    return all;
}

std::vector<BrowserTab> BrowserTabs::tabsForWindow(const std::string &windowTitle, bool focused) const {
    if (windowTitle.empty() || sessions_.empty()) return {};

    std::string cleanTitle = windowTitle;
    while (!cleanTitle.empty() && std::isspace(static_cast<unsigned char>(cleanTitle.front()))) cleanTitle.erase(cleanTitle.begin());
    while (!cleanTitle.empty() && std::isspace(static_cast<unsigned char>(cleanTitle.back()))) cleanTitle.pop_back();

    std::string page = pageTitle(cleanTitle);

    int bestScore = 0;
    const BrowserWindow *bestWin = nullptr;

    auto consider = [&](const BrowserWindow &win, int score) {
        if (win.focused == focused) score += 10;
        if (score > bestScore) {
            bestScore = score;
            bestWin = &win;
        }
    };

    // Pass 1: activeTabTitle matches pageTitle or cleanTitle starts with activeTabTitle
    for (const auto &sess : sessions_) {
        for (const auto &win : sess.windows) {
            if (win.activeTabTitle.empty()) continue;
            std::string active = win.activeTabTitle;
            while (!active.empty() && std::isspace(static_cast<unsigned char>(active.back()))) active.pop_back();

            if (strCaseEq(page, active)) {
                consider(win, 2000 + int(active.size()));
            } else if (strCaseStartsWith(cleanTitle, active)) {
                consider(win, 1000 + int(active.size()));
            }
        }
    }

    // Pass 2: any tab in the window matches page title
    if (bestScore == 0) {
        for (const auto &sess : sessions_) {
            for (const auto &win : sess.windows) {
                for (const auto &tab : win.tabs) {
                    std::string t = tab.title;
                    while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
                    if (t.size() >= 2 && strCaseEq(page, t)) {
                        consider(win, 500 + int(t.size()));
                    }
                }
            }
        }
    }

    return bestWin ? bestWin->tabs : std::vector<BrowserTab>{};
}

void BrowserTabs::sendTo(int windowId, std::string_view payload) {
    if (!send_) return;

    uint64_t targetConn = 0;
    if (windowId > 0) {
        for (const auto &sess : sessions_) {
            for (const auto &win : sess.windows) {
                if (win.windowId == windowId) {
                    targetConn = sess.conn;
                    break;
                }
            }
            if (targetConn) break;
        }
    }

    if (targetConn) {
        send_(targetConn, payload);
    } else {
        for (const auto &sess : sessions_) {
            send_(sess.conn, payload);
        }
    }
}

void BrowserTabs::activateTab(int tabId, int windowId) {
    std::string msg = "{\"action\":\"activateTab\",\"tabId\":" + std::to_string(tabId) +
                      ",\"windowId\":" + std::to_string(windowId) + "}";
    sendTo(windowId, msg);
}

void BrowserTabs::newTab(int windowId, const std::string &url) {
    std::string msg = "{\"action\":\"newTab\",\"windowId\":" + std::to_string(windowId);
    if (!url.empty()) {
        msg += ",\"url\":" + json::quote(url);
    }
    msg += "}";
    sendTo(windowId, msg);
}

// The palette's "Chrome Tabs" group (ipc/palette_native.cpp pushes it and answers its
// picks). One row per tab: the title, the site (and "Showing" for each window's active
// tab); the action is tab:<tabId>:<chromeWindowId>.
NativeRows BrowserTabs::paletteRows() const {
    NativeRows r;
    const std::vector<BrowserTab> tabs = allTabs();

    const auto site = [](const std::string &url) {
        std::string_view u = url;
        const size_t scheme = u.find("://");
        if (scheme != std::string_view::npos) u.remove_prefix(scheme + 3);
        u = u.substr(0, u.find('/'));
        if (u.rfind("www.", 0) == 0) u.remove_prefix(4);
        return std::string(u.empty() ? std::string_view(url) : u);
    };
    const bool manyWindows = windows().size() > 1;
    for (const auto &t : tabs) {
        std::string desc = site(t.url);
        if (t.active) desc += desc.empty() ? "Showing" : " · Showing";
        if (manyWindows) desc += " · window " + std::to_string(t.windowId);
        r.items.push_back({"tab:" + std::to_string(t.id), t.title.empty() ? t.url : t.title, desc, "symbol:tab",
                           "tab:" + std::to_string(t.id) + ":" + std::to_string(t.windowId)});
    }
    return r;
}

}  // namespace stillwater::svc
