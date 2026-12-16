// sd-bus helpers for the ui_service's readers (services/*.cpp), not a
// general binding: variants of basic types, string and path arrays and byte
// arrays, a{sv} dictionaries, GetAll, async calls with a C++ callback.
#pragma once

#include <systemd/sd-bus.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace stillwater::svc::sdbus {

// A variant's value: numbers in i (and d), strings and paths in s, string
// or path arrays in strs, byte arrays in bytes. type: the D-Bus type's first
// letter ('A' string/path array, 'Y' bytes, 0 skipped).
struct Var {
    char type = 0;
    int64_t i = 0;
    double d = 0;
    std::string s;
    std::vector<std::string> strs;
    std::vector<uint8_t> bytes;
    bool b() const { return i != 0; }
};

// At a 'v': reads it into `v` (skips what Var can't hold).
bool readVar(sd_bus_message *m, Var &v);

// At an a{sv}: fn(name, m) for each entry; fn must read the entry's 'v'
// (readVar, or enter it for a nested dictionary).
template <class F>
bool forEachEntry(sd_bus_message *m, F fn) {
    if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return false;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *name = nullptr;
        sd_bus_message_read_basic(m, 's', &name);
        fn(name ? name : "", m);
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return true;
}

// At an a{sv}: fn(name, Var) for each.
template <class F>
bool readDict(sd_bus_message *m, F fn) {
    return forEachEntry(m, [&](const char *name, sd_bus_message *mm) {
        Var v;
        readVar(mm, v);
        fn(name, v);
    });
}

// At a 'v' holding an a{sv} (MPRIS Metadata): fn(name, Var) for each.
template <class F>
bool readVarDict(sd_bus_message *m, F fn) {
    char type = 0;
    const char *contents = nullptr;
    if (sd_bus_message_peek_type(m, &type, &contents) <= 0 || type != 'v' || !contents || std::strcmp(contents, "a{sv}")) {
        Var skip;
        return readVar(m, skip) && false;
    }
    if (sd_bus_message_enter_container(m, 'v', contents) < 0) return false;
    readDict(m, fn);
    sd_bus_message_exit_container(m);
    return true;
}

// Properties.GetAll(iface): fn(name, m) for each (fn reads the 'v').
template <class F>
bool getAllRaw(sd_bus *bus, const char *dest, const char *path, const char *iface, F fn) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    const int r = sd_bus_call_method(bus, dest, path, "org.freedesktop.DBus.Properties", "GetAll", &err, &reply, "s", iface);
    sd_bus_error_free(&err);
    if (r < 0) return false;
    forEachEntry(reply, fn);
    sd_bus_message_unref(reply);
    return true;
}

// Properties.GetAll(iface): fn(name, Var) for each.
template <class F>
bool getAll(sd_bus *bus, const char *dest, const char *path, const char *iface, F fn) {
    return getAllRaw(bus, dest, path, iface, [&](const char *name, sd_bus_message *m) {
        Var v;
        readVar(m, v);
        fn(name, v);
    });
}

// Properties.Get: false if the call failed.
bool get(sd_bus *bus, const char *dest, const char *path, const char *iface, const char *name, Var &out);

// An async method call whose reply goes to `done(reply, error)` (error
// null on success) on the bus thread. The call is built by `args`
// (append the arguments to the message), may be empty.
using Reply = std::function<void(sd_bus_message *reply, const sd_bus_error *error)>;
bool callAsync(sd_bus *bus, const char *dest, const char *path, const char *iface, const char *member,
               const std::function<int(sd_bus_message *)> &args, Reply done, uint64_t timeoutUs = 25000000);

// A readable reason from a failed call's error.
std::string errorText(const sd_bus_error *e);

}  // namespace stillwater::svc::sdbus
