// files: which app wrote each file in ~/Downloads, ~/Documents and ~/Pictures, and notifications
// for browser downloads, while no shell does it (the MyShell repo's system/filetracker.cpp and
// system/downloadnotifier.cpp, without Qt; the plugin's palette ("Downloaded by"), files-neo and
// the shell's app widgets read the result). The same database and format:
//   $XDG_DATA_HOME/MyShell/TelemetryService/downloaded_files.json, keyed by absolute path:
//   { "app_name": comm, "exe": path, "flatpak_id": id, "pid": n, "timestamp": ISO,
//     "chrome_app_id"/"chrome_profile_dir" | "firefox_profile_ulid" (a PWA), "inferred": true,
//     "desktop_id", "source_url", "attributed_by": "history" (the browser's own records) }
// Each entry is also written onto its file (user.stillwater.source, the same JSON; the link into
// user.xdg.origin.url when the browser left none), so it survives moves out of the watched folders.
// Each takeover, after the history backfill, a stamp pass writes every entry already in the database
// onto its file (100 at a time, 50 ms apart; one already equal is only read).
//
// fanotify (FAN_REPORT_DFID_NAME, unprivileged since 5.13) marks Downloads flat and Documents and
// Pictures two folders deep (hidden folders, git checkouts and Pictures/Screenshots left out). It
// only says which file changed; the writer is found by walking this user's /proc/*/fd for a
// descriptor open on it for writing (recent writers first: a small download is gone in
// milliseconds). A browser's .crdownload / .part that finished before it was caught is credited
// to that browser family's main process ("inferred"). Renames carry the writer along.
//
// Browser history (browser_history.hpp): a .crdownload / .part renamed to its final name is
// looked up in that browser family's own download records, 1.5, 5, 15 and 30 s later (Chrome
// commits History in batches). A match names the exact app (the PWA that started it) and the
// page it came from; it replaces a guess or a caught browser process, never another app caught
// writing. 20 s after tracking starts, the last 90 days of records fill in what was missed.
// The SQLite reads run on a worker thread.
//
// Download notifications: an in-progress .crdownload / .part directly in Downloads gets a quiet
// "Downloading <name>" notification after 1.5 s, updated in place each second with the size so
// far and the speed (browsers don't preallocate, so there's no total). When it lands under its
// final name that gives way to "Download complete" with Open / Show in Folder; a cancelled one's
// just goes. Both are credited to the writing app (util/file_attribution.hpp).
//
// The shell's FileTracker also has the netmon daemon's writer feed, so it wins: it holds a lock
// on downloaded_files.lock while it runs. This service tests that lock every 10 s and tracks only
// while it's free, re-reading the database each time it takes over.
//
// State: {"active": bool, "watched": n, "entries": n, "downloading": n, "path": "..."}.
#include "browser_history.hpp"
#include "daemon.hpp"
#include "jsonw.hpp"
#include "util.hpp"

#include "services/sdbus.hpp"
#include "util/file_attribution.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <set>
#include <thread>
#include <tuple>
#include <iterator>
#include <sys/eventfd.h>
#include <sys/fanotify.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#ifndef FAN_RENAME
#define FAN_RENAME 0x10000000
#endif
#ifndef FAN_EVENT_INFO_TYPE_DFID_NAME
#define FAN_EVENT_INFO_TYPE_DFID_NAME 2
#endif
#ifndef FAN_EVENT_INFO_TYPE_OLD_DFID_NAME
#define FAN_EVENT_INFO_TYPE_OLD_DFID_NAME 10
#endif
#ifndef FAN_EVENT_INFO_TYPE_NEW_DFID_NAME
#define FAN_EVENT_INFO_TYPE_NEW_DFID_NAME 12
#endif

namespace settingsd {
namespace {

namespace json = stillwater::json;

constexpr int kWatchDepth = 2, kMaxWatchedDirs = 512, kRecentWriters = 8;
constexpr int64_t kLockPollMs = 10000, kSaveDelayMs = 1000, kRescanAfterMissMs = 1000;
// Chrome commits History in batches: a download that just finished may not be in it yet.
constexpr int64_t kHistoryRetryMs[] = {1500, 5000, 15000, 30000};
constexpr int64_t kBackfillDelayMs = 20000, kBackfillDays = 90;
// Short downloads go straight to "complete": no flash of a progress card.
constexpr int64_t kShowAfterMs = 1500, kCompleteDelayMs = 400;
constexpr size_t kMaxFinished = 32;

std::string readText(const std::string &path) {
    std::string s;
    readFile(path, s);
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

std::string canonical(const std::string &p) {
    char buf[PATH_MAX];
    return ::realpath(p.c_str(), buf) ? std::string(buf) : std::string();
}

// XDG user dirs (user-dirs.dirs), else the English defaults.
std::string userDir(const char *key, const char *fallback) {
    const std::string home = envOr("HOME");
    std::string text;
    if (readFile(configHome() + "/user-dirs.dirs", text)) {
        const std::string want = std::string(key) + "=\"";
        for (size_t at = text.find(want); at != std::string::npos; at = text.find(want, at + 1)) {
            if (at > 0 && text[at - 1] != '\n') continue;
            const size_t start = at + want.size(), end = text.find('"', start);
            std::string v = text.substr(start, end - start);
            if (v.rfind("$HOME", 0) == 0) v = home + v.substr(5);
            return v;
        }
    }
    return home + "/" + fallback;
}

std::string handleOf(const std::string &path) {
    struct {
        file_handle fh;
        unsigned char buf[MAX_HANDLE_SZ];
    } h{};
    h.fh.handle_bytes = MAX_HANDLE_SZ;
    int mount = 0;
    if (::name_to_handle_at(AT_FDCWD, path.c_str(), &h.fh, &mount, 0) < 0) return {};
    return std::string(reinterpret_cast<const char *>(h.fh.f_handle), h.fh.handle_bytes);
}

std::string isoAt(int64_t ms) {
    const std::time_t t = std::time_t(ms / 1000);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &tm);
    return buf;
}

std::string isoNow() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &tm);
    return buf;
}

