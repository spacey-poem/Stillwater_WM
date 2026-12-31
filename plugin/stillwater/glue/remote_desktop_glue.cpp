// Remote desktop: which apps may move the pointer, click and type, and passing that on.
//
// An app asks through xdg-desktop-portal's RemoteDesktop portal; its backend is ours,
// stillwater-remote-desktop (tools/remote-desktop), one per account on that account's bus. It
// talks to us over myshell-wm.sock:
//
//   REMOTE_RESTORE <sid> <devices> <persist> <kind> <app|-> [target...]
//                                             a session carrying a valid restore_data token
//   REMOTE_ASK <sid> <devices> <app id|-> [persist]
//                                             a session wants control (devices: 1 keyboard, 2 pointer)
//     -> EVENT:REMOTE_ALLOWED <sid> [<remember:0|1> <kind:0|1|2> [target...]] | EVENT:REMOTE_DENIED <sid> <why>
//   REMOTE_INPUT <sid> <event...>             its input, once allowed (remoteInputLine)
//   REMOTE_END <sid>                          over, or its request was withdrawn
//   EVENT:REMOTE_ENDED <sid>                  we ended it (0: all of them, after a reload)
//
// What guards it:
//   - a session asks on a modal card of the critical overlay unless it carries a restore token
//     that the person explicitly granted with "Allow & remember" (and hasn't forgotten in Settings).
//     Enter, Escape and the time-out all mean no, and a click on Allow/Remember counts only once
//     the card has been up for a moment (a click meant for what was under it);
//   - only the installed backend may ask (its executable, as with the share picker), and only
//     for the account on screen;
//   - a session's input never reaches a card of the overlay: not this one, nor the share picker,
//     a password prompt or Settings' confirmations (overlayRemoteHeld). While a modal card is up
//     even the pointer stays put. The core drops all of it behind the lock;
//   - while it lasts the bar's privacy indicator shows it, with Stop.
#include "interface.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace stillwater::iface {

std::string canonicalPath(const std::string &p);  // cast_pick_glue.cpp
std::string besideCore(const std::string &name);  // cast_pick_glue.cpp
std::string exeOfPid(uint32_t pid, bool *verified = nullptr);               // cast_pick_glue.cpp

namespace {
constexpr int kAskPriority = 96;  // above the share picker (95), below polkit (100)
constexpr uint32_t kAskTimeoutMs = 60000;
constexpr uint64_t kSettleMs = 600;
constexpr uint32_t kKeyboard = 1, kPointer = 2;
constexpr size_t kMaxAsks = 4;

// $PREFIX/bin/stillwater-remote-desktop, beside the core (MYSHELL_REMOTE_DESKTOP_EXE: another
// one, for test rigs).
std::string backendExe() {
    if (const char *e = std::getenv("MYSHELL_REMOTE_DESKTOP_EXE"); e && *e) return canonicalPath(e);
    return besideCore("stillwater-remote-desktop");
}

bool isBackend(uint32_t pid) {
    bool verified = false;  // the kernel's word: anyone can put the backend's name in argv[0]
    std::string exe = exeOfPid(pid, &verified);
    if (!verified) return false;
    // Replaced by an update while it runs.
    constexpr std::string_view gone = " (deleted)";
    if (exe.size() > gone.size() && exe.compare(exe.size() - gone.size(), gone.size(), gone) == 0) exe.resize(exe.size() - gone.size());
    const std::string ours = backendExe();
    return !ours.empty() && canonicalPath(exe) == ours;
}
}  // namespace

bool Interface::remoteCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    if (cmd.rfind("REMOTE_", 0) != 0) return false;
    uint32_t sid = 0;
    if (!(args >> sid) || !sid) return true;
    const RemoteKey key{conn, sid};
    if (cmd == "REMOTE_INPUT") {
        auto it = remotes_.find(key);
        if (it != remotes_.end() && it->second.allowed && onScreen(conn)) remoteInputLine(it->second, args);
    } else if (cmd == "REMOTE_RESTORE") {
        uint32_t devices = 0, persist = 0, kind = 0;
        std::string app, target;
        if (args >> devices >> persist >> kind >> app) {
            std::getline(args >> std::ws, target);
            while (!target.empty() && (target.back() == ' ' || target.back() == '\r')) target.pop_back();
            remoteRestore(key, devices & (kKeyboard | kPointer), std::min(persist, 2u), kind <= 2 ? kind : 0,
                          app == "-" ? "" : app, kind == 0 ? "" : target);
        }
    } else if (cmd == "REMOTE_ASK") {
        uint32_t devices = 0, persist = 0;
        std::string app;
        args >> devices >> app >> persist;
        remoteAsk(key, devices & (kKeyboard | kPointer), app == "-" ? "" : app, std::min(persist, 2u));
    } else if (cmd == "REMOTE_END") {
        remoteEnd(key, false);
    }
    return true;
}

