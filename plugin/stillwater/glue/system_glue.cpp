// The system's state and its panels' actions for plugins that draw the system's popouts themselves
// (sdk/wit/system.wit; ext/ext_system.cpp says who may). What is read is what the built-in control,
// calendar and media popouts show; what is done goes the way theirs does. Ids are opaque to the plugin: a
// device's address, an access point or a player's bus name stays here.
#include "interface.hpp"
#include "shell_ui/launcher/command_palette.hpp"
#include "shell_ui/bar/dock_menu.hpp"
#include "shell_ui/prompts/notify_ui.hpp"
#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/popouts/media_popout.hpp"
#include "shell_ui/launcher/start_panel.hpp"
#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/bar/topbar.hpp"
#include "shell_ui/bar/tray_menu.hpp"
#include "services/settingsd_client.hpp"
#include "util/time_format.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <random>
#include <set>

namespace stillwater::iface {

namespace {

using Fields = std::vector<std::pair<std::string, std::string>>;

std::string yes(bool b) { return b ? "true" : "false"; }
std::string num(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3f", v);
    return b;
}
// "2026-12-21" here.
std::string dayOf(int64_t ms) {
    const std::time_t t = std::time_t(ms / 1000);
    std::tm tm{};
    localtime_r(&t, &tm);
    char b[16];
    std::strftime(b, sizeof b, "%Y-%m-%d", &tm);
    return b;
}
// ui::loadArt takes URLs: a '%' in a name isn't an escape.
std::string fileUrl(const std::string &path) {
    std::string u = "file://";
    for (char c : path) u += c == '%' ? std::string("%25") : std::string(1, c);
    return u;
}
// At most `n` bytes, on a character's edge.
std::string cut(std::string s, size_t n = 256) {
    if (s.size() <= n) return s;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xc0) == 0x80) --n;
    s.resize(n);
    return s;
}

}  // namespace

// This session's name for `real`, the same for as long as this version of the interface layer runs.
std::string Interface::sysId(const std::string &real) const {
    static const uint64_t salt = [] {
        std::random_device rd;
        return uint64_t(rd()) << 32 | rd();
    }();
    uint64_t h = 1469598103934665603ull ^ salt;
    for (unsigned char c : real) h = (h ^ c) * 1099511628211ull;
    h ^= h >> 29, h *= 0xBF58476D1CE4E5B9ull, h ^= h >> 32;
    char b[24];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(h));
    return b;
}

