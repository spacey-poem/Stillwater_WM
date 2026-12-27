// The login screen's view, before anybody has signed in, runs as the display's account: what holds a plugin then is not the WASM
// sandbox alone. This shuts the whole process off, for good, before it reads a byte of the package.
#pragma once

#include <string>

namespace lockview {

// From here on: files are read from the system's folders and `home`, written in home/.cache only, besides the graphics card; no
// program is started, no socket made, no other process touched. "" or why it couldn't be done (don't go on then).
// Call it with no other thread running.
std::string confine(const std::string &home);

}  // namespace lockview
