#include "app_storage.hpp"

#include "plugins/package.hpp"
#include "plugins/storage_client.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sys/prctl.h>
#include <unistd.h>

namespace files::appstorage {

namespace sto = stillwater::storage;
namespace plugins = stillwater::plugins;

namespace {

struct Held {
    Space space;
    int fd = -1;
};
std::map<std::string, Held> held;       // by app id
std::map<std::string, int64_t> failed;  // app id -> when it couldn't be opened
int64_t askedAt = -1;

int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string nameOf(const std::string &id) {
    for (const auto &p : plugins::discover())
        if (p.manifest.id == id && !p.manifest.name.empty()) return p.manifest.name;
    return id;
}

}  // namespace

const Space *open(const std::string &id) {
    closeIfLocked();
    if (auto it = held.find(id); it != held.end()) return &it->second.space;
    const int64_t now = nowMs();
    if (auto it = failed.find(id); it != failed.end() && now - it->second < 10000) return nullptr;
    std::string why;
    const int fd = sto::openApp(id, why);
    if (fd < 0) {
        failed[id] = now;
        return nullptr;
    }
    failed.erase(id);
    // While it holds them, other programs of this person can't reach them through /proc/<pid>/fd.
    const char *keep = std::getenv("STILLWATER_APP_DUMPABLE");
    if (!keep || std::strcmp(keep, "1") != 0) ::prctl(PR_SET_DUMPABLE, 0);
    if (held.empty()) askedAt = now;
    Held &h = held[id];
    h.fd = fd;
    h.space = {id, nameOf(id), "/proc/self/fd/" + std::to_string(fd)};
    return &h.space;
}

void closeIfLocked() {
    if (held.empty()) return;
    const int64_t now = nowMs();
    if (now - askedAt < 10000) return;
    askedAt = now;
    if (sto::state() == sto::State::Unlocked) return;
    for (auto &[id, h] : held) ::close(h.fd);
    held.clear();
}

const Space *spaceFor(const std::string &path) {
    for (const auto &[id, h] : held) {
        const std::string &root = h.space.path;
        if (path == root || (path.size() > root.size() && path.compare(0, root.size(), root) == 0 && path[root.size()] == '/'))
            return &h.space;
    }
    return nullptr;
}

}  // namespace files::appstorage
