// stacks.wit: stacks of the app's own files, shown in Files (tools/files-neo/app_stacks.*).
//
// Publishing: the app's stacks go to $XDG_RUNTIME_DIR/stillwater/app-stacks/<package>.json, which
// Files reads. A stack lists paths in the app's storage; Files opens that storage itself (it is
// one of the storage daemon's clients), so nothing here hands out a path or a descriptor.
//
// Offers: Files runs `stillwater-app <package> <app> --offer <stack> --files PATH...`. Each path
// becomes an opened file (folders.hpp) and the app gets `--offer <stack> --files <id>...`. Its
// answers (stacks.answer) go back, once every file is answered or after 30 s, one line per path in
// the order given: "<index>\t<1 taken | 0 turned down>\t<reason>\n". They go to the process that
// handed the start over (main.cpp keeps its connection open for them), or at a first start to
// this process's own stdout, which main.cpp set aside for them (offerReplyFd).
#include "app.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace swapp {

namespace {

constexpr uint64_t kOfferMs = 30000;
constexpr size_t kMaxStacks = 16;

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

}  // namespace

std::string App::stacksFile() const {
    const std::string dir = stacksDir();
    return dir.empty() ? std::string() : dir + "/" + pkg_.manifest.id + ".json";
}

// What an earlier run published stays (the files are still in the storage): read it once.
void App::readStacks() {
    if (stacksRead_) return;
    stacksRead_ = true;
    const std::string path = stacksFile();
    if (path.empty()) return;
    std::string text;
    if (FILE *f = std::fopen(path.c_str(), "re")) {
        char buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
        std::fclose(f);
    }
    const stillwater::json::Value v = stillwater::json::parse(text);
    const stillwater::json::Value *list = v.get("stacks");
    if (!list) return;
    for (const auto &s : list->a) {
        StackPub p;
        p.id = s.str("id");
        p.title = s.str("title");
        if (const auto *acc = s.get("accepts"))
            for (const auto &a : acc->a) p.accepts.push_back(a.s);
        if (const auto *items = s.get("items"))
            for (const auto &it : items->a) p.items.push_back({it.str("path"), it.str("name")});
        if (!p.id.empty() && stacks_.size() < kMaxStacks) stacks_.push_back(std::move(p));
    }
}

void App::writeStacks() {
    const std::string path = stacksFile();
    if (path.empty()) return;
    if (stacks_.empty()) {
        ::unlink(path.c_str());
        return;
    }
    using stillwater::json::quote;
    // The app Files starts for an offer: the one running (set before init), else the package's first.
    const std::string app = currentApp.empty() && !pkg_.manifest.apps.empty() ? pkg_.manifest.apps.front().id : currentApp;
    const auto *decl = pkg_.manifest.app(app);
    std::string o = "{\n  \"version\": 1,\n  \"package\": " + quote(pkg_.manifest.id) + ",\n  \"app\": " + quote(app) +
                    ",\n  \"name\": " + quote(decl && !decl->title.empty() ? decl->title : pkg_.manifest.name) +
                    ",\n  \"icon\": " + quote(decl ? decl->icon : std::string()) + ",\n  \"stacks\": [";
    for (size_t i = 0; i < stacks_.size(); ++i) {
        const StackPub &s = stacks_[i];
        o += i ? ",\n    {" : "\n    {";
        o += "\"id\": " + quote(s.id) + ", \"title\": " + quote(s.title) + ", \"accepts\": [";
        for (size_t k = 0; k < s.accepts.size(); ++k) o += (k ? ", " : "") + quote(s.accepts[k]);
        o += "],\n      \"items\": [";
        for (size_t k = 0; k < s.items.size(); ++k)
            o += std::string(k ? ",\n        " : "\n        ") + "{\"path\": " + quote(s.items[k].first) + ", \"name\": " + quote(s.items[k].second) + "}";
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
    case SWR_STACK_PUBLISH: {
        if (lines.size() < 3) return fail("bad stack");
        readStacks();
        StackPub p;
        p.id = lines[0];
        p.title = lines[1];
        std::stringstream acc(lines[2]);
        for (std::string a; acc >> a;) p.accepts.push_back(a);
        for (size_t i = 3; i < lines.size(); ++i) {
            const size_t tab = lines[i].find('\t');
            std::string path = lines[i].substr(0, tab), name = tab == std::string::npos ? std::string() : lines[i].substr(tab + 1);
            if (!storagePath(path)) return fail("not a path in the app's storage: " + path);
            p.items.emplace_back(std::move(path), std::move(name));
        }
        auto it = std::find_if(stacks_.begin(), stacks_.end(), [&](const StackPub &s) { return s.id == p.id; });
        if (it != stacks_.end()) *it = std::move(p);
        else if (stacks_.size() >= kMaxStacks) return fail("at most 16 stacks");
        else stacks_.push_back(std::move(p));
        writeStacks();
        return 0;
    }
    case SWR_STACK_WITHDRAW: {
        readStacks();
        const auto n = stacks_.size();
        stacks_.erase(std::remove_if(stacks_.begin(), stacks_.end(), [&](const StackPub &s) { return s.id == text; }), stacks_.end());
        if (stacks_.size() != n) writeStacks();
        return 0;
    }
    case SWR_STACK_ANSWER: {
        if (lines.size() < 2) return fail("bad answer");
        const std::string reason = lines.size() > 2 ? lines[2] : std::string();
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
}

uint64_t App::nextOfferDue() const {
    uint64_t t = UINT64_MAX;
    for (const auto &o : offers_) t = std::min(t, o.deadline);
    return t;
}

}  // namespace swapp
