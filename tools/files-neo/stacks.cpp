#include "stacks.hpp"

#include "fsguard.hpp"
#include "util/json.hpp"

#include <signal.h>
#include <sys/stat.h>
#include <cerrno>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <sstream>

namespace files {
namespace fs = std::filesystem;
namespace json = stillwater::json;

namespace {

std::string nowIso() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &tm);
    return buf;
}

std::string newId() {
    static std::mt19937_64 rng{std::random_device{}() ^ (uint64_t(::getpid()) << 32) ^ uint64_t(std::time(nullptr))};
    uint64_t v = rng();
    std::string s;
    do {
        s += "0123456789abcdefghijklmnopqrstuvwxyz"[v % 36];
        v /= 36;
    } while (v);
    std::reverse(s.begin(), s.end());
    return s;
}

std::string baseName(const std::string &path) { return path.substr(path.rfind('/') + 1); }

std::string folderOf(const std::string &path) {
    const size_t slash = path.rfind('/');
    return slash != std::string::npos && slash > 0 ? path.substr(0, slash) : std::string("/");
}

size_t utf8Length(const std::string &s) {
    size_t n = 0;
    for (const unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

// The first n characters
std::string utf8Left(const std::string &s, size_t n) {
    size_t chars = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80 && chars++ == n) return s.substr(0, i);
    }
    return s;
}

std::string trimmed(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Runs of white space as one space, none at the ends (QString::simplified)
std::string simplified(const std::string &s) {
    std::string out;
    bool space = false;
    for (const char c : s) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { space = !out.empty(); continue; }
        if (space) out += ' ', space = false;
        out += c;
    }
    return out;
}

// A folder? Asked with a bound (fsguard): a mount that stopped answering says "a file"
bool isDir(const std::string &p) {
    return fsguard::call(p, false, [p] { std::error_code ec; return fs::is_directory(p, ec); }, 300);
}

std::string lowerAscii(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

std::string readText(const fs::path &p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// The process an app's file was written by still runs (one that was killed leaves its file)
bool running(const json::Value &root) {
    const json::Value *v = root.get("pid");
    const pid_t pid = v && v->kind == json::Value::Number ? pid_t(v->n) : 0;
    return pid > 0 && (::kill(pid, 0) == 0 || errno == EPERM);
}

}  // namespace

std::string StackStore::defaultFile() {
    const char *x = std::getenv("XDG_DATA_HOME");
    const char *h = std::getenv("HOME");
    const std::string data = (x && *x == '/') ? std::string(x) : std::string(h ? h : "/tmp") + "/.local/share";
    return data + "/myshell/stacks.json";
}

std::string StackStore::defaultAppDir() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return rt && *rt == '/' ? std::string(rt) + "/stillwater/app-stacks" : std::string();
}

StackStore::StackStore(std::string file, std::string appDir) : file_(std::move(file)), appDir_(std::move(appDir)) {
    load();
    stamp();
    loadApps();
    appStamp_ = appStamp();
}

bool StackStore::Stack::takes(const std::string &mime) const {
    for (const std::string &a : accepts) {
        if (a == "*/*" || a == "*" || a == mime) return true;
        if (a.size() > 2 && a.compare(a.size() - 2, 2, "/*") == 0 && mime.compare(0, a.size() - 1, a, 0, a.size() - 1) == 0) return true;
    }
    return false;
}

// Each file's mtime and size, and their names, folded into one number: any publish changes it
int64_t StackStore::appStamp() const {
    if (appDir_.empty()) return -1;
    std::error_code ec;
    int64_t h = 1469598103934665603LL;
    auto mix = [&](int64_t v) { h = (h ^ v) * 1099511628211LL; };
    for (fs::directory_iterator it(appDir_, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.size() < 6 || name.compare(name.size() - 5, 5, ".json") != 0) continue;
        struct stat st{};
        if (::stat(it->path().c_str(), &st) != 0) continue;
        for (const char c : name) mix(c);
        mix(int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec);
        mix(st.st_size);
        const auto pid = appPids_.find(name);
        mix(pid != appPids_.end() && ::kill(pid_t(pid->second), 0) != 0 && errno != EPERM);
    }
    return h;
}

