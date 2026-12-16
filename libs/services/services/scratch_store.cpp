#include "services/scratch_store.hpp"
#include "util/account.hpp"

#include "util/json.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// QUuid::toString(QUuid::Id128): 32 lowercase hex digits, a version 4 UUID.
std::string newId() {
    static std::mt19937_64 rng{std::random_device{}()};
    uint64_t hi = rng(), lo = rng();
    hi = (hi & ~0xF000ull) | 0x4000ull;                       // version 4
    lo = (lo & 0x3FFFFFFFFFFFFFFFull) | 0x8000000000000000ull;  // variant 10
    char buf[33];
    std::snprintf(buf, sizeof buf, "%016llx%016llx", static_cast<unsigned long long>(hi), static_cast<unsigned long long>(lo));
    return buf;
}

std::string defaultPath() {
    return stillwater::account::dataHome() + "/MyShell/TelemetryService/scratchpad.json";
}

std::string hostName() {
    if (const char *f = std::getenv("MYSHELL_SYNC_DEVICE"); f && *f) return f;
    char buf[256] = {};
    if (::gethostname(buf, sizeof buf - 1) != 0) return "localhost";
    return buf;
}

json::Value num(double n) {
    json::Value v;
    v.kind = json::Value::Number;
    v.n = n;
    return v;
}
json::Value str(const std::string &s) {
    json::Value v;
    v.kind = json::Value::String;
    v.s = s;
    return v;
}
json::Value boolean(bool b) {
    json::Value v;
    v.kind = json::Value::Bool;
    v.b = b;
    return v;
}

bool flag(const json::Value &o, const char *key) {
    const json::Value *v = o.get(key);
    return v && v->kind == json::Value::Bool && v->b;
}

}  // namespace

ScratchStore::ScratchStore(std::string path, std::string device)
    : path_(path.empty() ? defaultPath() : std::move(path)), device_(device.empty() ? hostName() : std::move(device)) {}

void ScratchStore::load() {
    notes_.clear();
    currentId_.clear();
    std::ifstream in(path_, std::ios::binary);
    std::ostringstream ss;
    if (in) ss << in.rdbuf();
    const json::Value root = json::parse(ss.str());
    if (root.isObject() && root.num("version", 0) < 2) {
        // Version 1, { "pages": [text...], "current": index }: fresh pages in order, blank ones dropped.
        const json::Value *pages = root.get("pages");
        const int current = int(root.num("current", 0));
        if (pages && pages->isArray()) {
            const int64_t base = nowMs() - int64_t(pages->a.size());
            for (size_t i = 0; i < pages->a.size(); ++i) {
                Note n;
                n.id = newId();
                n.text = pages->a[i].kind == json::Value::String ? pages->a[i].s : std::string();
                n.created = n.updated = base + int64_t(i);
                n.device = device_;
                n.dirty = n.text.find_first_not_of(" \t\r\n") != std::string::npos;
                if (!n.dirty && int(i) != current) continue;
                if (int(i) == current) currentId_ = n.id;
                notes_.push_back(std::move(n));
            }
        }
    } else if (root.isObject()) {
        if (const json::Value *arr = root.get("notes"); arr && arr->isArray())
            for (const json::Value &o : arr->a) {
                if (!o.isObject()) continue;
                Note n;
                n.id = o.str("id");
                if (n.id.empty()) continue;
                n.text = o.str("text");
                n.created = int64_t(o.num("created"));
                n.updated = int64_t(o.num("updated"));
                n.device = o.str("device");
                n.rev = int64_t(o.num("rev"));
                n.dirty = flag(o, "dirty");
                n.deleted = flag(o, "deleted");
                n.seq = uint64_t(o.num("seq"));
                if (const json::Value *c = o.get("conflict"); c && c->isObject() && !c->o.empty()) {
                    n.conflict = c->str("kind");
                    n.theirText = c->str("text");
                    n.theirDevice = c->str("device");
                    n.theirRev = int64_t(c->num("rev"));
                    n.theirUpdated = int64_t(c->num("updated"));
                }
                notes_.push_back(std::move(n));
            }
        currentId_ = root.str("current");
    }
    sort();
    ensurePage();
    if (indexOf(currentId_) < 0) currentId_ = pages().front()->id;
}

std::vector<const ScratchStore::Note *> ScratchStore::pages() const {
    std::vector<const Note *> out;
    for (const Note &n : notes_)
        if (!n.deleted) out.push_back(&n);
    return out;
}

int ScratchStore::find(const std::string &id) const {
    for (size_t i = 0; i < notes_.size(); ++i)
        if (notes_[i].id == id) return int(i);
    return -1;
}

int ScratchStore::indexOf(const std::string &id) const {
    int index = 0;
    for (const Note &n : notes_) {
        if (n.deleted) continue;
        if (n.id == id) return index;
        ++index;
    }
    return -1;
}

int ScratchStore::visibleCount() const {
    return int(std::count_if(notes_.begin(), notes_.end(), [](const Note &n) { return !n.deleted; }));
}

void ScratchStore::touch(Note &n) {
    n.updated = nowMs();
    n.device = device_;
    n.dirty = true;
    ++n.seq;
}

