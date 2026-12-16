// An sd-bus connection driven by the Loop: its fd is watched with the
// events and timeout sd-bus asks for, and it is processed before every
// poll. Method calls made with sd_bus_call are capped at 3 s so a stuck
// service never stalls the daemon past the supervisor's hang timeout.
#pragma once

#include <systemd/sd-bus.h>

#include <functional>
#include <string>

namespace settingsd {

class Loop;

class Bus {
public:
    enum Kind { System, Session };
    Bus(Loop &loop, Kind kind);
    ~Bus();
    Bus(const Bus &) = delete;
    Bus &operator=(const Bus &) = delete;

    sd_bus *get() const { return bus_; }
    explicit operator bool() const { return bus_ != nullptr; }

    // A signal match (sd_bus_match_signal_async); the slot lives with the bus.
    // fn gets the message positioned at its first argument.
    bool onSignal(const char *sender, const char *path, const char *iface, const char *member,
                  std::function<void(sd_bus_message *)> fn);

    // NameOwnerChanged for `name` (also unique names): fn(old, new).
    bool onOwnerChanged(const std::string &name, std::function<void(const std::string &, const std::string &)> fn);

    bool nameHasOwner(const std::string &name);

private:
    int64_t prePoll();
    // The connection closed (the bus went away): its fd would report a hang-up on every poll.
    void lost();
    Loop &loop_;
    Kind kind_;
    sd_bus *bus_ = nullptr;
    int watch_ = -1;
    bool closed_ = false;
};

}  // namespace settingsd
