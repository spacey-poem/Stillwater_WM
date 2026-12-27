// Whose traffic it is that the network broker names ("maps.tiles", "app:<package>"; docs/network.md), for lists of apps.
#pragma once

#include <string>

namespace stillwater::plugins {

struct NetName {
    std::string key, name, appId, icon;
};
// A package under its own name; Stillwater's own parts together, as "Stillwater". Reads the packages: keep the answer.
NetName netName(const std::string &who);

}  // namespace stillwater::plugins
