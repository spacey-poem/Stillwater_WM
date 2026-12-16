#include "util/fprint.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace fprint {

namespace {

constexpr const char *kName = "net.reactivated.Fprint";
constexpr const char *kManagerPath = "/net/reactivated/Fprint/Manager";
constexpr const char *kManagerIface = "net.reactivated.Fprint.Manager";
constexpr const char *kDeviceIface = "net.reactivated.Fprint.Device";
constexpr const char *kStopped = "stillwater.Fprint.Stopped";
constexpr uint64_t kShortUsec = 10ull * 1000 * 1000;    // an ordinary call
constexpr uint64_t kPolkitUsec = 180ull * 1000 * 1000;  // a call polkit may ask a password for
constexpr int kRestartMs = 2000;                        // a reader that went away: scan again after

void bump(int fd) {
    if (fd < 0) return;
    const uint64_t one = 1;
    (void)!::write(fd, &one, sizeof one);
}

uint64_t nowUsec() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000ull + uint64_t(t.tv_nsec) / 1000ull;
}

// The worker's connection: calls that give up when the worker is told to stop, and the signals.
struct Conn {
    sd_bus *bus = nullptr;
    int wake = -1;
    const std::atomic<bool> *stop = nullptr;
    std::string owner;  // fprintd's unique name: signals from anyone else are ignored
    std::string device;
    std::vector<std::pair<std::string, bool>> statuses;  // (result, done), oldest first

    ~Conn() {
        if (bus) sd_bus_flush_close_unref(bus);
    }

    // Runs the bus for at most maxMs (less when the bus has a timeout due, or the worker is woken).
    void pump(int maxMs) {
        while (sd_bus_process(bus, nullptr) > 0) {}
        int to = maxMs;
        uint64_t due = 0;
        if (sd_bus_get_timeout(bus, &due) >= 0 && due != UINT64_MAX) {
            const uint64_t now = nowUsec();
            to = std::min<int64_t>(to, due > now ? int64_t((due - now + 999) / 1000) : 0);
        }
        pollfd fds[2] = {{sd_bus_get_fd(bus), short(sd_bus_get_events(bus)), 0}, {wake, POLLIN, 0}};
        ::poll(fds, 2, to);
        if (fds[1].revents & POLLIN) {
            uint64_t v = 0;
            (void)!::read(wake, &v, sizeof v);
        }
        while (sd_bus_process(bus, nullptr) > 0) {}
    }

    sd_bus_message *method(const char *path, const char *iface, const char *member) {
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus, &m, kName, path, iface, member) < 0) return nullptr;
        return m;
    }

    struct Pending {
        bool done = false;
        sd_bus_message *reply = nullptr;
    };
    static int onReply(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *p = static_cast<Pending *>(ud);
        p->reply = sd_bus_message_ref(m);
        p->done = true;
        return 0;
    }

    // Sends `m` (taking it) and waits for the reply, which the caller unrefs. nullptr on an error
    // (its name and message in err/msg) or, unless `always`, when the worker is told to stop.
    sd_bus_message *call(sd_bus_message *m, uint64_t usec, std::string &err, std::string &msg, bool always = false) {
        err.clear(), msg.clear();
        if (!m) {
            err = SD_BUS_ERROR_NO_MEMORY;
            return nullptr;
        }
        Pending p;
        sd_bus_slot *slot = nullptr;
        const int r = sd_bus_call_async(bus, &slot, m, onReply, &p, usec);
        sd_bus_message_unref(m);
        if (r < 0) {
            err = SD_BUS_ERROR_FAILED, msg = std::strerror(-r);
            return nullptr;
        }
        while (!p.done && (always || !stop->load())) pump(1000);
        sd_bus_slot_unref(slot);  // a call still waiting is given up
        if (!p.done) {
            err = kStopped;
            return nullptr;
        }
        if (const sd_bus_error *e = sd_bus_message_get_error(p.reply)) {
            err = e->name ? e->name : SD_BUS_ERROR_FAILED;
            msg = e->message ? e->message : "";
            sd_bus_message_unref(p.reply);
            return nullptr;
        }
        return p.reply;
    }

    // A device method with no answer worth reading: true when it worked.
    bool device0(const char *member, std::string &err, std::string &msg, bool always = false) {
        sd_bus_message *r = call(method(device.c_str(), kDeviceIface, member), kShortUsec, err, msg, always);
        if (r) sd_bus_message_unref(r);
        return r != nullptr;
    }

    bool deviceS(const char *member, const std::string &arg, bool interactive, uint64_t usec, std::string &err, std::string &msg) {
        sd_bus_message *m = method(device.c_str(), kDeviceIface, member);
        if (m) {
            if (interactive) sd_bus_message_set_allow_interactive_authorization(m, 1);
            sd_bus_message_append(m, "s", arg.c_str());
        }
        sd_bus_message *r = call(m, usec, err, msg);
        if (r) sd_bus_message_unref(r);
        return r != nullptr;
    }

    static int onStatus(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<Conn *>(ud);
        const char *sender = sd_bus_message_get_sender(m);
        if (!sender || self->owner != sender) return 0;
        const char *result = nullptr;
        int done = 0;
        if (sd_bus_message_read(m, "sb", &result, &done) < 0 || !result) return 0;
        self->statuses.emplace_back(result, done != 0);
        return 0;
    }
};

