#include "services/shell_bus.hpp"

#include <systemd/sd-bus.h>

#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace stillwater::svc {

namespace {

constexpr const char *kShellName = "org.myshell.Shell", *kShellPath = "/org/myshell/Shell", *kShellIface = "org.myshell.Shell1";
constexpr const char *kPalName = "org.myshell.CommandPalette", *kPalPath = "/org/myshell/CommandPalette", *kPalIface = "org.myshell.CommandPalette";
constexpr const char *kMenuName = "com.canonical.AppMenu.Registrar", *kMenuPath = "/com/canonical/AppMenu/Registrar",
                     *kMenuIface = "com.canonical.AppMenu.Registrar";
constexpr const char *kPrivName = "org.myshell.PrivacyMonitor", *kPrivPath = "/org/myshell/PrivacyMonitor", *kPrivIface = "org.myshell.PrivacyMonitor1";

using Clock = std::chrono::steady_clock;

}  // namespace

// The bus thread's state, the vtables' userdata.
struct ShellBusState {
    ShellBus *d = nullptr;
    sd_bus *bus = nullptr;
    std::vector<sd_bus_slot *> slots;
    uint64_t nextCall = 1;
    std::map<uint64_t, sd_bus_message *> calls;  // awaiting the compositor's answer
    int nextProvider = 1;
    std::map<std::string, std::string> providerOwner;  // provider id -> its unique bus name
    std::map<uint32_t, std::pair<std::string, std::string>> menus;  // X11 window id -> (service, path)
    std::set<std::string> owned;
    // The privacy monitor's own sources, while the name is ours.
    PwGraph pw;
    pid_t pwPid = -1;
    int pwFd = -1;
    Clock::time_point pwRestart{}, pwRecompute{}, v4l2Scan{};
    bool pwDirty = false, v4l2Dirty = false;
    int inotify = -1;
    std::map<int, std::string> videoWatches;
    std::map<std::string, int64_t> v4l2Since;
    std::vector<PrivacyUse> pwUses, v4l2Uses;
    bool privacyOn = false;

    void queue(ShellBusEvent e) { d->push(std::move(e)); }
    std::vector<PrivacyEntry> users() {
        std::lock_guard lock(d->mu_);
        return d->users_;
    }
    std::string historyPath() {
        std::lock_guard lock(d->mu_);
        return d->historyPath_;
    }
    uint64_t hold(sd_bus_message *m) {
        const uint64_t id = nextCall++;
        calls[id] = sd_bus_message_ref(m);
        return id;
    }
    sd_bus_message *release(uint64_t id) {
        auto it = calls.find(id);
        if (it == calls.end()) return nullptr;
        sd_bus_message *m = it->second;
        calls.erase(it);
        return m;
    }
};