void Interface::remoteRestore(const RemoteKey &key, uint32_t devices, uint32_t persistMode, uint32_t sourceKind,
                              const std::string &appId, const std::string &target) {
    auto c = clients_.find(key.first);
    if (c == clients_.end() || !c->second.peerPid || !isBackend(c->second.peerPid)) return;
    if (!onScreen(key.first) || host.sessionLocked() || !host.canRemoteInput() || !devices) return;
    if (remotes_.count(key)) return;
    if (sourceKind != 0 && target.empty()) sourceKind = 0;

    RemoteSession s;
    s.devices = devices;
    s.persistMode = persistMode;
    s.appId = appId;
    s.name = appId;
    if (auto cat = apps_ ? apps_->get() : nullptr; cat && !appId.empty())
        if (const svc::AppEntry *e = cat->findLoose(appId)) s.name = e->name;
    if (s.name.empty()) s.name = "An unidentified app";
    s.restored = true;
    s.restoreDevices = devices;
    s.restoreKind = sourceKind;
    s.restoreTarget = target;
    s.askedMs = host.timeMs();
    s.timer = host.timerStart(kAskTimeoutMs, false);
    remotes_[key] = std::move(s);
    host.debug("remote desktop: restore pending for " + remotes_[key].name);
}

bool Interface::remoteAutoPickCast(ms_handle conn, uint32_t portalPid, const std::vector<CastTarget> &targets) {
    if (host.sessionLocked()) return false;
    const uint64_t now = host.timeMs();
    for (auto &[key, s] : remotes_) {
        if (!s.restored || s.allowed || s.restoreUsed || s.restoreFailed || s.restoreKind == 0) continue;
        if (!onScreen(key.first)) continue;
        if (now - s.askedMs > kAskTimeoutMs) continue;
        for (const CastTarget &t : targets) {
            const uint32_t tWireKind = t.kind == MS_CAPTURE_SRC_WINDOW ? 2u : 1u;
            if (tWireKind != s.restoreKind || t.target != s.restoreTarget) continue;
            s.restoreUsed = true;
            CastGrant g;
            g.pid = portalPid;
            g.kind = t.kind;
            g.id = t.id;
            g.sinceMs = int64_t(now);
            g.target = t.target;
            if (t.kind == MS_CAPTURE_SRC_WINDOW) {
                auto w = world.windows.find(t.id);
                g.what = w == world.windows.end() ? "a window" : (!w->second.title.empty() ? w->second.title : w->second.appId);
            } else {
                for (const OutputInfo &o : world.outputs)
                    if (o.id == t.id) g.what = world.outputs.size() > 1 ? "screen " + o.name : "the whole screen";
            }
            const std::string pickedWhat = g.what;
            host.captureGrant(g.pid, g.kind, g.id, true);
            castGrants_.push_back(std::move(g));
            if (!castGrantTimer_) castGrantTimer_ = host.timerStart(1000, true);
            reply(conn, "EVENT:CAST_PICKED " + t.label);
            privacyRebuild();
            host.info("remote desktop: auto-picked " + pickedWhat + " for " + s.name);
            return true;
        }
        // Remembered target is no longer present: fall back to asking on both cards.
        s.restoreFailed = true;
    }
    return false;
}

