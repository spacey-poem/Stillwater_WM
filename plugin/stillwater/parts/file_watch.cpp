#include "parts/file_watch.hpp"

#include <cerrno>
#include <iterator>
#include <sys/inotify.h>
#include <unistd.h>

namespace stillwater::iface {

namespace {

constexpr uint32_t kMask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_CREATE | IN_DELETE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;

std::string parentOf(const std::string &p) {
    const size_t at = p.rfind('/');
    return at == std::string::npos ? std::string() : at == 0 ? "/" : p.substr(0, at);
}
std::string nameOf(const std::string &p) { return p.substr(p.rfind('/') + 1); }

}  // namespace

FileWatch::FileWatch() : fd_(::inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) {}

FileWatch::~FileWatch() {
    if (fd_ >= 0) ::close(fd_);
}

void FileWatch::set(const std::vector<Want> &wants) {
    if (fd_ < 0) return;
    std::map<std::string, Names> folders;
    for (const Want &w : wants) {
        std::string p = w.path;
        while (p.size() > 1 && p.back() == '/') p.pop_back();
        if (p.empty() || p[0] != '/') continue;
        if (w.folder) folders[p].insert("");
        else folders[parentOf(p)].insert(nameOf(p));
    }
    full_ = false;
    std::map<int, Names> now;
    // From the longest path on: what isn't there is asked of its parent, which comes later in this order.
    while (!folders.empty()) {
        const auto it = std::prev(folders.end());
        const std::string dir = it->first;
        const Names names = std::move(it->second);
        folders.erase(it);
        const int wd = ::inotify_add_watch(fd_, dir.c_str(), kMask);  // one it has: the same number again
        if (wd >= 0) now[wd].insert(names.begin(), names.end());
        else if (errno == ENOSPC || errno == ENOMEM) full_ = true;
        else if ((errno == ENOENT || errno == ENOTDIR) && dir != "/") folders[parentOf(dir)].insert(nameOf(dir));
        // (else: not ours to read, the slow look has it)
    }
    for (const auto &[wd, names] : names_)
        if (!now.count(wd)) ::inotify_rm_watch(fd_, wd);
    names_ = std::move(now);
}

bool FileWatch::read() {
    bool any = false;
    alignas(inotify_event) char buf[16384];
    for (ssize_t n; fd_ >= 0 && (n = ::read(fd_, buf, sizeof buf)) > 0;)
        for (ssize_t at = 0; at < n;) {
            const auto *e = reinterpret_cast<const inotify_event *>(buf + at);
            at += ssize_t(sizeof *e + e->len);
            if (e->mask & IN_Q_OVERFLOW) any = true;
            const auto it = names_.find(e->wd);
            if (it == names_.end()) continue;  // one that was taken back
            if (e->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED | IN_UNMOUNT)) any = true;
            else any = any || it->second.count("") || (e->len && it->second.count(e->name));
            if (e->mask & IN_IGNORED) names_.erase(it);
        }
    return any;
}

}  // namespace stillwater::iface
