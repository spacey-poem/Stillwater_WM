// stacks.wit: stacks of the app's own files, shown in Files (tools/files-neo/stacks.*, stacks_ui.cpp).
//
// Publishing: the app's stacks go to $XDG_RUNTIME_DIR/stillwater/app-stacks/<package>.json, which
// Files reads. A stack lists paths in the app's storage; Files opens that storage itself (it is
// one of the storage daemon's clients), so nothing here hands out a descriptor. Items that are no
// storage files (handed over, or the package's own) are said by where they are. The file goes with
// this process; "pid" says whose it was after a crash.
//
// Offers: Files runs `stillwater-app <package> <app> --offer <stack> --files PATH...`. Each path
// becomes an opened file (folders.hpp) and the app gets `--offer <stack> --files <id>...`. Its
// answers (stacks.answer) go back, once every file is answered or after 30 s, one line per path in
// the order given: "<index>\t<1 taken | 0 turned down>\t<reason>\n". They go to the process that
// handed the start over (main.cpp keeps its connection open for them).
//
// Editing in another app: Files copies the item into a folder of its own (stack-edits/<package>/<n>/
// under $XDG_RUNTIME_DIR/stillwater or ~/.cache/stillwater) and says so here, before it starts the
// other app: `--stack edit <stack> <key> COPY`. This process keeps the item out (the app is told, and
// kept running) until `--stack done|discard|closed <stack> <key>`; closed: the other app has ended.
// Replies: "1\t" done, "0\t<reason>" refused, "2\t" still at it. Any program of the account can say
// these, but none gets anything of the app's by it: the reading is Files'.
#include "app.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace swapp {

namespace {

constexpr uint64_t kOfferMs = 30000;
constexpr size_t kMaxStacks = 16;
constexpr size_t kMaxEdits = 64;
// An editor that ended this soon with nothing changed only handed the file to one that was running.
constexpr uint64_t kHandedOnMs = 10000;

swr_str S(const std::string &s) { return {s.data(), s.size()}; }

std::string stacksDir() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return {};
    const std::string base = std::string(rt) + "/stillwater";
    ::mkdir(base.c_str(), 0700);
    const std::string dir = base + "/app-stacks";
    ::mkdir(dir.c_str(), 0700);
    return dir;
}

// A path within the app's storage: relative, no "..", no empty part.
bool storagePath(const std::string &p) {
    if (p.empty() || p[0] == '/' || p.back() == '/') return false;
    std::stringstream in(p);
    for (std::string part; std::getline(in, part, '/');)
        if (part.empty() || part == "." || part == "..") return false;
    return true;
}

void writeAll(int fd, const std::string &s) {
    size_t off = 0;
    while (off < s.size()) {
        const ssize_t n = ::write(fd, s.data() + off, s.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        off += size_t(n);
    }
}

// The copy as it was handed out, to tell whether it was changed.
std::string stampOfCopy(const std::string &path) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return {};
    return std::to_string(st.st_ino) + " " + std::to_string(st.st_size) + " " + std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec);
}

// COPY is <base>/stillwater/stack-edits/<package>/<n>/<name>: its folder is this process's to remove.
bool isEditCopy(const std::string &path, const std::string &pkg) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path real = fs::canonical(path, ec);
    if (ec || real != fs::path(path)) return false;
    const fs::path base = real.parent_path().parent_path().parent_path();
    if (real.parent_path().parent_path().filename() != pkg) return false;
    const char *rt = std::getenv("XDG_RUNTIME_DIR"), *cache = std::getenv("XDG_CACHE_HOME"), *home = std::getenv("HOME");
    for (const std::string &b : {rt ? std::string(rt) : std::string(), cache && *cache ? std::string(cache) : home ? std::string(home) + "/.cache" : std::string()}) {
        if (b.empty()) continue;
        const fs::path want = fs::canonical(b + "/stillwater/stack-edits", ec);
        if (!ec && want == base) return true;
    }
    return false;
}

}  // namespace

std::string App::stacksFile() const {
    const std::string dir = stacksDir();
    return dir.empty() ? std::string() : dir + "/" + pkg_.manifest.id + ".json";
}

// Nothing of an earlier run that crashed, and nothing left behind.
void App::clearStacks() {
    if (const std::string path = stacksFile(); !path.empty()) ::unlink(path.c_str());
    for (const Edit &e : edits_)  // a changed copy is the person's work: it stays where it is
        if (stampOfCopy(e.copy) == e.stamp) dropCopy(e);
        else log(2, "ended while “" + e.item.name + "” was being edited elsewhere: the changed file is " + e.copy);
    edits_.clear();
}

