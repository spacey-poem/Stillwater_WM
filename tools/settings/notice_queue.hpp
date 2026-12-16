#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace settings {

struct Notice {
    enum Kind { Info, Success, Error } kind = Info;
    std::string text, action;
    std::function<void()> invoke;
    bool persistent = false;  // Non-cancelling: no auto-expire and never auto-dropped for space
    std::string tag;          // Optional key to update or dismiss programmatically
};

struct NoticeItem {
    uint64_t id = 0;
    Notice notice;
    uint64_t expiresAt = 0;   // 0 = no timeout
    bool leaving = false;     // Stack card currently sliding off below bottom edge
    bool removed = false;     // Truly dismissed/expired (vs sliding off to regroup in tray)
    bool entered = false;     // Whether stack card animation start Y was seeded
    float y = 0.f;

    bool nonDroppable() const { return notice.persistent || notice.kind == Notice::Error; }
};

enum class NoticeMode { Stack, CollapsingToTray, Tray };

class NoticeQueue {
public:
    static constexpr size_t kMaxStack = 5;

    uint64_t push(Notice n, uint64_t nowMs);
    bool dismiss(uint64_t id);
    bool dismissTag(const std::string &tag);
    void clearDismissible();
    bool expire(uint64_t nowMs);

    void onStackAllOffScreen();
    void onTrayOffScreen();
    void trimRemovedStackCards(float offscreenY);

    uint64_t nextExpiryMs() const;
    int activeStackCount() const;
    size_t itemCount() const { return items_.size(); }
    bool empty() const { return items_.empty(); }
    NoticeMode mode() const { return mode_; }
    bool trayLeaving() const { return trayLeaving_; }

    float targetBottomMargin(float winH, float trayH) const;

    std::vector<NoticeItem> &items() { return items_; }
    const std::vector<NoticeItem> &items() const { return items_; }

private:
    void enterCollapsingToTray();

    std::vector<NoticeItem> items_;
    uint64_t nextId_ = 0;
    NoticeMode mode_ = NoticeMode::Stack;
    bool trayLeaving_ = false;
};

}  // namespace settings