void Interface::remoteAsk(const RemoteKey &key, uint32_t devices, const std::string &appId, uint32_t persistMode) {
    auto refuse = [&](const char *why) {
        host.info("remote desktop: refused (" + std::string(why) + ")");
        reply(key.first, "EVENT:REMOTE_DENIED " + std::to_string(key.second) + " " + why);
    };
    auto c = clients_.find(key.first);
    if (c == clients_.end() || !c->second.peerPid || !isBackend(c->second.peerPid)) return refuse("not-the-portal");
    if (!onScreen(key.first)) return refuse("not-on-screen");
    if (host.sessionLocked()) return refuse("locked");
    if (!overlay_ || !host.canRemoteInput()) return refuse("unavailable");
    if (!devices) return refuse("no-devices");
    if (auto prev = remotes_.find(key); prev != remotes_.end()) {
        RemoteSession &rs = prev->second;
        if (rs.restored && !rs.allowed && !rs.restoreFailed && (devices & ~rs.restoreDevices) == 0 &&
            (!rs.restoreKind || rs.restoreUsed)) {
            if (rs.timer) host.timerCancel(std::exchange(rs.timer, 0));
            rs.devices = devices;
            rs.persistMode = persistMode;
            rs.appId = appId;
            if (auto cat = apps_ ? apps_->get() : nullptr; cat && !appId.empty())
                if (const svc::AppEntry *e = cat->findLoose(appId)) rs.name = e->name;
            rs.allowed = true;
            rs.since = svc::nowUs();
            for (CastGrant &g : castGrants_)
                if (!g.used) g.sinceMs = int64_t(host.timeMs());
            std::string ok = "EVENT:REMOTE_ALLOWED " + std::to_string(key.second);
            if (rs.persistMode >= 1) {
                ok += " 1 " + std::to_string(rs.restoreKind);
                if (rs.restoreKind && !rs.restoreTarget.empty()) ok += " " + rs.restoreTarget;
            }
            host.info("remote desktop: " + rs.name + " restored");
            reply(key.first, ok);
            privacyRebuild();
            return;
        }
        if (rs.allowed || rs.card) return refuse("bad-request");
        if (rs.timer) host.timerCancel(std::exchange(rs.timer, 0));
        remotes_.erase(prev);
    }
    if (std::count_if(remotes_.begin(), remotes_.end(), [](const auto &r) { return r.second.card != 0; }) >= long(kMaxAsks)) return refuse("busy");
    castRetired_.clear();  // a socket line: no card callback runs now

    RemoteSession s;
    s.devices = devices;
    s.persistMode = persistMode;
    s.appId = appId;
    s.name = appId;
    if (auto cat = apps_ ? apps_->get() : nullptr; cat && !appId.empty())
        if (const svc::AppEntry *e = cat->findLoose(appId)) s.name = e->name;
    const bool known = !s.name.empty();
    if (!known) s.name = "An unidentified app";

    const char *what = devices == kKeyboard ? "type and press keys" : devices == kPointer ? "move the pointer, click and scroll"
                                                                                          : "move the pointer, click and type";
    ui::NoticeSpec spec;
    spec.icon = "settings_remote";
    spec.title = "Let " + (known ? s.name : std::string("an app")) + " control this computer?";
    spec.body = s.name + (known && s.name != appId ? " (" + appId + ")" : std::string()) + " will be able to " + what +
                " in every window, as if it were you, and so may whoever is using it from elsewhere. " +
                (known ? "" : "It didn't say which app it is. ") +
                (persistMode >= 1
                     ? "It also asked to remember this permission so it doesn't ask again. You can forget it in Settings > Privacy & security > App permissions."
                     : "Allow this only if you just asked for it. You can stop it from the privacy indicator in the bar.");
    // The last button is the filled one, and Enter's: the safe answer.
    if (persistMode >= 1)
        spec.buttons = {{"allow", "Allow once"}, {"remember", "Allow & remember"}, {"deny", "Don't allow"}};
    else
        spec.buttons = {{"allow", "Allow control"}, {"deny", "Don't allow"}};
    s.content = std::make_shared<ui::NoticeContent>(std::move(spec), [this, key](const std::string &a) { remoteAnswer(key, a); });
    s.askedMs = host.timeMs();
    s.timer = host.timerStart(kAskTimeoutMs, false);
    s.content->setDeadline(s.askedMs + kAskTimeoutMs);
    auto &slot = remotes_[key];
    slot = std::move(s);
    slot.card = overlay_->show(slot.content.get(), ui::Backdrop::Translucent, 0.6f, kAskPriority, true);
    host.info("remote desktop: asking for " + slot.name);
}

