#include "store.hpp"
#include "util/machine_config.hpp"
#include "loop.hpp"
#include "util.hpp"

#include <cstdio>
#include <cstdlib>
#include <optional>

#include <sys/inotify.h>
#include <unistd.h>

namespace settingsd {

namespace {
constexpr int64_t kSettleMs = 60;
constexpr uint32_t kMask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MOVED_FROM;

bool fail(std::string *err, std::string why) {
    if (err) *err = std::move(why);
    return false;
}
}

Store::Store(Loop &loop) : loop_(loop) {
    inotify_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_ >= 0) loop_.watch(inotify_, POLLIN, [this](short) { onInotify(); });
    else std::perror("settingsd: inotify");
}

Store::~Store() {
    if (inotify_ >= 0) ::close(inotify_);
}

void Store::addDefaults() {
    const std::string cfg = configHome();
    add("telemetry", telemetryConfPath(), ConfFile::Ini);
    add("power", envOr("MYSHELL_POWER_CONF", cfg + "/myshell/power.conf"), ConfFile::Env);
    add("startup", envOr("MYSHELL_STARTUP_CONF", cfg + "/myshell/startup.conf"), ConfFile::Env);
    // Machine settings (phase 6): their own folder when it exists, else the home's.
    const auto machineOr = [&](const char *file) {
        const std::string m = stillwater::machinePath(file);
        return m.empty() ? cfg + "/myshell/" + file : m;
    };
    add("input", machineOr("input.conf"), ConfFile::Env);
    add("player", cfg + "/myshell/player.conf", ConfFile::Ini);
    add("adaptive", machineOr("adaptive_brightness.conf"), ConfFile::Env);
    add("playermgr", cfg + "/MyShell/PlayerManager.conf", ConfFile::Ini);
}

void Store::add(const std::string &domain, const std::string &path, ConfFile::Format fmt) {
    if (path.empty()) return;
    Domain &d = domains_[domain];
    d.name = domain;
    d.path = path;
    d.file = ConfFile(fmt);
    std::string text;
    if (readFile(path, text)) d.file.parse(text);
    watchDir(d);
}

void Store::watchDir(Domain &d) {
    if (inotify_ < 0) return;
    const std::string dir = dirName(d.path);
    mkdirs(dir);  // a missing folder can't be watched; the file may come later
    d.wd = inotify_add_watch(inotify_, dir.c_str(), kMask);
}

std::vector<std::pair<std::string, std::string>> Store::domains() const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto &[name, d] : domains_) out.emplace_back(name, d.path);
    return out;
}

const std::string *Store::get(const std::string &domain, const std::string &key) const {
    auto it = domains_.find(domain);
    if (it == domains_.end()) return nullptr;
    auto v = it->second.file.values().find(key);
    return v == it->second.file.values().end() ? nullptr : &v->second;
}

std::string Store::get(const std::string &domain, const std::string &key, const std::string &fallback) const {
    const std::string *v = get(domain, key);
    return v ? *v : fallback;
}

bool Store::getBool(const std::string &domain, const std::string &key, bool fallback) const {
    const std::string *v = get(domain, key);
    return v ? parseBool(*v, fallback) : fallback;
}

int Store::getInt(const std::string &domain, const std::string &key, int fallback) const {
    const std::string *v = get(domain, key);
    if (!v || v->empty()) return fallback;
    char *end = nullptr;
    const long n = std::strtol(v->c_str(), &end, 10);
    return end && *end == 0 ? int(n) : fallback;
}

std::vector<std::pair<std::string, std::string>> Store::dump(const std::string &domain, const std::string &prefix) const {
    std::vector<std::pair<std::string, std::string>> out;
    auto it = domains_.find(domain);
    if (it == domains_.end()) return out;
    for (const auto &[k, v] : it->second.file.values())
        if (k.compare(0, prefix.size(), prefix) == 0) out.emplace_back(k, v);
    return out;
}

