#include "util/account.hpp"

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <unistd.h>

namespace stillwater::account {

namespace {
std::mutex mu;
bool haveCurrent = false;
Paths cur;
std::atomic<uint64_t> gen{0};

std::string env(const char *name) {
    const char *v = std::getenv(name);
    return v && *v ? std::string(v) : std::string();
}
std::string orDefault(const std::string &v, const std::string &home, const char *rel) {
    if (!v.empty()) return v;
    return home.empty() ? std::string() : home + rel;
}
}  // namespace

Paths primary() {
    Paths p;
    p.uid = static_cast<uint32_t>(::getuid());
    p.home = env("HOME");
    p.config = orDefault(env("XDG_CONFIG_HOME"), p.home, "/.config");
    p.data = orDefault(env("XDG_DATA_HOME"), p.home, "/.local/share");
    p.state = orDefault(env("XDG_STATE_HOME"), p.home, "/.local/state");
    p.cache = orDefault(env("XDG_CACHE_HOME"), p.home, "/.cache");
    return p;
}

Paths mirrored(uint32_t uid, const std::string &home) {
    Paths p;
    p.uid = uid;
    p.home = home;
    p.config = home + "/.config";
    p.data = home + "/.local/share";
    p.state = home + "/.local/state";
    p.cache = home + "/.cache";
    p.mirror = true;
    return p;
}

Paths current() {
    std::lock_guard<std::mutex> l(mu);
    if (!haveCurrent) {
        cur = primary();
        haveCurrent = true;
    }
    return cur;
}

void setCurrent(const Paths &p) {
    {
        std::lock_guard<std::mutex> l(mu);
        cur = p;
        haveCurrent = true;
    }
    gen.fetch_add(1);
}

uint64_t generation() { return gen.load(); }

std::string home() { return current().home; }
std::string configHome() { return current().config; }
std::string dataHome() { return current().data; }
std::string stateHome() { return current().state; }
std::string cacheHome() { return current().cache; }

}  // namespace stillwater::account