void App::dropCopy(const Edit &e) {
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(e.copy).parent_path(), ec);
}

App::Edit *App::editOf(const std::string &stack, const std::string &key) {
    for (Edit &e : edits_)
        if (e.stack == stack && e.item.key == key) return &e;
    return nullptr;
}

void App::writeStacks() {
    const std::string path = stacksFile();
    if (path.empty()) return;
    // One taken out by the app stays while something of it is being edited.
    std::erase_if(stacks_, [&](const StackPub &s) {
        return s.withdrawn && std::none_of(edits_.begin(), edits_.end(), [&](const Edit &e) { return e.stack == s.id; });
    });
    if (stacks_.empty()) {
        ::unlink(path.c_str());
        return;
    }
    using stillwater::json::quote;
    // The app Files starts for an offer: the one running (set before init), else the package's first.
    const std::string app = currentApp.empty() && !pkg_.manifest.apps.empty() ? pkg_.manifest.apps.front().id : currentApp;
    const auto *decl = pkg_.manifest.app(app);
    std::string o = "{\n  \"version\": 1,\n  \"pid\": " + std::to_string(::getpid()) + ",\n  \"package\": " + quote(pkg_.manifest.id) + ",\n  \"app\": " + quote(app) +
                    ",\n  \"name\": " + quote(decl && !decl->title.empty() ? decl->title : pkg_.manifest.name) +
                    ",\n  \"icon\": " + quote(decl ? decl->icon : std::string()) + ",\n  \"stacks\": [";
    for (size_t i = 0; i < stacks_.size(); ++i) {
        const StackPub &s = stacks_[i];
        o += i ? ",\n    {" : "\n    {";
        o += "\"id\": " + quote(s.id) + ", \"title\": " + quote(s.title) + ", \"accepts\": [";
        for (size_t k = 0; k < s.accepts.size(); ++k) o += (k ? ", " : "") + quote(s.accepts[k]);
        o += "],\n      \"items\": [";
        std::vector<const SourcePub *> items;
        for (const SourcePub &it : s.items) items.push_back(&it);
        for (const Edit &e : edits_)  // out, and the app dropped it meanwhile: still there to finish or discard
            if (e.stack == s.id && std::none_of(s.items.begin(), s.items.end(), [&](const SourcePub &it) { return it.key == e.item.key; })) items.push_back(&e.item);
        for (size_t k = 0; k < items.size(); ++k) {
            const SourcePub &it = *items[k];
            o += k ? ",\n        {" : "\n        {";
            if (it.folder == kAppFolder) o += "\"path\": " + quote(it.path);
            else o += "\"file\": " + quote(it.folder == "package" ? pkg_.dir + "/assets/" + it.path : folders ? folders->openedPath(it.folder) : std::string());
            o += ", \"name\": " + quote(it.name);
            if (!it.key.empty()) o += ", \"key\": " + quote(it.key) + ", \"editable\": " + (it.editable ? "true" : "false");
            if (const Edit *e = it.key.empty() ? nullptr : editOf(s.id, it.key)) o += ", \"editing\": true, \"why\": " + quote(e->why);
            o += "}";
        }
        o += "]}";
    }
    o += "\n  ]\n}\n";
    const std::string tmp = path + ".tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        log(2, "stacks: " + tmp + ": " + std::strerror(errno));
        return;
    }
    writeAll(fd, o);
    ::close(fd);
    if (::rename(tmp.c_str(), path.c_str()) != 0) log(2, "stacks: " + path + ": " + std::strerror(errno));
}

