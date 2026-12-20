#include "transfers.hpp"
#include "file_ops.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <linux/fs.h>
#include <mutex>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace files {
namespace fs = std::filesystem;

namespace {
#ifndef FILES_STALL_MS
#define FILES_STALL_MS (15 * 1000)  // a test build sets it shorter
#endif
constexpr int64_t kStallMs = FILES_STALL_MS;
constexpr size_t kChunk = 1 << 20;

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::string nameOf(const std::string &p) { return fs::path(p).filename().string(); }
std::string join(const std::string &dir, const std::string &name) { return (dir == "/" ? "" : dir) + "/" + name; }
bool isUnder(const std::string &dir, const std::string &ancestor) {
    return dir == ancestor || (dir.size() > ancestor.size() && dir.compare(0, ancestor.size(), ancestor) == 0 &&
                               (ancestor.back() == '/' || dir[ancestor.size()] == '/'));
}

// Every xattr the source has that the target takes (user.* carries file comments; security.*
// and system.* may be refused, which is fine)
void copyXattrs(int from, int to) {
    char names[16384];
    const ssize_t len = ::flistxattr(from, names, sizeof names);
    for (ssize_t i = 0; i < len;) {
        const char *name = names + i;
        i += ssize_t(std::strlen(name)) + 1;
        char value[65536];
        const ssize_t vlen = ::fgetxattr(from, name, value, sizeof value);
        if (vlen >= 0) ::fsetxattr(to, name, value, size_t(vlen), 0);
    }
}
void copyXattrsPath(const std::string &from, const std::string &to) {
    char names[16384];
    const ssize_t len = ::llistxattr(from.c_str(), names, sizeof names);
    for (ssize_t i = 0; i < len;) {
        const char *name = names + i;
        i += ssize_t(std::strlen(name)) + 1;
        char value[65536];
        const ssize_t vlen = ::lgetxattr(from.c_str(), name, value, sizeof value);
        if (vlen >= 0) ::lsetxattr(to.c_str(), name, value, size_t(vlen), 0);
    }
}
}  // namespace

const char *choiceLabel(const std::string &c) {
    if (c == "retry") return "Retry";
    if (c == "skip") return "Skip";
    if (c == "skipAll") return "Skip all";
    if (c == "wait") return "Wait";
    if (c == "stop") return "Stop";
    return "OK";
}

// The job: everything a worker needs, and what it leaves for the next worker after a stall's
// Skip (a worker of a newer generation picks up where the last left off)
struct Transfers::Control {
    uint64_t id = 0;
    bool move = false, extract = false;
    std::vector<std::string> sources;
    std::unordered_map<std::string, Transfers::ItemOptions> itemOptions;
    std::string dest;
    std::function<void()> wake;

    std::atomic<bool> cancelled{false};
    std::atomic<int> generation{0};
    std::atomic<int64_t> beat{0};  // the last sign of life from the worker

    mutable std::mutex m;
    std::condition_variable cv;
    // [m] where the worker is, for the stall prompt and its Skip
    std::string currentSource, currentTarget;
    bool scanning = false;
    // [m] the question
    Prompt prompt;
    std::string choice;
    bool skipAll = false, stopped = false;
    // [m] progress, kept across workers
    std::unordered_map<std::string, std::string> targets;   // top-level source -> its target
    std::unordered_map<std::string, uint64_t> sizes;        // top-level source -> bytes
    std::unordered_set<std::string> handled;                // sources copied or skipped
    std::unordered_set<std::string> madeDirs;               // folders this job made
    std::vector<std::string> removeFiles, removeDirs;       // a move's originals to remove (this item)
    std::vector<std::string> skipped, created;
    int copied = 0;
    uint64_t done = 0;
    int64_t total = -1;
    // [m] the end
    bool finished = false, reported = false;
    State state = State::Running;
};

namespace {

class Worker {
public:
    using Control = Transfers::Control;
    Worker(std::shared_ptr<Control> c, int gen, std::string cleanup) : c_(std::move(c)), gen_(gen), cleanup_(std::move(cleanup)) {}

