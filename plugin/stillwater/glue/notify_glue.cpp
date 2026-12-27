// The notifications, served and drawn here (docs/plugin-interface.md):
//
//   daemon   services/notify_daemon.hpp: org.freedesktop.Notifications on the plugin's own
//            sd-bus thread, in place of the shell's Qt NotificationManager
//   list     services/notify_store.hpp: notifications.json and the [Notifications] settings
//   cards    shell_ui/prompts/notify_ui.hpp: the banners (top middle) and the center (a hero out of the
//            bell button)
//
// The shell is told (EVENT:SHELL_FLAG skia_notify 1) only while this process owns the bus
// name and the Skia bar is on: its own banners and popout then stay shut and its bell asks
// for ours (SHELL_NOTIFY toggle). What the shell still asks of the list: SHELL_NOTIFY dnd |
// banners | timeout | urgent | max <value>, markall, clearall; what it may read:
// EVENT:SHELL_OPEN notify state <unread> <dnd 0|1>, after every change.
#include "interface.hpp"
#include "util/account.hpp"

#if defined(MYSHELL_HAVE_SKIA) && defined(MYSHELL_HAVE_SDBUS)

#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#include "services/notify_daemon.hpp"
#include "services/notify_store.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"
#include "shell_ui/prompts/notify_ui.hpp"
#include "ui/skia_gpu.hpp"
#include "shell_ui/bar/topbar.hpp"
#include "util/icons.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkPixmap.h"
#include "include/encode/SkPngEncoder.h"
#include "include/core/SkStream.h"