int32_t App::stacksCall(uint32_t op, swr_bytes data, swr_out *err) {
    auto fail = [&](const std::string &why) {
        swr_out_str(err, S(why));
        return -1;
    };
    const std::string text(reinterpret_cast<const char *>(data.ptr), data.len);
    std::vector<std::string> lines;
    {
        std::stringstream in(text);
        for (std::string l; std::getline(in, l);) lines.push_back(l);
    }
    switch (op) {
    case SWR_STACK_PUBLISH:
    case SWR_STACK_PUBLISH_LIBRARY: {
        if (lines.size() < 3) return fail("bad stack");
        StackPub p;
        p.id = lines[0];
        p.title = lines[1];
        std::stringstream acc(lines[2]);
        for (std::string a; acc >> a;) p.accepts.push_back(a);
        for (size_t i = 3; i < lines.size(); ++i) {
            std::vector<std::string> f;
            std::stringstream in(lines[i]);
            for (std::string part; std::getline(in, part, '\t');) f.push_back(part);
            f.resize(op == SWR_STACK_PUBLISH ? 2 : 5);
            SourcePub it;
            if (op == SWR_STACK_PUBLISH) it.folder = kAppFolder, it.path = f[0], it.name = f[1];
            else it.key = f[0], it.folder = f[1], it.path = f[2], it.editable = f[3] == "1", it.name = f[4];
            const bool opened = it.folder.rfind("opened:", 0) == 0;
            if (opened ? !it.path.empty() || !folders || folders->openedPath(it.folder).empty() : it.folder != kAppFolder && it.folder != "package")
                return fail("not a folder a stack's item can be in: " + it.folder);
            if (!opened && !storagePath(it.path)) return fail(std::string("not a path in the app's ") + (it.folder == "package" ? "package: " : "storage: ") + it.path);
            p.items.push_back(std::move(it));
        }
        auto it = std::find_if(stacks_.begin(), stacks_.end(), [&](const StackPub &s) { return s.id == p.id; });
        if (it != stacks_.end()) *it = std::move(p);
        else if (stacks_.size() >= kMaxStacks) return fail("at most 16 stacks");
        else stacks_.push_back(std::move(p));
        writeStacks();
        return 0;
    }
    case SWR_STACK_WITHDRAW:
        for (StackPub &s : stacks_)
            if (s.id == text) s.withdrawn = true, s.items.clear(), s.accepts.clear();
        writeStacks();
        return 0;
    case SWR_STACK_ANSWER: {
        if (lines.size() < 2) return fail("bad answer");
        const std::string reason = lines.size() > 2 ? lines[2] : std::string();
        for (size_t i = 0; i < edits_.size(); ++i)
            if (Edit &e = edits_[i]; e.asked == lines[0]) {
                if (lines[1] == "1") return endEdit(i, ""), 0;
                e.asked.clear();
                e.why = reason.empty() ? "turned down" : reason;
                replyEdit(e, "0\t" + e.why);
                writeStacks();
                return 0;
            }
        for (auto &o : offers_)
            for (size_t i = 0; i < o.ids.size(); ++i)
                if (o.ids[i] == lines[0] && !o.answered[i]) {
                    o.answered[i] = true;
                    o.answers[i] = (lines[1] == "1" ? "1\t" : "0\t") + reason;
                    return 0;
                }
        return 0;  // not offered, or answered already: ignored
    }
    default: return fail("unknown stacks call");
    }
}

// ---- an item edited in another app ----

void App::replyEdit(Edit &e, const std::string &line) {
    if (e.fd < 0) return;
    writeAll(e.fd, line + "\n");
    ::close(e.fd);
    e.fd = -1;
}

// Back: the copy goes, the app hears it after the call it may be in (stackEvents).
void App::endEdit(size_t i, const std::string &said) {
    Edit e = std::move(edits_[i]);
    edits_.erase(edits_.begin() + long(i));
    dropCopy(e);
    replyEdit(e, "1\t" + said);
    stackSay_.push_back({"stacks:released", e.stack + "\t" + e.item.key});
    writeStacks();
}

void App::stackEvents() {
    while (!stackSay_.empty() && !dead_) {
        const auto [key, text] = stackSay_.front();
        stackSay_.erase(stackSay_.begin());
        swr_value v{};
        v.kind = SWR_VALUE_TEXT;
        v.text = S(text);
        call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(key), &v); });
        afterCall();
    }
}

