// Files and folders somebody else may change (Settings, an install, the person by hand), told by the kernel (inotify) instead
// of looked at every second. It says only that something changed: whoever cares compares its own stamps, so a needless word
// costs one look. What isn't there yet is watched for in the nearest folder that is. Knows no core: `parts/file_watch_test.cpp`.
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

namespace stillwater::iface {

class FileWatch {
public:
    struct Want {
        std::string path;
        bool folder = false;  // anything in it (not below), else this one file
    };

    FileWatch();
    ~FileWatch();
    FileWatch(const FileWatch &) = delete;
    FileWatch &operator=(const FileWatch &) = delete;

    int fd() const { return fd_; }  // readable: call read()
    // All there is to watch, in place of what was. Again after a change: a folder may have come, gone or been replaced.
    void set(const std::vector<Want> &wants);
    // What came since: true if any of it was about something wanted.
    bool read();
    // The kernel gives no (more) watches: look every second, as if there were none of this.
    bool blind() const { return fd_ < 0 || full_; }
    size_t folders() const { return names_.size(); }

private:
    using Names = std::set<std::string>;  // "": any
    int fd_ = -1;
    bool full_ = false;
    std::map<int, Names> names_;  // by watch
};

}  // namespace stillwater::iface