// May run inside the card's own callback: its content is retired, not freed.
void Interface::remoteAnswer(const RemoteKey &key, const std::string &action) {
    auto it = remotes_.find(key);
    if (it == remotes_.end() || it->second.allowed || action == "hide") return;
    RemoteSession &s = it->second;
    const bool allow = action == "allow" || action == "remember";
    const bool remember = action == "remember" && s.persistMode >= 1;
    if (allow && host.timeMs() - s.askedMs < kSettleMs) return;
    if (s.timer) host.timerCancel(std::exchange(s.timer, 0));
    castRetired_.push_back(std::move(s.content));
    s.content.reset();
    if (overlay_ && s.card) overlay_->close(s.card);
    s.card = 0;
    const std::string sid = std::to_string(key.second);
    // Its account may have left the screen meanwhile: this answer was someone else's.
    if (!allow || !onScreen(key.first) || host.sessionLocked()) {
        host.info("remote desktop: " + s.name + " not allowed");
        remotes_.erase(it);
        reply(key.first, "EVENT:REMOTE_DENIED " + sid + (action == "timeout" ? " timeout" : " cancelled"));
        return;
    }
    s.allowed = true;
    s.since = svc::nowUs();
    host.info("remote desktop: " + s.name + (remember ? " allowed and remembered" : " allowed"));
    // What it was picked to see waited behind this card: its minute starts now.
    uint32_t castKind = 0;
    std::string castTarget;
    for (auto g = castGrants_.rbegin(); g != castGrants_.rend(); ++g) {
        if (!g->used) {
            g->sinceMs = int64_t(host.timeMs());
            if (!castKind && !g->target.empty()) {
                castKind = g->kind == MS_CAPTURE_SRC_WINDOW ? 2u : 1u;
                castTarget = g->target;
            }
        }
    }
    std::string ok = "EVENT:REMOTE_ALLOWED " + sid;
    if (remember) {
        ok += " 1 " + std::to_string(castKind);
        if (castKind && !castTarget.empty()) ok += " " + castTarget;
    }
    reply(key.first, ok);
    privacyRebuild();
}

void Interface::remoteEnd(const RemoteKey &key, bool tell) {
    auto it = remotes_.find(key);
    if (it == remotes_.end()) return;
    RemoteSession s = std::move(it->second);
    remotes_.erase(it);
    if (s.timer) host.timerCancel(s.timer);
    if (s.content) castRetired_.push_back(s.content);
    if (overlay_ && s.card) overlay_->close(s.card);
    if (tell) reply(key.first, "EVENT:REMOTE_ENDED " + std::to_string(key.second));
    if (!s.allowed) return;
    host.info("remote desktop: " + s.name + " ended");
    // Held keys aren't told apart by session: the others press theirs again.
    host.remoteInput(MS_REMOTE_RELEASE_ALL);
    privacyRebuild();
}

void Interface::remoteEndAll(ms_handle conn) {
    std::vector<RemoteKey> keys;
    for (const auto &[k, s] : remotes_)
        if (!conn || k.first == conn) keys.push_back(k);
    for (const RemoteKey &k : keys) remoteEnd(k, !conn);
}

bool Interface::remoteControlled() const {
    return std::any_of(remotes_.begin(), remotes_.end(), [](const auto &r) { return r.second.allowed; });
}

bool Interface::remoteAsking() const {
    return std::any_of(remotes_.begin(), remotes_.end(), [](const auto &r) { return !r.second.allowed; });
}

bool Interface::remoteTimer(ms_handle t) {
    if (!t) return false;
    for (auto &[key, s] : remotes_)
        if (s.timer == t) {
            s.timer = 0;
            remoteAnswer(RemoteKey(key), "timeout");
            return true;
        }
    return false;
}

