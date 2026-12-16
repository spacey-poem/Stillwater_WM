// Settings files that survive a slot rollback (docs/updates.md, "State").
//
// Slots roll back binaries, not files. So a change to a file's format that an older build
// couldn't read is never written over the old file: the new build writes `name.vN` beside it,
// and the old build keeps reading `name`. Readers take the newest version they understand.
//
//   const std::string in  = versionedRead(path, kMyVersion);   // read this one (may not exist)
//   const std::string out = versionedWrite(path, kMyVersion);  // write this one
//
// Version 1 is the plain name (every file from before this rule). A first write of version
// N copies nothing: the reader got the old file from versionedRead and converts it in memory.
// Header only: the plugin and the tools (settingsd, files-neo, settings) share it.
#pragma once

#include <filesystem>
#include <string>
#include <system_error>

namespace stillwater {

inline std::string versionedPath(const std::string &base, int version) {
    return version <= 1 ? base : base + ".v" + std::to_string(version);
}

// The newest existing version <= `mine`, else the plain name.
inline std::string versionedRead(const std::string &base, int mine) {
    std::error_code ec;
    for (int v = mine; v > 1; --v) {
        const std::string p = versionedPath(base, v);
        if (std::filesystem::exists(p, ec)) return p;
    }
    return base;
}

inline std::string versionedWrite(const std::string &base, int mine) { return versionedPath(base, mine); }

}  // namespace stillwater