void StackStore::loadApps() {
    appStacks_.clear();
    appPids_.clear();
    if (appDir_.empty()) return;
    std::error_code ec;
    std::vector<fs::path> list;
    for (fs::directory_iterator it(appDir_, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".json") list.push_back(it->path());
    std::sort(list.begin(), list.end());
    for (const fs::path &p : list) {
        const json::Value root = json::parse(readText(p));
        if (!running(root)) continue;
        const std::string pkg = root.str("package");
        // Written by stillwater-app as <package>.json; a package id is [a-z0-9.-] (no '/')
        if (pkg.empty() || p.stem().string() != pkg || pkg.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-_") != std::string::npos) continue;
        appPids_[p.filename().string()] = int64_t(root.get("pid")->n);
        const json::Value *list2 = root.get("stacks");
        if (!list2 || !list2->isArray()) continue;
        for (const json::Value &v : list2->a) {
            Stack s;
            const std::string id = v.str("id");
            if (id.empty() || id.size() > 40 || id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos) continue;
            s.pkg = pkg;
            s.app = root.str("app");
            s.appName = root.str("name", pkg);
            s.appIcon = root.str("icon");
            s.id = "app:" + pkg + "/" + id;
            s.slug = pkg + "/" + id;
            s.name = v.str("title", id);
            if (const json::Value *acc = v.get("accepts"); acc && acc->isArray())
                for (const json::Value &a : acc->a)
                    if (!a.s.empty()) s.accepts.push_back(a.s);
            if (const json::Value *items = v.get("items"); items && items->isArray())
                for (const json::Value &iv : items->a) {
                    Item i;
                    i.path = iv.str("path");
                    i.name = iv.str("name");
                    i.key = iv.str("key");
                    i.why = iv.str("why");
                    const auto is = [&](const char *k) { const json::Value *b = iv.get(k); return b && b->kind == json::Value::Bool && b->b; };
                    i.editable = is("editable") && !i.key.empty();
                    i.editing = is("editing");
                    if (const std::string file = iv.str("file"); !file.empty() && file[0] == '/') {
                        i.path = file;
                        s.items.push_back(std::move(i));
                    } else if (!i.path.empty() && i.path[0] != '/' && i.path.find("..") == std::string::npos) s.items.push_back(std::move(i));
                }
            appStacks_.push_back(std::move(s));
        }
    }
}

void StackStore::stamp() {
    struct stat st{};
    if (::stat(file_.c_str(), &st) == 0) {
        mtimeNs_ = int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
        size_ = st.st_size;
    } else {
        mtimeNs_ = size_ = -1;
    }
}

bool StackStore::reloadIfChanged() {
    const int64_t m = mtimeNs_, s = size_;
    stamp();
    bool changed = false;
    if (m != mtimeNs_ || s != size_) load(), changed = true;
    if (appStamp() != appStamp_) loadApps(), appStamp_ = appStamp(), changed = true;
    return changed;
}

void StackStore::load() {
    stacks_.clear();
    std::ifstream f(file_);
    if (!f) return;
    std::stringstream ss;
    ss << f.rdbuf();
    const json::Value root = json::parse(ss.str());
    const json::Value *list = root.get("stacks");
    if (!list || !list->isArray()) return;
    for (const json::Value &v : list->a) {
        if (!v.isObject()) continue;
        Stack s;
        s.id = v.str("id");
        s.name = v.str("name");
        s.slug = v.str("slug");
        s.created = v.str("created");
        s.updated = v.str("updated");
        if (const json::Value *items = v.get("items"); items && items->isArray()) {
            std::set<std::string> seen;
            for (const json::Value &iv : items->a) {
                Item i;
                i.path = iv.str("path");
                i.added = iv.str("added");
                const json::Value *d = iv.get("dir");
                i.dir = d && d->kind == json::Value::Bool && d->b;
                if (!i.path.empty() && seen.insert(i.path).second) s.items.push_back(std::move(i));
            }
        }
        if (s.id.empty() || s.items.empty()) continue;
        if (s.name.empty()) s.name = s.id;
        if (s.slug.empty()) s.slug = uniqueSlug(s.name, s.id);
        stacks_.push_back(std::move(s));
    }
}

void StackStore::save() {
    std::string o = "{\n    \"stacks\": [";
    for (size_t k = 0; k < stacks_.size(); ++k) {
        const Stack &s = stacks_[k];
        o += k ? ",\n" : "\n";
        o += "        {\n";
        o += "            \"created\": " + json::quote(s.created) + ",\n";
        o += "            \"id\": " + json::quote(s.id) + ",\n";
        o += "            \"items\": [";
        for (size_t i = 0; i < s.items.size(); ++i) {
            const Item &it = s.items[i];
            o += i ? ",\n" : "\n";
            o += "                {\n";
            o += "                    \"added\": " + json::quote(it.added) + ",\n";
            o += std::string("                    \"dir\": ") + (it.dir ? "true" : "false") + ",\n";
            o += "                    \"path\": " + json::quote(it.path) + "\n";
            o += "                }";
        }
        o += s.items.empty() ? "],\n" : "\n            ],\n";
        o += "            \"name\": " + json::quote(s.name) + ",\n";
        o += "            \"slug\": " + json::quote(s.slug) + ",\n";
        o += "            \"updated\": " + json::quote(s.updated) + "\n";
        o += "        }";
    }
    o += stacks_.empty() ? "],\n" : "\n    ],\n";
    o += "    \"version\": 1\n}\n";

    // A temporary file renamed over: a reader never sees half of it
    std::error_code ec;
    fs::create_directories(fs::path(file_).parent_path(), ec);
    const std::string tmp = file_ + ".tmp-" + std::to_string(::getpid());
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f || !(f << o) || !f.flush()) {
            fs::remove(tmp, ec);
            lastError_ = "Couldn’t save the stacks (" + file_ + ")";
            std::fprintf(stderr, "files-neo: can't write %s\n", file_.c_str());
            return;
        }
    }
    fs::rename(tmp, file_, ec);
    if (ec) {
        fs::remove(tmp, ec);
        lastError_ = "Couldn’t save the stacks (" + file_ + ")";
        return;
    }
    lastError_.clear();
    stamp();
}

