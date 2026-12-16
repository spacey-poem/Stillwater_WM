#pragma once

// Which app wrote each file, for "Downloaded by" / "Saved by", the Source column on the Recent
// page and the New downloads cards (the QML Files app's TrackerIndex). It reads the file
// tracker's database, $XDG_DATA_HOME/MyShell/TelemetryService/downloaded_files.json, written by
// the shell's FileTracker or myshell-settingsd's files service, and resolves each entry to an
// installed app through util/file_attribution.hpp.
//
// poll() re-reads the file when its mtime changed (the app calls it about once a second);
// lookups are cached until then.

#include "util/file_attribution.hpp"
#include "util/json.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace files {

class TrackerIndex {
public:
    static TrackerIndex &instance();

    // True when the database changed since the last call (the views then refresh).
    bool poll();

    // The writer of path (or of its canonical path); an empty name when nobody tracked it.
    const stillwater::attribution::Writer &writerFor(const std::string &path);

private:
    TrackerIndex();

    std::string path_;
    int64_t mtimeNs_ = -2;
    stillwater::json::Value db_;
    std::unordered_map<std::string, stillwater::attribution::Writer> resolved_;
};

}  // namespace files