std::vector<ext::SystemItem> Interface::extSystemRead(const std::string &part) {
    std::vector<ext::SystemItem> out;
    auto add = [&](const std::string &id, Fields f) {
        if (out.size() < (part == "apps" ? 2000 : 256)) out.push_back({id, std::move(f)});
    };
    const svc::Audio &au = uiStatus_.audio;
    const svc::Network &net = uiStatus_.network;
    if (part == "sound" && au.present) {
        add("output", {{"name", cut(au.outName)}, {"kind", au.outKind}, {"volume", std::to_string(au.outVolume)}, {"muted", yes(au.outMuted)}, {"bluetooth", yes(au.outBluetooth)}});
        if (au.hasInput) add("input", {{"name", cut(au.inName)}, {"volume", std::to_string(au.inVolume)}, {"muted", yes(au.inMuted)}});
    } else if (part == "outputs" || part == "inputs") {
        for (const svc::AudioDevice &d : part == "outputs" ? au.sinks : au.sources)
            add(sysId(d.name), {{"name", cut(d.description)}, {"kind", d.kind}, {"volume", std::to_string(d.volume)}, {"muted", yes(d.muted)}, {"default", yes(d.isDefault)}, {"bluetooth", yes(d.bluetooth)}});
    } else if (part == "streams") {
        for (const svc::AudioStream &s : au.streams)
            add(sysId("stream " + std::to_string(s.index)), {{"app", cut(s.app)}, {"title", cut(s.title)}, {"volume", std::to_string(s.volume)}, {"muted", yes(s.muted)}, {"silent", yes(s.corked)}});
    } else if (part == "network" && net.present) {
        static const char *const reach[] = {"unknown", "none", "sign-in", "limited", "full"};
        const std::string internet = reach[std::clamp(net.internet, 0, 4)];
        add("wifi", {{"on", yes(net.wifiEnabled)}, {"connected", yes(net.wifiConnected)}, {"connecting", yes(net.connecting)}, {"name", cut(net.connecting && !net.connectingSsid.empty() ? net.connectingSsid : net.ssid)},
                     {"strength", std::to_string(net.strength)}, {"failed", cut(net.failedSsid)}, {"reason", cut(net.failedReason)}, {"internet", internet}});
        if (net.wired) add("wired", {{"name", cut(net.wiredName)}, {"primary", yes(net.wiredPrimary)}, {"tethered", yes(net.usbTethered)}, {"internet", internet}});
    } else if (part == "networks") {
        for (const svc::WifiNetwork &n : net.networks)
            if (!n.ssid.empty())
                add(sysId("wifi " + n.ssid), {{"name", cut(n.ssid)}, {"strength", std::to_string(n.strength)}, {"secure", yes(n.secure)}, {"known", yes(n.known)}, {"active", yes(n.active)}});
    } else if (part == "bluetooth" && uiStatus_.bluetooth.available) {
        add("adapter", {{"on", yes(uiStatus_.bluetooth.powered)}, {"connected", std::to_string(uiStatus_.bluetooth.connected)}});
    } else if (part == "devices") {
        for (const svc::BtDevice &d : uiStatus_.bluetooth.devices) {
            if (!d.paired) continue;
            Fields f = {{"name", cut(d.name.empty() ? "Unnamed device" : d.name)}, {"icon", d.icon}, {"connected", yes(d.connected)}, {"state", d.state}, {"error", cut(d.error)}};
            if (d.battery >= 0) f.push_back({"battery", std::to_string(d.battery)});
            add(sysId(d.path), std::move(f));
        }
    } else if (part == "battery") {
        const svc::Battery &b = uiStatus_.battery;
        Fields f = {{"present", yes(b.present)}, {"mode", b.profile}};
        if (b.present) {
            f.insert(f.end(), {{"percent", std::to_string(b.percent)}, {"charging", yes(b.charging)}, {"plugged", yes(b.plugged)}, {"full", yes(b.full)}, {"held", yes(b.limitHolding)}, {"watts", num(b.watts)}});
            if (b.toEmpty > 0) f.push_back({"to-empty", std::to_string(b.toEmpty)});
            if (b.toFull > 0) f.push_back({"to-full", std::to_string(b.toFull)});
        }
        add("battery", std::move(f));
    } else if (part == "brightness") {
        std::string name;
        if (const int p = controlBrightness(name); p >= 0) add("screen", {{"name", cut(name)}, {"percent", std::to_string(p)}});
        name.clear();
        if (const int p = controlKbdBacklight(name); p >= 0) add("keyboard", {{"name", cut(name)}, {"percent", std::to_string(p)}});
    } else if (part == "tailscale" && uiStatus_.tailscale.available) {
        const svc::Tailscale &t = uiStatus_.tailscale;
        add("tailscale", {{"on", yes(t.state == "Running")}, {"state", t.state}, {"tailnet", cut(t.tailnet)}, {"online", std::to_string(t.peersOnline)}});
    } else if (part == "timers" && timers_) {
        // The settings timers running (myshell-settingsd's; ipc/timers.cpp): started from the command palette.
        for (const settingsd::TimerRun &r : timers_->timers().timers)
            add(sysId("timer " + r.id), {{"name", cut(r.name)}, {"icon", r.icon}, {"value", cut(r.valueLabel)}, {"restore", cut(r.restoreLabel)},
                                         {"start", std::to_string(r.startMs / 1000)}, {"end", std::to_string(r.endMs / 1000)}, {"repeats", yes(!r.scheduleId.empty())}});
    } else if (part == "players") {
        for (const svc::Player &p : uiStatus_.media.players)
            add(sysId(p.bus), {{"title", cut(p.title)}, {"artist", cut(p.artist)}, {"album", cut(p.album)}, {"app", cut(p.identity.empty() ? p.name : p.identity)},
                               {"playing", yes(p.playing())}, {"active", yes(p.bus == uiStatus_.media.active)},
                               {"can-toggle", yes(p.playing() ? p.canPause : p.canPlay)}, {"can-next", yes(p.canNext)}, {"can-previous", yes(p.canPrevious)},
                               {"can-seek", yes(p.canSeek && p.lengthUs > 0)}, {"length", num(double(p.lengthUs) / 1e6)},
                               {"position", num(double(p.positionAt(svc::monoMs())) / 1e6)}, {"rate", num(p.rate)},
                               // Another cover, another word: ask for it again.
                               {"cover", p.artUrl.rfind("file://", 0) == 0 ? sysId("art " + p.artUrl) : std::string()}});
    } else if (part == "up-next") {
        for (const svc::Player &p : uiStatus_.media.players)
            for (const auto &n : p.upNext) add(sysId(p.bus + " " + n.id), {{"player", sysId(p.bus)}, {"title", cut(n.title)}, {"artist", cut(n.artist)}});
    } else if (part == "events") {
        for (const svc::CalEvent &e : uiStatus_.agenda.events)
            add(std::to_string(out.size()), {{"title", cut(e.summary)}, {"calendar", cut(e.calendar)}, {"color", e.color}, {"first-day", dayOf(e.startMs)}, {"last-day", dayOf(std::max(e.startMs, e.endMs - 1))},
                                               {"from", e.allDay ? std::string() : timefmt::formatTime(e.startMs)}, {"to", e.allDay ? std::string() : timefmt::formatTime(e.endMs)}, {"all-day", yes(e.allDay)}});
    } else if (part == "apps") {
        const auto cat = apps_ ? apps_->get() : nullptr;
        if (!cat) return out;
        std::set<const svc::AppEntry *> running;
        for (const std::string &id : cat->running)
            if (const svc::AppEntry *a = cat->findLoose(id)) running.insert(a);
        for (const svc::AppEntry &a : cat->apps) {
            const auto n = cat->counts.find(a.id);
            Fields f = {{"name", cut(a.name)}, {"generic", cut(a.genericName)}, {"comment", cut(a.comment)}, {"icon", "app:" + a.key()},
                        {"running", yes(running.count(&a))}, {"launches", std::to_string(n == cat->counts.end() ? 0 : n->second)}};
            if (const auto s = std::find(cat->shown.begin(), cat->shown.end(), a.id); s != cat->shown.end()) {
                const size_t i = size_t(s - cat->shown.begin());
                const auto k = i < cat->shownKind.size() ? cat->shownKind[i] : svc::AppCatalog::Slot::Auto;
                f.push_back({"slot", std::to_string(i)});
                f.push_back({"slot-kind", k == svc::AppCatalog::Slot::Pinned ? "pinned" : k == svc::AppCatalog::Slot::New ? "new" : "auto"});
            }
            add(sysId("app " + a.id), std::move(f));
        }
    } else if (part == "menu") {
        BarMenuAbout about;
        const auto items = barMenuItems(about);
        if (items.empty()) return out;
        add("about", {{"name", cut(about.name)}, {"subtitle", cut(about.subtitle)}, {"icon", about.icon.empty() ? std::string() : "app:" + about.icon}, {"not-responding", yes(about.hung)}});
        for (const BarMenuItem &i : items)
            add(i.id, {{"kind", i.kind}, {"label", cut(i.label)}, {"glyph", i.glyph}, {"enabled", yes(i.enabled)}, {"on", yes(i.on)}, {"submenu", yes(i.submenu)},
                       {"parent", i.parent}, {"shortcut", cut(i.shortcut)}, {"confirm", yes(i.confirm)}});
    } else if (part == "app-menu") {
        out = stripSystemRead();
    } else if (part == "notifications" && notifyStore_) {
        add("settings", {{"do-not-disturb", yes(notifyStore_->settings().dnd)}});
        const auto cat = apps_ ? apps_->get() : nullptr;
        for (const svc::NoteItem &it : notifyStore_->items()) {
            const svc::Note &n = it.note;
            const svc::AppEntry *a = nullptr;
            if (cat) a = cat->findLoose(!n.desktopEntry.empty() ? n.desktopEntry : n.appName);
            Fields f = {{"app", cut(a ? a->name : n.appName)}, {"title", cut(n.summary)}, {"body", cut(svc::NotifyStore::plainBody(n.body), 1024)}, {"time", svc::NotifyStore::timeOf(it.timestamp)},
                        {"day", dayOf(it.timestamp)}, {"unread", yes(it.unread)}, {"urgency", n.urgency == 2 ? "critical" : n.urgency == 0 ? "low" : "normal"},
                        {"icon", a ? "app:" + a->key() : std::string()}, {"image", it.imageFile.empty() ? std::string() : sysId("image " + it.imageFile + std::to_string(it.timestamp))}};
            int k = 0;
            for (const svc::NoteAction &x : n.actions) {
                if (x.key == "default") f.push_back({"opens", "true"});
                else if (k < 8) f.push_back({"action-" + std::to_string(k++), cut(x.text)});
            }
            add(sysId("note " + std::to_string(n.id)), std::move(f));
        }
    }
    return out;
}