void StackStore::touched(Stack &s) {
    s.updated = nowIso();
    save();
}

const StackStore::Stack *StackStore::find(const std::string &id) const {
    for (const Stack &s : stacks_)
        if (s.id == id) return &s;
    for (const Stack &s : appStacks_)
        if (s.id == id) return &s;
    return nullptr;
}

StackStore::Stack *StackStore::findMutable(const std::string &id) {
    for (Stack &s : stacks_)
        if (s.id == id) return &s;
    return nullptr;
}

const StackStore::Stack *StackStore::forUri(const std::string &uri) const {
    const std::string slug = slugOf(uri);
    if (slug.empty()) return nullptr;
    for (const Stack &s : stacks_)
        if (s.slug == slug) return &s;
    for (const Stack &s : appStacks_)
        if (s.slug == slug) return &s;
    return nullptr;
}

std::string StackStore::uniqueSlug(const std::string &name, const std::string &exceptId) const {
    // Letters and digits (any script's: bytes past ASCII are kept), runs of the rest as one '-'
    std::string base;
    for (const char c : lowerAscii(name)) {
        const unsigned char u = static_cast<unsigned char>(c);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || u >= 0x80) base += c;
        else if (!base.empty() && base.back() != '-') base += '-';
    }
    while (!base.empty() && base.back() == '-') base.pop_back();
    if (base.empty()) base = "stack";
    const auto taken = [&](const std::string &slug) {
        for (const Stack &s : stacks_)
            if (s.id != exceptId && s.slug == slug) return true;
        return false;
    };
    std::string slug = base;
    for (int n = 2; taken(slug); ++n) slug = base + "-" + std::to_string(n);
    return slug;
}

std::string StackStore::checkName(const std::string &id, const std::string &name) const {
    const std::string n = trimmed(name);
    if (n.empty()) return "Give the stack a name.";
    if (utf8Length(n) > kMaxName) return "That’s longer than " + std::to_string(kMaxName) + " characters.";
    for (const Stack &s : stacks_)
        if (s.id != id && lowerAscii(s.name) == lowerAscii(n)) return "There’s already a stack called that.";
    return {};
}

