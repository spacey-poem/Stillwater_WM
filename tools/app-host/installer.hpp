// stillwater-app --install IMAGE [--move]: the system's installer for a package image (.swapp,
// .swplugin; plugins/image.hpp). One window, drawn by the host (the package's code never runs
// here), that asks first:
//
//   Review   the package's name, version, author and description; everything it asks for (each
//            permission in words, the folders it will ask for, the websites it may reach) and its
//            own encrypted storage; Cancel or Install (Update / Reinstall when one is installed)
//   Done     installed into ~/Applications (~/Plugins), turned on with what was shown (the consent
//            Settings would ask for), its storage made; Open, or Close
//   Failed   why, and Close
//
// Files opens an image here (an app opens it the same way). Groundwork for apps as their own kind
// (docs/plugins.md "Installing"): today an application is a plugin package with an app part.
#pragma once

#include <string>

namespace swapp {

class Display;

// The window until it is closed: 0 installed, 1 not (cancelled, failed).
int runInstaller(Display &d, const std::string &image, bool move);

}  // namespace swapp
