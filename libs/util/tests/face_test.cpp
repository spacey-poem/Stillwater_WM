// util/face.cpp against a stand-in for Visage's visaged on a private bus (run under
// dbus-run-session: the session bus stands in for the system bus). Verify(s) -> b:
// "match" true, "miss" false, "nomodels" an error, "hang" no answer (stop() must not wait).
#include "util/face.hpp"

#include <systemd/sd-bus.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <string>
#include <thread>

namespace {

int failures = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c); \
            ++failures;                                                  \
        }                                                                \
    } while (0)

int verify(sd_bus_message *m, void *, sd_bus_error *err) {
    const char *user = nullptr;
    if (sd_bus_message_read(m, "s", &user) < 0) return -EINVAL;
    const std::string u = user;
    if (u == "match") return sd_bus_reply_method_return(m, "b", 1);
    if (u == "miss") return sd_bus_reply_method_return(m, "b", 0);
    if (u == "nomodels") return sd_bus_error_set(err, SD_BUS_ERROR_FAILED, "verify: no enrolled models"), -EIO;
    if (u == "hang") return 1;  // never answered
    return sd_bus_reply_method_return(m, "b", 0);
}

const sd_bus_vtable kTable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Verify", "s", "b", verify, 0),
    SD_BUS_VTABLE_END,
};

std::atomic<bool> daemonStop{false}, daemonUp{false};

void fakeDaemon() {
    sd_bus *bus = nullptr;
    if (sd_bus_open_user(&bus) < 0) return;
    sd_bus_slot *slot = nullptr;
    sd_bus_add_object_vtable(bus, &slot, "/org/freedesktop/Visage1", "org.freedesktop.Visage1", kTable, nullptr);
    if (sd_bus_request_name(bus, "org.freedesktop.Visage1", 0) < 0) return;
    daemonUp = true;
    while (!daemonStop) {
        while (sd_bus_process(bus, nullptr) > 0) {}
        sd_bus_wait(bus, 100000);
    }
    sd_bus_slot_unref(slot);
    sd_bus_flush_close_unref(bus);
}

// Waits for the worker to finish and returns its last event.
face::Event runOnce(face::Worker &w, const std::string &user, bool *sawLooking = nullptr) {
    w.start(user);
    face::Event last;
    last.kind = face::Event::Error;
    last.error = "timeout";
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < until) {
        pollfd p{w.fd(), POLLIN, 0};
        ::poll(&p, 1, 100);
        bool final = false;
        for (face::Event &e : w.take()) {
            if (e.kind == face::Event::Looking) {
                if (sawLooking) *sawLooking = true;
                continue;
            }
            last = e, final = true;
        }
        if (final) break;
    }
    w.stop();
    return last;
}

}  // namespace

int main() {
    const char *session = getenv("DBUS_SESSION_BUS_ADDRESS");
    if (!session) {
        std::fprintf(stderr, "face_test: run under dbus-run-session\n");
        return 77;
    }
    setenv("DBUS_SYSTEM_BUS_ADDRESS", session, 1);
    face::Worker w;

    // No daemon yet: an absent error, worth retrying.
    face::Event e = runOnce(w, "match");
    CHECK(e.kind == face::Event::Error && face::errorIsAbsent(e.error));

    std::thread d(fakeDaemon);
    for (int i = 0; i < 50 && !daemonUp; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(daemonUp);

    bool looking = false;
    e = runOnce(w, "match", &looking);
    CHECK(e.kind == face::Event::Match);
    CHECK(looking);
    e = runOnce(w, "miss");
    CHECK(e.kind == face::Event::Miss);
    e = runOnce(w, "nomodels");
    CHECK(e.kind == face::Event::Error && face::errorIsFinal(e.error, e.message));

    // A look that never ends: stop() comes back at once.
    w.start("hang");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto t0 = std::chrono::steady_clock::now();
    w.stop();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500));
    CHECK(!w.running());

    daemonStop = true;
    d.join();
    if (failures) std::fprintf(stderr, "face_test: %d failure(s)\n", failures);
    else std::puts("face_test: ok");
    return failures ? 1 : 0;
}