std::string StackStore::suggestName(const std::vector<std::string> &paths) const {
    if (paths.empty()) return {};
    // Several from one folder: the folder's name; else the first file's own, without the extension
    std::string name;
    const std::string folder = folderOf(paths.front());
    const bool oneFolder = std::all_of(paths.begin(), paths.end(), [&](const std::string &p) { return folderOf(p) == folder; });
    if (paths.size() > 1 && oneFolder && folder != "/") {
        name = baseName(folder);
    } else {
        name = baseName(paths.front());
        const size_t dot = name.rfind('.');
        if (dot != std::string::npos && dot > 0) name.resize(dot);
    }
    name = trimmed(utf8Left(simplified(name), kMaxName - 4));
    if (name.empty()) name = "Stack";
    std::string free = name;
    for (int n = 2; !checkName({}, free).empty(); ++n) free = name + " " + std::to_string(n);
    return free;
}

std::string StackStore::create(const std::vector<std::string> &paths, const std::string &name) {
    Stack s;
    s.created = nowIso();
    std::set<std::string> seen;
    for (const std::string &p : paths) {
        if (p.empty() || !seen.insert(p).second) continue;
        s.items.push_back({p, s.created, isDir(p)});
    }
    if (s.items.empty()) return {};
    s.id = newId();
    s.name = checkName({}, name).empty() ? trimmed(name) : suggestName(paths);
    s.slug = uniqueSlug(s.name, s.id);
    stacks_.push_back(std::move(s));
    touched(stacks_.back());
    return stacks_.back().id;
}

int StackStore::add(const std::string &id, const std::vector<std::string> &paths) {
    Stack *s = findMutable(id);
    if (!s) return 0;
    std::set<std::string> have;
    for (const Item &i : s->items) have.insert(i.path);
    const std::string now = nowIso();
    int added = 0;
    for (const std::string &p : paths) {
        if (p.empty() || !have.insert(p).second) continue;
        s->items.push_back({p, now, isDir(p)});
        ++added;
    }
    if (added) touched(*s);
    return added;
}

std::optional<StackStore::Stack> StackStore::remove(const std::string &id, const std::vector<std::string> &paths) {
    Stack *s = findMutable(id);
    if (!s) return std::nullopt;
    Stack before = *s;
    const std::set<std::string> gone(paths.begin(), paths.end());
    const size_t n = std::erase_if(s->items, [&](const Item &i) { return gone.count(i.path) > 0; });
    if (n == 0) return std::nullopt;
    if (s->items.empty()) {
        std::erase_if(stacks_, [&](const Stack &x) { return x.id == id; });
        save();
    } else {
        touched(*s);
    }
    return before;
}

std::optional<StackStore::Stack> StackStore::removeStack(const std::string &id) {
    const Stack *s = find(id);
    if (!s) return std::nullopt;
    std::vector<std::string> all;
    for (const Item &i : s->items) all.push_back(i.path);
    return remove(id, all);
}

void StackStore::restore(const Stack &snapshot) {
    Stack s = snapshot;
    if (s.id.empty() || s.items.empty()) return;
    if (Stack *old = findMutable(s.id)) {
        *old = s;
        touched(*old);
        return;
    }
    // Its name, or its address, may have been taken since
    if (!checkName(s.id, s.name).empty()) s.name = suggestName({s.items.front().path});
    s.slug = uniqueSlug(s.name, s.id);
    stacks_.push_back(std::move(s));
    touched(stacks_.back());
}

std::string StackStore::rename(const std::string &id, const std::string &name) {
    Stack *s = findMutable(id);
    if (!s) return "That stack is gone.";
    if (std::string problem = checkName(id, name); !problem.empty()) return problem;
    const std::string n = trimmed(name);
    if (s->name == n) return {};
    s->name = n;
    s->slug = uniqueSlug(n, id);
    touched(*s);
    return {};
}

int StackStore::newCount(const std::string &id, const std::vector<std::string> &paths) const {
    const Stack *s = find(id);
    if (!s) return int(paths.size());
    std::set<std::string> have;
    for (const Item &i : s->items) have.insert(i.path);
    int n = 0;
    for (const std::string &p : paths) n += !have.count(p);
    return n;
}

}  // namespace files