std::string Interface::extSystemCover(const std::string &player) const {
    if (player.rfind("note:", 0) == 0) {
        if (notifyStore_)
            for (const svc::NoteItem &it : notifyStore_->items())
                if (sysId("note " + std::to_string(it.note.id)) == player.substr(5) && !it.imageFile.empty()) return fileUrl(it.imageFile);
        return {};
    }
    for (const svc::Player &p : uiStatus_.media.players)
        if (sysId(p.bus) == player) return p.artUrl.rfind("file://", 0) == 0 ? p.artUrl : std::string();
    return {};
}

// What ext_system.cpp let through. A target that names nothing now does nothing.
void Interface::extSystemAct(const std::string &action, const std::string &target, double value) {
    const bool on = value != 0;
    const int pct = int(std::lround(std::clamp(value, 0.0, 100.0)));
    using K = svc::Command;
    auto send = [&](K::Kind k, std::string t = {}, double v = 0, bool o = false, std::string text = {}) {
        if (!uiService_) return;
        svc::Command c;
        c.kind = k, c.target = std::move(t), c.value = v, c.on = o, c.text = std::move(text);
        uiService_->send(c);
    };
    auto device = [&](const std::vector<svc::AudioDevice> &all, K::Kind k) {
        for (const auto &d : all)
            if (sysId(d.name) == target) return send(k, d.name);
    };
    auto stream = [&](K::Kind k) {
        for (const auto &s : uiStatus_.audio.streams)
            if (sysId("stream " + std::to_string(s.index)) == target) return send(k, std::to_string(s.index), pct, on);
    };
    auto bluetooth = [&](K::Kind k) {
        for (const auto &d : uiStatus_.bluetooth.devices)
            if (d.paired && sysId(d.path) == target) return send(k, d.path);  // pairing is Settings' only
    };
    auto settings = [&](const std::string &page) {
        if (ext_) ext_->closePopout();
        openSettingsApp(page);
    };
    if (action == "volume") send(K::OutVolume, {}, pct);
    else if (action == "mute") send(K::OutMute, {}, 0, on);
    else if (action == "mic-volume") send(K::InVolume, {}, pct);
    else if (action == "mic-mute") send(K::InMute, {}, 0, on);
    else if (action == "output") device(uiStatus_.audio.sinks, K::DefaultSink);
    else if (action == "input") device(uiStatus_.audio.sources, K::DefaultSource);
    else if (action == "stream-volume") stream(K::StreamVolume);
    else if (action == "stream-mute") stream(K::StreamMute);
    else if (action == "wifi") send(K::WifiEnable, {}, 0, on);
    else if (action == "wifi-disconnect") send(K::WifiDisconnect);
    else if (action == "wifi-connect") {
        for (const auto &n : uiStatus_.network.networks) {
            if (n.ssid.empty() || sysId("wifi " + n.ssid) != target || n.active) continue;
            if (n.secure && !n.known) settings("wifi");  // its password is Settings' to ask, never a plugin's
            else send(K::WifiConnect, n.ssid);
            break;
        }
    } else if (action == "bluetooth") send(K::BtPower, {}, 0, on);
    else if (action == "device-connect") bluetooth(K::BtConnect);
    else if (action == "device-disconnect") bluetooth(K::BtDisconnect);
    else if (action == "power-mode") {
        if (target == "power-saver" || target == "balanced" || target == "performance") send(K::PowerProfile, {}, 0, false, target);
    } else if (action == "brightness") setControlBrightness(pct);
    else if (action == "keyboard-light") setControlKbdBacklight(pct);
    else if (action == "tailscale") send(K::TailscaleUp, {}, 0, on);
    else if (action == "settings") {
        static const std::set<std::string> pages = {"sound", "wifi", "bluetooth", "battery", "display", "time", "calendars"};
        if (pages.count(target)) settings(target);
    } else if (action == "timer-cancel") {
        if (timers_)
            for (const settingsd::TimerRun &r : timers_->timers().timers)
                if (sysId("timer " + r.id) == target) return void(timers_->timersDo("cancel " + r.id, "Timer"));
    } else if (action == "power-menu") {
        if (ext_) ext_->closePopout();
        runQuickAction("power", false, "");
    } else if (action == "launch" || action == "menu-for") {
        const auto cat = apps_ ? apps_->get() : nullptr;
        if (!cat) return;
        const auto a = std::find_if(cat->apps.begin(), cat->apps.end(), [&](const auto &x) { return sysId("app " + x.id) == target; });
        if (a == cat->apps.end()) return;
        if (action == "menu-for") {
            barMenuTarget("app", a->id);
            if (ext_) ext_->systemChanged({"menu"});
            skiaBarSync();
            return;
        }
        const ui::ShellAction go{"launch", a->id, on ? "new" : ""};
        if (ext_) ext_->closePopout();
        shellAct(go);
    } else if (action == "menu") {
        barMenuPick(target);
    } else if (action.rfind("app-menu", 0) == 0) {
        stripSystemAct(action, target);
    } else if (action == "menu-open") {
        barMenuOpened(target);
    } else if (action == "do-not-disturb") {
        notifyCommand(on ? "dnd 1" : "dnd 0");
    } else if (action == "notes-clear") {
        notifyAct({ui::NotifyAction::ClearAll, 0, {}});
    } else if (action.rfind("note-", 0) == 0) {
        if (!notifyStore_) return;
        for (const svc::NoteItem &it : notifyStore_->items()) {
            const uint32_t id = it.note.id;
            if (sysId("note " + std::to_string(id)) != target) continue;
            using N = ui::NotifyAction;
            if (action == "note-dismiss") return notifyAct({N::Remove, id, {}});
            if (action == "note-open") {
                const bool opens = std::any_of(it.note.actions.begin(), it.note.actions.end(), [](const auto &x) { return x.key == "default"; });
                notifyAct({N::Activate, id, {}});
                if (opens && ext_) ext_->closePopout();
                return;
            }
            int k = 0;
            for (const svc::NoteAction &x : it.note.actions) {
                if (x.key == "default" || k++ != int(value)) continue;
                const std::string key = x.key;  // the note goes with it
                return notifyAct({N::Invoke, id, key});
            }
            return;
        }
    } else if (action == "play-item") {
        for (const auto &p : uiStatus_.media.players)
            for (const auto &n : p.upNext)
                if (sysId(p.bus + " " + n.id) == target) return send(K::MediaGoTo, p.bus, 0, false, n.id);
    } else {
        const auto &all = uiStatus_.media.players;
        const auto p = std::find_if(all.begin(), all.end(), [&](const auto &q) { return sysId(q.bus) == target; });
        if (p == all.end()) return;
        if (action == "play-pause") send(K::MediaPlayPause, p->bus);
        else if (action == "next") send(K::MediaNext, p->bus);
        else if (action == "previous") send(K::MediaPrevious, p->bus);
        else if (action == "seek") send(K::MediaSeek, p->bus, std::max(0.0, value));
        else if (action == "show-player" && showPlayer(p->pid, p->title) && ext_) ext_->closePopout();
    }
    // What the services don't tell of by themselves.
    if (ext_ && (action == "brightness" || action == "keyboard-light")) ext_->systemChanged({"brightness"});
}