    void run() {
        if (!cleanup_.empty()) ::unlink(cleanup_.c_str());  // the half-copy a stuck worker left
        beat({}, {});
        bool scan;
        {
            std::lock_guard l(c_->m);
            scan = c_->total < 0;
            c_->scanning = scan;
        }
        if (scan) {
            std::unordered_map<std::string, uint64_t> sizes;
            uint64_t total = 0;
            for (const auto &src : c_->sources) {
                if (!alive() || c_->cancelled) return finish();
                sizes[src] = treeSize(src);
                total += sizes[src];
            }
            std::lock_guard l(c_->m);
            if (!alive()) return;
            c_->sizes = std::move(sizes);
            if (c_->total < 0) c_->total = int64_t(total);  // a stall's Skip may have set it to 0
            c_->scanning = false;
        }
        wake();
        for (const auto &src : c_->sources) {
            if (!alive() || c_->cancelled) break;
            if (isHandled(src)) continue;
            if (item(src) == Outcome::Stop) break;
        }
        finish();
    }

private:
    enum class Outcome { Ok, Skipped, Stop };
    std::shared_ptr<Control> c_;
    int gen_;
    std::string cleanup_;
    int64_t lastWake_ = 0;

    bool alive() const { return c_->generation.load() == gen_; }
    bool stopping() const { return !alive() || c_->cancelled.load(); }
    void wake() { if (c_->wake) c_->wake(); }

    void beat(const std::string &source, const std::string &target) {
        c_->beat = nowMs();
        if (source.empty() && target.empty()) return;
        std::lock_guard l(c_->m);
        if (!alive()) return;
        c_->currentSource = source;
        c_->currentTarget = target;
    }

    void progress(int64_t bytes) {
        c_->beat = nowMs();
        {
            std::lock_guard l(c_->m);
            if (!alive()) return;
            c_->done = uint64_t(std::max<int64_t>(0, int64_t(c_->done) + bytes));
        }
        const int64_t t = nowMs();
        if (t - lastWake_ > 80) { lastWake_ = t; wake(); }
    }

    void finish() {
        {
            std::lock_guard l(c_->m);
            if (!alive() || c_->finished) return;
            c_->finished = true;
            c_->state = c_->cancelled ? Transfers::State::Cancelled
                      : c_->stopped ? Transfers::State::Stopped
                      : c_->skipped.empty() ? Transfers::State::Done : Transfers::State::Partial;
            c_->prompt = {};
        }
        wake();
    }

    bool isHandled(const std::string &src) {
        std::lock_guard l(c_->m);
        return c_->handled.count(src) > 0;
    }
    void markSkipped(const std::string &src) {
        std::lock_guard l(c_->m);
        if (!alive()) return;
        c_->handled.insert(src);
        c_->skipped.push_back(nameOf(src));
    }
    void markCopied(const std::string &src) {
        std::lock_guard l(c_->m);
        if (!alive()) return;
        c_->handled.insert(src);
        c_->copied++;
        if (c_->move) c_->removeFiles.push_back(src);
    }

    // Pauses on a question for the window: "retry", "skip" or "stop"
    std::string ask(const std::string &title, const std::string &message, bool canRetry) {
        {
            std::lock_guard l(c_->m);
            if (!alive()) return "stop";
            if (c_->skipAll) return "skip";
            c_->choice.clear();
            c_->prompt.kind = Transfers::Prompt::Error;
            c_->prompt.title = title;
            c_->prompt.message = message;
            c_->prompt.choices.clear();
            if (canRetry) c_->prompt.choices.push_back("retry");
            for (const char *ch : {"skip", "skipAll", "stop"}) c_->prompt.choices.push_back(ch);
        }
        wake();
        std::unique_lock l(c_->m);
        c_->cv.wait(l, [this] { return !c_->choice.empty() || !alive() || c_->cancelled.load(); });
        c_->beat = nowMs();
        if (!alive() || c_->cancelled) return "stop";
        std::string choice = c_->choice;
        c_->choice.clear();
        c_->prompt = {};
        if (choice == "skipAll") { c_->skipAll = true; choice = "skip"; }
        if (choice == "stop") c_->stopped = true;
        return choice;
    }

