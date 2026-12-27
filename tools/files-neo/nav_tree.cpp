#include "nav_tree.hpp"
#include "fsguard.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <set>
#include <sys/inotify.h>
#include <thread>
#include <unistd.h>

namespace files {
namespace {
namespace fs = std::filesystem;
constexpr auto kSkip = fs::directory_options::skip_permission_denied;

bool nameBefore(const NavTree::Entry &a, const NavTree::Entry &b) {
    return std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) < std::tolower(static_cast<unsigned char>(y));
    });
}

bool isDir(const fs::directory_entry &e) {
    std::error_code ec;
    return e.is_directory(ec);  // follows links
}

std::vector<NavTree::Entry> listDirs(const std::string &dir) {
    std::vector<NavTree::Entry> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, kSkip, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (!isDir(*it)) continue;
        const std::string name = it->path().filename().string();
        if (!name.empty()) out.push_back({name, it->path().string()});
    }
    std::sort(out.begin(), out.end(), nameBefore);
    return out;
}

void lookInto(NavTree::Entry &e) {
    e.known = true;
    std::error_code ec;
    for (fs::directory_iterator it(e.path, kSkip, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (!isDir(*it)) continue;
        const std::string name = it->path().filename().string();
        if (name.empty()) continue;
        if (name[0] != '.') { e.visibleSubs = true; return; }
        e.hiddenSubs = true;
    }
}
}  // namespace

NavTree::Box::~Box() {
    if (fd >= 0) ::close(fd);
}

NavTree::NavTree(std::function<void()> wake) : box_(std::make_shared<Box>()) {
    fd_ = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    box_->wake = std::move(wake);
    box_->fd = fd_;
}

NavTree::~NavTree() {
    std::lock_guard lk(box_->mu);
    box_->wake = nullptr;
}

bool NavTree::slow(const std::string &dir) { return fsguard::slowReads(dir); }

const std::vector<NavTree::Entry> *NavTree::cached(const std::string &dir) const {
    const auto it = dirs_.find(dir);
    return it != dirs_.end() && it->second.listed ? &it->second.entries : nullptr;
}

const std::vector<NavTree::Entry> *NavTree::children(const std::string &dir) {
    Dir &d = dirs_[dir];
    if (!d.listed && !d.listing) list(dir);
    return d.listed ? &d.entries : nullptr;
}

void NavTree::list(const std::string &dir) {
    Dir &d = dirs_[dir];
    if (d.listing) { d.stale = true; return; }  // once more when this one is in
    d.listing = true;
    // Listings go before arrows: a folder just opened shouldn't wait for them
    const auto at = std::find_if(queue_.begin(), queue_.end(), [](const Job &j) { return !j.probe.empty(); });
    queue_.insert(at, {dir, fsguard::mountFor(dir).root, {}});
    start();
}

void NavTree::probe(const std::string &dir, std::vector<std::string> names) {
    if (names.empty() || slow(dir)) return;
    queue_.push_back({dir, fsguard::mountFor(dir).root, std::move(names)});
    start();
}

void NavTree::start() {
    for (auto it = queue_.begin(); it != queue_.end();) {
        if (running_[it->mount] > 0) { ++it; continue; }
        ++running_[it->mount];
        std::thread([box = box_, job = std::move(*it)] {
            Result r{job, {}, -1};
            if (job.probe.empty()) {
                // Watched before it is read, so that nothing falls between. Not on a network or FUSE
                // mount: no events come from there.
                if (!fsguard::slowReads(job.dir)) {
                    if (box->fd >= 0)
                        r.watch = inotify_add_watch(box->fd, job.dir.c_str(), IN_CREATE | IN_DELETE | IN_MOVED_FROM |
                                                    IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR);
                }
                r.entries = listDirs(job.dir);
            } else {
                for (const std::string &name : job.probe) {
                    Entry e{name, (fs::path(job.dir) / name).string()};
                    lookInto(e);
                    r.entries.push_back(std::move(e));
                }
            }
            std::lock_guard lk(box->mu);
            box->done.push_back(std::move(r));
            if (box->wake) box->wake();
        }).detach();
        it = queue_.erase(it);
    }
}