// The parts whose reading changed since `was`: the plugins that show them are told.
void Interface::extSystemDiff(const svc::Status &was) {
    if (!ext_) return;
    const svc::Status &now = uiStatus_;
    std::vector<std::string> parts;
    if (!(was.audio == now.audio)) parts.insert(parts.end(), {"sound", "outputs", "inputs", "streams"});
    if (!(was.network == now.network)) parts.insert(parts.end(), {"network", "networks"});
    if (!(was.bluetooth == now.bluetooth)) parts.insert(parts.end(), {"bluetooth", "devices"});
    if (!(was.battery == now.battery)) parts.push_back("battery");
    if (!(was.tailscale == now.tailscale)) parts.push_back("tailscale");
    if (!(was.media == now.media)) parts.insert(parts.end(), {"players", "up-next"});
    if (!(was.agenda == now.agenda)) parts.push_back("events");
    ext_->systemChanged(parts);
}

// The bar's button `key` opens the popout the plugin's bar draws in the built-in one's place. False: it draws
// none (or may not now), and the built-in one opens.
bool Interface::barPluginPopout(const std::string &key, bool pressed) {
    std::string kind = key, tab;
    if (key == "square") kind = "control", tab = "overview";
    else if (key.rfind("status:", 0) == 0) kind = "control", tab = key.substr(7);
    else if (key == "clock") kind = "calendar";
    else if (key == "start") kind = "launcher";
    static const std::set<std::string> tabs = {"", "overview", "audio", "wifi", "bluetooth", "battery", "tailscale"};
    // By its key, on a bar with no control button: out of the first status icon there is.
    std::string from = key;
    if (ms_rect r{}; key == "square" && skiaBar_ && !skiaBar_->targetRect(key, r))
        for (const char *k : {"status:audio", "status:wifi", "status:battery", "status:bluetooth"})
            if (skiaBar_->targetRect(k, r)) {
                from = k;
                break;
            }
    return tabs.count(tab) && barPluginOpen(kind, tab, from, pressed);
}

}  // namespace stillwater::iface