    uint64_t treeSize(const std::string &path) {
        beat(path, {});
        struct stat st{};
        if (::lstat(path.c_str(), &st) != 0) return 0;
        if (!S_ISDIR(st.st_mode)) return S_ISREG(st.st_mode) ? uint64_t(st.st_size) : 0;
        uint64_t total = 0;
        std::error_code ec;
        fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec);
        for (; !ec && it != fs::recursive_directory_iterator() && alive(); it.increment(ec)) {
            c_->beat = nowMs();
            std::error_code e2;
            if (it->is_regular_file(e2) && !it->is_symlink(e2)) total += uint64_t(it->file_size(e2));
        }
        return total;
    }

    // A top-level item: its target picked (once: a later worker reuses it), then copied (or,
    // for a move on the same filesystem, renamed)
    Outcome item(const std::string &src) {
        std::string target;
        {
            std::lock_guard l(c_->m);
            if (auto it = c_->targets.find(src); it != c_->targets.end()) target = it->second;
        }
        if (target.empty()) {
            struct stat st{};
            while (::lstat(src.c_str(), &st) != 0) {
                const std::string ch = ask("“" + nameOf(src) + "” is no longer there", std::strerror(errno), true);
                if (ch == "skip") { markSkipped(src); return Outcome::Skipped; }
                if (ch == "stop") return Outcome::Stop;
            }
            if (S_ISDIR(st.st_mode) && isUnder(c_->dest, src)) {
                ask("“" + nameOf(src) + "” can’t go into itself", "The destination is inside it.", false);
                if (stopping()) return Outcome::Stop;
                markSkipped(src);
                return Outcome::Skipped;
            }
            Transfers::ItemOptions opt;
            if (auto it = c_->itemOptions.find(src); it != c_->itemOptions.end()) opt = it->second;
            const std::string chosenName = opt.targetName.empty() ? nameOf(src) : opt.targetName;
            if (c_->move && fs::path(src).parent_path() == fs::path(c_->dest) && chosenName == nameOf(src)) {  // already there
                std::lock_guard l(c_->m);
                c_->handled.insert(src);
                return Outcome::Ok;
            }
            if (opt.replace) {
                target = join(c_->dest, chosenName);
                if (target != src) {
                    std::error_code ec;
                    fs::remove_all(target, ec);
                } else {
                    target = join(c_->dest, ops::freeName(c_->dest, chosenName, !S_ISDIR(st.st_mode)));
                }
            } else {
                target = join(c_->dest, ops::freeName(c_->dest, chosenName, !S_ISDIR(st.st_mode)));
            }
            if (c_->move) {
                beat(src, target);
                if (::rename(src.c_str(), target.c_str()) == 0) {
                    std::lock_guard l(c_->m);
                    if (!alive()) return Outcome::Stop;
                    c_->handled.insert(src);
                    c_->created.push_back(target);
                    c_->copied++;
                    c_->done += c_->sizes.count(src) ? c_->sizes[src] : 0;
                    return Outcome::Ok;
                }
                // EXDEV (another filesystem) and the rest: copied, then the originals removed
            }
            std::lock_guard l(c_->m);
            if (!alive()) return Outcome::Stop;
            c_->targets[src] = target;
            c_->created.push_back(target);
        }
        const Outcome o = node(src, target);
        if (o == Outcome::Stop) return o;
        if (c_->move) removeOriginals();
        std::lock_guard l(c_->m);
        if (alive()) c_->handled.insert(src);
        return o;
    }

    // A move's originals, once their copies are made: the files copied, then the folders that
    // are empty now (deepest first; one still holding a skipped file stays)
    void removeOriginals() {
        std::vector<std::string> files, dirs;
        {
            std::lock_guard l(c_->m);
            if (!alive()) return;
            files.swap(c_->removeFiles);
            dirs.swap(c_->removeDirs);
        }
        for (const auto &f : files) { c_->beat = nowMs(); ::unlink(f.c_str()); }
        for (const auto &d : dirs) { c_->beat = nowMs(); ::rmdir(d.c_str()); }
    }

    Outcome node(const std::string &src, const std::string &dst) {
        if (isHandled(src)) return Outcome::Ok;
        if (stopping()) return Outcome::Stop;
        beat(src, {});
        struct stat st{};
        while (::lstat(src.c_str(), &st) != 0) {
            const std::string ch = ask("Couldn’t read “" + nameOf(src) + "”", std::strerror(errno), true);
            if (ch == "skip") { markSkipped(src); return Outcome::Skipped; }
            if (ch == "stop") return Outcome::Stop;
        }
        if (S_ISLNK(st.st_mode)) return link(src, dst);
        if (S_ISDIR(st.st_mode)) return dir(src, dst, st);
        if (S_ISREG(st.st_mode)) return file(src, dst, st);
        markSkipped(src);  // sockets, fifos, devices: not copied (a move leaves them)
        return Outcome::Skipped;
    }