// Properties.Get by hand: sd_bus_get_property_*() refuse fprintd's names ("scan-type" isn't a
// valid member name, and they check).
sd_bus_message *getProp(sd_bus *bus, const std::string &path, const char *name, char type) {
    sd_bus_message *m = nullptr;
    sd_bus_error e = SD_BUS_ERROR_NULL;
    const int r = sd_bus_call_method(bus, kName, path.c_str(), "org.freedesktop.DBus.Properties", "Get", &e, &m, "ss", kDeviceIface, name);
    sd_bus_error_free(&e);
    const char sig[2] = {type, 0};
    if (r < 0 || sd_bus_message_enter_container(m, 'v', sig) < 0) {
        sd_bus_message_unref(m);
        return nullptr;
    }
    return m;
}

std::string propString(sd_bus *bus, const std::string &path, const char *name) {
    std::string out;
    if (sd_bus_message *m = getProp(bus, path, name, 's')) {
        const char *s = nullptr;
        if (sd_bus_message_read_basic(m, 's', &s) > 0 && s) out = s;
        sd_bus_message_unref(m);
    }
    return out;
}

int propInt(sd_bus *bus, const std::string &path, const char *name) {
    int32_t v = 0;
    if (sd_bus_message *m = getProp(bus, path, name, 'i')) {
        if (sd_bus_message_read_basic(m, 'i', &v) <= 0) v = 0;
        sd_bus_message_unref(m);
    }
    return v;
}

}  // namespace

Worker::Worker() {
    notify_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    wake_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
}

Worker::~Worker() {
    stop();
    for (int *f : {&notify_, &wake_})
        if (*f >= 0) ::close(*f), *f = -1;
}

void Worker::start(Op op, const std::string &finger) {
    stop();
    stop_ = false;
    scanning_ = true;
    running_ = true;
    op_ = op;
    thread_ = std::thread([this, op, finger] { run(op, finger); });
}

void Worker::stop() {
    if (!thread_.joinable()) return;
    stop_ = true;
    bump(wake_);
    thread_.join();
    running_ = false;
}

