// An app's icon file by app id (util/icons.cpp).
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace stillwater::iface {

// A PNG or SVG path, "" if none is found.
std::string iconPathFor(const std::string &appId);
// The same, from this process's own view only (never asks an agent).
std::string iconPathLocal(const std::string &appId);
// The icon an app's window set for itself (xdg-toplevel-icon, the plugin writes it to a file):
// what iconPathFor gives when nothing installed names one ("" path: none again). A change moves
// iconEpoch(), so caches look again.
void setOwnIcon(const std::string &appId, const std::string &path);
// The process behind a Windows program's window ("notepad.exe"), when the plugin knows it (an X11
// window's own client, glue/x11_glue.cpp): its icon is read from that process's exe first, before
// any running process of that name. Thread-safe.
void setExeProcess(const std::string &appId, uint32_t pid);
// An action icon by name (e.g. "window-close-symbolic") from the installed
// themes (Adwaita's symbolic set, then any theme's actions), "" if none.
std::string actionIconPath(const std::string &name);
// What a desktop entry says an app's icon is ("" none): a theme's name, or a path.
std::string iconNameOf(const std::string &appId);
// Icons in place of the apps' own, in this process: asked by iconPathFor on any thread with the app's id, its icon's name and
// its own file ("" none); "" leaves it that one. Null: none again. Moves iconEpoch(). iconPathOwn is always the app's own.
using IconStandIn = std::function<std::string(const std::string &appId, const std::string &iconName, const std::string &own)>;
void setIconStandIn(IconStandIn f);
std::string iconPathOwn(const std::string &appId);
// A named icon from the shell's themes in one index.theme Context ("Places", "MimeTypes",
// "Applications"); an absolute path as is; "" if none. Cached; safe from any thread.
std::string themeIconPath(const std::string &name, const char *context);

// Another account on screen (phase 7, docs/updates.md): its icons are in its home, which this
// process can't read, so what isn't found here is asked of its agent. While agent mode is on, a
// miss is queued (iconAgentTake hands the plugin the queue to send) and returns "" for now; the
// answer (iconAgentAnswer: a path this process can read, "" for none) bumps iconEpoch(), and a
// cache that remembered the miss looks again (shell_ui/base/app_icons.cpp). Thread-safe: the desktop's
// thread looks icons up too. `kind` is "app" (iconPathFor) or a theme context (themeIconPath).
void setIconAgentMode(bool on);  // also forgets the last account's answers
void iconAgentAnswer(const std::string &kind, const std::string &name, const std::string &path);
std::vector<std::pair<std::string, std::string>> iconAgentTake();
uint64_t iconEpoch();
// The installed desktop entries or icon folders changed (an install, an app added or removed:
// svc::Apps' rescan calls it): every cached lookup, hit or miss, is looked up again.
void iconsChanged();

}  // namespace stillwater::iface
