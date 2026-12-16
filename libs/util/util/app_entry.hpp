#pragma once

#include <string>

// What an app says about itself in its desktop entry (the freedesktop
// .desktop file named after its app_id), for the compositor's own use.
namespace stillwater::iface::app_entry {

// The app asks for the shell's app-window glass (`X-MyShell-App=true` in
// its [Desktop Entry]): its windows get the whole-window blur rule the
// shell's own apps get, from their first frame — for an app that can't ask
// through ext-background-effect-v1 (which is how the app SDK asks).
//
// Looked up as <app_id>.desktop in $XDG_DATA_HOME and $XDG_DATA_DIRS
// (applications/), then by shorter app_ids — "myshell-files-picker" finds
// myshell-files.desktop — the first entry found deciding. Answers are kept
// for half a minute, so an app installed while the compositor runs is
// seen at its next window.
bool wantsShellGlass(const std::string &appId);

}  // namespace stillwater::iface::app_entry