void Worker::setScanning(bool on) {
    if (scanning_.exchange(on) != on) bump(wake_);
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

void Worker::run(Op op, std::string finger) {
    Conn c;
    c.wake = wake_;
    c.stop = &stop_;
    auto finished = [&] {
        Event e;
        e.kind = Event::Finished;
        post(std::move(e));
        running_ = false;
    };
    auto fail = [&](Event::Kind kind, const std::string &err, const std::string &msg) {
        Event e;
        e.kind = kind;
        e.error = err, e.message = msg;
        post(std::move(e));
    };
    if (sd_bus_open_system(&c.bus) < 0 || !c.bus) {
        c.bus = nullptr;
        fail(Event::NoDevice, SD_BUS_ERROR_NO_SERVER, "No system bus");
        return finished();
    }

    // The default reader: the call starts fprintd (D-Bus activated) if it isn't running.
    std::string err, msg;
    sd_bus_message *r = c.call(c.method(kManagerPath, kManagerIface, "GetDefaultDevice"), kShortUsec, err, msg);
    if (!r) {
        if (err != kStopped) fail(Event::NoDevice, err, msg);
        return finished();
    }
    const char *path = nullptr;
    if (sd_bus_message_read(r, "o", &path) >= 0 && path) c.device = path;
    sd_bus_message_unref(r);
    if (c.device.empty()) {
        fail(Event::NoDevice, "net.reactivated.Fprint.Error.NoSuchDevice", "");
        return finished();
    }
    {
        sd_bus_message *m = nullptr;
        sd_bus_error e = SD_BUS_ERROR_NULL;
        const char *owner = nullptr;
        if (sd_bus_call_method(c.bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner", &e, &m, "s", kName) >= 0 &&
            sd_bus_message_read(m, "s", &owner) >= 0 && owner)
            c.owner = owner;
        sd_bus_message_unref(m);
        sd_bus_error_free(&e);
    }
    {
        Event e;
        e.kind = Event::Device;
        e.name = propString(c.bus, c.device, "name");
        e.scanType = propString(c.bus, c.device, "scan-type");
        e.stages = propInt(c.bus, c.device, "num-enroll-stages");
        post(std::move(e));
    }

    // The prints of the user this runs as ("": the caller's own). None is an error to fprintd.
    auto listFingers = [&] {
        sd_bus_message *m = c.method(c.device.c_str(), kDeviceIface, "ListEnrolledFingers");
        if (m) sd_bus_message_append(m, "s", "");
        std::string lerr, lmsg;
        sd_bus_message *lr = c.call(m, kShortUsec, lerr, lmsg, true);
        Event e;
        e.kind = Event::Fingers;
        if (lr) {
            if (sd_bus_message_enter_container(lr, 'a', "s") >= 0) {
                const char *s = nullptr;
                while (sd_bus_message_read_basic(lr, 's', &s) > 0)
                    if (s) e.fingers.emplace_back(s);
                sd_bus_message_exit_container(lr);
            }
            sd_bus_message_unref(lr);
        } else if (lerr != "net.reactivated.Fprint.Error.NoEnrolledPrints") {
            fail(Event::Error, lerr, lmsg);
            return;
        }
        post(std::move(e));
    };
    if (op == Op::List) {
        listFingers();
        return finished();
    }

    // Claim: Enroll and Delete may need the person's password (polkit asks through the session's
    // agent, which takes as long as they take); Verify must never ask.
    const bool interactive = op != Op::Verify;
    if (!c.deviceS("Claim", "", interactive, interactive ? kPolkitUsec : kShortUsec, err, msg)) {
        if (err != kStopped) fail(Event::Error, err, msg);
        return finished();
    }
    sd_bus_slot *enrollSlot = nullptr, *verifySlot = nullptr;
    const char *sender = c.owner.empty() ? kName : c.owner.c_str();
    sd_bus_match_signal(c.bus, &enrollSlot, sender, c.device.c_str(), kDeviceIface, "EnrollStatus", Conn::onStatus, &c);
    sd_bus_match_signal(c.bus, &verifySlot, sender, c.device.c_str(), kDeviceIface, "VerifyStatus", Conn::onStatus, &c);
    auto status = [&](const std::string &result, bool done) {
        Event e;
        e.kind = Event::Status;
        e.result = result, e.done = done;
        post(std::move(e));
    };

    if (op == Op::Enroll) {
        if (!c.deviceS("EnrollStart", finger, true, kPolkitUsec, err, msg)) {
            if (err != kStopped) fail(Event::Error, err, msg);
        } else {
            Event started;
            started.kind = Event::Scanning;
            started.done = true;
            post(std::move(started));
            bool done = false;
            while (!done && !stop_) {
                c.pump(1000);
                for (auto &[result, last] : c.statuses) {
                    status(result, last);
                    done = done || last;
                }
                c.statuses.clear();
            }
            c.device0("EnrollStop", err, msg, true);
            if (done) listFingers();
        }
    } else if (op == Op::Verify) {
        bool scanning = false;
        uint64_t restartAt = 0;
        auto scanned = [&](bool on) {
            scanning = on;
            Event e;
            e.kind = Event::Scanning;
            e.done = on;
            post(std::move(e));
        };
        while (!stop_) {
            const bool want = scanning_ && nowUsec() >= restartAt;
            if (want && !scanning) {
                if (!c.deviceS("VerifyStart", "any", false, kShortUsec, err, msg)) {
                    if (err == kStopped) break;
                    fail(Event::Error, err, msg);  // NoEnrolledPrints, the reader gone, ...
                    break;
                }
                scanned(true);
            } else if (!scanning_ && scanning) {
                c.device0("VerifyStop", err, msg);
                scanned(false);
            }
            c.pump(restartAt ? kRestartMs : 1000);
            for (auto &[result, last] : c.statuses) {
                status(result, last);
                if (!last || !scanning) continue;
                // A verification is over (a match, a miss, the reader gone): VerifyStop before the
                // next VerifyStart, as fprintd asks. A reader that failed is given a moment.
                c.device0("VerifyStop", err, msg, true);
                scanned(false);
                const bool broken = result == "verify-disconnected" || result == "verify-unknown-error";
                restartAt = broken ? nowUsec() + uint64_t(kRestartMs) * 1000 : 0;
            }
            c.statuses.clear();
        }
        if (scanning) c.device0("VerifyStop", err, msg, true);
    } else {
        const bool one = op == Op::Delete;
        bool ok = false;
        if (one) {
            ok = c.deviceS("DeleteEnrolledFinger", finger, true, kPolkitUsec, err, msg);
        } else {
            sd_bus_message *m = c.method(c.device.c_str(), kDeviceIface, "DeleteEnrolledFingers2");
            if (m) sd_bus_message_set_allow_interactive_authorization(m, 1);
            sd_bus_message *dr = c.call(m, kPolkitUsec, err, msg);
            ok = dr != nullptr;
            if (dr) sd_bus_message_unref(dr);
        }
        if (!ok && err != kStopped) fail(Event::Error, err, msg);
        listFingers();
    }
    sd_bus_slot_unref(enrollSlot);
    sd_bus_slot_unref(verifySlot);
    c.device0("Release", err, msg, true);
    finished();
}

const std::vector<std::string> &fingerNames() {
    static const std::vector<std::string> names = {
        "right-index-finger", "right-thumb", "right-middle-finger", "right-ring-finger", "right-little-finger",
        "left-index-finger",  "left-thumb",  "left-middle-finger",  "left-ring-finger",  "left-little-finger"};
    return names;
}

std::string fingerLabel(const std::string &name) {
    std::string s = name;
    std::replace(s.begin(), s.end(), '-', ' ');
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = char(s[0] - 'a' + 'A');
    return s.empty() ? "A finger" : s;
}

std::string statusText(const std::string &r, bool swipe) {
    const char *again = swipe ? "swipe again" : "lift your finger and touch again";
    if (r == "enroll-stage-passed") return std::string("Got it — ") + again;
    if (r == "enroll-completed") return "Fingerprint added";
    if (r == "enroll-failed") return "Couldn't add the fingerprint";
    if (r == "enroll-data-full") return "The reader is full: remove a fingerprint first";
    if (r == "enroll-duplicate") return "That finger is enrolled already";
    if (r == "enroll-disconnected" || r == "verify-disconnected") return "The reader went away";
    if (r == "enroll-unknown-error" || r == "verify-unknown-error") return "The reader had a problem";
    if (r == "enroll-retry-scan" || r == "verify-retry-scan") return swipe ? "Couldn't read that — swipe again" : "Couldn't read that — touch again";
    if (r == "enroll-swipe-too-short" || r == "verify-swipe-too-short") return "Too short — swipe again";
    if (r == "enroll-finger-not-centered" || r == "verify-finger-not-centered") return "Centre your finger on the reader";
    if (r == "enroll-remove-and-retry" || r == "verify-remove-and-retry") return "Lift your finger, then try again";
    if (r == "verify-no-match") return "Fingerprint not recognised";
    if (r == "verify-match") return "";
    return r;
}

std::string errorText(const std::string &e, const std::string &m) {
    auto is = [&](const char *tail) { return e == std::string("net.reactivated.Fprint.Error.") + tail; };
    if (e == SD_BUS_ERROR_SERVICE_UNKNOWN || e == SD_BUS_ERROR_NAME_HAS_NO_OWNER) return "fprintd isn't installed";
    if (e == SD_BUS_ERROR_NO_SERVER) return "No system bus";
    if (is("NoSuchDevice")) return "No fingerprint reader";
    if (is("PermissionDenied") || e == SD_BUS_ERROR_ACCESS_DENIED || e == SD_BUS_ERROR_INTERACTIVE_AUTHORIZATION_REQUIRED) return "Not allowed";
    if (is("AlreadyInUse")) return "Another program is using the reader";
    if (is("NoEnrolledPrints")) return "No fingerprints enrolled";
    if (is("PrintsNotDeleted") || is("PrintsNotDeletedFromDevice")) return "Couldn't delete the fingerprint";
    if (is("InvalidFingername")) return "fprintd doesn't know that finger";
    if (e == SD_BUS_ERROR_NO_REPLY || e == SD_BUS_ERROR_TIMEOUT) return "fprintd didn't answer";
    if (e == SD_BUS_ERROR_UNKNOWN_METHOD) return "This fprintd is too old for that";
    return m.empty() ? e : m;
}

}  // namespace fprint
