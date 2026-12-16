#include "notice_queue.hpp"

#include <cassert>

int main() {
    using namespace settings;

    // 1. Stacks up to 5 toasts and shrinks/grows bottom scroll margin per card.
    {
        NoticeQueue q;
        assert(q.targetBottomMargin(680.f, 240.f) == 12.f);
        const uint64_t t0 = 1000;
        for (int i = 0; i < 5; ++i) {
            q.push({Notice::Info, "Toast " + std::to_string(i)}, t0 + uint64_t(i) * 500);
        }
        assert(q.mode() == NoticeMode::Stack);
        assert(q.activeStackCount() == 5);
        assert(q.targetBottomMargin(680.f, 240.f) == 12.f + 64.f + 4.f * 60.f);

        // Dynamic cancellation: earliest toast expires at t0 + 6000 without touching newer toasts.
        assert(q.nextExpiryMs() == t0 + 6000);
        assert(q.expire(t0 + 6000));
        assert(q.activeStackCount() == 4);
        assert(q.targetBottomMargin(680.f, 240.f) == 12.f + 64.f + 3.f * 60.f);
        assert(q.nextExpiryMs() == t0 + 6500);
    }

    // 2. Eviction drops oldest droppable toast first, sparing persistent/non-cancelling toasts.
    {
        NoticeQueue q;
        q.push({Notice::Info, "Scanning", "", {}, true, "bt/scanning"}, 100);
        const auto d1 = q.push({Notice::Info, "Droppable 1"}, 200);
        q.push({Notice::Info, "Droppable 2"}, 300);
        q.push({Notice::Info, "Droppable 3"}, 400);
        q.push({Notice::Info, "Droppable 4"}, 500);
        q.push({Notice::Info, "New 6th"}, 600);
        assert(q.mode() == NoticeMode::Stack);
        assert(q.activeStackCount() == 5);
        // Scanning persisted; Droppable 1 was marked leaving/removed.
        bool scanAlive = false, d1Removed = false;
        for (const auto &it : q.items()) {
            if (it.notice.tag == "bt/scanning") scanAlive = !it.leaving && !it.removed;
            if (it.id == d1) d1Removed = it.leaving && it.removed;
        }
        assert(scanAlive && d1Removed);
        assert(q.dismissTag("bt/scanning"));
        assert(q.activeStackCount() == 4);
    }

    // 3. Edge case: 5 non-droppable toasts + 6th collapses stack off-screen into single scrolling tray.
    {
        NoticeQueue q;
        for (int i = 0; i < 5; ++i) {
            q.push({Notice::Error, "Error " + std::to_string(i)}, 1000);
        }
        assert(q.mode() == NoticeMode::Stack);
        assert(q.activeStackCount() == 5);

        // Pushing a 6th toast cannot drop any of the 5 Errors -> transitions to CollapsingToTray.
        q.push({Notice::Info, "Scanning...", "", {}, true, "bt/scan"}, 1100);
        assert(q.mode() == NoticeMode::CollapsingToTray);
        // Existing cards fly off-screen while still retained (`!removed`).
        int retained = 0;
        for (const auto &it : q.items())
            if (!it.removed) ++retained;
        assert(retained == 6);

        // Once stack cards finish sliding off below bottom edge, Tray enters with all 6 items.
        q.onStackAllOffScreen();
        assert(q.mode() == NoticeMode::Tray);
        assert(!q.trayLeaving());
        assert(q.itemCount() == 6);
        assert(q.targetBottomMargin(680.f, 240.f) == 264.f);

        // Tray stays active even when item count drops below 5, until ALL items clear!
        for (int i = 0; i < 4; ++i) {
            const uint64_t id = q.items().front().id;
            assert(q.dismiss(id));
        }
        assert(q.mode() == NoticeMode::Tray);
        assert(q.itemCount() == 2);
        assert(!q.trayLeaving());

        // Clear remaining 2 items -> tray slides off screen, then returns to Stack mode.
        while (!q.empty()) q.dismiss(q.items().front().id);
        assert(q.trayLeaving());
        assert(q.targetBottomMargin(680.f, 240.f) == 12.f);
        q.onTrayOffScreen();
        assert(q.mode() == NoticeMode::Stack);
        assert(!q.trayLeaving());
    }

    return 0;
}