    Outcome link(const std::string &src, const std::string &dst) {
        for (;;) {
            std::string target(4096, '\0');
            const ssize_t n = ::readlink(src.c_str(), target.data(), target.size());
            int er = 0;
            if (n < 0) er = errno;
            else {
                target.resize(size_t(n));
                // Recreated with the same (possibly relative) target
                if (::symlink(target.c_str(), dst.c_str()) == 0) { markCopied(src); return Outcome::Ok; }
                er = errno;
            }
            const std::string ch = ask("Couldn’t copy the link “" + nameOf(src) + "”", std::strerror(er), true);
            if (ch == "skip") { markSkipped(src); return Outcome::Skipped; }
            if (ch == "stop") return Outcome::Stop;
        }
    }

    Outcome dir(const std::string &src, const std::string &dst, const struct stat &st) {
        bool made;
        { std::lock_guard l(c_->m); made = c_->madeDirs.count(dst) > 0; }
        while (!made) {
            beat(src, dst);
            if (::mkdir(dst.c_str(), 0700) == 0) {  // its own mode once it's filled
                std::lock_guard l(c_->m);
                if (!alive()) return Outcome::Stop;
                c_->madeDirs.insert(dst);
                made = true;
                break;
            }
            const int er = errno;
            const std::string ch = ask(er == ENOSPC ? "There isn’t enough space on the destination"
                                                    : "Couldn’t make the folder “" + nameOf(dst) + "”",
                                       std::strerror(er), true);
            if (ch == "skip") { markSkipped(src); return Outcome::Skipped; }
            if (ch == "stop") return Outcome::Stop;
        }
        std::vector<std::string> entries;
        for (;;) {
            entries.clear();
            DIR *d = ::opendir(src.c_str());
            int er = 0;
            if (d) {
                errno = 0;
                while (dirent *e = ::readdir(d)) {
                    c_->beat = nowMs();
                    if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, "..")) continue;
                    entries.emplace_back(e->d_name);
                }
                er = errno;  // readdir's 0 at the end, else why it stopped
                ::closedir(d);
            } else {
                er = errno;
            }
            if (!er) break;
            const std::string ch = ask("Couldn’t read the folder “" + nameOf(src) + "”", std::strerror(er), true);
            if (ch == "skip") { markSkipped(src); return Outcome::Skipped; }
            if (ch == "stop") return Outcome::Stop;
        }
        bool anySkipped = false;
        for (const auto &name : entries) {
            const Outcome o = node(join(src, name), join(dst, name));
            if (o == Outcome::Stop) return o;
            if (o == Outcome::Skipped) anySkipped = true;
        }
        // The folder's own mode, xattrs and times, last (adding entries changes its mtime)
        ::chmod(dst.c_str(), st.st_mode & 07777);
        copyXattrsPath(src, dst);
        const timespec times[2] = {st.st_atim, st.st_mtim};
        ::utimensat(AT_FDCWD, dst.c_str(), times, AT_SYMLINK_NOFOLLOW);
        std::lock_guard l(c_->m);
        if (!alive()) return Outcome::Stop;
        c_->handled.insert(src);
        if (c_->move) c_->removeDirs.push_back(src);  // children were pushed before it: deepest first
        return anySkipped ? Outcome::Skipped : Outcome::Ok;
    }

    Outcome file(const std::string &src, const std::string &dst, const struct stat &st) {
        for (;;) {
            beat(src, dst);
            int64_t copiedHere = 0;
            int er = 0;
            std::string what = "Couldn’t copy “" + nameOf(src) + "”";
            const int in = ::open(src.c_str(), O_RDONLY | O_CLOEXEC);
            if (in < 0) {
                er = errno;
                what = "Couldn’t read “" + nameOf(src) + "”";
            }
            int out = -1;
            if (!er) {
                out = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
                if (out < 0) { er = errno; what = "Couldn’t write “" + nameOf(dst) + "”"; }
            }
            if (!er) {
                struct stat ost{};
                ::fstat(out, &ost);
                bool sameFs = ost.st_dev == st.st_dev;
                bool done = false;
                // A reflink first: instant, and the data shared until either side changes
                if (sameFs && st.st_size > 0 && ::ioctl(out, FICLONE, in) == 0) {
                    copiedHere = st.st_size;
                    progress(st.st_size);
                    done = true;
                }
                bool useRange = sameFs;
                std::vector<char> buf;
                while (!done) {
                    if (stopping()) { er = -1; break; }
                    ssize_t n;
                    if (useRange) {
                        n = ::copy_file_range(in, nullptr, out, nullptr, 8 * kChunk, 0);
                        if (n < 0 && copiedHere == 0 && (errno == EXDEV || errno == EINVAL || errno == ENOSYS ||
                                                         errno == EOPNOTSUPP || errno == EBADF)) {
                            useRange = false;  // not here: plain reads and writes
                            continue;
                        }
                        if (n < 0 && errno == EINTR) continue;
                        if (n < 0) { er = errno; break; }
                    } else {
                        if (buf.empty()) buf.resize(kChunk);
                        n = ::read(in, buf.data(), buf.size());
                        if (n < 0 && errno == EINTR) continue;
                        if (n < 0) { er = errno; what = "Couldn’t read “" + nameOf(src) + "”"; break; }
                        for (ssize_t off = 0; off < n;) {
                            const ssize_t w = ::write(out, buf.data() + off, size_t(n - off));
                            if (w < 0 && errno == EINTR) continue;
                            if (w <= 0) { er = w < 0 ? errno : EIO; what = "Couldn’t write “" + nameOf(dst) + "”"; break; }
                            off += w;
                        }
                        if (er) break;
                    }
                    if (n == 0) break;
                    copiedHere += n;
                    progress(n);
                }
                if (!er) {
                    ::fchmod(out, st.st_mode & 07777);
                    copyXattrs(in, out);
                    const timespec times[2] = {st.st_atim, st.st_mtim};
                    ::futimens(out, times);
                }
            }
            if (in >= 0) ::close(in);
            if (out >= 0 && ::close(out) != 0 && !er) { er = errno; what = "Couldn’t write “" + nameOf(dst) + "”"; }
            if (!er) { markCopied(src); return Outcome::Ok; }
            if (out >= 0) ::unlink(dst.c_str());  // only the file caught half-way goes
            progress(-copiedHere);
            if (er == -1) return Outcome::Stop;  // cancelled or abandoned
            const std::string ch = ask(er == ENOSPC ? "There isn’t enough space on the destination" : what,
                                       std::strerror(er), true);
            if (ch == "skip") { markSkipped(src); return Outcome::Skipped; }
            if (ch == "stop") return Outcome::Stop;
        }
    }
};

