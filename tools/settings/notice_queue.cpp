#include "notice_queue.hpp"

#include <algorithm>

namespace settings {

uint64_t NoticeQueue::push(Notice n, uint64_t nowMs) {
    const bool sticky = n.persistent || n.kind == Notice::Error;
    const uint64_t expiry = sticky ? 0 : (nowMs + 6000);

    if (!n.tag.empty()) {
        for (auto &it : items_) {
            if (!it.removed && it.notice.tag == n.tag) {
                it.notice = std::move(n);
                it.expiresAt = expiry;
                it.leaving = false;
                if (mode_ == NoticeMode::Tray) trayLeaving_ = false;
                return it.id;
            }
        }
    }

    NoticeItem item;
    item.id = ++nextId_;
    item.expiresAt = expiry;
    item.notice = std::move(n);
    const uint64_t id = item.id;

    if (mode_ == NoticeMode::Stack) {
        int active = activeStackCount();
        while (active >= int(kMaxStack)) {
            auto droppable = std::find_if(items_.begin(), items_.end(), [](const NoticeItem &it) {
                return !it.removed && !it.leaving && !it.nonDroppable();
            });
            if (droppable != items_.end()) {
                droppable->leaving = true;
                droppable->removed = true;
                --active;
            } else {
                // No cancellable card left to drop and cannot queue beyond 5: collapse stack into scrolling tray.
                enterCollapsingToTray();
                break;
            }
        }
    } else if (mode_ == NoticeMode::Tray) {
        trayLeaving_ = false;
    }

    items_.push_back(std::move(item));
    return id;
}

void NoticeQueue::enterCollapsingToTray() {
    mode_ = NoticeMode::CollapsingToTray;
    trayLeaving_ = false;
    for (auto &it : items_) {
        if (!it.removed) it.leaving = true;  // Slide existing cards off below bottom edge cleanly
    }
}

bool NoticeQueue::dismiss(uint64_t id) {
    bool changed = false;
    if (mode_ == NoticeMode::Stack) {
        for (auto &it : items_) {
            if (!it.removed && (id == 0 || it.id == id)) {
                it.leaving = true;
                it.removed = true;
                changed = true;
                if (id != 0) break;
            }
        }
        return changed;
    }

    const size_t before = items_.size();
    std::erase_if(items_, [id](const NoticeItem &it) { return it.removed || id == 0 || it.id == id; });
    changed = items_.size() != before;
    if (items_.empty() && mode_ == NoticeMode::Tray) trayLeaving_ = true;
    else if (items_.empty() && mode_ == NoticeMode::CollapsingToTray) mode_ = NoticeMode::Stack;
    return changed;
}

bool NoticeQueue::dismissTag(const std::string &tag) {
    if (tag.empty()) return false;
    bool changed = false;
    if (mode_ == NoticeMode::Stack) {
        for (auto &it : items_) {
            if (!it.removed && it.notice.tag == tag) {
                it.leaving = true;
                it.removed = true;
                changed = true;
            }
        }
        return changed;
    }

    const size_t before = items_.size();
    std::erase_if(items_, [&](const NoticeItem &it) { return it.removed || it.notice.tag == tag; });
    changed = items_.size() != before;
    if (items_.empty() && mode_ == NoticeMode::Tray) trayLeaving_ = true;
    else if (items_.empty() && mode_ == NoticeMode::CollapsingToTray) mode_ = NoticeMode::Stack;
    return changed;
}

void NoticeQueue::clearDismissible() {
    if (mode_ == NoticeMode::Stack) {
        for (auto &it : items_) {
            if (!it.removed && !it.notice.persistent) {
                it.leaving = true;
                it.removed = true;
            }
        }
        return;
    }
    std::erase_if(items_, [](const NoticeItem &it) { return it.removed || !it.notice.persistent; });
    if (items_.empty() && mode_ == NoticeMode::Tray) trayLeaving_ = true;
    else if (items_.empty() && mode_ == NoticeMode::CollapsingToTray) mode_ = NoticeMode::Stack;
}

bool NoticeQueue::expire(uint64_t nowMs) {
    bool changed = false;
    if (mode_ == NoticeMode::Stack) {
        for (auto &it : items_) {
            if (!it.removed && !it.leaving && it.expiresAt > 0 && nowMs >= it.expiresAt) {
                it.leaving = true;
                it.removed = true;
                changed = true;
            }
        }
        return changed;
    }

    const size_t before = items_.size();
    std::erase_if(items_, [nowMs](const NoticeItem &it) {
        return it.removed || (it.expiresAt > 0 && nowMs >= it.expiresAt);
    });
    changed = items_.size() != before;
    if (items_.empty() && mode_ == NoticeMode::Tray) trayLeaving_ = true;
    else if (items_.empty() && mode_ == NoticeMode::CollapsingToTray) mode_ = NoticeMode::Stack;
    return changed;
}

void NoticeQueue::onStackAllOffScreen() {
    if (mode_ != NoticeMode::CollapsingToTray) return;
    std::erase_if(items_, [](const NoticeItem &it) { return it.removed; });
    if (items_.empty()) {
        mode_ = NoticeMode::Stack;
        trayLeaving_ = false;
        return;
    }
    for (auto &it : items_) {
        it.leaving = false;
        it.entered = false;
    }
    mode_ = NoticeMode::Tray;
    trayLeaving_ = false;
}

void NoticeQueue::onTrayOffScreen() {
    if (mode_ == NoticeMode::Tray && trayLeaving_ && items_.empty()) {
        mode_ = NoticeMode::Stack;
        trayLeaving_ = false;
    }
}

void NoticeQueue::trimRemovedStackCards(float offscreenY) {
    if (mode_ != NoticeMode::Stack) return;
    std::erase_if(items_, [offscreenY](const NoticeItem &it) {
        return it.removed && it.leaving && (!it.entered || it.y >= offscreenY);
    });
}

uint64_t NoticeQueue::nextExpiryMs() const {
    uint64_t earliest = 0;
    for (const auto &it : items_) {
        if (!it.removed && !(mode_ == NoticeMode::Stack && it.leaving) && it.expiresAt > 0) {
            if (earliest == 0 || it.expiresAt < earliest) earliest = it.expiresAt;
        }
    }
    return earliest;
}

int NoticeQueue::activeStackCount() const {
    if (mode_ != NoticeMode::Stack) return 0;
    int count = 0;
    for (const auto &it : items_)
        if (!it.removed && !it.leaving) ++count;
    return count;
}

float NoticeQueue::targetBottomMargin(float winH, float trayH) const {
    if (mode_ == NoticeMode::Stack) {
        const int k = activeStackCount();
        if (k <= 0) return 12.f;
        return std::min(winH * 0.65f, 12.f + 64.f + float(k - 1) * 60.f);
    }
    if (mode_ == NoticeMode::CollapsingToTray) return 12.f;
    return trayLeaving_ ? 12.f : std::min(winH * 0.65f, 24.f + trayH);
}

}  // namespace settings
