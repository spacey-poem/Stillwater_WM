// "<App> is not responding" as cards on the critical overlay (shell_ui/prompts/critical_overlay.hpp), in place
// of the shell's HungAppPrompt.qml (told to stay shut: EVENT:SHELL_FLAG skia_hung 1).
//
// policy/heartbeat.cpp finds the hangs (pings to the focused window, to hung ones and to ones
// asked to close). Here, one non-modal card per hung app (its process), Keep waiting / Force quit:
//   quiet    when the app you're using stops answering: it waits in the bar's `overlay` icon,
//            nothing is forced on you (the dock's red badge and menu banner say it too)
//   shown    when you asked it to close (Mod+Q, the dock's Close: you're waiting on that), or it
//            is fullscreen (the bar, and so the icon, is out of sight); a card already waiting
//            in the bar comes out when that happens
// The card goes by itself when the app answers again or its windows are gone. Keep waiting (or
// the close button) silences that app until it has recovered and hangs again.
#include "interface.hpp"

#if defined(MYSHELL_HAVE_SKIA)

#include "shell_ui/prompts/critical_overlay.hpp"

namespace stillwater::iface {

namespace {
constexpr int kHungPriority = 60;  // over a client's default (50), under polkit
}

void Interface::hungCardsSync() {
    if (!overlay_) {
        hungCards_.clear();  // the overlay went (and its cards with it)
        return;
    }
    if (sessionHoldsHung()) {  // the session end's rows show them (ui/session_glue.cpp)
        for (auto &[pid, c] : hungCards_)
            if (c.card) overlay_->close(c.card);
        hungCards_.clear();
        return;
    }
    // The hung windows by process: what each app's card is about.
    struct App {
        uint64_t window = 0;     // the one force quit acts on
        bool urgent = false;     // asked to close, or fullscreen
        std::string appId, title;
    };
    std::map<uint32_t, App> apps;
    for (const auto &[id, h] : hangs_) {
        if (!h.hung) continue;
        auto w = world.windows.find(id);
        if (w == world.windows.end() || !w->second.mapped() || w->second.pid <= 1) continue;
        App &a = apps[w->second.pid];
        const bool urgent = h.closePending || w->second.fullscreen();
        if (!a.window || (urgent && !a.urgent) || w->second.focused()) {
            a.window = id;
            a.appId = w->second.appId;
            a.title = w->second.title;
        }
        a.urgent = a.urgent || urgent;
    }
    // Recovered or gone: its card goes, and a later hang may ask again.
    for (auto it = hungCards_.begin(); it != hungCards_.end();) {
        if (apps.count(it->first)) {
            ++it;
            continue;
        }
        if (it->second.card) overlay_->close(it->second.card);
        hungWaited_.erase(it->first);
        it = hungCards_.erase(it);
    }
    for (auto it = hungWaited_.begin(); it != hungWaited_.end();) it = apps.count(*it) ? std::next(it) : hungWaited_.erase(it);

    for (const auto &[pid, a] : apps) {
        if (hungWaited_.count(pid)) continue;
        HungCard &c = hungCards_[pid];
        c.window = a.window;
        if (!c.content) {
            std::string name = a.appId;
            if (apps_)
                if (auto cat = apps_->get())
                    if (const svc::AppEntry *e = cat->findLoose(a.appId)) name = e->name;
            if (name.empty()) name = !a.title.empty() ? a.title : "This app";
            ui::NoticeSpec spec;
            spec.icon = "hourglass_disabled";
            spec.title = name + " is not responding";
            spec.body = "It may recover by itself. Force quit ends it at once: anything unsaved in it is lost.";
            spec.buttons = {{"wait", "Keep waiting"}, {"force", "Force quit"}};
            spec.destructive = true;
            const uint32_t p = pid;
            c.content = std::make_shared<ui::NoticeContent>(std::move(spec), [this, p](const std::string &action) { hungCardAction(p, action); });
            c.card = overlay_->show(c.content.get(), ui::Backdrop::Transparent, 0.f, kHungPriority, false, !a.urgent);
            host.info("hung app: " + name + (a.urgent ? " (card shown)" : " (card waiting in the bar)"));
        } else if (a.urgent && overlay_->isHidden(c.card)) {
            overlay_->reveal(c.card);  // now you're waiting on it: out of the bar
        }
    }
}

// The card's answer. May run inside the card's own callback: NoticeContent copies what it needs
// before calling, so the card may go now.
void Interface::hungCardAction(uint32_t pid, std::string action) {
    if (action == "hide") {  // not an answer: to the bar
        if (overlay_) overlay_->hideNonModal();
        return;
    }
    auto it = hungCards_.find(pid);
    if (it == hungCards_.end()) return;
    const uint64_t window = it->second.window;
    if (overlay_ && it->second.card) overlay_->close(it->second.card);
    hungCards_.erase(it);
    if (action == "force") {
        forceQuitWindow(window);
        return;
    }
    hungWaited_.insert(pid);  // Keep waiting, the close button, Escape
}

void Interface::hungCardsStop() {
    for (auto &[pid, c] : hungCards_)
        if (overlay_ && c.card) overlay_->close(c.card);
    hungCards_.clear();
    hungWaited_.clear();
}

}  // namespace stillwater::iface

#else

namespace stillwater::iface {
void Interface::hungCardsSync() {}
void Interface::hungCardAction(uint32_t, std::string) {}
void Interface::hungCardsStop() {}
}  // namespace stillwater::iface

#endif