bool fdForWriting(const std::string &pidDir, const char *fd) {
    FILE *f = std::fopen((pidDir + "/fdinfo/" + fd).c_str(), "r");
    if (!f) return false;
    char line[128];
    unsigned flags = 0;
    while (std::fgets(line, sizeof line, f))
        if (std::sscanf(line, "flags: %o", &flags) == 1) break;
    std::fclose(f);
    return (flags & O_ACCMODE) != O_RDONLY;
}

// A descriptor held open on `target` for writing (indexers and thumbnailers only read).
bool holdsForWriting(const std::string &pidDir, const std::string &target) {
    DIR *fds = ::opendir((pidDir + "/fd").c_str());
    if (!fds) return false;
    bool found = false;
    while (dirent *fe = ::readdir(fds)) {
        if (fe->d_name[0] == '.') continue;
        char dest[4096];
        const ssize_t n = ::readlink((pidDir + "/fd/" + fe->d_name).c_str(), dest, sizeof dest);
        if (n == ssize_t(target.size()) && std::memcmp(dest, target.data(), size_t(n)) == 0 && fdForWriting(pidDir, fe->d_name)) {
            found = true;
            break;
        }
    }
    ::closedir(fds);
    return found;
}

std::string partialSuffix(const std::string &p) {
    auto ends = [&](const char *s) {
        const size_t n = std::strlen(s);
        return p.size() >= n && p.compare(p.size() - n, n, s) == 0;
    };
    return ends(".crdownload") ? "crdownload" : ends(".part") ? "part" : "";
}

const std::vector<std::string> &browserComms(const std::string &suffix) {
    static const std::vector<std::string> chromium = {"chrome", "chromium", "chromium-browse", "brave", "msedge", "vivaldi-bin", "opera", "thorium"};
    static const std::vector<std::string> firefox = {"firefox", "firefox-bin", "librewolf", "floorp", "waterfox", "zen", "zen-bin"};
    return suffix == "crdownload" ? chromium : firefox;
}

int64_t fileMtimeMs(const std::string &p) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) return -1;
    return int64_t(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
}

int64_t fileSize(const std::string &p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 ? int64_t(st.st_size) : -1;
}

// QLocale::formattedDataSize(bytes, 1, DataSizeTraditionalFormat): "512 bytes", "1.5 MB".
std::string sizeText(int64_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + " bytes";
    static const char *const units[] = {"KB", "MB", "GB", "TB"};
    double v = double(bytes);
    int u = -1;
    while (v >= 1024 && u < 3) v /= 1024, ++u;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f %s", v, units[u]);
    return buf;
}

// "report.pdf.crdownload" -> "report.pdf"; Chrome's placeholder before it has settled on a name
// ("Unconfirmed 123456.crdownload") says nothing.
std::string displayName(const std::string &path) {
    std::string name = path.substr(path.rfind('/') + 1);
    for (const char *suffix : {".crdownload", ".part"}) {
        const size_t n = std::strlen(suffix);
        if (name.size() > n && name.compare(name.size() - n, n, suffix) == 0) name.resize(name.size() - n);
    }
    return name.rfind("Unconfirmed ", 0) == 0 ? "file" : name;
}

json::Value jstr(const std::string &s) {
    json::Value v;
    v.kind = json::Value::String;
    v.s = s;
    return v;
}

struct Writer {
    int pid = 0;
    std::string comm, exe, flatpakId, chromeAppId, chromeProfileDir, firefoxUlid;
};