bool NavTree::take() {
    std::vector<Result> done;
    {
        std::lock_guard lk(box_->mu);
        done.swap(box_->done);
    }
    bool differs = false;
    for (Result &r : done) {
        --running_[r.job.mount];
        const auto it = dirs_.find(r.job.dir);
        if (it == dirs_.end()) continue;  // dropped meanwhile
        Dir &d = it->second;
        if (r.job.probe.empty()) {
            std::unordered_map<std::string, const Entry *> before;
            for (const Entry &e : d.entries) before[e.name] = &e;
            std::vector<std::string> names;
            for (Entry &e : r.entries) {
                // Arrows already known stay until they are looked at again
                if (const auto b = before.find(e.name); b != before.end()) e = *b->second;
                if (!e.known || d.listed) names.push_back(e.name);
            }
            d.entries = std::move(r.entries);
            d.listed = true;
            d.listing = false;
            if (r.watch >= 0) {
                const auto [a, b] = watches_.equal_range(r.watch);
                if (std::none_of(a, b, [&](const auto &w) { return w.second == r.job.dir; })) watches_.emplace(r.watch, r.job.dir);
            }
            differs = true;
            probe(r.job.dir, std::move(names));
            if (d.stale) { d.stale = false; list(r.job.dir); }
        } else {
            std::unordered_map<std::string, const Entry *> found;
            for (const Entry &e : r.entries) found[e.name] = &e;
            for (Entry &e : d.entries) {
                const auto f = found.find(e.name);
                if (f == found.end()) continue;
                const Entry &n = *f->second;
                differs |= !e.known || e.visibleSubs != n.visibleSubs || e.hiddenSubs != n.hiddenSubs;
                e = n;
            }
        }
    }
    start();
    return differs;
}

bool NavTree::busy() const {
    if (!queue_.empty()) return true;
    for (const auto &[mount, n] : running_)
        if (n > 0) return true;
    return false;
}

void NavTree::changed(const std::string &dir) {
    if (dirs_.count(dir)) list(dir);
    // Its arrow, where it is listed
    const fs::path p(dir);
    const std::string parent = p.parent_path().string();
    if (parent != dir && cached(parent)) probe(parent, {p.filename().string()});
}

void NavTree::changedAll() {
    std::vector<std::string> all;
    for (const auto &[dir, d] : dirs_) all.push_back(dir);
    for (const std::string &dir : all) list(dir);
}

void NavTree::drainWatches() {
    alignas(inotify_event) char buf[4096];
    std::set<std::string> again;
    bool overflow = false;
    for (;;) {
        const ssize_t len = ::read(fd_, buf, sizeof(buf));
        if (len <= 0) break;
        for (ssize_t at = 0; at < len;) {
            const auto *ev = reinterpret_cast<const inotify_event *>(buf + at);
            at += ssize_t(sizeof(inotify_event) + ev->len);
            if (ev->mask & IN_Q_OVERFLOW) { overflow = true; continue; }
            const auto [first, last] = watches_.equal_range(ev->wd);
            if (first == last) continue;
            if (ev->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                // Gone, moved or unmounted: what was read of it goes, to be read anew if asked for
                if (!(ev->mask & IN_IGNORED)) inotify_rm_watch(fd_, ev->wd);
                for (auto w = first; w != last; ++w) dirs_.erase(w->second);
                watches_.erase(first, last);
                continue;
            }
            for (auto w = first; w != last; ++w) {
                if (ev->mask & IN_ISDIR) {
                    again.insert(w->second);
                } else if (ev->len && (ev->mask & (IN_CREATE | IN_MOVED_TO))) {
                    // A link to a folder comes without IN_ISDIR
                    std::error_code ec;
                    if (fs::is_symlink(fs::path(w->second) / ev->name, ec)) again.insert(w->second);
                }
            }
        }
    }
    if (overflow) changedAll();
    else for (const std::string &dir : again) changed(dir);
}

}  // namespace files
