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

constexpr size_t kMost = 2u << 20;          // the whole (relay.cpp has the same)
constexpr size_t kMostText = 512 * 1024;    // any part

// "theme" app_theme.json; "conf" what the theme and the clock read of TelemetryService.conf; "dark" 0 or 1; "lock-theme" the
// theme file of their lock screen (util/lock_theme.hpp), if it isn't the built-in one; "input" the on-screen keyboard's lines of
// input.conf.
using Parts = std::vector<std::pair<std::string, std::string>>;

std::string pack(const Parts &parts);
// False: not one, or something in it isn't as above.
bool unpack(const std::string &all, Parts &out);
// Lays the file out below `home`, which is emptied first (this makes it: 0700). `dark`: -1 not said.
bool layOut(const std::string &file, const std::string &home, int &dark);

// Where the core's account keeps them: <dir>/people/<uid>. $STILLWATER_DISPLAY_DIR, else /var/lib/stillwater-display.
std::string pathOf(uint32_t uid);

}  // namespace stillwater::look
