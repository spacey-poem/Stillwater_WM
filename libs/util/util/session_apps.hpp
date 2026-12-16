// Apps that exist only while this session runs: the enabled plugin packages' apps (docs/plugins.md
// "Apps: in the app list"). They are never written to an applications folder (no .desktop file
// anywhere), so another desktop on the same account (GNOME, KDE) never lists them; this session's
// app list (services/apps.hpp), its icon lookup (util/icons.hpp) and its own clients (the
// myshell-apps-v1 protocol, plugin protocols/session_apps.cpp) read them from here.
//
// One list per process, replaced whole by the interface layer when the enabled packages change.
// Thread-safe: the app scan and icon lookups run on threads of their own.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::iface {

struct SessionApp {
    std::string id;       // the app id its windows carry: "sw.<package id>.<app id>"
    std::string package;  // the package id
    std::string app;      // the manifest's apps[].id
    std::string name;     // the app's title
    std::string comment;  // the package's description
    std::string icon;     // an icon file (PNG or SVG), "" none
    std::string exec;     // a shell command that starts it (/bin/sh -c)
};

void setSessionApps(std::vector<SessionApp> apps);
std::vector<SessionApp> sessionApps();
// Bumped by each setSessionApps that changed the list.
uint64_t sessionAppsVersion();
// The app with this app id ("sw.a.b", or "sw.a.b.desktop"); false if none.
bool findSessionApp(const std::string &id, SessionApp &out);

}  // namespace stillwater::iface
