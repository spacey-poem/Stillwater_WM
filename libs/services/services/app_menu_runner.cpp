#include "services/app_menu_runner.hpp"

#include <utility>

namespace stillwater::svc {

namespace {

struct Candidate {
    AppMenuHow how;
    std::string source;
    std::string role;
    std::string label;
    std::string keys;
    std::string within;
    std::string path;
    int bonus = 0;
};

void collectDbus(const std::vector<MenuItem> &items, const std::string &path, bool preferOpen, std::vector<Candidate> &out) {
    for (const MenuItem &m : items) {
        if (m.type == "separator" || !m.visible || m.label.empty()) continue;
        const std::string next = path.empty() ? m.label : path + " > " + m.label;
        if (preferOpen && m.submenu) {
            Candidate c;
            c.how.kind = AppMenuHow::Dbus;
            c.how.dbusId = m.id;
            c.source = "dbusmenu";
            c.role = "menu";
            c.label = m.label;
            c.keys = m.shortcut;
            c.path = next;
            out.push_back(std::move(c));
        }
        if (m.submenu && !m.items.empty()) {
            collectDbus(m.items, next, preferOpen, out);
        } else if (!preferOpen) {
            Candidate c;
            c.how.kind = AppMenuHow::Dbus;
            c.how.dbusId = m.id;
            c.source = "dbusmenu";
            c.role = "menu item";
            c.label = m.label;
            c.keys = m.shortcut;
            c.path = next;
            out.push_back(std::move(c));
        }
    }
}

void collectBar(const std::vector<AtspiMenuNode> &nodes, const std::string &path, bool preferOpen, std::vector<Candidate> &out) {
    for (const AtspiMenuNode &n : nodes) {
        if (n.separator || n.item.label.empty()) continue;
        const std::string next = path.empty() ? n.item.label : path + " > " + n.item.label;
        if (!n.items.empty()) {
            if (preferOpen) {
                Candidate c;
                c.how.kind = AppMenuHow::Press;
                c.how.item = n.item;
                c.source = "menubar";
                c.role = n.item.role;
                c.label = n.item.label;
                c.keys = n.item.shortcut;
                c.within = n.item.within;
                c.path = next;
                out.push_back(std::move(c));
            }
            collectBar(n.items, next, preferOpen, out);
        } else if (!preferOpen) {
            Candidate c;
            c.how.kind = AppMenuHow::Press;
            c.how.item = n.item;
            c.source = "menubar";
            c.role = n.item.role;
            c.label = n.item.label;
            c.keys = n.item.shortcut;
            c.within = n.item.within;
            c.path = next;
            out.push_back(std::move(c));
        }
    }
}

}  // namespace

bool resolveMacroTarget(const AppMenuMatcher &match, bool preferOpen, const MenuTree *dbus,
                        const AtspiTree *atspi, const std::string &openLevel, AppMenuHow &out) {
    std::vector<Candidate> cands;
    // Items inside a menu that an earlier Open step just opened get top priority.
    if (atspi && !openLevel.empty()) {
        if (const AtspiLevel *lvl = atspi->level(openLevel); lvl && lvl->state == AtspiLevel::Menu) {
            for (const AtspiItem &it : lvl->items) {
                if (it.label.empty()) continue;
                Candidate c;
                const bool openable = preferOpen || it.popup;
                c.how.kind = openable ? AppMenuHow::Open : AppMenuHow::Press;
                c.how.item = it;
                c.source = "control";
                c.role = it.role;
                c.label = it.label;
                c.keys = it.shortcut;
                c.within = it.within;
                c.path = it.label;
                c.bonus = 40;
                cands.push_back(std::move(c));
            }
        }
    }
    if (dbus && dbus->available) collectDbus(dbus->menus, "", preferOpen, cands);
    if (atspi) {
        collectBar(atspi->menuBar, "", preferOpen, cands);
        for (const AtspiItem &it : atspi->items) {
            if (it.label.empty()) continue;
            Candidate c;
            const bool openable = preferOpen || it.popup || it.title;
            c.how.kind = openable ? AppMenuHow::Open : AppMenuHow::Press;
            c.how.item = it;
            c.source = it.title ? "title" : "control";
            c.role = it.role;
            c.label = it.label;
            c.keys = it.shortcut;
            c.within = it.within;
            c.path = it.label;
            cands.push_back(std::move(c));
        }
    }

    const Candidate *best = nullptr;
    int bestScore = 0;
    for (const Candidate &c : cands) {
        int s = appMenuMatchScore(match, c.source, c.role, c.label, c.keys, c.within, c.path);
        if (s <= 0) continue;
        s += c.bonus;
        if (preferOpen && c.how.kind == AppMenuHow::Open) s += 10;
        if (!preferOpen && c.how.kind != AppMenuHow::Open) s += 5;
        if (s > bestScore) {
            bestScore = s;
            best = &c;
        }
    }
    if (!best) return false;
    out = best->how;
    return true;
}

const std::string &AppMenuRunner::statusText() const {
    if (state_ == Idle) {
        statusCache_ = lastError_.empty() ? "idle" : "idle (last error: " + lastError_ + ")";
    } else {
        statusCache_ = "waiting-open step " + std::to_string(index_ + 1) + "/" + std::to_string(steps_.size()) +
                       " opener=" + waitingOpener_;
    }
    return statusCache_;
}

std::string AppMenuRunner::start(const std::vector<AppMenuStep> &steps, AppMenuSafety safety, uint64_t windowId,
                                 const MenuTree *dbus, const AtspiTree *atspi, const AppMenuRunnerOps &ops,
                                 bool allowConfirm) {
    if (steps.empty()) {
        lastError_ = "macro has no steps";
        return lastError_;
    }
    if (safety == AppMenuSafety::Confirm && !allowConfirm) {
        lastError_ = "confirmation required";
        return lastError_;
    }
    if (state_ != Idle) cancel();

    ops_ = ops;
    steps_ = steps;
    windowId_ = windowId;
    index_ = 0;
    waitingOpener_.clear();
    openLevel_.clear();
    popupOpened_ = false;
    lastError_.clear();
    return advance(dbus, atspi);
}

std::string AppMenuRunner::advance(const MenuTree *dbus, const AtspiTree *atspi) {
    const auto finder = ops_.find ? ops_.find : resolveMacroTarget;
    while (index_ < steps_.size()) {
        const AppMenuStep &step = steps_[index_];
        switch (step.op) {
        case AppMenuStep::Shell: {
            if (!ops_.shell) {
                finish("shell actions unavailable", popupOpened_);
                return lastError_;
            }
            if (const std::string err = ops_.shell(step.action); !err.empty()) {
                finish(err, popupOpened_);
                return lastError_;
            }
            ++index_;
            break;
        }
        case AppMenuStep::Scroll: {
            if (!ops_.scroll) {
                finish("scroll actions unavailable", popupOpened_);
                return lastError_;
            }
            if (const std::string err = ops_.scroll(step.action); !err.empty()) {
                finish(err, popupOpened_);
                return lastError_;
            }
            ++index_;
            break;
        }
        case AppMenuStep::Keys: {
            if (!ops_.keys) {
                finish("shortcut dispatch unavailable", popupOpened_);
                return lastError_;
            }
            if (const std::string err = ops_.keys(step.action); !err.empty()) {
                finish(err, popupOpened_);
                return lastError_;
            }
            ++index_;
            break;
        }
        case AppMenuStep::Open: {
            AppMenuHow target;
            if (!finder(step.match, true, dbus, atspi, openLevel_, target)) {
                finish("macro target not found", popupOpened_);
                return lastError_;
            }
            // If the target lives in an already-readable tree (dbusmenu or closed AT-SPI menuBar),
            // there is no popup to wait for — move straight to the next step.
            if (target.kind == AppMenuHow::Dbus || (target.kind == AppMenuHow::Press && atspi && !atspi->menuBar.empty())) {
                ++index_;
                break;
            }
            if (!ops_.open || !ops_.open(target)) {
                finish("couldn't open menu", popupOpened_);
                return lastError_;
            }
            const bool isLast = (index_ + 1 >= steps_.size());
            if (isLast) {
                // Leave the opened menu up for the user.
                finish("", false);
                return {};
            }
            state_ = WaitingOpen;
            waitingOpener_ = target.item.key();
            popupOpened_ = true;
            if (ops_.armTimeout) ops_.armTimeout();
            return {};
        }
        case AppMenuStep::Press: {
            AppMenuHow target;
            if (!finder(step.match, false, dbus, atspi, openLevel_, target)) {
                finish("macro target not found", popupOpened_);
                return lastError_;
            }
            if (target.kind == AppMenuHow::Open) {
                finish("macro target opens a menu; use op \"open\" first", popupOpened_);
                return lastError_;
            }
            if (!ops_.press) {
                finish("press action unavailable", popupOpened_);
                return lastError_;
            }
            if (const std::string err = ops_.press(target); !err.empty()) {
                finish(err, popupOpened_);
                return lastError_;
            }
            popupOpened_ = false;  // pressing a menu item closes the popup in the app
            openLevel_.clear();
            ++index_;
            break;
        }
        case AppMenuStep::Unknown:
            finish("unknown macro step", popupOpened_);
            return lastError_;
        }
    }
    finish("", popupOpened_);
    return {};
}

bool AppMenuRunner::onTreeUpdated(uint64_t windowId, const MenuTree *dbus, const AtspiTree *atspi) {
    if (state_ != WaitingOpen) return false;
    if (windowId != windowId_) {
        cancel();
        return true;
    }
    if (!atspi) return false;
    const AtspiLevel *lvl = atspi->level(waitingOpener_);
    if (!lvl || lvl->state == AtspiLevel::Opening) return false;
    if (ops_.cancelTimeout) ops_.cancelTimeout();
    if (lvl->state == AtspiLevel::Nothing) {
        finish("nothing opened", true);
        return true;
    }
    if (lvl->state == AtspiLevel::Unreadable) {
        finish("opened menu couldn't be read", false);
        return true;
    }
    openLevel_ = waitingOpener_;
    waitingOpener_.clear();
    state_ = Idle;
    ++index_;
    advance(dbus, atspi);
    return true;
}

void AppMenuRunner::onTimeout() {
    if (state_ != WaitingOpen) return;
    finish("timed out waiting for menu", popupOpened_);
}

void AppMenuRunner::cancel() {
    if (state_ == Idle && !popupOpened_) return;
    if (ops_.cancelTimeout) ops_.cancelTimeout();
    finish("cancelled", popupOpened_);
}

void AppMenuRunner::finish(std::string error, bool closePopup) {
    state_ = Idle;
    windowId_ = 0;
    steps_.clear();
    index_ = 0;
    waitingOpener_.clear();
    openLevel_.clear();
    const bool hadPopup = popupOpened_;
    popupOpened_ = false;
    lastError_ = std::move(error);
    if (closePopup && hadPopup && ops_.closePopup) ops_.closePopup();
}

}  // namespace stillwater::svc