// "--stack <what> <stack> <key> [COPY]"; fd: whoever asked, for the reply.
void App::stackAsked(const std::vector<std::string> &a, int fd) {
    auto say = [&](const std::string &line) {
        writeAll(fd, line + "\n");
        ::close(fd);
    };
    if (a.size() < 4) return say("0\tbad request");
    const std::string &what = a[1], &stack = a[2], &key = a[3];
    Edit *e = editOf(stack, key);
    if (what == "edit") {
        if (e) return say("0\tIt is being edited already");
        const auto s = std::find_if(stacks_.begin(), stacks_.end(), [&](const StackPub &x) { return x.id == stack; });
        if (s == stacks_.end()) return say("0\tThat stack is gone");
        const auto it = std::find_if(s->items.begin(), s->items.end(), [&](const SourcePub &x) { return x.key == key; });
        if (it == s->items.end()) return say("0\tIt isn't in the app any more");
        if (!it->editable) return say("0\tThe app doesn't take a changed version of it");
        if (edits_.size() >= kMaxEdits) return say("0\tToo many are being edited already");
        if (a.size() < 5 || !isEditCopy(a[4], pkg_.manifest.id)) return say("0\tbad request");
        Edit n;
        n.stack = stack, n.item = *it, n.copy = a[4], n.stamp = stampOfCopy(a[4]), n.since = nowMs();
        edits_.push_back(std::move(n));
        log(1, "out for editing: " + stack + " " + key);
        writeStacks();
        stackSay_.push_back({"stacks:edit", stack + "\t" + key});
        stackEvents();
        return say("1\t");
    }
    if (!e) return say("0\tIt isn't being edited");
    const size_t at = size_t(e - edits_.data());
    if (!e->asked.empty()) return say("2\t");  // the app is taking it in
    if (what == "discard") {
        e->fd = fd;
        endEdit(at, "");
    } else if (what == "done" || what == "closed") {
        const std::string now = stampOfCopy(e->copy);
        if (now == e->stamp) {
            if (what == "closed" && nowMs() < e->since + kHandedOnMs) return say("2\t");
            e->fd = fd;
            endEdit(at, "unchanged");
        } else {
            std::string why = "The edited file is gone", id = now.empty() || !folders ? std::string() : folders->addOpened(e->copy, why);
            if (id.empty()) {
                e->why = why;
                writeStacks();
                return say("0\t" + why);
            }
            log(1, "edited: " + stack + " " + key);
            e->why.clear();
            e->asked = id;
            e->fd = fd;
            e->deadline = nowMs() + kOfferMs;
            stackSay_.push_back({"stacks:edited", stack + "\t" + key + "\t" + id});
        }
    } else {
        return say("0\tbad request");
    }
    stackEvents();
}

// "--offer <stack> --files PATH...": the paths as opened files, the offer kept for its answers.
std::vector<std::string> App::offerArgs(const std::vector<std::string> &raw) {
    Offer o;
    o.fd = offerReplyFd;
    offerReplyFd = -1;
    o.deadline = nowMs() + kOfferMs;
    std::string stack;
    std::vector<std::string> out;
    bool files = false;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == "--offer" && i + 1 < raw.size()) {
            stack = raw[++i];
        } else if (raw[i] == "--files") {
            files = true;
        } else if (files) {
            std::string why, id = folders ? folders->addOpened(raw[i], why) : std::string();
            if (!folders) why = "no files here";
            o.ids.push_back(id);
            o.answered.push_back(id.empty());
            o.answers.push_back(id.empty() ? "0\t" + why : std::string());
            if (!id.empty()) out.push_back(id);
        }
    }
    const bool any = !out.empty();
    offers_.push_back(std::move(o));
    if (!any) return {};
    out.insert(out.begin(), {"--offer", stack, "--files"});
    log(1, "offer to stack " + stack + ": " + std::to_string(out.size() - 3) + " file(s)");
    return out;
}

// Offers every file of which is answered, or that ran out of time (all: every one, the app ending).
void App::offersDue(uint64_t now, bool all) {
    for (size_t k = 0; k < offers_.size();) {
        Offer &o = offers_[k];
        const bool done = std::all_of(o.answered.begin(), o.answered.end(), [](bool b) { return b; });
        if (!done && !all && now < o.deadline) {
            ++k;
            continue;
        }
        std::string reply;
        for (size_t i = 0; i < o.ids.size(); ++i)
            reply += std::to_string(i) + "\t" + (o.answered[i] ? o.answers[i] : std::string("0\tno answer from the app")) + "\n";
        if (o.fd >= 0) {
            writeAll(o.fd, reply);
            ::close(o.fd);
        }
        offers_.erase(offers_.begin() + long(k));
    }
    for (Edit &e : edits_)
        if (e.fd >= 0 && (all || now >= e.deadline)) replyEdit(e, "2\t");  // whoever asked needn't wait on; the app may take its time
}

uint64_t App::nextOfferDue() const {
    uint64_t t = UINT64_MAX;
    for (const auto &o : offers_) t = std::min(t, o.deadline);
    for (const auto &e : edits_)
        if (e.fd >= 0) t = std::min(t, e.deadline);
    return t;
}

}  // namespace swapp