void launch(const std::shared_ptr<Transfers::Control> &c, int gen, std::string cleanup) {
    std::thread([c, gen, cleanup = std::move(cleanup)] { Worker(c, gen, cleanup).run(); }).detach();
}

}  // namespace

Transfers::Transfers(std::function<void()> wake) : wake_(std::move(wake)) {}

Transfers::~Transfers() {
    for (auto &c : jobs_) {
        c->cancelled = true;
        { std::lock_guard l(c->m); }
        c->cv.notify_all();
    }
}

uint64_t Transfers::start(bool move, std::vector<std::string> sources, std::string dest, bool extract,
                          std::unordered_map<std::string, ItemOptions> itemOptions) {
    auto c = std::make_shared<Control>();
    c->id = nextId_++;
    c->move = move;
    c->extract = extract;
    for (auto &s : sources) s = fs::path(s).lexically_normal().string();
    for (auto &[k, v] : itemOptions) c->itemOptions[fs::path(k).lexically_normal().string()] = std::move(v);
    c->sources = std::move(sources);
    c->dest = fs::path(dest).lexically_normal().string();
    c->wake = wake_;
    c->beat = nowMs();
    jobs_.push_back(c);
    launch(c, 0, {});
    return c->id;
}

void Transfers::cancel(uint64_t id) {
    for (auto &c : jobs_) {
        if (c->id != id) continue;
        c->cancelled = true;
        bool stalled;
        {
            std::lock_guard l(c->m);
            stalled = c->prompt.kind == Prompt::Stall;
        }
        c->cv.notify_all();
        if (stalled) {  // the worker is stuck: the job ends here, without it
            std::lock_guard l(c->m);
            ++c->generation;
            c->finished = true;
            c->state = State::Cancelled;
            c->prompt = {};
            if (!c->currentTarget.empty()) std::thread([t = c->currentTarget] { ::unlink(t.c_str()); }).detach();
        }
        if (wake_) wake_();
    }
}

