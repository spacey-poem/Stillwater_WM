#include "services/app_menu_scanner.hpp"

#include "services/app_menu.hpp"
#include "services/app_menu_keys.hpp"

#include <utility>

namespace stillwater::svc {

const std::string &AppMenuScanner::statusText() const {
    if (!active_) {
        statusCache_ = lastStatus_;
    } else {
        statusCache_ = "scanning menu " + std::to_string(visited_) + " (" + current_.path + "), " +
                       std::to_string(found_.size()) + " shortcuts found, " +
                       std::to_string(queue_.size()) + " queued";
    }
    return statusCache_;
}

std::string AppMenuScanner::start(uint64_t windowId, const AtspiTree *atspi, const AppMenuScannerOps &ops,
                                  int maxDepth, int maxMenus) {
    if (!atspi || atspi->items.empty()) return "no AT-SPI controls read yet";
    if (!ops.open) return "cannot open menus";
    if (active_) cancel();

    queue_.clear();
    seenOpeners_.clear();
    seenKeys_.clear();
    found_.clear();
    visited_ = 0;
    maxDepth_ = maxDepth < 1 ? 1 : maxDepth;
    maxMenus_ = maxMenus < 1 ? 1 : maxMenus;

    // Prefer lazy-filled menu bar titles (VS Code / Electron).
    for (const AtspiItem &it : atspi->items) {
        if (!it.title || it.label.empty()) continue;
        AtspiItem opens = it;
        opens.popup = true;
        if (seenOpeners_.insert(opens.key()).second) queue_.push_back({std::move(opens), it.label, 1});
    }
    // Fallback: explicit popup app-menu button (e.g. Nautilus's "Main Menu").
    if (queue_.empty()) {
        for (const AtspiItem &it : atspi->items) {
            if (!it.popup || it.label.empty()) continue;
            if (menuHomeOf(it.role, it.label, it.shortcut) == MenuHome::App) {
                if (seenOpeners_.insert(it.key()).second) queue_.push_back({it, it.label, 1});
            }
        }
    }
    if (queue_.empty()) return "no scannable menus found";

    ops_ = ops;
    windowId_ = windowId;
    active_ = true;
    waiting_ = false;
    lastStatus_ = "scanning";
    stepNext();
    return active_ ? std::string{} : (lastStatus_ == "idle" ? std::string{} : lastStatus_);
}

void AppMenuScanner::stepNext() {
    while (!queue_.empty() && int(visited_) < maxMenus_) {
        current_ = std::move(queue_.front());
        queue_.pop_front();
        ++visited_;
        if (ops_.open(current_.item)) {
            waiting_ = true;
            if (ops_.armTimeout) ops_.armTimeout();
            return;
        }
    }
    finish("");
}

void AppMenuScanner::recordItems(const Pending &cur, const std::vector<AtspiItem> &items) {
    for (const AtspiItem &it : items) {
        if (it.label.empty()) continue;
        if (!it.shortcut.empty()) {
            const std::string canon = canonicalShortcut(it.shortcut);
            if (!canon.empty()) {
                const std::string dedup = cur.path + '\n' + plainLabel(it.label) + '\n' + canon;
                if (seenKeys_.insert(dedup).second) {
                    found_.push_back({it.label, cur.path, canon, it.role});
                }
            }
        }
        if (it.popup && cur.depth < maxDepth_ && int(visited_ + queue_.size()) < maxMenus_) {
            const std::string nextPath = cur.path.empty() ? it.label : cur.path + " > " + it.label;
            if (seenOpeners_.insert(it.key()).second) queue_.push_back({it, nextPath, cur.depth + 1});
        }
    }
}

bool AppMenuScanner::onTreeUpdated(uint64_t windowId, const AtspiTree *atspi) {
    if (!active_ || !waiting_) return false;
    if (windowId != windowId_) {
        cancel();
        return true;
    }
    if (!atspi) return false;
    const AtspiLevel *lvl = atspi->level(current_.item.key());
    if (!lvl || lvl->state == AtspiLevel::Opening) return false;
    if (ops_.cancelTimeout) ops_.cancelTimeout();
    waiting_ = false;
    if (lvl->state == AtspiLevel::Menu) recordItems(current_, lvl->items);
    if (ops_.closePopup) ops_.closePopup();
    stepNext();
    return true;
}

void AppMenuScanner::onTimeout() {
    if (!active_ || !waiting_) return;
    waiting_ = false;
    if (ops_.closePopup) ops_.closePopup();
    stepNext();
}

void AppMenuScanner::cancel() {
    if (!active_) return;
    if (ops_.cancelTimeout) ops_.cancelTimeout();
    if (waiting_ && ops_.closePopup) ops_.closePopup();
    waiting_ = false;
    finish("cancelled");
}

void AppMenuScanner::finish(std::string error) {
    active_ = false;
    windowId_ = 0;
    queue_.clear();
    waiting_ = false;
    std::vector<AppMenuShortcutItem> results = std::move(found_);
    found_.clear();
    if (error.empty()) {
        lastStatus_ = "done (" + std::to_string(results.size()) + " shortcuts across " + std::to_string(visited_) + " menus)";
    } else {
        lastStatus_ = error;
    }
    auto cb = std::move(ops_.onDone);
    ops_ = {};
    if (cb) cb(std::move(results), std::move(error));
}

}  // namespace stillwater::svc
