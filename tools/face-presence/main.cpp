// stillwater-face-presence: one look through the IR camera (Visage) just before the screen dims.
// Exit 0 if the account's own face is there, 1 if not (or nothing can look: no daemon, no faces,
// a lock already up). The idle ladder (data/stillwater-autostart) runs it a little before the dim
// step and, on 0, tells the compositor `activity`, which restarts every idle timer: someone at
// the machine keeps it awake. It never unlocks anything and never talks to the lock.
#include "util/face.hpp"

#include <poll.h>
#include <pwd.h>
#include <unistd.h>

int main() {
    const passwd *pw = getpwuid(getuid());
    if (!pw || !pw->pw_name) return 1;
    face::Worker w;
    w.start(pw->pw_name);
    for (;;) {
        pollfd p{w.fd(), POLLIN, 0};
        if (poll(&p, 1, 15000) <= 0) return 1;  // Visage's own limit is a few seconds
        for (const face::Event &e : w.take()) {
            if (e.kind == face::Event::Match) return 0;
            if (e.kind == face::Event::Miss || e.kind == face::Event::Error) return 1;
        }
    }
}