void Transfers::answer(uint64_t id, const std::string &choice) {
    for (auto &c : jobs_) {
        if (c->id != id) continue;
        std::unique_lock l(c->m);
        if (c->finished) return;
        if (c->prompt.kind == Prompt::Error) {
            c->choice = choice;
            c->prompt = {};
            l.unlock();
            c->cv.notify_all();
        } else if (c->prompt.kind == Prompt::Stall) {
            c->prompt = {};
            if (choice == "wait") {
                c->beat = nowMs();
            } else if (choice == "skip") {
                // The stuck worker is left to it; a new one goes on past what it was on
                std::string cleanup;
                if (c->scanning) {
                    c->total = 0;  // sizes unknown: the card counts files instead
                    c->scanning = false;
                } else if (!c->currentSource.empty()) {
                    c->handled.insert(c->currentSource);
                    c->skipped.push_back(nameOf(c->currentSource));
                    cleanup = c->currentTarget;
                }
                const int gen = ++c->generation;
                c->beat = nowMs();
                l.unlock();
                c->cv.notify_all();
                launch(c, gen, cleanup);
            } else {  // stop
                ++c->generation;
                c->stopped = true;
                c->finished = true;
                c->state = State::Stopped;
                if (!c->currentTarget.empty()) std::thread([t = c->currentTarget] { ::unlink(t.c_str()); }).detach();
                l.unlock();
                c->cv.notify_all();
            }
        }
        if (wake_) wake_();
        return;
    }
}

void Transfers::dismiss(uint64_t id) {
    std::erase_if(jobs_, [&](const std::shared_ptr<Control> &c) {
        std::lock_guard l(c->m);
        return c->id == id && c->finished;
    });
}

std::vector<Transfers::View> Transfers::jobs() const {
    std::vector<View> out;
    out.reserve(jobs_.size());
    for (const auto &c : jobs_) {
        std::lock_guard l(c->m);
        View v;
        v.id = c->id;
        v.move = c->move;
        v.extract = c->extract;
        v.dest = c->dest;
        v.state = c->finished ? c->state : State::Running;
        v.done = c->done;
        v.total = c->total;
        v.copied = c->copied;
        v.items = c->sources.size();
        v.current = nameOf(c->currentSource);
        v.prompt = c->prompt;
        v.skipped = c->skipped;
        v.created = c->created;
        out.push_back(std::move(v));
    }
    return out;
}

std::vector<Transfers::View> Transfers::tick(uint64_t now) {
    std::vector<uint64_t> ended;
    for (auto &c : jobs_) {
        std::unique_lock l(c->m);
        if (c->finished) {
            if (!c->reported) { c->reported = true; ended.push_back(c->id); }
            continue;
        }
        const int64_t quiet = int64_t(now) - c->beat.load();
        if (c->prompt.kind == Prompt::None && c->choice.empty()) {
            if (c->cancelled && quiet > 2000) {  // cancelled, and the worker doesn't come back to see it
                ++c->generation;
                c->finished = true;
                c->state = State::Cancelled;
            } else if (quiet > kStallMs) {
                c->prompt.kind = Prompt::Stall;
                const std::string what = c->currentSource.empty() ? nameOf(c->dest) : nameOf(c->currentSource);
                c->prompt.title = "“" + what + "” isn’t responding";
                c->prompt.message = "Nothing has come back from the drive for 15 seconds.";
                c->prompt.choices = {"wait", "skip", "stop"};
            }
        }
    }
    std::vector<View> out;
    if (ended.empty()) return out;
    for (auto &v : jobs())
        for (uint64_t id : ended) if (v.id == id) out.push_back(v);
    return out;
}

bool Transfers::running() const {
    for (const auto &c : jobs_) {
        std::lock_guard l(c->m);
        if (!c->finished) return true;
    }
    return false;
}

}  // namespace files