void ScratchStore::sort() {
    std::stable_sort(notes_.begin(), notes_.end(), [](const Note &a, const Note &b) { return a.created != b.created ? a.created < b.created : a.id < b.id; });
}

void ScratchStore::ensurePage() {
    if (visibleCount() > 0) return;
    Note n;
    n.id = newId();
    n.created = n.updated = nowMs();
    n.device = device_;
    notes_.push_back(std::move(n));
}

// The page on show went: its neighbour takes its place.
void ScratchStore::fixCurrent(int indexBefore) {
    if (indexOf(currentId_) >= 0) return;
    const std::vector<const Note *> p = pages();
    currentId_ = p[size_t(std::clamp(indexBefore, 0, int(p.size()) - 1))]->id;
}

bool ScratchStore::set(const std::string &id, const std::string &text) {
    const int i = find(id);
    if (i < 0 || notes_[size_t(i)].deleted || notes_[size_t(i)].text == text) return false;
    notes_[size_t(i)].text = text;
    touch(notes_[size_t(i)]);
    return save();
}

bool ScratchStore::add() {
    Note n;
    n.id = newId();
    n.created = n.updated = nowMs();
    n.device = device_;
    currentId_ = n.id;  // stays local until something is written on it
    notes_.push_back(std::move(n));
    sort();
    return save();
}

bool ScratchStore::remove(const std::string &id) {
    if (visibleCount() <= 1) return false;  // there's always a page
    const int i = find(id);
    if (i < 0 || notes_[size_t(i)].deleted) return false;
    const int before = std::max(0, indexOf(currentId_));
    Note &n = notes_[size_t(i)];
    if (n.conflict == "deleted" || (n.rev == 0 && n.conflict.empty())) {
        // Never uploaded, or already removed elsewhere: nothing to tell anyone.
        notes_.erase(notes_.begin() + i);
    } else {
        // Removed over the other machine's edit: the removal wins.
        if (n.conflict == "edited") n.rev = n.theirRev;
        n.conflict.clear();
        n.deleted = true;
        touch(n);
    }
    fixCurrent(before);
    return save();
}

bool ScratchStore::current(const std::string &id) {
    if (id == currentId_ || indexOf(id) < 0) return false;
    currentId_ = id;
    return save();
}

bool ScratchStore::resolve(const std::string &id, const std::string &choice) {
    const int i = find(id);
    if (i < 0 || notes_[size_t(i)].deleted || notes_[size_t(i)].conflict.empty()) return false;
    const int before = std::max(0, indexOf(currentId_));
    Note &n = notes_[size_t(i)];
    const bool edited = n.conflict == "edited";
    auto takeTheirs = [](Note &t) {
        t.text = t.theirText;
        t.updated = t.theirUpdated;
        t.device = t.theirDevice;
        t.rev = t.theirRev;
        t.dirty = false;
        t.conflict.clear();
    };
    if (choice == "mine") {
        // Written over theirs (or back over their removal) on the next upload.
        n.rev = n.theirRev;
        n.conflict.clear();
        touch(n);
    } else if (choice == "theirs") {
        if (edited) takeTheirs(n);
        else notes_.erase(notes_.begin() + i);
    } else if (choice == "both" && edited) {
        Note mine;
        mine.id = newId();
        mine.text = n.text;
        mine.created = n.created + 1;  // right after theirs in the shared order
        touch(mine);
        takeTheirs(n);
        notes_.push_back(std::move(mine));
        sort();
    } else {
        return false;
    }
    ensurePage();
    fixCurrent(before);
    return save();
}

// The shell's layout (saveToDisk): written whole or not at all, as it is the only copy of
// anything not uploaded yet.
bool ScratchStore::save() {
    json::Value notes;
    notes.kind = json::Value::Array;
    for (const Note &n : notes_) {
        json::Value o;
        o.kind = json::Value::Object;
        o.o = {{"id", str(n.id)},           {"text", str(n.text)},       {"created", num(double(n.created))},
               {"updated", num(double(n.updated))}, {"device", str(n.device)}, {"rev", num(double(n.rev))},
               {"dirty", boolean(n.dirty)}, {"deleted", boolean(n.deleted)}, {"seq", num(double(n.seq))}};
        if (!n.conflict.empty()) {
            json::Value c;
            c.kind = json::Value::Object;
            c.o = {{"kind", str(n.conflict)}, {"text", str(n.theirText)}, {"device", str(n.theirDevice)},
                   {"rev", num(double(n.theirRev))}, {"updated", num(double(n.theirUpdated))}};
            o.o.emplace_back("conflict", std::move(c));
        }
        notes.a.push_back(std::move(o));
    }
    json::Value root;
    root.kind = json::Value::Object;
    root.o = {{"version", num(2)}, {"current", str(currentId_)}, {"notes", std::move(notes)}};
    const std::string text = json::dump(root) + "\n";

    // The folder, as QStandardPaths' mkpath made it.
    for (size_t p = path_.find('/', 1); p != std::string::npos; p = path_.find('/', p + 1)) ::mkdir(path_.substr(0, p).c_str(), 0755);
    const std::string tmp = path_ + ".tmp";
    FILE *f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fclose(f) != 0 || !ok) {
        std::remove(tmp.c_str());
        return false;
    }
    return std::rename(tmp.c_str(), path_.c_str()) == 0;
}

}  // namespace stillwater::svc
