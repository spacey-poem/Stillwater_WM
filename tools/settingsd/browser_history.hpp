// Which browser, and which of its installed web apps, downloaded a file, from the browser's
// own download records (the MyShell repo's system/browserhistory.cpp, on the SQLite C API).
// Neither browser tags the file itself on Linux, but both keep a history per profile:
//
//   Chromium family  <config>/<profile>/History, table downloads: the target path, the tab's
//                    url, and by_web_app_id: the installed PWA whose window started it, which a
//                    process scan can't tell apart (every PWA shares the browser process).
//   Firefox family   <profile>/places.sqlite, moz_annos downloads/destinationFileURI and
//                    downloads/metaData. firefoxpwa gives each web app its own profile, so the
//                    profile a record is in names the app.
//
// Both databases are open in a running browser, so they're read without taking a lock:
// Chrome's in place as immutable (its rollback journal leaves only committed data in the main
// file), Firefox's from a private copy of the db and its WAL when a read-only open is refused.
// Chrome commits History in batches every several seconds, so a download that just finished
// may not be in it yet: the caller retries.
//
// Blocking (each source is a query of a few ms): the files service calls it on its worker.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace settingsd::history {

struct Download {
    std::string path;          // canonical
    std::string sourceUrl;     // the page (Chrome) or file url (Firefox) it came from
    std::string browser;       // process name, for when no desktop entry resolves
    std::string desktopId;     // the app to credit: the PWA's entry, else the browser's own
    std::string chromeAppId;   // a Chromium PWA download
    std::string chromeProfileDir;
    std::string firefoxProfileUlid;  // a firefoxpwa download
    int64_t endMs = 0;         // when it finished, ms since the epoch
};

// The finished download that produced path, ending within a couple of minutes of mtimeMs (the
// file's own mtime), so an older download that once had the same name can't claim it.
// family: "crdownload" reads Chromium browsers only, "part" Firefox ones only, "" both.
std::optional<Download> lookup(const std::string &path, int64_t mtimeMs, const std::string &family = {});

// Every finished download recorded since sinceMs, newest first.
std::vector<Download> since(int64_t sinceMs);

// Whether a record's finish time and a file's mtime describe the same write.
bool matchesMtime(const Download &d, int64_t mtimeMs);

// A browser's process name ("chrome", "firefox", ...): a caught writer that is one may be
// refined by the history; any other process knows better.
bool isBrowserComm(const std::string &comm);

}  // namespace settingsd::history
