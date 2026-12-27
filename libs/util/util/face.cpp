#include "util/face.hpp"

#include <systemd/sd-bus.h>

#include <cstdint>
#include <cstring>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace face {

namespace {

constexpr const char *kName = "org.freedesktop.Visage1";
constexpr const char *kPath = "/org/freedesktop/Visage1";
constexpr const char *kIface = "org.freedesktop.Visage1";
constexpr uint64_t kVerifyUsec = 30ull * 1000 * 1000;  // the daemon's own timeout is a few seconds

void bump(int fd) {
    if (fd < 0) return;
    const uint64_t one = 1;
    (void)!::write(fd, &one, sizeof one);
}

struct Pending {
    bool done = false;
    sd_bus_message *reply = nullptr;
};

int onReply(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *p = static_cast<Pending *>(ud);
    p->reply = sd_bus_message_ref(m);
    p->done = true;
    return 0;
}

}  // namespace

bool errorIsAbsent(const std::string &e) {
    return e == "org.freedesktop.DBus.Error.ServiceUnknown" || e == "org.freedesktop.DBus.Error.NameHasNoOwner" ||
           e == "org.freedesktop.DBus.Error.NoReply" || e == "org.freedesktop.DBus.Error.Disconnected" ||
           e == "org.freedesktop.DBus.Error.Timeout" || e == SD_BUS_ERROR_NO_SERVER;
}

bool errorIsFinal(const std::string &e, const std::string &msg) {
    return e == "org.freedesktop.DBus.Error.AccessDenied" || msg.find("no enrolled models") != std::string::npos ||
           msg.find("unknown user") != std::string::npos || msg.find("does not match") != std::string::npos;
}

Worker::Worker() {
    notify_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    wake_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
}

Worker::~Worker() {
    stop();
    if (notify_ >= 0) ::close(notify_);
    if (wake_ >= 0) ::close(wake_);
}

void Worker::start(const std::string &user) {
    stop();
    stop_ = false;
    running_ = true;
    thread_ = std::thread([this, user] { run(user); });
}

void Worker::stop() {
    if (!thread_.joinable()) return;
    stop_ = true;
    bump(wake_);
    thread_.join();
    running_ = false;
}

void Worker::post(Event e) {
    {
        std::lock_guard lock(mu_);
        events_.push_back(std::move(e));
    }
    bump(notify_);
}

std::vector<Event> Worker::take() {
    uint64_t n = 0;
    if (notify_ >= 0) (void)!::read(notify_, &n, sizeof n);
    std::lock_guard lock(mu_);
    std::vector<Event> out;
    out.swap(events_);
    return out;
}

void Worker::run(std::string user) {
    auto fail = [&](const char *err, std::string msg) {
        Event e;
        e.kind = Event::Error;
        e.error = err;
        e.message = std::move(msg);
        post(std::move(e));
    };
    sd_bus *bus = nullptr;
    if (sd_bus_open_system(&bus) < 0 || !bus) {
        fail(SD_BUS_ERROR_NO_SERVER, "No system bus");
        running_ = false;
        return;
    }
    // The owner's unique name: the call goes there, so only that process can answer it.
    std::string owner;
    {
        sd_bus_error e = SD_BUS_ERROR_NULL;
        sd_bus_message *m = nullptr;
        const char *o = nullptr;
        if (sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner", &e, &m, "s", kName) >= 0 &&
            sd_bus_message_read(m, "s", &o) >= 0 && o)
            owner = o;
        else
            fail(e.name ? e.name : SD_BUS_ERROR_FAILED, e.message ? e.message : "");
        sd_bus_message_unref(m);
        sd_bus_error_free(&e);
    }
    if (owner.empty()) {
        sd_bus_flush_close_unref(bus);
        running_ = false;
        return;
    }
    sd_bus_message *m = nullptr;
    Pending p;
    sd_bus_slot *slot = nullptr;
    int r = sd_bus_message_new_method_call(bus, &m, owner.c_str(), kPath, kIface, "Verify");
    if (r >= 0) r = sd_bus_message_append(m, "s", user.c_str());
    if (r >= 0) r = sd_bus_call_async(bus, &slot, m, onReply, &p, kVerifyUsec);
    sd_bus_message_unref(m);
    if (r < 0) {
        fail(SD_BUS_ERROR_FAILED, std::strerror(-r));
    } else {
        post({Event::Looking, {}, {}});
        while (!p.done && !stop_) {
            while (sd_bus_process(bus, nullptr) > 0) {}
            if (p.done) break;
            pollfd fds[2] = {{sd_bus_get_fd(bus), short(sd_bus_get_events(bus)), 0}, {wake_, POLLIN, 0}};
            ::poll(fds, 2, 1000);
            if (fds[1].revents & POLLIN) {
                uint64_t v = 0;
                (void)!::read(wake_, &v, sizeof v);
            }
        }
        sd_bus_slot_unref(slot);
        if (p.done) {
            const char *sender = sd_bus_message_get_sender(p.reply);
            if (const sd_bus_error *e = sd_bus_message_get_error(p.reply)) {
                fail(e->name ? e->name : SD_BUS_ERROR_FAILED, e->message ? e->message : "");
            } else if (!sender || owner != sender) {
                fail(SD_BUS_ERROR_ACCESS_DENIED, "an answer from another process");
            } else {
                int ok = 0;
                if (sd_bus_message_read(p.reply, "b", &ok) < 0)
                    fail(SD_BUS_ERROR_INVALID_ARGS, "unexpected reply");
                else
                    post({ok ? Event::Match : Event::Miss, {}, {}});
            }
            sd_bus_message_unref(p.reply);
        }
    }
    sd_bus_flush_close_unref(bus);
    running_ = false;
}

}  // namespace face
