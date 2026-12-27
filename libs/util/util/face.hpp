// Visage (org.freedesktop.Visage1, an IR-camera face daemon: github visage, `visaged`) for the
// lock's unlock. Visage owns the camera and the enrolled faces; this only asks it, from a worker
// thread with its own system-bus connection, the way util/fprint.hpp asks fprintd. Plain sd-bus:
// compiled into each program that uses it (not part of sw_util).
//
//   Worker::start(user)  one Verify(user) call: the daemon looks through the camera for a few
//                        seconds and answers true (a match) or false. Visaged checks that the
//                        caller's uid is `user`'s, so a program can only ever verify its own account.
//   Worker::stop()       gives the call up (the daemon finishes its look on its own).
//
// The call goes to the daemon's unique name, looked up first, so the answer can only come from
// the process that owns org.freedesktop.Visage1: nothing else on the bus can fake a match.
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace face {

struct Event {
    enum Kind {
        Looking,  // the call went out: the camera is looking
        Match,    // a face that's enrolled for this user
        Miss,     // no match (or the daemon saw no usable face)
        Error,    // no daemon, no faces, rate limited, ...: error (D-Bus name), message
    } kind = Miss;
    std::string error, message;
};

class Worker {
public:
    Worker();
    ~Worker();
    Worker(const Worker &) = delete;
    Worker &operator=(const Worker &) = delete;

    int fd() const { return notify_; }
    void start(const std::string &user);
    void stop();  // blocks until the thread is gone (at once: the wait is woken)
    bool running() const { return running_; }
    std::vector<Event> take();

private:
    void run(std::string user);
    void post(Event e);

    std::thread thread_;
    std::mutex mu_;
    std::vector<Event> events_;
    std::atomic<bool> stop_{false}, running_{false};
    int notify_ = -1, wake_ = -1;
};

// The daemon isn't there (not installed, not running, restarting after a resume): worth a later try.
bool errorIsAbsent(const std::string &error);
// The daemon can't ever unlock this account as it is (no faces enrolled, not permitted).
bool errorIsFinal(const std::string &error, const std::string &message);

}  // namespace face