void describe(int pid, Writer &w) {
    const std::string dir = "/proc/" + std::to_string(pid);
    w.pid = pid;
    w.comm = readText(dir + "/comm");
    char exe[4096];
    const ssize_t n = ::readlink((dir + "/exe").c_str(), exe, sizeof exe - 1);
    if (n > 0) w.exe.assign(exe, size_t(n));
    std::string info;
    if (readFile(dir + "/root/.flatpak-info", info)) {
        bool inApp = false;
        size_t start = 0;
        while (start < info.size()) {
            size_t end = info.find('\n', start);
            if (end == std::string::npos) end = info.size();
            const std::string line = info.substr(start, end - start);
            if (!line.empty() && line[0] == '[') inApp = line.rfind("[Application]", 0) == 0;
            else if (inApp && line.rfind("name=", 0) == 0) w.flatpakId = line.substr(5);
            start = end + 1;
        }
    }
    // A PWA: Chrome's --app-id and --profile-directory, firefoxpwa's profile (FileTracker::identifyPwa).
    std::string raw;
    readFile(dir + "/cmdline", raw);
    size_t start = 0;
    std::vector<std::string> args;
    while (start < raw.size()) {
        const size_t end = raw.find('\0', start);
        args.push_back(raw.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string &a = args[i];
        if (a.rfind("--app-id=", 0) == 0) w.chromeAppId = a.substr(9);
        else if (a.rfind("--profile-directory=", 0) == 0) w.chromeProfileDir = a.substr(20);
        else if (a == "--profile" && i + 1 < args.size()) {
            const std::string &p = args[i + 1];
            if (p.find("firefoxpwa/profiles/") != std::string::npos) w.firefoxUlid = p.substr(p.find_last_of('/') + 1);
        }
    }
    if (!w.chromeAppId.empty() && w.chromeProfileDir.empty()) w.chromeProfileDir = "Default";
}

class Files : public Service {
public:
    explicit Files(Daemon &d)
        : Service(d), dbPath_(dataHome() + "/MyShell/TelemetryService/downloaded_files.json"),
          lockPath_(dataHome() + "/MyShell/TelemetryService/downloaded_files.lock") {}
    const char *name() const override { return "files"; }

    void start() override {
        startWorker();
        // Open / Show in Folder on a "Download complete".
        if (d_.session && *d_.session)
            d_.session->onSignal(nullptr, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "ActionInvoked",
                                 [this, life = std::weak_ptr<int>(life_)](sd_bus_message *m) {
                                     if (life.expired()) return;
                                     uint32_t id = 0;
                                     const char *key = nullptr;
                                     if (sd_bus_message_read(m, "us", &id, &key) >= 0 && key) onAction(id, key);
                                 });
        poll();
        pollTimer_ = d_.loop.timer(kLockPollMs, [this] { poll(); }, kLockPollMs);
    }
    void stop() override {
        d_.loop.cancel(pollTimer_);
        deactivate();
        stopWorker();
        life_.reset();
    }
    std::string state() const override {
        JsonW j;
        j.beginObj().boolean("active", fan_ >= 0).num("watched", int(dirs_.size())).num("entries", int(db_.o.size()))
            .num("downloading", int(downloads_.size())).str("path", dbPath_).endObj();
        return j.done();
    }

private:
    struct Dir {
        std::string path;
        int depthLeft = 0;
    };

    // The shell's FileTracker holds the lock while it runs: tracking is ours only while it's free.
    void poll() {
        const size_t slash = lockPath_.rfind('/');
        makeDirs(lockPath_.substr(0, slash));
        const int fd = ::open(lockPath_.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
        bool free = false;
        if (fd >= 0) {
            free = ::flock(fd, LOCK_EX | LOCK_NB) == 0;
            if (free) ::flock(fd, LOCK_UN);  // only a test: the shell may take it any time
            ::close(fd);
        }
        if (free && fan_ < 0) activate();
        else if (!free && fan_ >= 0) deactivate();
    }

    void activate() {
        fan_ = ::fanotify_init(FAN_CLASS_NOTIF | FAN_REPORT_DFID_NAME | FAN_NONBLOCK | FAN_CLOEXEC, O_RDONLY);
        if (fan_ < 0) {
            if (!warned_) std::fprintf(stderr, "settingsd files: fanotify_init: %s (needs Linux >= 5.13)\n", std::strerror(errno));
            warned_ = true;
            return;
        }
        // Another writer (the shell) may have changed it since: start from the file.
        std::string text;
        db_ = readFile(dbPath_, text) ? json::parse(text) : json::Value{};
        if (!db_.isObject()) db_ = json::Value{}, db_.kind = json::Value::Object;
        const std::string home = canonical(envOr("HOME"));
        auto root = [&](const std::string &p, int depth) {
            const std::string c = canonical(p);
            if (c.empty() || c == home) return;  // an XDG dir that falls back to $HOME: everything
            watchDir(c, depth);
        };
        root(userDir("XDG_DOWNLOAD_DIR", "Downloads"), 0);
        downloadsRoot_ = canonical(userDir("XDG_DOWNLOAD_DIR", "Downloads"));
        root(userDir("XDG_DOCUMENTS_DIR", "Documents"), kWatchDepth);
        root(userDir("XDG_PICTURES_DIR", "Pictures"), kWatchDepth);
        screenshots_ = canonical(userDir("XDG_PICTURES_DIR", "Pictures")) + "/Screenshots";
        watch_ = d_.loop.watch(fan_, POLLIN, [this](short) { readEvents(); });
        // Downloads missed while nobody tracked (or lost to the race) are in the browsers' records.
        backfillTimer_ = d_.loop.timer(kBackfillDelayMs, [this] {
            submit({Job::Since, {}, 0, {}, 0, wallMs() - kBackfillDays * 86400 * 1000});
            // Then every entry already in the database goes onto its file (those from before files
            // were stamped, and any the shell's tracker wrote), a slice at a time
            stampQueue_.clear();
            for (const auto &kv : db_.o) stampQueue_.push_back(kv.first);
            stampNext();
        });
        changed();
    }

    // The stamp pass: kStampSlice entries, then the loop's turn. An entry stamped already is only read
    // (stamp() writes nothing that's equal); a file gone, or on a drive without user attributes, is passed.
    void stampNext() {
        size_t n = 0;
        while (!stampQueue_.empty() && n < kStampSlice) {
            const std::string path = std::move(stampQueue_.back());
            stampQueue_.pop_back();
            if (const json::Value *e = db_.get(path); e && e->isObject()) stamp(path, *e), ++n;
        }
        if (!stampQueue_.empty()) stampTimer_ = d_.loop.timer(kStampGapMs, [this] { stampNext(); });
    }

    void deactivate() {
        if (fan_ < 0) return;
        d_.loop.cancel(backfillTimer_);
        d_.loop.cancel(stampTimer_);
        stampQueue_.clear();
        for (uint64_t t : historyTimers_) d_.loop.cancel(t);
        historyTimers_.clear();
        // The shell's notifier takes over from here: ours go.
        for (auto &[id, a] : downloads_) closeNotification(d_, a.notification);
        downloads_.clear();
        activeByPath_.clear();
        d_.loop.cancel(tickTimer_);
        flush();
        d_.loop.unwatch(watch_);
        ::close(fan_);
        fan_ = -1;
        dirs_.clear();
        changed();
    }

    void watchDir(const std::string &dir, int depthLeft) {
        if (int(dirs_.size()) >= kMaxWatchedDirs) return;
        const std::string base = dir.substr(dir.rfind('/') + 1);
        if (!base.empty() && base[0] == '.') return;
        if (dir == screenshots_) return;  // the shell writes those, named by app already
        struct stat st{};
        if (::stat((dir + "/.git").c_str(), &st) == 0) return;  // a checkout: a build would flood it
        uint64_t mask = FAN_CREATE | FAN_MODIFY | FAN_RENAME | FAN_DELETE | FAN_EVENT_ON_CHILD;
        if (depthLeft > 0) mask |= FAN_ONDIR;
        if (::fanotify_mark(fan_, FAN_MARK_ADD, mask, AT_FDCWD, dir.c_str()) < 0) return;
        const std::string h = handleOf(dir);
        if (h.empty()) return;
        dirs_[h] = {dir, depthLeft};
        if (depthLeft <= 0) return;
        if (DIR *d = ::opendir(dir.c_str())) {
            while (dirent *e = ::readdir(d))
                if (e->d_type == DT_DIR && e->d_name[0] != '.') watchDir(dir + "/" + e->d_name, depthLeft - 1);
            ::closedir(d);
        }
    }

    struct Ref {
        std::string dir, name;
    };
    static Ref parseDfidName(const fanotify_event_info_fid *fid, const char *end) {
        const auto *fh = reinterpret_cast<const file_handle *>(fid->handle);
        Ref r;
        r.dir.assign(reinterpret_cast<const char *>(fh->f_handle), fh->handle_bytes);
        const char *name = reinterpret_cast<const char *>(fh->f_handle) + fh->handle_bytes;
        if (name < end) r.name.assign(name, strnlen(name, size_t(end - name)));
        if (r.name == ".") r.name.clear();
        return r;
    }

    std::string pathOf(const Ref &r) const {
        if (r.name.empty()) return {};
        const auto it = dirs_.find(r.dir);
        return it == dirs_.end() ? std::string() : it->second.path + "/" + r.name;
    }
    int depthUnder(const Ref &r) const {
        const auto it = dirs_.find(r.dir);
        return it == dirs_.end() ? -1 : it->second.depthLeft - 1;
    }

    void readEvents() {
        alignas(fanotify_event_metadata) char buf[8192];
        ssize_t len;
        while ((len = ::read(fan_, buf, sizeof buf)) > 0) {
            const auto *m = reinterpret_cast<const fanotify_event_metadata *>(buf);
            for (; FAN_EVENT_OK(m, len); m = FAN_EVENT_NEXT(m, len)) {
                if (m->vers != FANOTIFY_METADATA_VERSION || (m->mask & FAN_Q_OVERFLOW)) continue;
                Ref entry, oldEntry, newEntry;
                const char *p = reinterpret_cast<const char *>(m) + m->metadata_len;
                const char *end = reinterpret_cast<const char *>(m) + m->event_len;
                while (p + sizeof(fanotify_event_info_header) <= end) {
                    const auto *hdr = reinterpret_cast<const fanotify_event_info_header *>(p);
                    if (hdr->len == 0 || p + hdr->len > end) break;
                    const auto *fid = reinterpret_cast<const fanotify_event_info_fid *>(hdr);
                    if (hdr->info_type == FAN_EVENT_INFO_TYPE_DFID_NAME) entry = parseDfidName(fid, p + hdr->len);
                    else if (hdr->info_type == FAN_EVENT_INFO_TYPE_OLD_DFID_NAME) oldEntry = parseDfidName(fid, p + hdr->len);
                    else if (hdr->info_type == FAN_EVENT_INFO_TYPE_NEW_DFID_NAME) newEntry = parseDfidName(fid, p + hdr->len);
                    p += hdr->len;
                }
                if (m->mask & FAN_ONDIR) {  // folders are followed, never recorded
                    const Ref &made = (m->mask & FAN_RENAME) ? newEntry : entry;
                    if ((m->mask & (FAN_CREATE | FAN_RENAME)) && !pathOf(made).empty() && depthUnder(made) >= 0) watchDir(pathOf(made), depthUnder(made));
                    continue;
                }
                if (m->mask & FAN_RENAME) {
                    const std::string from = pathOf(oldEntry), to = pathOf(newEntry);
                    if (!from.empty() && !to.empty()) renamed(from, to);
                    else if (!from.empty()) erase(from), downloadGone(from);  // moved out
                    else if (!to.empty()) written(to, true);                 // moved in
                    if (!to.empty()) trackDownload(to);
                }
                if (m->mask & (FAN_CREATE | FAN_MODIFY))
                    if (const std::string path = pathOf(entry); !path.empty()) written(path, m->mask & FAN_CREATE), trackDownload(path);
                if (m->mask & FAN_DELETE)
                    if (const std::string path = pathOf(entry); !path.empty()) erase(path), partial_.erase(path), downloadGone(path);
            }
        }
    }

    bool known(const std::string &path) const { return db_.get(path.c_str()) != nullptr; }

    void erase(const std::string &path) {
        for (auto it = db_.o.begin(); it != db_.o.end(); ++it)
            if (it->first == path) {
                db_.o.erase(it);
                scheduleSave();
                return;
            }
    }

    void written(const std::string &path, bool created) {
        // A fresh file under a reused name is a new download: forget the old writer.
        if (created) erase(path), lastMiss_.erase(path);
        else if (known(path)) return;
        const int64_t now = nowMs();
        if (auto it = lastMiss_.find(path); it != lastMiss_.end() && now - it->second < kRescanAfterMissMs) return;
        Writer w = findWriter(path);
        if (w.pid) {
            lastMiss_.erase(path);
            partial_.erase(path);
            rememberPid(w.pid);
            record(path, w, false);
            return;
        }
        lastMiss_[path] = now;
        // Too quick to catch: a finished browser download is the browser's.
        const auto suffix = partial_.find(path);
        if (suffix == partial_.end() || known(path)) return;
        Writer b = inferBrowser(suffix->second);
        partial_.erase(suffix);
        if (b.pid) rememberPid(b.pid), record(path, b, true);
    }

    void renamed(const std::string &from, const std::string &to) {
        const std::string fromSuffix = partialSuffix(from);
        if (!fromSuffix.empty() && partialSuffix(to).empty()) {
            partial_[to] = fromSuffix;
            lookupHistory(to, fromSuffix, 0);  // a finished browser download: its own records name it
        } else if (auto it = partial_.find(from); it != partial_.end()) {
            partial_[to] = it->second, partial_.erase(it);
        }
        // An in-progress download: renamed again ("Unconfirmed N.crdownload" -> "x.crdownload"), or done.
        if (auto it = activeByPath_.find(from); it != activeByPath_.end()) {
            const int id = it->second;
            activeByPath_.erase(it);
            if (!partialSuffix(to).empty() && dirName(to) == downloadsRoot_) {
                activeByPath_[to] = id;
                downloads_[id].path = to;
            } else {
                downloadFinished(id, to);
            }
        }
        for (auto &[k, v] : db_.o)
            if (k == from) {
                // The writer comes along (a .crdownload finishing, an editor's atomic save).
                json::Value moved = v;
                erase(from);
                erase(to);
                db_.o.emplace_back(to, std::move(moved));
                partial_.erase(to);
                scheduleSave();
                return;
            }
        if (partial_.count(to)) lastMiss_.erase(to);
        written(to, false);
    }

    Writer findWriter(const std::string &path) {
        const std::string self = std::to_string(::getpid());
        Writer w;
        // Whoever wrote last is usually writing again: a handful checked first (~1 ms against ~30).
        for (int pid : recent_)
            if (holdsForWriting("/proc/" + std::to_string(pid), path)) {
                describe(pid, w);
                return w;
            }
        DIR *proc = ::opendir("/proc");
        if (!proc) return w;
        while (dirent *pe = ::readdir(proc)) {
            if (pe->d_name[0] < '1' || pe->d_name[0] > '9' || self == pe->d_name) continue;
            const int pid = std::atoi(pe->d_name);
            if (std::find(recent_.begin(), recent_.end(), pid) != recent_.end()) continue;
            if (!holdsForWriting(std::string("/proc/") + pe->d_name, path)) continue;
            describe(pid, w);
            break;
        }
        ::closedir(proc);
        return w;
    }

    // The family's recent writer, else its oldest main process (a browser's renderers are its children).
    Writer inferBrowser(const std::string &suffix) {
        const auto &comms = browserComms(suffix);
        Writer w;
        for (int pid : recent_)
            if (std::find(comms.begin(), comms.end(), readText("/proc/" + std::to_string(pid) + "/comm")) != comms.end()) {
                describe(pid, w);
                return w;
            }
        int best = 0;
        DIR *proc = ::opendir("/proc");
        if (!proc) return w;
        const uid_t uid = ::getuid();
        while (dirent *pe = ::readdir(proc)) {
            const int pid = std::atoi(pe->d_name);
            if (pid <= 0) continue;
            const std::string dir = std::string("/proc/") + pe->d_name;
            struct stat st{};
            if (::stat(dir.c_str(), &st) != 0 || st.st_uid != uid) continue;
            if (std::find(comms.begin(), comms.end(), readText(dir + "/comm")) == comms.end()) continue;
            // A main process: its parent isn't the same browser.
            std::string stat = readText(dir + "/stat");
            const size_t close = stat.rfind(')');
            int ppid = 0;
            if (close != std::string::npos) std::sscanf(stat.c_str() + close + 2, "%*c %d", &ppid);
            if (std::find(comms.begin(), comms.end(), readText("/proc/" + std::to_string(ppid) + "/comm")) != comms.end()) continue;
            if (!best || pid < best) best = pid;
        }
        ::closedir(proc);
        if (best) describe(best, w);
        return w;
    }

    void rememberPid(int pid) {
        recent_.erase(std::remove(recent_.begin(), recent_.end(), pid), recent_.end());
        recent_.push_front(pid);
        if (recent_.size() > size_t(kRecentWriters)) recent_.pop_back();
    }

    void record(const std::string &path, const Writer &w, bool inferred) {
        struct stat st{};
        if (::stat(path.c_str(), &st) != 0) return;
        // Editors' atomic-save temp files and lock files: scanned, never listed.
        if (path.substr(path.rfind('/') + 1).rfind('.', 0) == 0) return;
        auto str = [](const std::string &s) { json::Value v; v.kind = json::Value::String; v.s = s; return v; };
        json::Value e;
        e.kind = json::Value::Object;
        e.o.emplace_back("pid", [&] { json::Value v; v.kind = json::Value::Number; v.n = w.pid; return v; }());
        e.o.emplace_back("app_name", str(w.comm));
        e.o.emplace_back("exe", str(w.exe));
        if (!w.flatpakId.empty()) e.o.emplace_back("flatpak_id", str(w.flatpakId));
        if (!w.chromeAppId.empty()) e.o.emplace_back("chrome_app_id", str(w.chromeAppId)), e.o.emplace_back("chrome_profile_dir", str(w.chromeProfileDir));
        if (!w.firefoxUlid.empty()) e.o.emplace_back("firefox_profile_ulid", str(w.firefoxUlid));
        if (inferred) {
            json::Value b;
            b.kind = json::Value::Bool, b.b = true;
            e.o.emplace_back("inferred", b);
        }
        e.o.emplace_back("timestamp", str(isoNow()));
        stamp(path, e);
        erase(path);
        db_.o.emplace_back(path, std::move(e));
        scheduleSave();
    }

    // The entry goes onto the file too, so it travels with it: a move out of the watched folders
    // (or a copy by Files, which carries user.* attributes) keeps "Downloaded by" and the link.
    // user.stillwater.source is the entry as this database has it; the link also goes into the
    // freedesktop attributes browsers use, only where the browser didn't set them itself.
    // A filesystem without user attributes (FAT, most network drives) just says no.
    static void stamp(const std::string &path, const json::Value &entry) {
        auto get = [&](const char *name) {
            char buf[4096];
            const ssize_t n = ::getxattr(path.c_str(), name, buf, sizeof buf);
            return n > 0 ? std::string(buf, size_t(n)) : std::string();
        };
        auto set = [&](const char *name, const std::string &v) {
            if (get(name) != v) ::setxattr(path.c_str(), name, v.data(), v.size(), 0);
        };
        const std::string doc = json::dump(entry);
        if (doc.size() <= 2048) set("user.stillwater.source", doc);
        const std::string url = entry.str("source_url");
        if (!url.empty() && get("user.xdg.origin.url").empty()) set("user.xdg.origin.url", url);
    }

    void scheduleSave() {
        dirty_ = true;
        if (!d_.loop.active(saveTimer_)) saveTimer_ = d_.loop.timer(kSaveDelayMs, [this] { flush(); });
        changed();
    }

    void flush() {
        d_.loop.cancel(saveTimer_);
        if (!dirty_) return;
        dirty_ = false;
        makeDirs(dbPath_.substr(0, dbPath_.rfind('/')));
        if (!writeAtomic(dbPath_, json::dump(db_) + "\n")) std::fprintf(stderr, "settingsd files: can't write %s\n", dbPath_.c_str());
    }

    static int64_t nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    static void makeDirs(const std::string &dir) {
        for (size_t p = dir.find('/', 1); p != std::string::npos; p = dir.find('/', p + 1)) ::mkdir(dir.substr(0, p).c_str(), 0755);
        ::mkdir(dir.c_str(), 0755);
    }

    // ---- browser history (on the worker) ----

    struct Job {
        enum Kind { Lookup, Since } kind;
        std::string path;
        int64_t mtimeMs;
        std::string family;
        int attempt;
        int64_t sinceMs;
    };
    struct Result {
        Job job;
        std::optional<history::Download> found;
        std::vector<history::Download> all;
    };

    void startWorker() {
        doneFd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (doneFd_ < 0) return;
        doneWatch_ = d_.loop.watch(doneFd_, POLLIN, [this](short) { onResults(); });
        worker_ = std::thread([this] { work(); });
    }

    void stopWorker() {
        {
            std::lock_guard lock(mu_);
            quit_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
        if (doneFd_ >= 0) d_.loop.unwatch(doneWatch_), ::close(doneFd_), doneFd_ = -1;
    }

    void submit(Job job) {
        if (doneFd_ < 0) return;
        {
            std::lock_guard lock(mu_);
            jobs_.push_back(std::move(job));
        }
        cv_.notify_one();
    }

    void work() {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(mu_);
                cv_.wait(lock, [this] { return quit_ || !jobs_.empty(); });
                if (quit_) return;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            Result r{job, std::nullopt, {}};
            if (job.kind == Job::Lookup) r.found = history::lookup(job.path, job.mtimeMs, job.family);
            else r.all = history::since(job.sinceMs);
            {
                std::lock_guard lock(mu_);
                results_.push_back(std::move(r));
            }
            const uint64_t one = 1;
            [[maybe_unused]] ssize_t n = ::write(doneFd_, &one, sizeof one);
        }
    }

    void onResults() {
        uint64_t n;
        while (::read(doneFd_, &n, sizeof n) > 0) {}
        std::deque<Result> done;
        {
            std::lock_guard lock(mu_);
            done.swap(results_);
        }
        if (fan_ < 0) return;  // the shell took over meanwhile
        for (Result &r : done) {
            if (r.job.kind == Job::Lookup) {
                if (r.found) applyHistory(r.job.path, *r.found);
                else if (r.job.attempt + 1 < int(std::size(kHistoryRetryMs))) lookupHistory(r.job.path, r.job.family, r.job.attempt + 1);
                continue;
            }
            int filled = 0;
            for (const history::Download &d : r.all) {
                if (!underRoot(d.path)) continue;
                const json::Value *e = db_.get(d.path);
                if (e && e->str("attributed_by") == "history") continue;
                if (!history::matchesMtime(d, fileMtimeMs(d.path))) continue;
                if (applyHistory(d.path, d)) ++filled;
            }
            if (filled) std::fprintf(stderr, "settingsd files: attributed %d files from browser download history\n", filled);
        }
    }

    // Tries the browsers' records for path, as the shell does: family as history::lookup takes it.
    void lookupHistory(const std::string &path, const std::string &family, int attempt) {
        historyTimers_.push_back(d_.loop.timer(kHistoryRetryMs[attempt], [this, path, family, attempt] {
            const int64_t m = fileMtimeMs(path);
            if (m >= 0) submit({Job::Lookup, path, m, family, attempt, 0});
        }));
        if (historyTimers_.size() > 64) historyTimers_.erase(historyTimers_.begin());  // long fired
    }

    bool underRoot(const std::string &path) const {
        for (const auto &[h, dir] : dirs_)
            if (path.size() > dir.path.size() && path.compare(0, dir.path.size(), dir.path) == 0 && path[dir.path.size()] == '/') return true;
        return false;
    }

    // FileTracker::applyHistory: true when the entry changed.
    bool applyHistory(const std::string &path, const history::Download &dl) {
        if (fileMtimeMs(path) < 0) return false;
        json::Value before;
        before.kind = json::Value::Object;
        if (const json::Value *e = db_.get(path)) before = *e;
        const bool caught = before.get("pid") && !(before.get("inferred") && before.get("inferred")->b);
        // A process caught writing it that isn't a browser knows better: the record is a download
        // that merely ended about then.
        if (caught && !history::isBrowserComm(before.str("app_name"))) return false;
        json::Value entry;
        entry.kind = json::Value::Object;
        if (caught) entry = before;  // a caught browser keeps its process details
        else entry.o.emplace_back("app_name", jstr(dl.browser));
        static const char *const drop[] = {"inferred", "desktop_id", "chrome_app_id", "chrome_profile_dir", "firefox_profile_ulid", "source_url", "attributed_by"};
        entry.o.erase(std::remove_if(entry.o.begin(), entry.o.end(),
                                     [](const auto &kv) { return std::find_if(std::begin(drop), std::end(drop), [&](const char *k) { return kv.first == k; }) != std::end(drop); }),
                      entry.o.end());
        if (!dl.desktopId.empty()) entry.o.emplace_back("desktop_id", jstr(dl.desktopId));
        if (!dl.chromeAppId.empty()) entry.o.emplace_back("chrome_app_id", jstr(dl.chromeAppId)), entry.o.emplace_back("chrome_profile_dir", jstr(dl.chromeProfileDir));
        if (!dl.firefoxProfileUlid.empty()) entry.o.emplace_back("firefox_profile_ulid", jstr(dl.firefoxProfileUlid));
        if (!dl.sourceUrl.empty()) entry.o.emplace_back("source_url", jstr(dl.sourceUrl));
        entry.o.emplace_back("attributed_by", jstr("history"));
        if (!entry.get("timestamp")) entry.o.emplace_back("timestamp", jstr(isoAt(dl.endMs)));
        if (json::dump(entry) == json::dump(before)) return false;
        stamp(path, entry);
        erase(path);
        db_.o.emplace_back(path, std::move(entry));
        scheduleSave();
        return true;
    }

    // ---- download notifications (DownloadNotifier) ----

    struct Active {
        std::string path;
        int64_t startedMs = 0, lastSize = 0, lastSampleMs = 0;
        double bytesPerSec = 0;
        uint32_t notification = 0;
        bool inFlight = false;  // a Notify not answered yet: its id is needed to update in place
        std::string lastBody;
    };

    // In-progress browser downloads directly in Downloads, by temp name.
    void trackDownload(const std::string &path) {
        if (activeByPath_.count(path) || partialSuffix(path).empty() || downloadsRoot_.empty() || dirName(path) != downloadsRoot_) return;
        if (fileMtimeMs(path) < 0) return;
        const int id = ++nextDownload_;
        activeByPath_[path] = id;
        Active &a = downloads_[id];
        a.path = path;
        a.startedMs = monoMs();
        if (!d_.loop.active(tickTimer_)) tickTimer_ = d_.loop.timer(1000, [this] { tick(); }, 1000);
        changed();
    }

    void downloadGone(const std::string &path) {
        auto it = activeByPath_.find(path);
        if (it == activeByPath_.end()) return;
        const int id = it->second;
        activeByPath_.erase(it);
        dropDownload(id);
    }

    void downloadFinished(int id, const std::string &path) {
        dropDownload(id);
        // One that finished faster than a scan gets its writer a moment later (the browser inference).
        d_.loop.timer(kCompleteDelayMs, [this, path, life = std::weak_ptr<int>(life_)] {
            if (!life.expired() && fan_ >= 0) notifyComplete(path);
        });
    }

    void dropDownload(int id) {
        auto it = downloads_.find(id);
        if (it == downloads_.end()) return;
        closeNotification(d_, it->second.notification);  // one still in flight is closed when it answers
        downloads_.erase(it);
        if (downloads_.empty()) d_.loop.cancel(tickTimer_);
        changed();
    }

    void tick() {
        const int64_t now = monoMs();
        for (auto &[id, a] : downloads_) {
            const int64_t size = fileSize(a.path);
            if (size < 0) continue;  // mid-rename: finished or gone follows
            if (a.lastSampleMs > 0 && now > a.lastSampleMs) {
                const double rate = double(size - a.lastSize) * 1000.0 / double(now - a.lastSampleMs);
                // Smoothed, so the figure doesn't jump with every network hiccup.
                a.bytesPerSec = a.bytesPerSec <= 0 ? rate : 0.6 * a.bytesPerSec + 0.4 * std::max(0.0, rate);
            }
            a.lastSize = size;
            a.lastSampleMs = now;
            if (now - a.startedMs < kShowAfterMs || a.inFlight) continue;
            const std::string body = a.bytesPerSec >= 1 ? sizeText(size) + " · " + sizeText(int64_t(a.bytesPerSec)) + "/s" : sizeText(size) + " · stalled";
            if (body == a.lastBody) continue;
            a.lastBody = body;
            Notice n;
            std::tie(n.app, n.icon) = sourceFor(a.path);
            n.summary = "Downloading " + displayName(a.path);
            n.body = body;
            n.category = "transfer";
            n.urgency = 0;
            n.suppressSound = true;
            n.replaces = a.notification;  // in place after the first
            a.inFlight = true;
            notifyAsync(d_, n, [this, id = id, life = std::weak_ptr<int>(life_)](uint32_t nid) {
                if (life.expired()) return;
                auto it = downloads_.find(id);
                if (it == downloads_.end()) {
                    closeNotification(d_, nid);  // finished or cancelled while it was on its way
                    return;
                }
                it->second.inFlight = false;
                if (nid) it->second.notification = nid;
            });
        }
    }

    void notifyComplete(const std::string &path) {
        const int64_t size = fileSize(path);
        if (size < 0) return;
        Notice n;
        std::tie(n.app, n.icon) = sourceFor(path);
        n.summary = "Download complete";
        n.body = path.substr(path.rfind('/') + 1) + " · " + sizeText(size);
        n.actions = {"open", "Open", "reveal", "Show in Folder"};
        n.category = "transfer.complete";
        notifyAsync(d_, n, [this, path, life = std::weak_ptr<int>(life_)](uint32_t nid) {
            if (life.expired() || !nid) return;
            finished_.emplace_back(nid, path);
            while (finished_.size() > kMaxFinished) finished_.pop_front();
        });
    }

    void onAction(uint32_t id, const std::string &key) {
        for (auto it = finished_.begin(); it != finished_.end(); ++it) {
            if (it->first != id) continue;
            const std::string path = it->second;
            finished_.erase(it);
            if (key == "reveal") reveal(path);
            else if (key == "open" || key == "default") spawn({"xdg-open", path});
            return;
        }
    }

    // FileManager1 opens the folder with the file selected; xdg-open on the folder is the fallback.
    void reveal(const std::string &path) {
        std::string uri = "file://";
        for (unsigned char c : path) {
            if (std::isalnum(c) || std::strchr("/-._~", c)) uri += char(c);
            else {
                char hex[4];
                std::snprintf(hex, sizeof hex, "%%%02X", c);
                uri += hex;
            }
        }
        const std::string dir = dirName(path);
        const bool ok = d_.session && *d_.session &&
                        stillwater::svc::sdbus::callAsync(
                            d_.session->get(), "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1", "ShowItems",
                            [uri](sd_bus_message *m) {
                                int r = sd_bus_message_append(m, "as", 1, uri.c_str());
                                return r < 0 ? r : sd_bus_message_append(m, "s", "");
                            },
                            [dir](sd_bus_message *, const sd_bus_error *e) {
                                if (e) spawn({"xdg-open", dir});
                            });
        if (!ok) spawn({"xdg-open", dir});
    }

    // { name, icon } for a notification: the writing app, else the Downloads folder.
    std::pair<std::string, std::string> sourceFor(const std::string &path) const {
        const std::string c = canonical(path);
        const json::Value *e = db_.get(c.empty() ? path : c);
        if (!e) e = db_.get(path);
        if (e) {
            if (auto app = stillwater::attribution::writerApp(*e); app && !app->name.empty()) return {app->name, app->icon};
            if (std::string name = stillwater::attribution::fallbackName(*e); !name.empty()) return {name, "folder-download"};
        }
        return {"Downloads", "folder-download"};
    }

    std::string dbPath_, lockPath_, downloadsRoot_, screenshots_;
    json::Value db_;
    int fan_ = -1, watch_ = -1;
    uint64_t pollTimer_ = 0, saveTimer_ = 0, backfillTimer_ = 0, tickTimer_ = 0, stampTimer_ = 0;
    std::vector<std::string> stampQueue_;  // the stamp pass's paths still to do
    static constexpr size_t kStampSlice = 100;
    static constexpr int kStampGapMs = 50;
    std::vector<uint64_t> historyTimers_;
    std::shared_ptr<int> life_ = std::make_shared<int>(0);  // callbacks after stop() see it gone

    std::thread worker_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    std::deque<Result> results_;
    bool quit_ = false;
    int doneFd_ = -1, doneWatch_ = -1;

    std::map<int, Active> downloads_;           // id -> in progress
    std::map<std::string, int> activeByPath_;   // temp name -> id
    int nextDownload_ = 0;
    std::deque<std::pair<uint32_t, std::string>> finished_;  // "Download complete" ids still able to act
    bool warned_ = false, dirty_ = false;
    std::map<std::string, Dir> dirs_;               // directory handle -> folder
    std::map<std::string, std::string> partial_;    // finished name -> "crdownload" | "part"
    std::map<std::string, int64_t> lastMiss_;
    std::deque<int> recent_;
};

}  // namespace

std::unique_ptr<Service> makeFiles(Daemon &d) { return std::make_unique<Files>(d); }

}  // namespace settingsd