// One event (the portal's Notify* methods):
//   motion <dx> <dy> | abs <x> <y> <source> <sx> <sy> <sw> <sh> | button <code> <0|1>
//   scroll <dx> <dy> <0|1: goes on> | wheel <x> <y> | key <evdev> <0|1> | keysym <sym> <0|1>
// abs is in a stream's own space: source 1 a monitor, 2 a window; sx sy sw sh its place and size
// as the portal gave them (w, h 0: not given).
void Interface::remoteInputLine(const RemoteSession &s, std::istringstream &args) {
    std::string what;
    args >> what;
    const bool pointer = s.devices & kPointer, keyboard = s.devices & kKeyboard;
    const bool modal = overlay_ && overlay_->modalUp();
    double x = 0, y = 0;
    uint32_t code = 0, down = 0;
    if (what == "key" || what == "keysym") {
        if (!keyboard || !(args >> code >> down) || (modal && down)) return;
        host.remoteInput(what == "key" ? MS_REMOTE_KEY : MS_REMOTE_KEYSYM, code, down != 0);
        return;
    }
    if (!pointer) return;
    if (what == "button") {
        if (!(args >> code >> down) || (modal && down)) return;
        host.remoteInput(MS_REMOTE_BUTTON, code, down != 0);
        return;
    }
    if (modal || !(args >> x >> y) || !std::isfinite(x) || !std::isfinite(y)) return;
    if (what == "motion") {
        host.remoteInput(MS_REMOTE_MOTION, 0, false, x, y);
    } else if (what == "scroll") {
        args >> down;
        host.remoteInput(MS_REMOTE_SCROLL, 0, down != 0, x, y);
    } else if (what == "wheel") {
        host.remoteInput(MS_REMOTE_WHEEL, 0, false, x, y);
    } else if (what == "abs") {
        uint32_t source = 0;
        double sx = 0, sy = 0, sw = 0, sh = 0;
        args >> source >> sx >> sy >> sw >> sh;
        ms_rect r{};
        if (!remoteStreamRect(source, sx, sy, r)) return;
        if (sw > 0 && sh > 0) x *= r.w / sw, y *= r.h / sh;
        // Within what it was shown, whatever it sends.
        x = r.x + std::clamp(x, 0.0, std::max(0.0, r.w - 1.0));
        y = r.y + std::clamp(y, 0.0, std::max(0.0, r.h - 1.0));
        host.remoteInput(MS_REMOTE_MOTION_ABS, 0, false, x, y);
    }
}

// Where a stream's picture is on the screen, in the layout.
bool Interface::remoteStreamRect(uint32_t source, double sx, double sy, ms_rect &out) const {
    if (source == 2) {
        // The window last picked in the share picker, where it shows.
        for (auto g = castGrants_.rbegin(); g != castGrants_.rend(); ++g) {
            if (g->kind != MS_CAPTURE_SRC_WINDOW) continue;
            auto w = world.windows.find(g->id);
            if (w == world.windows.end() || !w->second.mapped() || w->second.minimized()) return false;
            out = w->second.rect;
            if (const OutputInfo *o = world.extraOutput(w->second.output)) out.x += o->rect.x, out.y += o->rect.y;
            else if (w->second.workspace != world.workspaces.active) return false;
            return out.w > 0 && out.h > 0;
        }
        return false;
    }
    const OutputInfo *found = nullptr;
    for (const OutputInfo &o : world.outputs)
        if (std::lround(sx) == o.rect.x && std::lround(sy) == o.rect.y) found = &o;
    if (!found)
        for (const OutputInfo &o : world.outputs)
            if (o.primary) found = &o;
    if (!found) return false;
    out = found->rect;
    return out.w > 0 && out.h > 0;
}

// A remote session's event the overlay would act on: kept from it (and from what is under it).
bool Interface::overlayRemoteHeld(bool keyboard) const {
    if (!overlay_ || !host.remoteInputNow() || !overlay_->isOpen()) return false;
    if (overlay_->modalUp()) return true;
    return keyboard ? overlay_->focused() != 0 : overlay_->owns(host.pointerNode());
}

std::string Interface::remoteMsg() const {
    std::ostringstream o;
    o << "backend: " << (backendExe().empty() ? "(stillwater-remote-desktop not found)" : backendExe());
    for (const auto &[k, s] : remotes_)
        o << "\nsession " << k.second << ": " << s.name << (s.devices & kPointer ? " pointer" : "") << (s.devices & kKeyboard ? " keyboard" : "")
          << (s.allowed ? " allowed" : " asking");
    return o.str();
}

}  // namespace stillwater::iface
