// What the core's side (relay.cpp) and a person's own process (person.cpp) say to each other, in wire.hpp's
// records, when the core is the display manager (docs/split-plan.md, section 15).
#ifndef STILLWATER_SPLIT_PERSON_HPP
#define STILLWATER_SPLIT_PERSON_HPP

#include "wire.hpp"

namespace split {

// Head::picked is the number of what it is about.
enum PersonFn : uint32_t {
    // the core's
    P_RUN = 0x5000,  // an interface: its socket, its plugin, its program (three descriptors)
    P_KILL,          // that interface
    P_SPAWN,         // uint32: told of its end; a descriptor for its stdin, or none; the command
    P_SIGNAL,        // int32
    P_LISTEN,        // a path, below XDG_RUNTIME_DIR if it isn't absolute
    P_BEGIN,         // the session's setup, once the interface is up
    P_BYE,           // signed out
    P_KEEP,          // a string to keep, unread, for the core after this one: each takes the place of the last
    P_TAKEN,         // that P_CLIENT is the core's now
    // the person's
    P_READY,      // its Wayland socket's name
    P_STARTED,    // uint32: of a P_RUN or P_SPAWN; 0: it couldn't be started
    P_EXIT,       // int32: as ms_module.process_exit
    P_LISTENING,  // a descriptor, or none
    P_CLIENT,     // uint32: enum ms_client_kind; the connection; its program
    P_KEPT,       // to a new core, before P_READY: the last P_KEEP
};

constexpr int kPersonFd = 3;

}  // namespace split

#endif
