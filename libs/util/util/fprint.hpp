// fprintd (net.reactivated.Fprint, the system's fingerprint daemon) for the Settings app's
// enrollment and the lock's unlock. fprintd owns the reader and the stored prints; this only asks
// it, from a worker thread with its own system-bus connection, and hands what it said back as
// events (fd() readable, then take()). Plain sd-bus, no other library: the lock links only system
// libraries, so this file is compiled into each program (not part of sw_util).
//
//   Worker::start(Op::List)            the default reader and its prints for this user
//   Worker::start(Op::Enroll, finger)  claims the reader, enrolls `finger` (Status events, one per
//                                      scan, until one is done), then lists the prints again
//   Worker::start(Op::Verify)          claims the reader and keeps scanning for any enrolled finger
//                                      until stop(); a miss scans again. setScanning(false) stops
//                                      scanning but keeps the reader claimed, so pam_fprintd (in the
//                                      lock's own PAM stack) finds it busy and lets the password through
//   Worker::start(Op::Delete, finger)  deletes one finger's print ("" with Op::DeleteAll: all of them)
//
// Every operation ends with Finished, after the reader is released. Enroll and Delete let polkit ask
// (fprintd's net.reactivated.fprint.device.enroll: the session's polkit prompt); Verify never does
// (the lock is over the screen; fprintd lets an active session verify its own prints).
//
// Status events come only from fprintd's current owner of the name (checked per signal): another
// process on the bus can't fake a match for the lock.
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fprint {

struct Event {
    enum Kind {
        Device,    // the reader: name, scanType ("press" or "swipe"), stages (an enrollment's scans)
        NoDevice,  // no reader, or no fprintd: error says which (a D-Bus error name)
        Fingers,   // the prints enrolled for this user: fingers (fprintd's names)
        Scanning,  // the reader is scanning now (done true) or not (done false): Verify, and Enroll
                   // once polkit let it start
        Status,    // a scan's result (fprintd's: enroll-stage-passed, verify-match, ...), done: the last one
        Error,     // a call failed: error (D-Bus name), message
        Finished,  // the operation is over and the reader released
    } kind = Finished;
    std::string name, scanType, result, error, message;
    std::vector<std::string> fingers;
    int stages = 0;
    bool done = false;
};

class Worker {
public:
    enum class Op { List, Enroll, Verify, Delete, DeleteAll };

    Worker();
    ~Worker();
    Worker(const Worker &) = delete;
    Worker &operator=(const Worker &) = delete;

    int fd() const { return notify_; }
    // Stops the running operation (if any), then starts this one.
    void start(Op op, const std::string &finger = {});
    // Stops the running operation: an enrollment or a scan is stopped, the reader released.
    // Blocks until the thread is gone (fprintd answers in milliseconds; 5 s at most).
    void stop();
    bool running() const { return running_; }
    Op op() const { return op_; }
    void setScanning(bool on);
    // On the caller's thread when fd() is readable: what happened since the last call.
    std::vector<Event> take();

private:
    void run(Op op, std::string finger);
    void post(Event e);

    std::thread thread_;
    std::mutex mu_;
    std::vector<Event> events_;
    std::atomic<bool> stop_{false}, running_{false}, scanning_{true};
    Op op_ = Op::List;
    int notify_ = -1, wake_ = -1;
};

// fprintd's finger names, in the order a picker shows them (the right hand first).
const std::vector<std::string> &fingerNames();
// "right-index-finger" -> "Right index finger".
std::string fingerLabel(const std::string &name);
// A Status result as a sentence for the screen ("" for a result that needs none).
std::string statusText(const std::string &result, bool swipe);
// An Error or NoDevice as a sentence for the screen.
std::string errorText(const std::string &error, const std::string &message);

}  // namespace fprint
