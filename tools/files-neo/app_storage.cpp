#include "app_storage.hpp"

#include "plugins/package.hpp"
#include "plugins/storage_client.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <sys/prctl.h>
#include <unistd.h>

namespace files::appstorage {

namespace sto = stillwater::storage;
namespace plugins = stillwater::plugins;

namespace {

std::map<std::string, int> held;  // app id -> its folder's descriptor, kept while Files runs
std::vector<Space> shown;
int64_t askedAt = -1;

int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int folderOf(const std::string &id) {
    if (auto it = held.find(id); it != held.end()) {
        if (::fcntl(it->second, F_GETFD) >= 0) return it->second;
        held.erase(it);
    }
    std::string why;
    const int fd = sto::openApp(id, why);
    if (fd < 0) return -1;
    held[id] = fd;
    // While it holds them, other programs of this person can't reach them through /proc/<pid>/fd.
    const char *keep = std::getenv("STILLWATER_APP_DUMPABLE");
    if (!keep || std::strcmp(keep, "1") != 0) ::prctl(PR_SET_DUMPABLE, 0);
    return fd;
}

}  // namespace

const std::vector<Space> &spaces() {
    const int64_t now = nowMs();
    if (askedAt >= 0 && now - askedAt < 10000) return shown;
    askedAt = now;
    shown.clear();
    if (sto::state() != sto::State::Unlocked) {
        for (auto &[id, fd] : held) ::close(fd);  // locked: the folders are going away
        held.clear();
        return shown;
    }
    std::string why;
    std::vector<std::string> ids = sto::listApps(why);
    if (std::find(ids.begin(), ids.end(), kFilesId) == ids.end()) ids.insert(ids.begin(), kFilesId);  // made on first use
    static std::map<std::string, std::string> names;  // package names: read again only for an id not seen yet
    if (std::any_of(ids.begin(), ids.end(), [](const std::string &id) { return id != kFilesId && !names.count(id); })) {
        for (const auto &p : plugins::discover()) names[p.manifest.id] = p.manifest.name.empty() ? p.manifest.id : p.manifest.name;
        for (const auto &id : ids) names.emplace(id, id);
    }
    for (const auto &id : ids) {
        const int fd = folderOf(id);
        if (fd < 0) continue;
        Space s;
        s.id = id;
        s.own = id == kFilesId;
        s.name = s.own ? "Private" : names.count(id) ? names[id] : id;
        s.path = "/proc/self/fd/" + std::to_string(fd);
        shown.push_back(std::move(s));
    }
    std::stable_sort(shown.begin() + (shown.empty() || !shown.front().own ? 0 : 1), shown.end(),
                     [](const Space &a, const Space &b) { return a.name < b.name; });
    return shown;
}

const Space *spaceFor(const std::string &path) {
    for (const auto &s : shown)
        if (path == s.path || (path.size() > s.path.size() && path.compare(0, s.path.size(), s.path) == 0 && path[s.path.size()] == '/'))
            return &s;
    return nullptr;
}

}  // namespace files::appstorage
