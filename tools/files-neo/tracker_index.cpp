#include "tracker_index.hpp"

#include <sys/xattr.h>

#include <climits>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace files {

namespace json = stillwater::json;

TrackerIndex &TrackerIndex::instance() {
    static TrackerIndex index;
    return index;
}

TrackerIndex::TrackerIndex() {
    // The shell's AppDataLocation (org MyShell, app TelemetryService).
    const char *x = std::getenv("XDG_DATA_HOME");
    const char *h = std::getenv("HOME");
    const std::string data = x && *x ? std::string(x) : std::string(h ? h : "") + "/.local/share";
    path_ = data + "/MyShell/TelemetryService/downloaded_files.json";
    poll();
}

bool TrackerIndex::poll() {
    struct stat st{};
    const int64_t m = ::stat(path_.c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : -1;
    if (m == mtimeNs_) return false;
    mtimeNs_ = m;
    std::ifstream in(path_, std::ios::binary);
    std::ostringstream ss;
    if (in) ss << in.rdbuf();
    // Written whole and renamed into place by both writers: a half-read is a parse error, kept out.
    json::Value v = json::parse(ss.str());
    if (m >= 0 && !v.isObject()) return false;
    db_ = v.isObject() ? std::move(v) : json::Value{};
    resolved_.clear();
    return true;
}

const stillwater::attribution::Writer &TrackerIndex::writerFor(const std::string &path) {
    if (auto it = resolved_.find(path); it != resolved_.end()) return it->second;
    stillwater::attribution::Writer w;
    if (db_.isObject()) {
        const json::Value *e = db_.get(path);
        if (!e) {
            char buf[PATH_MAX];
            if (::realpath(path.c_str(), buf) && path != buf) e = db_.get(buf);
        }
        if (e) w = stillwater::attribution::describe(*e);
    }
    if (w.name.empty()) {
        // Moved out of the tracked folders (or copied): the entry the tracker wrote onto the file
        char buf[4096];
        const ssize_t n = ::getxattr(path.c_str(), "user.stillwater.source", buf, sizeof buf);
        if (n > 0) {
            const auto v = stillwater::json::parse(std::string(buf, size_t(n)));
            if (v.isObject()) w = stillwater::attribution::describe(v);
        }
    }
    return resolved_.emplace(path, std::move(w)).first->second;
}

}  // namespace files
