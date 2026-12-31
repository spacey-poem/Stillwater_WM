#include "daemon.hpp"
#include "server.hpp"
#include "util.hpp"
#include "wm_client.hpp"

#include "services/sdbus.hpp"

#include <dirent.h>

#include <cstdio>

namespace settingsd {

// ---- battery ---------------------------------------------------------------

bool BatteryState::discharging() const {
    return hasBattery && !acOnline && lower(status) == "discharging";
}

Battery::Battery(Daemon &d) : d_(d) {
    refresh();
    d_.loop.timer(5000, [this] { refresh(); }, 5000);
}

void Battery::refresh() {
    BatteryState n;
    const std::string root = "/sys/class/power_supply";
    if (DIR *dir = ::opendir(root.c_str())) {
        while (dirent *e = ::readdir(dir)) {
            const std::string name = e->d_name;
            if (name.empty() || name[0] == '.') continue;
            const std::string p = root + "/" + name + "/";
            const std::string type = lower(readLine(p + "type"));
            const std::string lname = lower(name);
            if (type == "mains" || type == "usb" || lname.rfind("ac", 0) == 0 || lname.rfind("adp", 0) == 0 ||
                lname.rfind("cros_usbpd", 0) == 0) {
                if (readLine(p + "online") == "1") n.acOnline = true;
            }
            if ((type == "battery" || lname.rfind("bat", 0) == 0) && lower(readLine(p + "scope")) != "device") {
                if (n.hasBattery && name > n.name) continue;  // BAT0 before BAT1
                n.hasBattery = true;
                n.name = name;
                const std::string cap = readLine(p + "capacity");
                n.percent = cap.empty() ? 0 : std::atoi(cap.c_str());
                const std::string st = readLine(p + "status");
                if (!st.empty()) n.status = st;
            }
        }
        ::closedir(dir);
    }
    if (n == s_) return;
    s_ = n;
    auto ls = listeners_;
    for (auto &fn : ls) fn();
}

// ---- services --------------------------------------------------------------

void Service::changed() { d_.stateChanged(this); }

Daemon::Daemon(Options o) : opt_(std::move(o)) {}

Daemon::~Daemon() {
    for (auto it = services_.rbegin(); it != services_.rend(); ++it) (*it)->stop();
    services_.clear();
    server.reset();
}

Service *Daemon::service(const std::string &name) const {
    for (const auto &s : services_)
        if (name == s->name()) return s.get();
    return nullptr;
}

void Daemon::stateChanged(Service *s) {
    dirty_[s] = true;
    if (flush_) return;
    flush_ = loop.timer(0, [this] {
        flush_ = 0;
        auto dirty = std::move(dirty_);
        dirty_.clear();
        for (auto &[svc, on] : dirty)
            if (server) server->broadcastState(svc->name(), svc->state());
    });
}

int Daemon::run() {
    store.addDefaults();
    loop.onHangup([this] { store.reloadAll(); });

    server = std::make_unique<Server>(*this);
    const std::string path = opt_.socketPath.empty() ? runtimeDir() + "/myshell-settings.sock" : opt_.socketPath;
    if (!server->listen(path)) return 2;

    if (opt_.services) {
        system = std::make_unique<Bus>(loop, Bus::System);
        session = std::make_unique<Bus>(loop, Bus::Session);
        battery = std::make_unique<Battery>(*this);
        wm = std::make_unique<WmClient>(loop);
        if (opt_.connectWm) wm->start();

        // Order matters: a service may look up the ones before it in start().
        services_.push_back(makeBatteryService(*this));
        services_.push_back(makeNetUsage(*this));
        services_.push_back(makeTransferHold(*this));
        services_.push_back(makeLowBattery(*this));
        services_.push_back(makeScreensaver(*this));
        services_.push_back(makeSound(*this));
        services_.push_back(makeStartupApps(*this));
        services_.push_back(makeEnergy(*this));
        services_.push_back(makeFan(*this));
        services_.push_back(makeTimers(*this));
        services_.push_back(makeAppearance(*this));
        services_.push_back(makeIconTheme(*this));
        services_.push_back(makeFiles(*this));
        services_.push_back(makeCleanup(*this));
        services_.push_back(makeTimezone(*this));
        services_.push_back(makeWindowButtons(*this));
        for (auto &s : services_) s->start();
    }

    std::fprintf(stderr, "settingsd: listening on %s (%zu services)\n", path.c_str(), services_.size());
    return loop.run();
}

// ---- system calls shared by services ----------------------------------------

uint32_t notify(Daemon &d, uint32_t replaces, const std::string &icon, const std::string &summary,
                const std::string &body, int urgency) {
    if (!d.session || !*d.session) return 0;
    sd_bus_message *m = nullptr, *reply = nullptr;
    sd_bus *bus = d.session->get();
    if (sd_bus_message_new_method_call(bus, &m, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                       "org.freedesktop.Notifications", "Notify") < 0)
        return 0;
    sd_bus_message_append(m, "susss", "Power", replaces, icon.c_str(), summary.c_str(), body.c_str());
    sd_bus_message_append(m, "as", 0);
    sd_bus_message_open_container(m, 'a', "{sv}");
    sd_bus_message_append(m, "{sv}", "urgency", "y", uint8_t(urgency));
    sd_bus_message_append(m, "{sv}", "category", "s", "device");
    sd_bus_message_close_container(m);
    sd_bus_message_append(m, "i", int32_t(0));
    sd_bus_error err = SD_BUS_ERROR_NULL;
    uint32_t id = 0;
    if (sd_bus_call(bus, m, 3000000, &err, &reply) >= 0) sd_bus_message_read(reply, "u", &id);
    else std::fprintf(stderr, "settingsd: Notify failed: %s\n", err.message ? err.message : "?");
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);
    return id;
}