namespace stillwater::iface {

namespace {
std::string dataDir(const stillwater::account::Paths &p) { return p.data + "/MyShell/TelemetryService"; }

std::string iniPath(const stillwater::account::Paths &p) { return p.config + "/MyShell/TelemetryService.conf"; }

int64_t nowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

bool isFile(const std::string &p) {
    struct stat st{};
    return !p.empty() && ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// The picture a notification carries: image-data cached as a PNG, else image-path.
std::string imageOf(const svc::Note &n, const stillwater::account::Paths &acct) {
    if (n.image.valid()) {
        const svc::RawImage &r = n.image;
        const int ch = r.channels;
        SkBitmap bm;
        if (bm.tryAllocPixels(SkImageInfo::MakeN32Premul(r.width, r.height))) {
            for (int y = 0; y < r.height; ++y) {
                const uint8_t *src = r.data.data() + size_t(y) * size_t(r.stride);
                if (size_t(y) * size_t(r.stride) + size_t(r.width) * size_t(ch) > r.data.size()) break;
                uint32_t *dst = bm.getAddr32(0, y);
                for (int x = 0; x < r.width; ++x) {
                    const uint8_t *p = src + x * ch;
                    const uint8_t a = ch == 4 ? p[3] : 255;
                    dst[x] = SkPreMultiplyARGB(a, p[0], p[1], p[2]);
                }
            }
            const std::string dir = acct.cache + "/MyShell/TelemetryService/notifications";
            ::mkdir(acct.cache.c_str(), 0755);
            ::mkdir((acct.cache + "/MyShell").c_str(), 0755);
            ::mkdir((acct.cache + "/MyShell/TelemetryService").c_str(), 0755);
            ::mkdir(dir.c_str(), 0755);
            const std::string path = dir + "/img_" + std::to_string(n.id) + ".png";
            SkFILEWStream out(path.c_str());
            if (out.isValid() && SkPngEncoder::Encode(&out, bm.pixmap(), {})) return path;
        }
    }
    std::string p = n.imagePath;
    if (p.rfind("file://", 0) == 0) p = p.substr(7);
    return isFile(p) ? p : std::string();
}

// The app's icon file for the card's header ("" none: the bell glyph).
std::string iconOf(const svc::Note &n) {
    if (!n.desktopEntry.empty())
        if (std::string f = iconPathFor(n.desktopEntry); !f.empty()) return f;
    std::string icon = n.appIcon;
    if (icon.rfind("file://", 0) == 0) icon = icon.substr(7);
    if (!icon.empty() && icon[0] == '/') return isFile(icon) ? icon : "";
    if (!icon.empty())
        if (std::string f = iconPathFor(icon); !f.empty()) return f;
    return "";
}

ui::hero::Launch notifyLaunch(const ui::BarView *bar, const std::string &key) {
    ui::hero::Launch l;
    ms_rect r;
    if (bar && !key.empty() && bar->targetRect(key, r)) l.origin = r, l.hasOrigin = true, l.originRadius = bar->targetRadius(key);
    return l;
}
}  // namespace

void Interface::notifyStart() {
    if (!gpu_) return;
    if (!notifyStore_) {
        const account::Paths p = accountPaths(ownerUid());
        notifyStore_ = std::make_unique<svc::NotifyStore>(dataDir(p), iniPath(p));
        notifyStore_->load();
        notifyStoreUid_ = ownerUid();
        notifyIniMtime_ = 0;
    }
    if (!notifyDaemon_) {  // the primary account's bus; another's is its agent's (roles/account_agent.cpp)
        svc::NotifyStore *mine = notifyStoreFor(primaryUid());
        auto d = std::make_unique<svc::NotifyDaemon>();
        if (mine && d->start(mine->lastId())) {
            for (const auto &it : mine->items()) d->remember(it.note.id);
            notifyWatch_ = host.fdWatch(d->fd());
            if (notifyWatch_) notifyDaemon_ = std::move(d);
            else host.error("notifications: this core can't watch fds; no notification daemon");
        }
    }
    if (!notifyBanners_) {
        notifyBanners_ = new ui::NotifyBanners(host, *gpu_);
        notifyBanners_->setHandler([this](const ui::NotifyAction &a) { notifyAct(a); });
    }
    if (!notifyCenter_) {
        notifyCenter_ = new ui::NotifyCenter(host, *gpu_);
        notifyCenter_->setHandler([this](const ui::NotifyAction &a) { notifyAct(a); });
    }
    if (!notifyTimer_) notifyTimer_ = host.timerStart(2000, true);  // the ini: Settings may have changed it
    notifyFlag_ = false;  // said again by skiaBarSync
    notifyCenterCards();
}

void Interface::notifyStop() {
    if (notifyTimer_) host.timerCancel(notifyTimer_);
    notifyTimer_ = 0;
    delete notifyBanners_;
    notifyBanners_ = nullptr;
    delete notifyCenter_;
    notifyCenter_ = nullptr;
    if (notifyWatch_) host.fdUnwatch(notifyWatch_);
    notifyWatch_ = 0;
    notifyDaemon_.reset();  // joins its thread; the bus name goes with it
    if (notifyFlag_) broadcast("EVENT:SHELL_FLAG skia_notify 0");
    notifyFlag_ = false;
}

void Interface::notifyCenterCards() {
    if (!notifyCenter_ || !notifyStore_) return;
    std::vector<ui::NoteCard> cards;
    for (const auto &it : notifyStore_->items()) cards.push_back(ui::makeCard(it, iconOf(it.note)));
    notifyCenter_->setCards(std::move(cards));
}

// What the shell may show (a badge, a DND icon).
void Interface::notifyState() {
    if (!notifyStore_) return;
    if (ext_) ext_->systemChanged({"notifications"});
    broadcast("EVENT:SHELL_OPEN notify state " + std::to_string(notifyStore_->unreadCount()) + " " + (notifyStore_->settings().dnd ? "1" : "0"));
    const int unread = int(notifyStore_->unreadCount());
    if (notifyUnread_ >= 0 && unread > notifyUnread_) ++notifyRings_;
    notifyUnread_ = unread;
    if (!notifySyncing_) skiaBarSync();  // the bell
}

void Interface::notifyBell(bool &unread, bool &dnd) const {
    if (!notifyStore_) return;
    unread = notifyStore_->unreadCount() > 0;
    dnd = notifyStore_->settings().dnd;
}

// ---- per account: each has its list; the one on screen is notifyStore_, the others wait ----

svc::NotifyStore *Interface::notifyStoreFor(uint32_t uid) {
    if (notifyStore_ && uid == notifyStoreUid_) return notifyStore_.get();
    auto it = notifyParked_.find(uid);
    if (it != notifyParked_.end()) return it->second.get();
    if (uid != primaryUid() && !agentReady(uid)) return nullptr;  // its files aren't here
    const account::Paths p = accountPaths(uid);
    auto s = std::make_unique<svc::NotifyStore>(dataDir(p), iniPath(p));
    s->load();
    return (notifyParked_[uid] = std::move(s)).get();
}

// The account's daemon: the primary's on the plugin's thread, another's in its agent.
void Interface::noteRemember(uint32_t uid, uint32_t id) {
    if (uid == primaryUid()) {
        if (notifyDaemon_) notifyDaemon_->remember(id);
    } else if (auto it = agents_.find(uid); it != agents_.end()) {
        reply(it->second.conn, "EVENT:AGENT_NOTE_ALIVE " + std::to_string(id) + " 1");
    }
}
void Interface::noteForget(uint32_t uid, uint32_t id) {
    if (uid == primaryUid()) {
        if (notifyDaemon_) notifyDaemon_->forget(id);
    } else if (auto it = agents_.find(uid); it != agents_.end()) {
        reply(it->second.conn, "EVENT:AGENT_NOTE_ALIVE " + std::to_string(id) + " 0");
    }
}
void Interface::noteClosed(uint32_t uid, uint32_t id, uint32_t reason) {
    if (uid == primaryUid()) {
        if (notifyDaemon_) notifyDaemon_->closed(id, reason);
    } else if (auto it = agents_.find(uid); it != agents_.end()) {
        reply(it->second.conn, "EVENT:AGENT_NOTE_CLOSED " + std::to_string(id) + " " + std::to_string(reason));
    }
}
void Interface::noteAction(uint32_t uid, uint32_t id, const std::string &key) {
    if (comebackAct(id, key)) return;
    if (uid == primaryUid()) {
        if (notifyDaemon_) notifyDaemon_->actionInvoked(id, key);
    } else if (auto it = agents_.find(uid); it != agents_.end()) {
        reply(it->second.conn, "EVENT:AGENT_NOTE_ACTION " + std::to_string(id) + " " + key);
    }
}

// Whether the account on screen has a daemon owning its bus name.
bool Interface::notifyBusReady() const {
    const uint32_t owner = ownerUid();
    if (owner == primaryUid()) return notifyDaemon_ && notifyDaemon_->registered();
    auto it = agents_.find(owner);
    return it != agents_.end() && it->second.noteReady;
}

// A Notify or CloseNotification from `uid`'s daemon. Banners and sounds only for the account on
// screen; another's goes quietly into its list (its center shows it when it's back).
void Interface::notifyArrive(uint32_t uid, svc::DaemonEvent &e) {
    svc::NotifyStore *store = notifyStoreFor(uid);
    if (!store) return;
    const bool shown = store == notifyStore_.get();
    if (e.kind == svc::DaemonEvent::Close) {
        if (store->find(e.id)) store->remove(e.id);
        if (shown && notifyBanners_) notifyBanners_->withdraw(e.id);
        noteForget(uid, e.id);
        noteClosed(uid, e.id, 3);
    } else {
        const svc::Note &n = e.note;
        svc::NoteItem item;
        item.note = n;
        item.imageFile = imageOf(n, accountPaths(uid));
        item.timestamp = nowMs();
        const svc::Arrival a = store->add(n, item.imageFile, item.timestamp);
        if (n.transient && !store->find(n.id)) noteForget(uid, n.id);
        if (shown && a.sound) {
            if (const std::string cmd = store->soundCommand(n); !cmd.empty()) host.processSpawn(cmd, "notify-sound");
        }
        if (shown && a.banner && notifyBanners_) {
            const bool persistent = n.expire == 0 || (n.urgency == 2 && store->settings().keepUrgent);
            notifyBanners_->show(ui::makeCard(item, iconOf(n)), a.replaced, n.expire, persistent, store->settings());
        }
    }
    if (!shown) return;
    notifyCenterCards();
    notifyState();
}

// The account on screen changed (completeSwitch): its list comes forward, the other waits.
void Interface::notifySwitchAccount() {
    if (!notifyStore_) return;
    const uint32_t owner = ownerUid();
    if (owner == notifyStoreUid_) return;
    if (notifyBanners_) notifyBanners_->closeAll();
    if (notifyCenter_) notifyCenter_->close();
    svc::NotifyStore *next = notifyStoreFor(owner);
    if (!next) return;  // no files for it yet: the old list stays until its agent is ready
    std::unique_ptr<svc::NotifyStore> nextOwned = std::move(notifyParked_[owner]);
    notifyParked_.erase(owner);
    notifyParked_[notifyStoreUid_] = std::move(notifyStore_);
    notifyStore_ = std::move(nextOwned);
    notifyStoreUid_ = owner;
    notifyIniMtime_ = 0;
    notifyCenterCards();
    notifyState();
    skiaBarSync();
}

void Interface::notifyDrain() {
    if (!notifyDaemon_) return;
    for (svc::DaemonEvent &e : notifyDaemon_->take()) notifyArrive(primaryUid(), e);
}

// What a click on a card (or a header button) asked.
void Interface::notifyAct(const ui::NotifyAction &a) {
    if (!notifyStore_) return;
    const uint32_t uid = notifyStoreUid_;
    using K = ui::NotifyAction;
    const svc::NoteItem *it = notifyStore_->find(a.id);
    switch (a.kind) {
    case K::Activate: {
        bool def = false;
        if (it)
            for (const auto &x : it->note.actions) def |= x.key == "default";
        if (def) {
            noteAction(uid, a.id, "default");
            noteClosed(uid, a.id, 2);
            notifyStore_->remove(a.id);  // an action ran: dealt with
            noteForget(uid, a.id);
        } else {
            notifyStore_->markRead(a.id);
        }
        if (notifyBanners_) notifyBanners_->withdraw(a.id);
        break;
    }
    case K::Invoke:
        noteAction(uid, a.id, a.key);
        noteClosed(uid, a.id, 2);
        notifyStore_->remove(a.id);
        noteForget(uid, a.id);
        if (notifyBanners_) notifyBanners_->withdraw(a.id);
        break;
    case K::Remove:  // × in the center
        noteClosed(uid, a.id, 2);
        notifyStore_->remove(a.id);
        noteForget(uid, a.id);
        if (notifyBanners_) notifyBanners_->withdraw(a.id);
        break;
    case K::Dismiss:  // × on a banner: the card goes, the notification stays in the center
        if (notifyBanners_) notifyBanners_->withdraw(a.id);
        break;
    case K::MarkAll: notifyStore_->markAllRead(); break;
    case K::ClearAll:
        for (const auto &x : notifyStore_->items()) {
            noteClosed(uid, x.note.id, 2);
            noteForget(uid, x.note.id);
        }
        notifyStore_->clearAll();
        if (notifyBanners_) notifyBanners_->closeAll();
        break;
    case K::Dnd: notifyStore_->setDnd(!notifyStore_->settings().dnd); break;
    case K::Close: break;
    }
    notifyCenterCards();
    notifyState();
}

// From skiaBarSync: the flag, the screen and the theme.
void Interface::notifySync(const ui::PopoutFrame &frame, bool on) {
    on = on && notifyBanners_ && notifyBusReady();
    if (on != notifyFlag_) {
        notifyFlag_ = on;
        broadcast(std::string("EVENT:SHELL_FLAG skia_notify ") + (on ? "1" : "0"));
        notifySyncing_ = true;
        if (on) notifyState();
        else {
            if (notifyCenter_) notifyCenter_->close();
            if (notifyBanners_) notifyBanners_->closeAll();
        }
        notifySyncing_ = false;
    }
    if (!notifyBanners_ || !notifyCenter_ || !notifyStore_) return;
    // The centre is a card in the popouts' frame; the banners keep to the top right under the bar,
    // over the popouts (a notice's height).
    ui::NotifyConfig c;
    c.frame() = frame;
    c.dnd = notifyStore_->settings().dnd;
    notifyCenter_->update(c);
    notifyCenter_->setGlass(popoutGlass(frame.theme, notifyCenter_->box()));
    c.z = heights_.zFor(3.f);
    c.sideRight = c.sideLeft = -1.f;
    c.bar = {};
    notifyBanners_->update(c, notifyStore_->settings());
}

void Interface::notifyCommand(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string verb, val;
    in >> verb >> val;
    if (!notifyStore_) return;
    auto toggleAt = [&](const std::string &key) {
        if (notifyCenter_ && notifyFlag_) notifyCenter_->toggle(notifyLaunch(skiaBar_, !key.empty() ? key : !notifyKey_.empty() ? notifyKey_ : overflowKey()));
    };
    if (verb == "toggle") {
        if (!(notifyCenter_ && notifyCenter_->isOpen()) && barPluginOpen("notifications", "", !val.empty() ? val : !notifyKey_.empty() ? notifyKey_ : overflowKey(), false)) return;
        toggleAt(val);
        if (notifyCenter_ && notifyCenter_->isOpen()) notifyStore_->markAllRead(), notifyState();  // reading clears the badge
    } else if (verb == "dnd") notifyStore_->setDnd(val == "1");
    else if (verb == "banners") notifyStore_->setBanners(val == "1");
    else if (verb == "urgent") notifyStore_->setKeepUrgent(val == "1");
    else if (verb == "timeout") notifyStore_->setBannerTimeout(std::atoi(val.c_str()));
    else if (verb == "max") notifyStore_->setMaxBanners(std::atoi(val.c_str()));
    else if (verb == "markall") notifyStore_->markAllRead();
    else if (verb == "clearall") notifyAct({ui::NotifyAction::ClearAll, 0, {}});
    notifyCenterCards();
    notifyState();
    skiaBarSync();
}

std::string Interface::notifyMsg(std::string_view arg) {
    if (!notifyStore_) return "no notifications (the Skia bar is off)";
    std::istringstream in{std::string(arg)};
    std::string verb;
    in >> verb;
    if (verb == "toggle") {
        notifyCommand(arg);
        return notifyCenter_ && notifyCenter_->isOpen() ? "center open" : "center closed";
    }
    if (verb == "test") {  // a banner without D-Bus
        svc::Note n;
        n.id = notifyStore_->lastId() + 1;
        n.appName = "Test";
        n.summary = "A test notification";
        n.body = "Sent by <b>msg plugin notify test</b>.";
        n.actions = {{"default", "Open"}, {"ok", "Okay"}};
        noteRemember(notifyStoreUid_, n.id);
        const svc::Arrival a = notifyStore_->add(n, "", nowMs());
        if (a.banner && notifyBanners_) {
            svc::NoteItem it;
            it.note = n;
            it.timestamp = nowMs();
            notifyBanners_->show(ui::makeCard(it, ""), false, -1, false, notifyStore_->settings());
        }
        notifyCenterCards();
        notifyState();
        return "test notification " + std::to_string(n.id);
    }
    const auto &s = notifyStore_->settings();
    return "notifications: " + std::to_string(notifyStore_->items().size()) + " in the list, " + std::to_string(notifyStore_->unreadCount()) +
           " unread; bus name " + (notifyBusReady() ? "ours" : "not ours") + "; uid " + std::to_string(notifyStoreUid_) + "; dnd " + (s.dnd ? "on" : "off") +
           ", banners " + (s.banners ? "on" : "off") + ", flag " + (notifyFlag_ ? "1" : "0");
}

// A plugin's notification (ext/): into the list and a banner as a bus one would be, under an id
// the daemon will never hand out. 0 when there's no notification centre.
uint32_t Interface::notifyLocal(const std::string &app, const std::string &title, const std::string &body, const std::string &icon,
                                std::vector<svc::NoteAction> actions) {
    if (!notifyStore_) return 0;
    svc::DaemonEvent e;
    e.kind = svc::DaemonEvent::Notify;
    svc::Note &n = e.note;
    n.id = notifyDaemon_ ? notifyDaemon_->reserveId() : notifyStore_->lastId() + 1;
    n.appName = app;
    n.summary = title;
    n.body = body;
    n.appIcon = icon;
    if (!actions.empty()) n.expire = 0;  // (it waits for an answer)
    n.actions = std::move(actions);
    noteRemember(notifyStoreUid_, n.id);
    notifyArrive(notifyStoreUid_, e);
    return n.id;
}

void Interface::notifyLocalWithdraw(uint32_t id) {
    if (!notifyStore_ || !id) return;
    svc::DaemonEvent e;
    e.kind = svc::DaemonEvent::Close;
    e.id = id;
    notifyArrive(notifyStoreUid_, e);
}

bool Interface::notifyPointer(double x, double y) {
    if (notifyCenter_) notifyCenter_->pointer(x, y);
    if (notifyBanners_) notifyBanners_->pointer(x, y);
    return false;
}

bool Interface::notifyButton(uint32_t button, bool pressed) {
    if (notifyBanners_ && notifyBanners_->button(button, pressed)) return true;
    const bool wasOpen = notifyCenter_ && notifyCenter_->isOpen();
    if (pressed) notifyWasOpen_ = wasOpen;
    if (wasOpen && !notifyCenter_->button(button, pressed)) {
        if (!notifyCenter_->isOpen()) skiaBarSync();  // the bell's well goes
        return false;
    }
    if (wasOpen) return true;
    return notifyCenter_ && notifyCenter_->button(button, pressed);
}

bool Interface::notifyAxis(double dy, int32_t v120y, uint32_t source) { return notifyCenter_ && notifyCenter_->axis(dy, v120y, source); }
bool Interface::notifyKey(uint32_t sym) {
    if (!notifyCenter_ || !notifyCenter_->key(sym)) return false;
    skiaBarSync();
    return true;
}

bool Interface::notifyTimerFired(ms_handle t) {
    if (t && t == notifyTimer_) {
        // The ini changed (Settings, by the shell's Qt side): read it again.
        struct stat st{};
        const int64_t m = ::stat(iniPath(accountPaths(notifyStoreUid_)).c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : 0;
        if (m != notifyIniMtime_) {
            notifyIniMtime_ = m;
            if (notifyStore_ && notifyStore_->reloadSettings()) skiaBarSync(), notifyState();
        }
        return true;
    }
    if (notifyBanners_ && notifyBanners_->timer(t)) return true;
    return notifyCenter_ && notifyCenter_->timer(t);
}

bool Interface::notifySettled(ms_handle node) { return notifyCenter_ && notifyCenter_->settled(node); }

bool Interface::notifyPaint(ms_handle node, const ms_canvas_target &t) {
    if (notifyCenter_ && node == notifyCenter_->canvas()) return notifyCenter_->paint(t), true;
    if (notifyBanners_ && notifyBanners_->owns(node)) return notifyBanners_->paint(node, t), true;
    return false;
}

}  // namespace stillwater::iface

#else  // no Skia or sd-bus: no notification daemon here, the shell's own runs

namespace stillwater::iface {
void Interface::notifyStart() {}
svc::NotifyStore *Interface::notifyStoreFor(uint32_t) { return nullptr; }
void Interface::noteRemember(uint32_t, uint32_t) {}
void Interface::noteForget(uint32_t, uint32_t) {}
void Interface::noteClosed(uint32_t, uint32_t, uint32_t) {}
void Interface::noteAction(uint32_t, uint32_t, const std::string &) {}
bool Interface::notifyBusReady() const { return false; }
void Interface::notifyBell(bool &, bool &) const {}
void Interface::notifyArrive(uint32_t, svc::DaemonEvent &) {}
void Interface::notifySwitchAccount() {}
void Interface::notifyStop() {}
void Interface::notifyDrain() {}
void Interface::notifySync(const ui::PopoutFrame &, bool) {}
void Interface::notifyCommand(std::string_view) {}
std::string Interface::notifyMsg(std::string_view) { return "no Skia or sd-bus in this build"; }
uint32_t Interface::notifyLocal(const std::string &, const std::string &, const std::string &, const std::string &, std::vector<svc::NoteAction>) { return 0; }
void Interface::notifyLocalWithdraw(uint32_t) {}
bool Interface::notifyPointer(double, double) { return false; }
bool Interface::notifyButton(uint32_t, bool) { return false; }
bool Interface::notifyAxis(double, int32_t, uint32_t) { return false; }
bool Interface::notifyKey(uint32_t) { return false; }
bool Interface::notifyTimerFired(ms_handle) { return false; }
bool Interface::notifySettled(ms_handle) { return false; }
bool Interface::notifyPaint(ms_handle, const ms_canvas_target &) { return false; }
}  // namespace stillwater::iface

#endif
