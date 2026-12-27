// A person's look before they have signed in (docs/split-plan.md, section 16): what the login screen needs to be their lock
// screen. Their interface makes it (glue/login_look_glue.cpp), the core, in an account of its own, keeps it as it came and
// unread (plugin/split/relay.cpp: people/<uid>), and the login screen (tools/lock --greeter) lays it out as a small home folder
// that everything reads as if it were theirs.
//
// One file: "stillwater-look 1", a line "<name> <bytes>" for each part, an empty line, the parts. The names are the ones below and
// no others: a look says what is in a file, never where it goes.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace stillwater::look {

constexpr size_t kMost = 24u << 20;         // the whole
constexpr size_t kMostText = 512 * 1024;    // any part but a package

// "theme" app_theme.json; "conf" what the theme and the clock read of TelemetryService.conf; "dark" 0 or 1; and for a plugin's lock
// screen: "lock" lock_screen.conf, "plugins" plugins.json, "settings:<package>" its settings, "package.swplugin" / "package.swapp" its image.
using Parts = std::vector<std::pair<std::string, std::string>>;

std::string pack(const Parts &parts);
// False: not one, or something in it isn't as above.
bool unpack(const std::string &all, Parts &out);
// Lays the file out below `home`, which is emptied first (this makes it: 0700). `dark`: -1 not said.
bool layOut(const std::string &file, const std::string &home, int &dark);

// Where the core's account keeps them: <dir>/people/<uid>. $STILLWATER_DISPLAY_DIR, else /var/lib/stillwater-display.
std::string pathOf(uint32_t uid);

}  // namespace stillwater::look
