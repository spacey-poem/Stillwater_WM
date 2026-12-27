// The sound cards, cameras and gamepads (what udev's `uaccess` gives the person at a seat) of whoever is on
// screen, with a core that is the display manager (docs/split-plan.md, section 16). Their sessions have no seat,
// so logind gives them none; this does, by access list, and moves them when somebody else comes on screen:
//   - /run/myshell/devices says whose they are now. 74-stillwater-person.rules runs `myshell-userswitchd --device
//     NODE` for one plugged in, or set up again by udev, after which its list is as at the start
//   - each person's WirePlumber, which holds the cards, the cameras and Bluetooth for them, runs only while they have
//     the devices. Their PipeWire goes on: players stay connected to it, silent, and go on when it is back
//   - a program that opened a card or camera itself keeps it open whatever the list says: it is ended
#pragma once

#include <string>
#include <sys/types.h>
#include <vector>

namespace devices {

struct Person {
    std::string name;
    uid_t uid = 0;
};

// They are `to`'s now (null: nobody's); `everybody` is who is signed in. The lists change before this returns, the
// rest goes on by itself.
void give(const Person *to, const std::vector<Person> &everybody);
bool has(uid_t uid);
int plugged(const char *node);  // --device NODE

}  // namespace devices