bool Store::set(const std::string &domain, const std::string &key, const std::string &value, std::string *err) {
    return setMany(domain, {{key, value}}, err);
}

bool Store::setMany(const std::string &domain, const std::vector<std::pair<std::string, std::string>> &kv, std::string *err) {
    auto it = domains_.find(domain);
    if (it == domains_.end()) return fail(err, "no such domain");
    Domain &d = it->second;
    for (const auto &[key, value] : kv) {
        if (!d.file.validKey(key)) return fail(err, "bad key");
        if (value.find_first_of("\n\r") != std::string::npos) return fail(err, "line break in value");
    }

    ConfFile next = d.file;
    std::string text;
    if (readFile(d.path, text)) next.parse(text);  // someone else's edit since stays
    bool same = true;
    for (const auto &[key, value] : kv) {
        const auto v = next.values().find(key);
        if (v != next.values().end() && v->second == value) continue;
        same = false;
        next.set(key, value);
    }
    if (!same && !writeAtomic(d.path, next.text())) return fail(err, "cannot write " + d.path);
    apply(d, std::move(next));
    return true;
}

bool Store::unset(const std::string &domain, const std::string &key, std::string *err) {
    auto it = domains_.find(domain);
    if (it == domains_.end()) return fail(err, "no such domain");
    Domain &d = it->second;
    ConfFile next = d.file;
    std::string text;
    if (readFile(d.path, text)) next.parse(text);
    if (!next.remove(key)) {
        apply(d, std::move(next));
        return true;
    }
    if (!writeAtomic(d.path, next.text())) return fail(err, "cannot write " + d.path);
    apply(d, std::move(next));
    return true;
}

int Store::listen(Listener fn) {
    const int id = nextListener_++;
    listeners_[id] = std::move(fn);
    return id;
}

void Store::unlisten(int id) { listeners_.erase(id); }

void Store::apply(Domain &d, ConfFile next) {
    const auto old = d.file.values();
    d.file = std::move(next);
    const auto &now = d.file.values();
    std::vector<std::pair<std::string, const std::string *>> changes;
    for (const auto &[k, v] : now) {
        auto o = old.find(k);
        if (o == old.end() || o->second != v) changes.emplace_back(k, &v);
    }
    for (const auto &[k, v] : old)
        if (!now.count(k)) changes.emplace_back(k, nullptr);
    if (changes.empty()) return;
    // Copies: a listener may set() and so replace d.file under the pointers.
    std::vector<std::pair<std::string, std::optional<std::string>>> copies;
    for (const auto &[k, v] : changes) copies.emplace_back(k, v ? std::optional<std::string>(*v) : std::nullopt);
    const std::string name = d.name;
    auto listeners = listeners_;
    for (const auto &[k, v] : copies)
        for (auto &[id, fn] : listeners) fn(name, k, v ? &*v : nullptr);
}

void Store::reload(Domain &d) {
    ConfFile next = d.file;
    std::string text;
    if (readFile(d.path, text)) next.parse(text);
    else next.parse("");
    apply(d, std::move(next));
}

void Store::reloadAll() {
    for (auto &[name, d] : domains_) reload(d);
}

void Store::onInotify() {
    alignas(inotify_event) char buf[4096];
    for (;;) {
        const ssize_t n = ::read(inotify_, buf, sizeof buf);
        if (n <= 0) break;
        for (char *p = buf; p < buf + n;) {
            auto *ev = reinterpret_cast<inotify_event *>(p);
            p += sizeof(inotify_event) + ev->len;
            if (!ev->len) continue;
            const std::string file = ev->name;
            for (auto &[name, d] : domains_) {
                if (d.wd != ev->wd || baseName(d.path) != file) continue;
                if (d.pending) loop_.cancel(d.pending);
                const std::string key = name;
                d.pending = loop_.timer(kSettleMs, [this, key] {
                    auto it = domains_.find(key);
                    if (it == domains_.end()) return;
                    it->second.pending = 0;
                    reload(it->second);
                });
            }
        }
    }
}

}  // namespace settingsd