void notifyAsync(Daemon &d, const Notice &n, std::function<void(uint32_t)> done) {
    if (!d.session || !*d.session) {
        if (done) done(0);
        return;
    }
    const bool ok = stillwater::svc::sdbus::callAsync(
        d.session->get(), "org.freedesktop.Notifications", "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "Notify",
        [n](sd_bus_message *m) {
            int r = sd_bus_message_append(m, "susss", n.app.c_str(), n.replaces, n.icon.c_str(), n.summary.c_str(), n.body.c_str());
            if (r < 0) return r;
            if ((r = sd_bus_message_open_container(m, 'a', "s")) < 0) return r;
            for (const std::string &a : n.actions)
                if ((r = sd_bus_message_append(m, "s", a.c_str())) < 0) return r;
            if ((r = sd_bus_message_close_container(m)) < 0) return r;
            if ((r = sd_bus_message_open_container(m, 'a', "{sv}")) < 0) return r;
            sd_bus_message_append(m, "{sv}", "urgency", "y", uint8_t(n.urgency));
            if (!n.category.empty()) sd_bus_message_append(m, "{sv}", "category", "s", n.category.c_str());
            if (n.suppressSound) sd_bus_message_append(m, "{sv}", "suppress-sound", "b", 1);
            if ((r = sd_bus_message_close_container(m)) < 0) return r;
            return sd_bus_message_append(m, "i", int32_t(n.timeoutMs));
        },
        [done](sd_bus_message *reply, const sd_bus_error *e) {
            uint32_t id = 0;
            if (!e && reply) sd_bus_message_read(reply, "u", &id);
            else std::fprintf(stderr, "settingsd: Notify failed: %s\n", stillwater::svc::sdbus::errorText(e).c_str());
            if (done) done(id);
        });
    if (!ok && done) done(0);
}

void closeNotification(Daemon &d, uint32_t id) {
    if (!id || !d.session || !*d.session) return;
    stillwater::svc::sdbus::callAsync(d.session->get(), "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                   "org.freedesktop.Notifications", "CloseNotification",
                                   [id](sd_bus_message *m) { return sd_bus_message_append(m, "u", id); },
                                   [](sd_bus_message *, const sd_bus_error *) {});
}

void suspend(Daemon &d, std::function<void(bool, const std::string &)> done) {
    if (!d.system || !*d.system) {
        if (done) done(false, "no system bus");
        return;
    }
    const bool ok = stillwater::svc::sdbus::callAsync(
        d.system->get(), "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Suspend",
        [](sd_bus_message *m) { return sd_bus_message_append(m, "b", 0); },
        [done](sd_bus_message *, const sd_bus_error *e) {
            if (done) done(e == nullptr, e ? stillwater::svc::sdbus::errorText(e) : std::string());
        });
    if (!ok && done) done(false, "call failed");
}

}  // namespace settingsd
