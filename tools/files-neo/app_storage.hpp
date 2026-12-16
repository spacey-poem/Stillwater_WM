// The apps' encrypted storage, seen from Files (docs/storage.md): the system's file manager may
// look into every app's space; apps can't look into each other's.
//
//   Private          Files' own encrypted space (app id dev.stillwater.files), for the person
//   <app name>       each app that has storage, by its package's name
//
// No path reaches a space: stillwater-storaged hands each folder over as a descriptor, which this
// process keeps open and browses as "/proc/self/fd/<n>" (that works in this process only; other
// programs of the person can't follow it while Files isn't dumpable).
#pragma once

#include <string>
#include <vector>

namespace files::appstorage {

inline constexpr const char *kFilesId = "dev.stillwater.files";

struct Space {
    std::string id, name, path;  // path: /proc/self/fd/<n>
    bool own = false;            // Files' own (Private)
};

// The spaces open now (asked again at most every 10 s); none without the daemon, or while locked.
const std::vector<Space> &spaces();
// The space `path` is in (its root or below), else nullptr.
const Space *spaceFor(const std::string &path);

}  // namespace files::appstorage
