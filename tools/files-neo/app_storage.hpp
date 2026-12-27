// The apps' encrypted storage, as Files needs it (docs/storage.md): only to show an app's stack, whose
// items are files in that app's space. It isn't a place: no space is listed in the sidebar, and none is
// opened until a stack of its app is shown.
//
// No path reaches a space: stillwater-storaged hands the folder over as a descriptor, which this
// process keeps open and reads as "/proc/self/fd/<n>" (that works in this process only; other
// programs of the person can't follow it while Files isn't dumpable).
#pragma once

#include <string>

namespace files::appstorage {

struct Space {
    std::string id, name, path;  // the app's id and name; path: /proc/self/fd/<n>
};

// App `id`'s space, opened now if it wasn't; nullptr without the daemon, or while locked. A failure is
// remembered for 10 s. The pointer holds until the next call of open() or closeIfLocked().
const Space *open(const std::string &id);
// Lets go of the open ones once storage is locked (asked at most every 10 s, and only while one is open).
void closeIfLocked();
// The open space `path` is in (its root or below), else nullptr.
const Space *spaceFor(const std::string &path);

}  // namespace files::appstorage
