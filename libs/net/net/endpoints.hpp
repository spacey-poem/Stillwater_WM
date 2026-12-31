// Every address Stillwater's own parts contact, by name (docs/network.md). The broker (system/net) lets a part reach what
// its endpoint says and nothing else, and Settings lists them. A part that needs the internet gets a line here first.
#pragma once

#include <string_view>

namespace stillwater::net {

struct Endpoint {
    const char *id;
    const char *title;
    const char *purpose;
    const char *hosts;  // space separated; "*": any on the internet (the addresses come from the person or from what plays); "": connects to none
    bool lan;           // may be in the local network too, and without encryption
    const char *replace;  // it can have another server: what kind of address that takes ("": it can't)
};

inline constexpr Endpoint kEndpoints[] = {
    {"maps.tiles", "Map pictures", "The map in Settings > Location", "tile.openstreetmap.org basemaps.cartocdn.com tile.opentopomap.org", false, "A map tile server, with {z}, {x} and {y} where they go"},
    {"location.lookup", "Location by Wi-Fi", "Finds where you are from the Wi-Fi networks around you", "api.beacondb.net www.googleapis.com", false, "A server that speaks the Ichnaea (Mozilla Location Service) protocol"},
    {"timezone.lookup", "Time zone", "Finds the time zone once, on a new computer", "geoip.fedoraproject.org geoip.ubuntu.com", false, "A server that answers with JSON that has a time_zone"},
    {"packs.download", "Plugin downloads", "Dictionaries and the like a language pack names, when you ask for them", "*", false, ""},
    {"calendar.feeds", "Calendars", "The calendars you added", "*", true, ""},
    {"media.art", "Album covers", "The cover of what is playing", "*", true, ""},
    {"media.storyboards", "Video previews", "The small pictures over a video's seek bar", "*", true, ""},
    {"agent.model", "The agent's model", "The server you chose in Settings > Automation > Agent; not Claude, which its own command reaches", "*", true, ""},
    {"lan.find", "Finding devices", "Lists the servers on your network when you pick one for an app", "", true, ""},
};

constexpr const Endpoint *endpoint(std::string_view id) {
    for (const Endpoint &e : kEndpoints)
        if (id == e.id) return &e;
    return nullptr;
}

}  // namespace stillwater::net
