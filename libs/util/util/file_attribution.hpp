#pragma once

// Which installed app wrote a file, from its entry in the file tracker's
// downloaded_files.json (the shell's system/filetracker.cpp, or
// myshell-settingsd's files service): the MyShell repo's
// system/fileattribution.cpp without Qt, with its own .desktop lookup.
// Shared by settingsd (download notifications) and files-neo ("Downloaded by").
//
// Safe from any thread: the desktop index is behind a mutex.

#include "util/json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace stillwater::attribution {

struct App {
    std::string id;    // "org.gnome.TextEditor.desktop"
    std::string name;  // "Text Editor"
    std::string icon;  // the Icon= value: a theme name or an absolute path
};

// The applications/ folders, most important first: $XDG_DATA_HOME, $XDG_DATA_DIRS, and the
// flatpak exports when the environment doesn't list them.
std::vector<std::string> applicationDirs();

// An installed app by desktop id ("x.desktop", or a bare id / executable name), ignoring case,
// then by its Name (AppCatalog::findLoose). The index is rebuilt when it's 30 s old.
std::optional<App> findApp(const std::string &id);

// firefoxpwa: a profile's first site names its desktop file (FFPWA-<site>.desktop).
std::string firefoxPwaSiteId(const std::string &profileUlid);

// FileAttribution::writerApp: the PWA (Chrome's app id + profile, firefoxpwa's profile), the
// desktop_id the browser history named, the flatpak, else the executable name.
std::optional<App> writerApp(const json::Value &entry);

// When no app is found: the flatpak id, else the process name.
std::string fallbackName(const json::Value &entry);

// What the Files app shows (TrackerIndex::writerFor): the name (the fallback capitalised),
// the icon, when it was written and the page it came from.
struct Writer {
    std::string name, icon, sourceUrl;
    int64_t timeMs = 0;  // 0 when the entry has no timestamp
};
Writer describe(const json::Value &entry);

// "2026-11-22T10:15:03" (local) or with a zone ("Z", "+01:00"), as ms since the epoch; 0 when not.
int64_t parseIsoMs(const std::string &iso);

// "https://www.example.com/a/b" -> "www.example.com"; "" when there's no host.
std::string hostOf(const std::string &url);

}  // namespace stillwater::attribution
