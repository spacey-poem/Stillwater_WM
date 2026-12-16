// Screen time per app (util/usage.hpp): what the plugin feeds it. A snapshot
// of the world is taken on every window change, on input after an idle
// pause, and from a 15 s timer for what has no event (lock, inhibitors).

#include "interface.hpp"

namespace stillwater::iface {

namespace {
constexpr uint32_t kUsageTickMs = 15000;
}

void Interface::usageSettle(uint64_t gone) {
    if (!usage_) return;
    UsageTracker::State s;
    // The tracker's files are the primary's (~/.local/state/myshell/usage): while another account
    // is on screen nothing of the primary's runs or has focus, and that account's apps aren't
    // booked here (not recorded for it yet either).
    const bool away = ownerUid() != primaryUid();
    for (const auto &[id, w] : world.windows) {
        if (away) break;
        if (!w.mapped() || id == gone) continue;
        // A dialog counts under the top of its parent chain (bounded: a
        // cycle can't come from the core, but this is a loop on foreign data).
        const Window *top = &w;
        for (int depth = 0; top->parent && depth < 16; ++depth) {
            auto p = world.windows.find(top->parent);
            if (p == world.windows.end()) break;
            top = &p->second;
        }
        const std::string app = UsageTracker::appKey(top->appId, top->title);
        if (app.empty()) continue;
        s.running.insert(app);
        if (w.focused()) s.focused = app;
    }
    s.locked = host.sessionLocked() || away;
    s.inhibited = host.idleInhibited();
    usage_->settle(std::move(s));
}

void Interface::usageStart() {
    usage_ = std::make_unique<UsageTracker>();
    usageTimer_ = host.timerStart(kUsageTickMs, true);
}

void Interface::usageUnload() {
    if (!usage_) return;
    usageSettle();
    usage_->flush();
    if (usageTimer_) host.timerCancel(usageTimer_);
    usageTimer_ = 0;
    usage_.reset();
}

void Interface::usageActivity() {
    if (!usage_) return;
    // Input after a long pause: book the pause as idle before noting it.
    if (usage_->idleSeconds() > UsageTracker::kIdleGraceSeconds / 2) usageSettle();
    usage_->activity();
}

bool Interface::usageTimer(ms_handle t) {
    if (!usageTimer_ || t != usageTimer_) return false;
    usageSettle();
    if (usage_->flushDue()) usage_->flush();
    return true;
}

void Interface::usageFlush() {
    if (!usage_) return;
    usageSettle();
    usage_->flush();
}

} // namespace stillwater::iface
