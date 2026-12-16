#include "bus.hpp"
#include "loop.hpp"

#include <cstdio>
#include <cstring>
#include <ctime>

namespace settingsd {

namespace {
using Handler = std::function<void(sd_bus_message *)>;

int onMessage(sd_bus_message *m, void *ud, sd_bus_error *) {
    (*static_cast<Handler *>(ud))(m);
    return 0;
}
void freeHandler(void *ud) { delete static_cast<Handler *>(ud); }

uint64_t nowUsec() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000ULL + uint64_t(ts.tv_nsec) / 1000ULL;
}
}  // namespace

Bus::Bus(Loop &loop, Kind kind) : loop_(loop), kind_(kind) {
    const int r = kind == System ? sd_bus_open_system(&bus_) : sd_bus_open_user(&bus_);
    if (r < 0) {
        std::fprintf(stderr, "settingsd: cannot open the %s bus: %s\n", kind == System ? "system" : "session",
                     std::strerror(-r));
        bus_ = nullptr;
        return;
    }
    sd_bus_set_method_call_timeout(bus_, 3000000);
    watch_ = loop_.watch(sd_bus_get_fd(bus_), POLLIN, [this](short) {
        while (sd_bus_process(bus_, nullptr) > 0) {}
        if (sd_bus_is_open(bus_) <= 0) lost();
    });
    loop_.prePoll([this] { return prePoll(); });
}

Bus::~Bus() {
    if (bus_) sd_bus_flush_close_unref(bus_);
}

// The session bus gone means the session is over (dbus-run-session's ended, the login closed):
// the daemon goes with it, as a client of a dead session it only spun on the hang-up. Without
// the system bus it carries on, minus what needs it.
void Bus::lost() {
    if (closed_) return;
    closed_ = true;
    loop_.unwatch(watch_);
    watch_ = -1;
    std::fprintf(stderr, "settingsd: the %s bus went away%s\n", kind_ == System ? "system" : "session",
                 kind_ == Session ? ": the session is over, exiting" : "");
    if (kind_ == Session) loop_.quit(0);
}

int64_t Bus::prePoll() {
    if (!bus_ || closed_) return -1;
    while (sd_bus_process(bus_, nullptr) > 0) {}
    if (sd_bus_is_open(bus_) <= 0) {
        lost();
        return -1;
    }
    const int ev = sd_bus_get_events(bus_);
    loop_.modify(watch_, short(ev > 0 ? ev : POLLIN));
    uint64_t usec = 0;
    if (sd_bus_get_timeout(bus_, &usec) < 0 || usec == UINT64_MAX) return -1;
    const uint64_t now = nowUsec();
    return usec <= now ? 0 : int64_t((usec - now + 999) / 1000);
}

bool Bus::onSignal(const char *sender, const char *path, const char *iface, const char *member,
                   std::function<void(sd_bus_message *)> fn) {
    if (!bus_) return false;
    auto *h = new Handler(std::move(fn));
    sd_bus_slot *slot = nullptr;
    if (sd_bus_match_signal_async(bus_, &slot, sender, path, iface, member, onMessage, nullptr, h) < 0) {
        delete h;
        return false;
    }
    sd_bus_slot_set_destroy_callback(slot, freeHandler);
    sd_bus_slot_set_floating(slot, 1);
    sd_bus_slot_unref(slot);
    return true;
}

bool Bus::onOwnerChanged(const std::string &name, std::function<void(const std::string &, const std::string &)> fn) {
    if (!bus_) return false;
    const std::string rule = "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
                             "member='NameOwnerChanged',arg0='" + name + "'";
    auto *h = new Handler([fn = std::move(fn)](sd_bus_message *m) {
        const char *n = nullptr, *o = nullptr, *nw = nullptr;
        if (sd_bus_message_read(m, "sss", &n, &o, &nw) < 0) return;
        fn(o ? o : "", nw ? nw : "");
    });
    sd_bus_slot *slot = nullptr;
    if (sd_bus_add_match_async(bus_, &slot, rule.c_str(), onMessage, nullptr, h) < 0) {
        delete h;
        return false;
    }
    sd_bus_slot_set_destroy_callback(slot, freeHandler);
    sd_bus_slot_set_floating(slot, 1);
    sd_bus_slot_unref(slot);
    return true;
}

bool Bus::nameHasOwner(const std::string &name) {
    if (!bus_) return false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    int has = 0;
    if (sd_bus_call_method(bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                           "NameHasOwner", &err, &reply, "s", name.c_str()) >= 0)
        sd_bus_message_read(reply, "b", &has);
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
    return has != 0;
}

}  // namespace settingsd