namespace {

ShellBusState *st(void *u) { return static_cast<ShellBusState *>(u); }

// ---- org.myshell.Shell1 ----

int shellOpenSettings(sd_bus_message *m, void *u, sd_bus_error *) {
    const char *page = nullptr;
    if (sd_bus_message_read(m, "s", &page) < 0) return -EINVAL;
    ShellBusEvent e;
    e.kind = ShellBusEvent::OpenSettings;
    e.a = page ? page : "";
    st(u)->queue(std::move(e));
    return sd_bus_reply_method_return(m, "");
}

int shellOpenSettingsSection(sd_bus_message *m, void *u, sd_bus_error *) {
    const char *page = nullptr, *section = nullptr;
    if (sd_bus_message_read(m, "ss", &page, &section) < 0) return -EINVAL;
    ShellBusEvent e;
    e.kind = ShellBusEvent::OpenSettings;
    e.a = page ? page : "";
    e.b = section ? section : "";
    st(u)->queue(std::move(e));
    return sd_bus_reply_method_return(m, "");
}

int shellRequestSession(sd_bus_message *m, void *u, sd_bus_error *) {
    const char *action = nullptr;
    if (sd_bus_message_read(m, "s", &action) < 0) return -EINVAL;
    const std::string a = action ? action : "";
    if (a == "logout" || a == "restart" || a == "shutdown") {
        ShellBusEvent e;
        e.kind = ShellBusEvent::RequestSession;
        e.a = a;
        st(u)->queue(std::move(e));
    }
    return sd_bus_reply_method_return(m, "");
}

int shellPidCall(sd_bus_message *m, void *u, ShellBusEvent::Kind kind) {
    int32_t pid = 0;
    const char *hint = nullptr;
    if (sd_bus_message_read(m, "is", &pid, &hint) < 0) return -EINVAL;
    ShellBusEvent e;
    e.kind = kind;
    e.pid = pid;
    e.a = hint ? hint : "";
    e.call = st(u)->hold(m);
    st(u)->queue(std::move(e));
    return 1;  // answered later (ShellBus::reply / replyApp)
}

int shellFocus(sd_bus_message *m, void *u, sd_bus_error *) { return shellPidCall(m, u, ShellBusEvent::FocusWindowForPid); }
int shellAppForPid(sd_bus_message *m, void *u, sd_bus_error *) { return shellPidCall(m, u, ShellBusEvent::AppForPid); }

int shellGpuReport(sd_bus_message *m, void *u, sd_bus_error *) {
    ShellBusEvent e;
    e.kind = ShellBusEvent::GpuReport;
    e.call = st(u)->hold(m);
    st(u)->queue(std::move(e));
    return 1;
}

const sd_bus_vtable kShellVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD_WITH_NAMES("OpenSettings", "s", SD_BUS_PARAM(page), "", , shellOpenSettings, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("OpenSettingsSection", "ss", SD_BUS_PARAM(page) SD_BUS_PARAM(section), "", , shellOpenSettingsSection,
                             SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("RequestSession", "s", SD_BUS_PARAM(action), "", , shellRequestSession, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("FocusWindowForPid", "is", SD_BUS_PARAM(pid) SD_BUS_PARAM(hint), "s", SD_BUS_PARAM(reason), shellFocus,
                             SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("AppForPid", "is", SD_BUS_PARAM(pid) SD_BUS_PARAM(hint), "a{sv}", SD_BUS_PARAM(app), shellAppForPid,
                             SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("GpuReport", "", , "s", SD_BUS_PARAM(report), shellGpuReport, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END};

// ---- org.myshell.CommandPalette ----

// An a(sssssb) of palette items.
int readItems(sd_bus_message *m, std::vector<PaletteDbusItem> &out) {
    int r = sd_bus_message_enter_container(m, 'a', "(sssssb)");
    if (r < 0) return r;
    for (;;) {
        const char *id = nullptr, *text = nullptr, *desc = nullptr, *icon = nullptr, *action = nullptr;
        int compact = 0;
        r = sd_bus_message_read(m, "(sssssb)", &id, &text, &desc, &icon, &action, &compact);
        if (r <= 0) break;
        out.push_back({id ? id : "", text ? text : "", desc ? desc : "", icon ? icon : "", action ? action : "", compact != 0});
    }
    sd_bus_message_exit_container(m);
    return r < 0 ? r : 0;
}

int palRegister(sd_bus_message *m, void *u, sd_bus_error *) {
    const char *name = nullptr;
    if (sd_bus_message_read(m, "s", &name) < 0) return -EINVAL;
    ShellBusState *s = st(u);
    const std::string id = "dbus." + std::to_string(s->nextProvider++);
    if (const char *sender = sd_bus_message_get_sender(m)) s->providerOwner[id] = sender;
    ShellBusEvent e;
    e.kind = ShellBusEvent::PaletteRegister;
    e.a = id;
    e.b = name ? name : "";
    s->queue(std::move(e));
    return sd_bus_reply_method_return(m, "s", id.c_str());
}

int palItemsCall(sd_bus_message *m, void *u, ShellBusEvent::Kind kind, bool twoIds) {
    const char *pid = nullptr, *item = nullptr;
    if (sd_bus_message_read(m, "s", &pid) < 0) return -EINVAL;
    if (twoIds && sd_bus_message_read(m, "s", &item) < 0) return -EINVAL;
    ShellBusEvent e;
    e.kind = kind;
    e.a = pid ? pid : "";
    e.b = item ? item : "";
    if (kind != ShellBusEvent::PaletteClear && readItems(m, e.items) < 0) return -EINVAL;
    st(u)->queue(std::move(e));
    return sd_bus_reply_method_return(m, "");
}

int palPush(sd_bus_message *m, void *u, sd_bus_error *) { return palItemsCall(m, u, ShellBusEvent::PaletteItems, false); }
int palClear(sd_bus_message *m, void *u, sd_bus_error *) { return palItemsCall(m, u, ShellBusEvent::PaletteClear, false); }
int palContext(sd_bus_message *m, void *u, sd_bus_error *) { return palItemsCall(m, u, ShellBusEvent::PaletteContext, true); }
int palChildren(sd_bus_message *m, void *u, sd_bus_error *) { return palItemsCall(m, u, ShellBusEvent::PaletteChildren, true); }

// The compositor's palette searches its own model (services/palette_model.cpp); this answers
// empty, as a palette with nothing pushed would.
int palDebugSearch(sd_bus_message *m, void *, sd_bus_error *) {
    const char *q = nullptr;
    if (sd_bus_message_read(m, "s", &q) < 0) return -EINVAL;
    sd_bus_message *reply = nullptr;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    sd_bus_message_open_container(reply, 'a', "(sssssb)");
    sd_bus_message_close_container(reply);
    r = sd_bus_send(nullptr, reply, nullptr);
    sd_bus_message_unref(reply);
    return r;
}

const sd_bus_vtable kPalVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD_WITH_NAMES("RegisterProvider", "s", SD_BUS_PARAM(name), "s", SD_BUS_PARAM(providerId), palRegister, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("PushItems", "sa(sssssb)", SD_BUS_PARAM(providerId) SD_BUS_PARAM(items), "", , palPush, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("ClearItems", "s", SD_BUS_PARAM(providerId), "", , palClear, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("PushContextItems", "ssa(sssssb)", SD_BUS_PARAM(providerId) SD_BUS_PARAM(itemId) SD_BUS_PARAM(items), "", ,
                             palContext, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("PushChildItems", "ssa(sssssb)", SD_BUS_PARAM(providerId) SD_BUS_PARAM(parentItemId) SD_BUS_PARAM(items), "", ,
                             palChildren, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("DebugSearch", "s", SD_BUS_PARAM(query), "a(sssssb)", SD_BUS_PARAM(items), palDebugSearch, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("PaletteOpened", "", 0),
    SD_BUS_SIGNAL_WITH_NAMES("ItemActivated", "sss", SD_BUS_PARAM(providerId) SD_BUS_PARAM(itemId) SD_BUS_PARAM(actionData), 0),
    SD_BUS_VTABLE_END};

// ---- com.canonical.AppMenu.Registrar ----
// Its presence is what makes Qt hand its QMenuBar to D-Bus; X11 windows' menus are kept by id.

int menuRegister(sd_bus_message *m, void *u, sd_bus_error *) {
    uint32_t xid = 0;
    const char *path = nullptr;
    if (sd_bus_message_read(m, "uo", &xid, &path) < 0) return -EINVAL;
    const char *sender = sd_bus_message_get_sender(m);
    ShellBusState *s = st(u);
    s->menus[xid] = {sender ? sender : "", path ? path : "/"};
    sd_bus_emit_signal(s->bus, kMenuPath, kMenuIface, "WindowRegistered", "uso", xid, sender ? sender : "", path ? path : "/");
    return sd_bus_reply_method_return(m, "");
}

int menuUnregister(sd_bus_message *m, void *u, sd_bus_error *) {
    uint32_t xid = 0;
    if (sd_bus_message_read(m, "u", &xid) < 0) return -EINVAL;
    ShellBusState *s = st(u);
    if (s->menus.erase(xid)) sd_bus_emit_signal(s->bus, kMenuPath, kMenuIface, "WindowUnregistered", "u", xid);
    return sd_bus_reply_method_return(m, "");
}

int menuGet(sd_bus_message *m, void *u, sd_bus_error *) {
    uint32_t xid = 0;
    if (sd_bus_message_read(m, "u", &xid) < 0) return -EINVAL;
    ShellBusState *s = st(u);
    const auto it = s->menus.find(xid);
    if (it == s->menus.end()) return sd_bus_reply_method_return(m, "so", "", "/");
    return sd_bus_reply_method_return(m, "so", it->second.first.c_str(), it->second.second.c_str());
}

const sd_bus_vtable kMenuVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD_WITH_NAMES("RegisterWindow", "uo", SD_BUS_PARAM(windowId) SD_BUS_PARAM(menuObjectPath), "", , menuRegister,
                             SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("UnregisterWindow", "u", SD_BUS_PARAM(windowId), "", , menuUnregister, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("GetMenuForWindow", "u", SD_BUS_PARAM(windowId), "so", SD_BUS_PARAM(service) SD_BUS_PARAM(menuObjectPath), menuGet,
                             SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL_WITH_NAMES("WindowRegistered", "uso", SD_BUS_PARAM(windowId) SD_BUS_PARAM(service) SD_BUS_PARAM(menuObjectPath), 0),
    SD_BUS_SIGNAL_WITH_NAMES("WindowUnregistered", "u", SD_BUS_PARAM(windowId), 0),
    SD_BUS_VTABLE_END};

// ---- org.myshell.PrivacyMonitor1 ----

void dictStr(sd_bus_message *r, const char *k, const std::string &v) { sd_bus_message_append(r, "{sv}", k, "s", v.c_str()); }
void dictU(sd_bus_message *r, const char *k, uint32_t v) { sd_bus_message_append(r, "{sv}", k, "u", v); }
void dictX(sd_bus_message *r, const char *k, int64_t v) { sd_bus_message_append(r, "{sv}", k, "x", v); }
void dictB(sd_bus_message *r, const char *k, bool v) { sd_bus_message_append(r, "{sv}", k, "b", int(v)); }

// One user entry as the spec's a{sv}.
void appendEntry(sd_bus_message *r, const PrivacyEntry &e, const char *event = nullptr, int64_t time = 0) {
    sd_bus_message_open_container(r, 'a', "{sv}");
    dictStr(r, "kind", e.kind);
    dictStr(r, "app_name", e.appName);
    dictStr(r, "app_id", e.appId);
    dictStr(r, "icon", e.icon);
    dictU(r, "pid", e.pid);
    dictStr(r, "executable", e.executable);
    dictStr(r, "sandbox", e.sandbox);
    dictStr(r, "source", e.source);
    dictStr(r, "device", e.device);
    dictU(r, "streams", e.streams);
    dictX(r, "since", e.since);
    sd_bus_message_open_container(r, 'e', "sv");
    sd_bus_message_append(r, "s", "window_ids");
    sd_bus_message_open_container(r, 'v', "au");
    sd_bus_message_append_array(r, 'u', e.windowIds.data(), e.windowIds.size() * sizeof(uint32_t));
    sd_bus_message_close_container(r);
    sd_bus_message_close_container(r);
    // No rules here (the shell's): the rule and effect keys say off.
    if (e.kind == "microphone") {
        if (e.hasMuted) dictB(r, "muted", e.muted);
        dictB(r, "silenced", false);
    }
    if (e.kind == "camera") dictB(r, "grayed", false), dictB(r, "can_gray", false);
    if (e.kind == "screen") dictU(r, "target_window", e.targetWindow), dictB(r, "grayed", false);
    dictB(r, "rule_mute", false);
    if (e.kind != "microphone") dictB(r, "rule_gray", false);
    if (event) dictStr(r, "event", event), dictX(r, "time", time);
    sd_bus_message_close_container(r);
}

bool kindOk(const std::string &k) { return k.empty() || k == "camera" || k == "microphone" || k == "screen"; }

// A caller in a Flatpak or Snap sandbox is refused (the spec's Access).
bool callerConfined(sd_bus_message *m) {
    sd_bus_creds *c = nullptr;
    pid_t pid = 0;
    if (sd_bus_query_sender_creds(m, SD_BUS_CREDS_PID, &c) < 0 || !c) return false;
    const bool got = sd_bus_creds_get_pid(c, &pid) >= 0;
    sd_bus_creds_unref(c);
    return got && !sandboxOf(int(pid)).empty();
}

int privGetUsers(sd_bus_message *m, void *u, sd_bus_error *err) {
    const char *k = nullptr;
    if (sd_bus_message_read(m, "s", &k) < 0) return -EINVAL;
    const std::string kind = k ? k : "";
    if (callerConfined(m)) return sd_bus_error_set(err, SD_BUS_ERROR_ACCESS_DENIED, "sandboxed callers can't ask");
    if (!kindOk(kind)) return sd_bus_error_set(err, SD_BUS_ERROR_INVALID_ARGS, "kind: camera | microphone | screen | \"\"");
    const std::vector<PrivacyEntry> users = st(u)->users();
    sd_bus_message *reply = nullptr;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    sd_bus_message_open_container(reply, 'a', "a{sv}");
    for (const PrivacyEntry &e : users)
        if (kind.empty() || e.kind == kind) appendEntry(reply, e);
    sd_bus_message_close_container(reply);
    r = sd_bus_send(nullptr, reply, nullptr);
    sd_bus_message_unref(reply);
    return r;
}

// The log's JSON objects back as a{sv}, typed as the spec says.
void appendLogged(sd_bus_message *r, const json::Value &o) {
    sd_bus_message_open_container(r, 'a', "{sv}");
    for (const auto &[k, v] : o.o) {
        const char *key = k.c_str();
        if (k == "pid" || k == "streams" || k == "target_window") dictU(r, key, uint32_t(v.n));
        else if (k == "since" || k == "time") dictX(r, key, int64_t(v.n));
        else if (k == "window_ids") {
            std::vector<uint32_t> ids;
            for (const json::Value &i : v.a) ids.push_back(uint32_t(i.n));
            sd_bus_message_open_container(r, 'e', "sv");
            sd_bus_message_append(r, "s", key);
            sd_bus_message_open_container(r, 'v', "au");
            sd_bus_message_append_array(r, 'u', ids.data(), ids.size() * sizeof(uint32_t));
            sd_bus_message_close_container(r);
            sd_bus_message_close_container(r);
        } else if (v.kind == json::Value::Bool) dictB(r, key, v.b);
        else if (v.kind == json::Value::String) dictStr(r, key, v.s);
        else if (v.kind == json::Value::Number) dictX(r, key, int64_t(v.n));
    }
    sd_bus_message_close_container(r);
}

int privGetHistory(sd_bus_message *m, void *u, sd_bus_error *err) {
    int64_t since = 0;
    uint32_t limit = 0;
    if (sd_bus_message_read(m, "xu", &since, &limit) < 0) return -EINVAL;
    if (callerConfined(m)) return sd_bus_error_set(err, SD_BUS_ERROR_ACCESS_DENIED, "sandboxed callers can't ask");
    const std::string path = st(u)->historyPath();
    std::vector<json::Value> events;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        json::Value o = json::parse(line);
        if (o.isObject() && int64_t(o.num("time")) >= since) events.push_back(std::move(o));
    }
    if (limit && events.size() > limit) events.erase(events.begin(), events.end() - limit);
    sd_bus_message *reply = nullptr;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    sd_bus_message_open_container(reply, 'a', "a{sv}");
    for (const json::Value &o : events) appendLogged(reply, o);
    sd_bus_message_close_container(reply);
    r = sd_bus_send(nullptr, reply, nullptr);
    sd_bus_message_unref(reply);
    return r;
}

int privInUse(sd_bus *, const char *, const char *, const char *property, sd_bus_message *reply, void *u, sd_bus_error *) {
    const std::string want = std::strcmp(property, "CameraInUse") == 0 ? "camera" : std::strcmp(property, "MicrophoneInUse") == 0 ? "microphone" : "screen";
    bool on = false;
    for (const PrivacyEntry &e : st(u)->users()) on |= e.kind == want;
    return sd_bus_message_append(reply, "b", int(on));
}

const sd_bus_vtable kPrivVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("CameraInUse", "b", privInUse, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("MicrophoneInUse", "b", privInUse, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("ScreenInUse", "b", privInUse, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_METHOD_WITH_NAMES("GetUsers", "s", SD_BUS_PARAM(kind), "aa{sv}", SD_BUS_PARAM(users), privGetUsers, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_NAMES("GetHistory", "xu", SD_BUS_PARAM(since) SD_BUS_PARAM(limit), "aa{sv}", SD_BUS_PARAM(events), privGetHistory,
                             SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL_WITH_NAMES("UsersChanged", "s", SD_BUS_PARAM(kind), 0),
    SD_BUS_SIGNAL_WITH_NAMES("UsageStarted", "a{sv}", SD_BUS_PARAM(user), 0),
    SD_BUS_SIGNAL_WITH_NAMES("UsageStopped", "a{sv}", SD_BUS_PARAM(user), 0),
    SD_BUS_SIGNAL_WITH_NAMES("Screenshot", "a{sv}", SD_BUS_PARAM(capture), 0),
    SD_BUS_VTABLE_END};

void emitEntry(sd_bus *bus, const char *member, const PrivacyEntry &e) {
    sd_bus_message *sig = nullptr;
    if (sd_bus_message_new_signal(bus, &sig, kPrivPath, kPrivIface, member) < 0) return;
    appendEntry(sig, e);
    sd_bus_send(bus, sig, nullptr);
    sd_bus_message_unref(sig);
}

// ---- names ----

int onNameAcquired(sd_bus_message *m, void *u, sd_bus_error *) {
    const char *name = nullptr;
    if (sd_bus_message_read(m, "s", &name) >= 0 && name) {
        ShellBusState *s = st(u);
        if (!s->owned.insert(name).second) return 0;
        ShellBusEvent e;
        e.kind = ShellBusEvent::Names;
        e.names = s->owned;
        s->queue(std::move(e));
    }
    return 0;
}

int onNameLost(sd_bus_message *m, void *u, sd_bus_error *) {
    const char *name = nullptr;
    if (sd_bus_message_read(m, "s", &name) >= 0 && name) {
        ShellBusState *s = st(u);
        if (!s->owned.erase(name)) return 0;
        ShellBusEvent e;
        e.kind = ShellBusEvent::Names;
        e.names = s->owned;
        s->queue(std::move(e));
    }
    return 0;
}

// A client left the bus: its palette providers and X11 menus go with it.
int onOwnerChanged(sd_bus_message *m, void *u, sd_bus_error *) {
    const char *name = nullptr, *oldOwner = nullptr, *newOwner = nullptr;
    if (sd_bus_message_read(m, "sss", &name, &oldOwner, &newOwner) < 0 || !name || name[0] != ':' || (newOwner && *newOwner)) return 0;
    ShellBusState *s = st(u);
    for (auto it = s->providerOwner.begin(); it != s->providerOwner.end();) {
        if (it->second != name) {
            ++it;
            continue;
        }
        ShellBusEvent e;
        e.kind = ShellBusEvent::PaletteDrop;
        e.a = it->first;
        s->queue(std::move(e));
        it = s->providerOwner.erase(it);
    }
    for (auto it = s->menus.begin(); it != s->menus.end();) {
        if (it->second.first != name) {
            ++it;
            continue;
        }
        sd_bus_emit_signal(s->bus, kMenuPath, kMenuIface, "WindowUnregistered", "u", it->first);
        it = s->menus.erase(it);
    }
    return 0;
}

// ---- the privacy monitor's sources ----

void pwStart(ShellBusState &s) {
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0) return;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    char arg0[] = "pw-dump", arg1[] = "--monitor", arg2[] = "-N";
    char *argv[] = {arg0, arg1, arg2, nullptr};
    pid_t pid = -1;
    const int r = posix_spawnp(&pid, "pw-dump", &fa, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    ::close(fds[1]);
    if (r != 0) {
        ::close(fds[0]);
        s.pwRestart = Clock::now() + std::chrono::seconds(30);  // not installed: seldom ask again
        return;
    }
    ::fcntl(fds[0], F_SETFL, ::fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    s.pwPid = pid;
    s.pwFd = fds[0];
    s.pw.clear();
}

void pwStop(ShellBusState &s) {
    if (s.pwFd >= 0) ::close(s.pwFd), s.pwFd = -1;
    if (s.pwPid > 0) {
        ::kill(s.pwPid, SIGTERM);
        ::waitpid(s.pwPid, nullptr, 0);
        s.pwPid = -1;
    }
}

void watchVideo(ShellBusState &s, const std::string &path) {
    const int wd = ::inotify_add_watch(s.inotify, path.c_str(), IN_OPEN | IN_CLOSE);
    if (wd >= 0) s.videoWatches[wd] = path;
}

void privacyStart(ShellBusState &s) {
    if (s.privacyOn) return;
    s.privacyOn = true;
    pwStart(s);
    s.inotify = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (s.inotify >= 0) {
        ::inotify_add_watch(s.inotify, "/dev", IN_CREATE);  // hotplugged cameras get a watch as they appear
        for (int i = 0; i < 64; ++i)
            if (const std::string p = "/dev/video" + std::to_string(i); ::access(p.c_str(), F_OK) == 0) watchVideo(s, p);
    }
    s.v4l2Dirty = true;
    s.v4l2Scan = Clock::now();
}

void privacyStop(ShellBusState &s) {
    if (!s.privacyOn) return;
    s.privacyOn = false;
    pwStop(s);
    if (s.inotify >= 0) ::close(s.inotify), s.inotify = -1;
    s.videoWatches.clear();
    s.pwUses.clear();
    s.v4l2Uses.clear();
}

void privacyPublish(ShellBusState &s) {
    ShellBusEvent e;
    e.kind = ShellBusEvent::PrivacyRaw;
    e.raw = s.pwUses;
    e.raw.insert(e.raw.end(), s.v4l2Uses.begin(), s.v4l2Uses.end());
    s.queue(std::move(e));
}

}  // namespace

bool ShellBus::start() {
    if (thread_.joinable()) return true;
    notify_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    wake_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (notify_ < 0 || wake_ < 0) {
        stop();
        return false;
    }
    quit_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void ShellBus::stop() {
    quit_ = true;
    if (wake_ >= 0) {
        const uint64_t one = 1;
        (void)!write(wake_, &one, sizeof one);
    }
    if (thread_.joinable()) thread_.join();
    for (int *f : {&notify_, &wake_})
        if (*f >= 0) close(*f), *f = -1;
}

void ShellBus::push(ShellBusEvent e) {
    {
        std::lock_guard lock(mu_);
        in_.push_back(std::move(e));
    }
    const uint64_t one = 1;
    (void)!write(notify_, &one, sizeof one);
}

void ShellBus::post(Out o) {
    {
        std::lock_guard lock(mu_);
        out_.push_back(std::move(o));
    }
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof one);
}

std::vector<ShellBusEvent> ShellBus::take() {
    uint64_t n = 0;
    (void)!read(notify_, &n, sizeof n);
    std::lock_guard lock(mu_);
    std::vector<ShellBusEvent> out;
    out.swap(in_);
    return out;
}

void ShellBus::reply(uint64_t call, const std::string &text) {
    Out o;
    o.kind = Out::Reply;
    o.call = call;
    o.a = text;
    post(std::move(o));
}

void ShellBus::replyApp(uint64_t call, const std::string &appId, const std::string &name, const std::string &icon) {
    Out o;
    o.kind = Out::ReplyApp;
    o.call = call;
    o.a = appId, o.b = name, o.c = icon;
    post(std::move(o));
}

void ShellBus::paletteOpened() {
    Out o;
    o.kind = Out::Opened;
    post(std::move(o));
}

void ShellBus::itemActivated(const std::string &provider, const std::string &item, const std::string &action) {
    Out o;
    o.kind = Out::Activated;
    o.a = provider, o.b = item, o.c = action;
    post(std::move(o));
}

void ShellBus::setPrivacy(std::vector<PrivacyEntry> users, std::vector<PrivacyEntry> started, std::vector<PrivacyEntry> stopped,
                          std::set<std::string> changedKinds) {
    Out o;
    o.kind = Out::Privacy;
    o.started = std::move(started);
    o.stopped = std::move(stopped);
    o.kinds = std::move(changedKinds);
    {
        std::lock_guard lock(mu_);
        users_ = std::move(users);
    }
    post(std::move(o));
}

void ShellBus::screenshot(const PrivacyEntry &capture) {
    Out o;
    o.kind = Out::Screenshot;
    o.entry = capture;
    post(std::move(o));
}

void ShellBus::setHistoryPath(const std::string &path) {
    std::lock_guard lock(mu_);
    historyPath_ = path;
}

void ShellBus::run() {
    ShellBusState s;
    s.d = this;
    if (sd_bus_open_user(&s.bus) < 0 || !s.bus) return;
    auto add = [&](const char *path, const char *iface, const sd_bus_vtable *vt) {
        sd_bus_slot *slot = nullptr;
        if (sd_bus_add_object_vtable(s.bus, &slot, path, iface, vt, &s) >= 0) s.slots.push_back(slot);
    };
    add(kShellPath, kShellIface, kShellVtable);
    add(kPalPath, kPalIface, kPalVtable);
    add(kMenuPath, kMenuIface, kMenuVtable);
    add(kPrivPath, kPrivIface, kPrivVtable);
    using Watch = std::pair<const char *, sd_bus_message_handler_t>;
    for (auto [member, cb] : {Watch{"NameAcquired", onNameAcquired}, Watch{"NameLost", onNameLost}}) {
        sd_bus_slot *slot = nullptr;
        if (sd_bus_match_signal(s.bus, &slot, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", member, cb, &s) >= 0)
            s.slots.push_back(slot);
    }
    {
        sd_bus_slot *slot = nullptr;
        if (sd_bus_match_signal(s.bus, &slot, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged",
                                onOwnerChanged, &s) >= 0)
            s.slots.push_back(slot);
    }
    // Queued: a shell that holds a name keeps it; NameAcquired says when it's ours.
    for (const char *name : {kShellName, kPalName, kMenuName, kPrivName}) sd_bus_request_name(s.bus, name, SD_BUS_NAME_QUEUE);

    while (!quit_) {
        std::vector<Out> out;
        {
            std::lock_guard lock(mu_);
            out.swap(out_);
        }
        for (Out &o : out) {
            switch (o.kind) {
            case Out::Reply:
                if (sd_bus_message *m = s.release(o.call)) {
                    sd_bus_reply_method_return(m, "s", o.a.c_str());
                    sd_bus_message_unref(m);
                }
                break;
            case Out::ReplyApp:
                if (sd_bus_message *m = s.release(o.call)) {
                    sd_bus_message *reply = nullptr;
                    if (sd_bus_message_new_method_return(m, &reply) >= 0) {
                        sd_bus_message_open_container(reply, 'a', "{sv}");
                        if (!o.a.empty()) dictStr(reply, "appId", o.a), dictStr(reply, "name", o.b), dictStr(reply, "icon", o.c);
                        sd_bus_message_close_container(reply);
                        sd_bus_send(s.bus, reply, nullptr);
                        sd_bus_message_unref(reply);
                    }
                    sd_bus_message_unref(m);
                }
                break;
            case Out::Opened:
                sd_bus_emit_signal(s.bus, kPalPath, kPalIface, "PaletteOpened", "");
                break;
            case Out::Activated:
                sd_bus_emit_signal(s.bus, kPalPath, kPalIface, "ItemActivated", "sss", o.a.c_str(), o.b.c_str(), o.c.c_str());
                break;
            case Out::Privacy:
                for (const PrivacyEntry &e : o.stopped) emitEntry(s.bus, "UsageStopped", e);
                for (const PrivacyEntry &e : o.started) emitEntry(s.bus, "UsageStarted", e);
                for (const char *kind : {"camera", "microphone", "screen"})
                    if (o.kinds.count(kind)) sd_bus_emit_signal(s.bus, kPrivPath, kPrivIface, "UsersChanged", "s", kind);
                if (!o.kinds.empty())
                    sd_bus_emit_properties_changed(s.bus, kPrivPath, kPrivIface, "CameraInUse", "MicrophoneInUse", "ScreenInUse", nullptr);
                break;
            case Out::Screenshot:
                emitEntry(s.bus, "Screenshot", o.entry);
                break;
            }
        }

        // The privacy sources run while the name is ours (else the shell's monitor does it).
        if (s.owned.count(kPrivName)) privacyStart(s);
        else privacyStop(s);
        const auto now = Clock::now();
        if (s.privacyOn) {
            if (s.pwFd < 0 && s.pwPid < 0 && now >= s.pwRestart) pwStart(s);
            if (s.pwDirty && now >= s.pwRecompute) {
                s.pwDirty = false;
                s.pwUses = s.pw.uses();
                privacyPublish(s);
            }
            if (s.v4l2Dirty && now >= s.v4l2Scan) {
                s.v4l2Dirty = false;
                s.v4l2Uses = scanV4l2(s.v4l2Since);
                privacyPublish(s);
            }
        }

        while (sd_bus_process(s.bus, nullptr) > 0) {}
        pollfd fds[4] = {{sd_bus_get_fd(s.bus), short(sd_bus_get_events(s.bus)), 0}, {wake_, POLLIN, 0}, {s.pwFd, POLLIN, 0}, {s.inotify, POLLIN, 0}};
        int timeout = 1000;
        if (s.pwDirty || s.v4l2Dirty) timeout = 100;
        if (s.privacyOn && s.pwFd < 0) timeout = std::min(timeout, 1000);
        ::poll(fds, 4, timeout);
        if (fds[1].revents & POLLIN) {
            uint64_t v = 0;
            (void)!read(wake_, &v, sizeof v);
        }
        if (s.pwFd >= 0 && (fds[2].revents & (POLLIN | POLLHUP | POLLERR))) {
            char buf[65536];
            for (;;) {
                const ssize_t n = ::read(s.pwFd, buf, sizeof buf);
                if (n > 0) {
                    if (s.pw.feed(buf, size_t(n)) && !s.pwDirty) s.pwDirty = true, s.pwRecompute = Clock::now() + std::chrono::milliseconds(150);
                    continue;
                }
                if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
                    // PipeWire restarted (or pw-dump quit): start over in a bit, from a clean graph.
                    pwStop(s);
                    s.pw.clear();
                    s.pwUses.clear();
                    privacyPublish(s);
                    s.pwRestart = Clock::now() + std::chrono::seconds(3);
                }
                break;
            }
        }
        if (s.inotify >= 0 && (fds[3].revents & POLLIN)) {
            alignas(inotify_event) char buf[4096];
            for (;;) {
                const ssize_t n = ::read(s.inotify, buf, sizeof buf);
                if (n <= 0) break;
                for (ssize_t i = 0; i < n;) {
                    const auto *ev = reinterpret_cast<const inotify_event *>(buf + i);
                    if ((ev->mask & IN_CREATE) && ev->len && std::strncmp(ev->name, "video", 5) == 0) watchVideo(s, std::string("/dev/") + ev->name);
                    if (ev->mask & IN_IGNORED) s.videoWatches.erase(ev->wd);
                    i += ssize_t(sizeof(inotify_event) + ev->len);
                }
            }
            if (!s.v4l2Dirty) s.v4l2Dirty = true, s.v4l2Scan = Clock::now() + std::chrono::milliseconds(300);
        }
    }
    privacyStop(s);
    for (auto &[id, m] : s.calls) sd_bus_message_unref(m);
    for (sd_bus_slot *slot : s.slots) sd_bus_slot_unref(slot);
    sd_bus_flush_close_unref(s.bus);
}

}  // namespace stillwater::svc
