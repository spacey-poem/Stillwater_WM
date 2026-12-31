// The ui_service's place in the interface (services/ui_service.cpp): its
// thread started and stopped, its snapshots taken on the compositor thread
// when the fd watch fires, and handed to whatever draws them.
//
//   msg plugin uiservice                 the last snapshot, one line
//   msg plugin uiservice dump            all of it
//   msg plugin uiservice do KIND [TARGET] [VALUE|on|off] [TEXT]
//                                        an action (svc::Command; KIND as
//                                        named there: WifiList on, OutMute on,
//                                        MediaPlayPause BUS, MediaSeek BUS 30)
#include "interface.hpp"

#include <cstdlib>
#include <sstream>
#include <unistd.h>

namespace stillwater::iface {

#ifdef MYSHELL_HAVE_SDBUS

void Interface::uiServiceStart() {
    if (uiService_) return;
    auto s = std::make_unique<svc::UiService>();
    s->setAudioFocus(true);
    s->seed(uiStatus_);  // the last version's, from the stash
    if (!s->start()) {
        host.error("ui_service: no eventfd");
        return;
    }
    uiWatch_ = host.fdWatch(s->fd());
    if (!uiWatch_) {
        host.error("ui_service: this core can't watch fds; no system state");
        return;  // s stops its thread
    }
    uiService_ = std::move(s);
    uiBusFor_ = UINT32_MAX;
    uiUserBusFollow();
}

void Interface::uiUserBusFollow() {
    if (!uiService_) return;
    const uint32_t owner = ownerUid();
    if (owner == uiBusFor_) return;
    if (owner == primaryUid()) {
        uiBusFor_ = owner;
        uiService_->setUserBus(-1);
        return;
    }
    std::vector<std::string> lines;
    std::vector<int> fds;
    const bool ok = helperCall(helperRequest("USERBUS", owner), lines, &fds, 3000) && !lines.empty() && lines[0].rfind("OK", 0) == 0 && !fds.empty();
    for (size_t i = ok ? 1 : 0; i < fds.size(); ++i) ::close(fds[i]);
    if (!ok) {
        host.warn("ui_service: no session bus for " + userName(owner) + " (" + (lines.empty() ? "no answer" : lines[0]) + "): their players don't show");
        return;  // asked again at the next switch
    }
    uiBusFor_ = owner;
    uiService_->setUserBus(fds[0]);
    host.info("ui_service: " + userName(owner) + "'s session bus (their media players)");
}

void Interface::uiServiceStop() {
    host.fdUnwatch(uiWatch_);
    uiWatch_ = 0;
    uiService_.reset();  // joins its thread
}

void Interface::onFdReady(ms_handle watch, uint32_t) {
    if (houseFdReady(watch) || kbdHwFdReady(watch) || brightnessFdReady(watch) || rotationFdReady(watch) || xFdReady(watch)) return;
    if (agentFdReady(watch)) return;
    if (skiaGpuFdReady(watch)) return;
    if (scrollCapFdReady(watch) || captureFdReady(watch)) return;
    if (shellBusFdReady(watch)) return;
    if (timersFdReady(watch)) return;
    if (desktopFdReady(watch)) return;
    if (watch && watch == polkitWatch_) {
        polkitDrain();
        return;
    }
    if (watch && watch == notifyWatch_) {
        notifyDrain();
        return;
    }
    if (watch && watch == menuWatch_) {
        menuBusReady();
        return;
    }
    if (watch && watch == atspiWatch_) {
        atspiBusReady();
        return;
    }
    if (watch && watch == sniWatch_) {
        sniBusReady();
        return;
    }
    if (watch && watch == trayMenuWatch_) {
        trayMenuBusReady();
        return;
    }
    if (watch != uiWatch_ || !uiService_) return;
    const svc::Status was = uiStatus_;
    if (!uiService_->take(uiStatus_)) return;
    // The players are those on the session bus the thread reads (uiUserBusFollow): the account on
    // screen's own once it has handed over. Until then (or with no helper), another account's
    // are never shown. This used to blank them for anyone but the session's own account, which
    // since phase 7 (the compositor's own account) meant for every person.
    if (ownerUid() != uiBusFor_) uiStatus_.media = svc::Media{};
    if (uiService_->takeUserBusLost() && uiBusFor_ == ownerUid() && ownerUid() != primaryUid()) {
        uiBusFor_ = UINT32_MAX;  // the person's connection broke: a new one
        uiUserBusFollow();
    }
    host.debug("ui_service: " + svc::describe(uiStatus_));
    mediaFocusSync();  // a player started or stopped (policy/kbd_idle.cpp)
    spatial_.status(uiStatus_.audio, uiStatus_.media);
    lockMediaSync();   // the lock's media card (ipc/lock_controls.cpp)
    extSystemDiff(was);
    skiaBarSync();
}

std::string Interface::uiServiceCommand(std::string_view arg) {
    if (!uiService_) return "ui_service not running (it runs with the Skia bar)";
    std::istringstream in{std::string(arg)};
    std::string verb;
    in >> verb;
    if (verb.empty()) return svc::describe(uiService_->peek());
    if (verb == "dump") return svc::dump(uiService_->peek());
    if (verb != "do") return "uiservice [dump | do KIND [TARGET] [VALUE|on|off] [TEXT]]";
    std::string kind, target, value, text;
    in >> kind;
    svc::Command c{};
    if (!svc::commandKind(kind, c.kind)) return "no such action: " + kind;
    // Switches and levels without a target: the second word is the value.
    const bool targeted = c.kind == svc::Command::WifiConnect || c.kind == svc::Command::BtConnect ||
                          c.kind == svc::Command::BtDisconnect || c.kind == svc::Command::PowerProfile ||
                          (c.kind >= svc::Command::MediaPlayPause && c.kind <= svc::Command::MediaSeek) ||
                          c.kind == svc::Command::StreamVolume || c.kind == svc::Command::StreamMute ||
                          c.kind == svc::Command::DefaultSink || c.kind == svc::Command::DefaultSource;
    if (targeted) in >> target;
    in >> value;
    std::getline(in >> std::ws, text);
    c.target = target;
    c.on = value == "on" || value == "1" || value == "true";
    c.value = std::atof(value.c_str());
    c.text = c.kind == svc::Command::PowerProfile ? target : text;
    uiService_->send(c);
    return "sent " + kind;
}

#else

void Interface::uiServiceStart() {}
void Interface::uiUserBusFollow() {}
void Interface::uiServiceStop() {}
void Interface::onFdReady(ms_handle watch, uint32_t) {
    if (houseFdReady(watch) || kbdHwFdReady(watch) || brightnessFdReady(watch) || rotationFdReady(watch) || xFdReady(watch)) return;
    if (agentFdReady(watch)) return;
    if (skiaGpuFdReady(watch)) return;
    if (scrollCapFdReady(watch) || captureFdReady(watch)) return;
    if (!timersFdReady(watch)) desktopFdReady(watch);
}
std::string Interface::uiServiceCommand(std::string_view) { return "built without libsystemd (sd-bus)"; }

#endif

}  // namespace stillwater::iface
