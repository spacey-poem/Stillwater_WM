// Several people signed in on one screen (a core that is the display manager, docs/split-plan.md, section 16): what
// this interface does as another's desk comes on screen, and as its own is back. Its windows, drawing and keys are the
// core's business; this is about the machine's own things, which are nobody's while they are away:
//   - the keyboard's light: up again before leaving (it may be down for want of input), and no idle timer, which
//     would put it out while somebody else types
//   - the screen's brightness: adaptive brightness gives the panel back at its normal level and stops
//   - requests for a password wait, as they do under the lock: a card nobody sees, whose helper would hold the
//     fingerprint reader; and our lock lets go of the reader and the camera (EVENT:ON_SCREEN)
//   - on return both are taken as they are, not put back to what they were: they are the machine's, not a person's
// Sound, cameras and the monitors' control lines are moved by root (system/userswitch/devices.hpp).

#include "interface.hpp"

#include <algorithm>
#include <vector>

namespace stillwater::iface {

void Interface::onDeskShown(bool on) {
    if (on == deskShown_) return;
    if (deskBackTimer_) host.timerCancel(std::exchange(deskBackTimer_, 0));
    if (!on) {
        if (kbdRolledDown_ || kbdMediaRolledDown_) host.spawn("kbd-backlight leave >/dev/null 2>&1");
        kbdRolledDown_ = kbdMediaRolledDown_ = false;
        kbdIdleArm(0);
        if (ab_) ab_->away(true);
        deskShown_ = false;
        rotationSync();
        lockTellShown();
        awaySync();
        return;
    }
    deskShown_ = true;
    rotationSync();
    houseChanged_ = true;
    houseLast_ = 0, houseSoon(0);  // what changed meanwhile, at once
    lockTellShown();
    awaySync();
    // (In a moment: who left puts the lights up, and root moves the monitors' devices.)
    deskBackTimer_ = host.timerStart(700, false);
}

bool Interface::deskBackTimer(ms_handle t) {
    if (!t || t != deskBackTimer_) return false;
    deskBackTimer_ = 0;
    host.spawn("screen-backlight sync >/dev/null 2>&1; kbd-backlight sync >/dev/null 2>&1");
    if (ab_) ab_->away(false);
    if (brightness_) brightness_->refresh();
    kbdIdleChanged(false);
    return true;
}

void Interface::lockTellShown() {
    std::vector<ms_handle> locks;
    for (const auto &[conn, c] : clients_)
        if (c.role == "lock" && c.uid == primaryUid()) locks.push_back(conn);
    for (ms_handle conn : locks) reply(conn, deskShown_ ? "EVENT:ON_SCREEN 1" : "EVENT:ON_SCREEN 0");
}

void Interface::awaySync() {
    const bool hold = !deskShown_ || std::any_of(clients_.begin(), clients_.end(), [&](const auto &c) { return c.second.role == "lock" && c.second.uid == primaryUid(); });
    if (hold == awayHeld_) return;
    awayHeld_ = hold;
    polkitHold();
}

bool Interface::canSwitchScreen() {
    static const bool one = std::getenv("STILLWATER_PERSON") != nullptr;
    return one;
}

// Everybody there is, and who is signed in: the login screen. Ours stays as it is, locked or not.
void Interface::switchScreen() {
    host.info("switch user: to the login screen");
    host.request(R"({"type":"switch_user"})");
}

}  // namespace stillwater::iface
