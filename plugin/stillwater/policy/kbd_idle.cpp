// The keyboard backlight's idle tier (the original's IdleManager kbd timer):
// input rolls the backlight up (`kbd-backlight roll-up`) and starts the
// count again; quiet for the timeout rolls it down. The timeout is the
// shell's SET_KBD_IDLE seconds (0 = off), or 2 s while media focus is
// engaged (SET_MEDIA_FOCUS 1: a video fullscreen on the active workspace,
// the shell's MediaFocusManager decides) — even with the ordinary timeout
// off. Leaving media focus, or the connection that engaged it closing,
// rolls it back up at once.
// Input = the core's `activity` (every kind, locked too: typing the
// password at the lock screen brings the light back), and, for a core
// without it, what reaches the plugin: keys (pressed and released), pointer
// motion, buttons, gestures. One timer, not re-armed per event: it checks
// the time since the last input when it fires.

#include "interface.hpp"

namespace stillwater::iface {

namespace {
constexpr int kMediaFocusTimeoutMs = 2000;
}

int Interface::kbdIdleMs() const {
    if (mediaFocusNow()) return kMediaFocusTimeoutMs;
    return settings_.kbdIdleSeconds > 0 ? settings_.kbdIdleSeconds * 1000 : 0;
}

void Interface::kbdIdleArm(int ms) {
    if (kbdIdleTimer_) host.timerCancel(kbdIdleTimer_);
    kbdIdleTimer_ = ms > 0 && deskShown_ ? host.timerStart(static_cast<uint32_t>(ms), false) : 0;
}

void Interface::kbdRollUp() {
    if (!kbdRolledDown_ && !kbdMediaRolledDown_) return;
    kbdRolledDown_ = false;
    kbdMediaRolledDown_ = false;
    host.spawn("kbd-backlight roll-up >/dev/null 2>&1");
}

void Interface::kbdActivity() {
    kbdLastInput_ = std::chrono::steady_clock::now();
    kbdRollUp();
    if (!kbdIdleTimer_ && deskShown_) kbdIdleArm(kbdIdleMs());
}

// The timeout or media focus changed: counted afresh from now.
void Interface::kbdIdleChanged(bool mediaFocusWas) {
    if (mediaFocusWas && !mediaFocusNow()) kbdRollUp();
    kbdLastInput_ = std::chrono::steady_clock::now();
    kbdIdleArm(kbdIdleMs());
}

bool Interface::kbdIdleTimer(ms_handle t) {
    if (t != kbdIdleTimer_ || !t) return false;
    kbdIdleTimer_ = 0;
    const int ms = kbdIdleMs();
    if (ms <= 0) return true;
    const auto quiet = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - kbdLastInput_).count();
    if (quiet + 5 < ms) {  // input came since it was armed: the rest of the wait
        kbdIdleArm(ms - static_cast<int>(quiet));
        return true;
    }
    const bool media = mediaFocusNow();
    if (!kbdRolledDown_ || (media && !kbdMediaRolledDown_)) {
        kbdRolledDown_ = true;
        kbdMediaRolledDown_ = media;
        host.spawn(media ? "kbd-backlight --all roll-down >/dev/null 2>&1"
                         : "kbd-backlight roll-down >/dev/null 2>&1");
    }
    return true;
}

// The shell's MediaFocusManager::computeMatch, where no shell says it: a playing player joined to
// its window by the owning pid (several windows of that pid: the one whose title holds the
// track's), fullscreen on the active workspace.
void Interface::mediaFocusSync() {
    bool found = false;
    if (!shellPresent()) {  // a shell's MediaFocusManager says it (SET_MEDIA_FOCUS)
        for (const svc::Player &p : uiStatus_.media.players) {
            if (!p.playing()) continue;
            if (filmFull_) {  // the system's player covers the screen: its film may be on its app's own MPRIS player
                found = true;
                break;
            }
            if (!p.pid) continue;
            std::vector<const Window *> cands;
            for (auto &[id, w] : world.windows)
                if (w.pid == p.pid && w.mapped()) cands.push_back(&w);
            std::string title = p.title;
            for (char &c : title) c = char(std::tolower(static_cast<unsigned char>(c)));
            for (const Window *w : cands) {
                if (cands.size() > 1) {
                    std::string t = w->title;
                    for (char &c : t) c = char(std::tolower(static_cast<unsigned char>(c)));
                    if (title.empty() || t.find(title) == std::string::npos) continue;
                }
                if (w->fullscreen() && !w->minimized() && (w->workspace == world.workspaces.active || pips_.count(w->id))) found = true;
            }
            if (found) break;
        }
    }
    if (found == mprisFocus_) return;
    const bool was = mediaFocusNow();
    mprisFocus_ = found;
    host.debug(std::string("media focus (MPRIS): ") + (found ? "on" : "off"));
    kbdIdleChanged(was);
}

}  // namespace stillwater::iface
