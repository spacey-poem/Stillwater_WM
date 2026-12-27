// The status at the top right: battery, and on the greeter the network, read from sysfs (and nmcli for the Wi-Fi's
// name). Cheap enough to read every few seconds from the lock's loop.
#pragma once

#include <string>

namespace lockstatus {

struct Status {
    bool hasBattery = false;
    int percent = 0;        // 0..100
    bool charging = false;  // charging, or full on AC
    bool onAc = false;
    enum Net { None, Wired, Wifi } net = None;
    std::string netName;    // the Wi-Fi network's name ("" when unknown)
    std::string text() const;  // "84% · Wi-Fi HomeNet", for the label beside the icons
    bool operator==(const Status &) const = default;
};

// `network` false: the battery only (no nmcli).
Status read(bool network);

}  // namespace lockstatus
