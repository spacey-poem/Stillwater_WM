#pragma once
// Which programs are started behind the go-between (crates/between, docs/split-plan.md section 18), so that their windows stay
// over a new core. Only where a core may be followed by another: the core as the display manager.
//
// Every one, but for those it can do nothing for (keep_apps.cpp). ~/.config/stillwater/keep_apps.conf, one a line, says
// otherwise: a desktop id with - before it ("-org.gnome.Nautilus.desktop"): not this one; without: this one whatever it is; -*:
// none but those named. Files' service the session starts so itself (data/stillwater-session).

#include <string>

namespace stillwater::iface {

// `conf` is the file's text; `exec` the entry's command line. Never a Flatpak (its sandbox makes a connection of its own kind) nor
// a snap (its sandbox lets it at no socket of ours: it is an X11 program here, and those stay anyway).
bool keepsOver(const std::string &conf, const std::string &desktopId, const std::string &exec);

// The process behind a window whose connection is the go-between's; 0: it isn't.
unsigned programBehind(unsigned pid);

}  // namespace stillwater::iface
