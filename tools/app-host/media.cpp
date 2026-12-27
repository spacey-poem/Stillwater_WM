// The media interface's host side (media.hpp): the queue, libmpv, the scan and cover workers.
#include "media.hpp"
#include "outside.hpp"
#include "mpris.hpp"
#include "net.hpp"

#include "video/mpv_api.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace swapp {

namespace {

constexpr size_t kMaxQueue = 20000;
constexpr size_t kMaxScans = 4;
constexpr size_t kMaxCoverJobs = 256;
constexpr size_t kMaxCoverResults = 128;
constexpr uint32_t kArtSize = 512;

swr_str S(const std::string &s) { return {s.data(), s.size()}; }
std::string str(swr_str s) { return s.ptr ? std::string(s.ptr, s.len) : std::string(); }

uint64_t monoMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1000000;
}

void wake(int fd) {
    const uint64_t one = 1;
    if (fd >= 0) (void)!::write(fd, &one, sizeof one);
}

void drain(int fd) {
    uint64_t v;
    while (fd >= 0 && ::read(fd, &v, sizeof v) == sizeof v) {
    }
}

void closeFd(int &fd) {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

std::string baseName(const std::string &p) { return p.substr(p.rfind('/') + 1); }

// ---- workers ----

struct ScanJob {
    uint32_t id = 0;
    std::string folder;
    int root = -1;
    std::unordered_map<std::string, int64_t> known;
    std::atomic<bool> cancel{false};
    std::mutex mu;  // guards what follows
    std::vector<Tags> found;
    std::vector<std::string> removed;
    uint32_t seen = 0;
    bool done = false, fresh = false;
    bool announced = false;  // main thread only
    std::thread th;
};

struct CoverJob {
    uint32_t id = 0;   // 0: for MPRIS (art)
    uint64_t uid = 0;  // art: the item
    int fd = -1, dir = -1;
    uint32_t size = 0;
    std::string artPath;
};

struct CoverResult {
    bool ok = false;
    std::string bytes, err;
};

// The last name of "a/b/c" or "a/b/c/".
std::string lastName(std::string p) {
    while (!p.empty() && p.back() == '/') p.pop_back();
    const auto s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

void walk(ScanJob &job, int dirFd, const std::string &rel, int depth, std::unordered_set<std::string> &seen, uint64_t &lastWake, int wakeFd) {
    const int fd = ::dup(dirFd);
    if (fd < 0) return;
    DIR *dir = ::fdopendir(fd);
    if (!dir) {
        ::close(fd);
        return;
    }
    int dirCover = -1;  // unknown
    while (dirent *de = ::readdir(dir)) {
        if (job.cancel) break;
        const std::string name = de->d_name;
        if (name.empty() || name[0] == '.') continue;  // ".", "..", hidden
        struct stat st;
        if (::fstatat(::dirfd(dir), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth >= 32) continue;
            const int sub = ::openat(::dirfd(dir), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub < 0) continue;
            walk(job, sub, rel + name + "/", depth + 1, seen, lastWake, wakeFd);
            ::close(sub);
            continue;
        }
        if (!S_ISREG(st.st_mode) || !isAudioName(name)) continue;
        const std::string path = rel + name;
        seen.insert(path);
        {
            std::lock_guard lock(job.mu);
            ++job.seen;
        }
        if (auto k = job.known.find(path); k != job.known.end() && k->second == int64_t(st.st_mtim.tv_sec)) continue;
        const int f = ::openat(::dirfd(dir), de->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (f < 0) continue;
        Tags t;
        std::string err;
        const bool ok = readTags(f, t, err);
        ::close(f);
        if (!ok) continue;
        t.path = path;
        t.size = uint64_t(st.st_size);
        t.modified = int64_t(st.st_mtim.tv_sec);
        if (!t.hasCover) {
            if (dirCover < 0) {
                dirCover = folderHasCover(::dirfd(dir)) ? 1 : 0;
                // A disc folder's cover is usually the album folder's (never above the grant: rel "").
                if (!dirCover && rel.size() > 1 && isDiscFolder(lastName(rel))) {
                    const int up = ::openat(::dirfd(dir), "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                    if (up >= 0) dirCover = folderHasCover(up) ? 1 : 0, ::close(up);
                }
            }
            t.hasCover = dirCover == 1;
        }
        bool tell = false;
        {
            std::lock_guard lock(job.mu);
            job.found.push_back(std::move(t));
            const uint64_t now = monoMs();
            if (job.found.size() >= 64 || now - lastWake > 250) {
                job.fresh = true;
                lastWake = now;
                tell = true;
            }
        }
        if (tell) wake(wakeFd);
    }
    ::closedir(dir);
}

}  // namespace

// libmpv, opened at run time (libs/video's loader): a machine without it keeps the library,
// tags and covers and loses only playback. Called only once init() has the library.
static const stillwater::video::MpvApi &mpvLib() { return *stillwater::video::mpvApi(); }

// ---- Impl ----

struct Media::Impl {
    Media &m;
    int wakeFd = -1;  // the workers -> the app's loop
    int mpvFd = -1;   // mpv's wakeup -> the app's loop
    mpv_handle *mpv = nullptr;
    std::string mpvWhy;

    uint32_t nextId = 1;
    std::map<uint32_t, std::unique_ptr<ScanJob>> scans;

    std::thread coverTh;
    std::mutex cmu;  // guards cjobs, cquit, results, coversDone, artDone
    std::condition_variable ccv;
    std::deque<CoverJob> cjobs;
    bool cquit = false;
    std::map<uint32_t, CoverResult> results;
    std::vector<uint32_t> coversDone;
    std::vector<std::pair<uint64_t, std::string>> artDone;
    std::map<uint64_t, std::string> art;  // uid -> picture file
    std::set<uint64_t> artAsked;
    std::string artDir;
    std::string streamDir;

    uint64_t nextUid = 1;
    uint64_t curUid = 0, nextUidQ = 0;  // the items mpv holds: the current and the next
    uint64_t waitingUrlUid = 0;         // current item is waiting for update-stream
    uint64_t needUrlAskedUid = 0;       // deduplicates media:need-url per uid
    int64_t curEntry = 0, nextEntry = 0; // their mpv playlist entry ids
    uint64_t lastUid = 0;               // where play starts after a stop
    bool paused = false;
    double duration = 0;
    // The position and mute as mpv last told them (observed): status() never waits on mpv's core,
    // which can be busy for a while opening or closing a file. posS at monotonic posAt (ms).
    double posS = 0;
    uint64_t posAt = 0;
    bool muted = false;
    double position() const {
        if (!curUid) return 0;
        double p = posS + (paused ? 0.0 : double(monoMs() - posAt) / 1000.0);
        if (duration > 0) p = std::min(p, duration);
        return std::max(p, 0.0);
    }
    void setPosition(double s) {
        posS = s;
        posAt = monoMs();
    }
    std::vector<uint64_t> order;        // shuffled play order (shuffle on)
    std::vector<uint64_t> history;      // what played before, for previous
    std::string error;
    mutable std::unordered_map<uint64_t, int> index;
    mutable bool indexDirty = true;
    std::mt19937 rng{std::random_device{}()};

    Events pending;
    uint32_t statusSerial = 0, queueSerial = 0;
    std::unique_ptr<Mpris> mpris;

    explicit Impl(Media &media) : m(media) {}

    // ---- the queue ----
    int idx(uint64_t uid) const {
        if (!uid) return -1;
        if (indexDirty) {
            index.clear();
            for (size_t i = 0; i < m.items_.size(); ++i) index[m.items_[i].uid] = int(i);
            indexDirty = false;
        }
        auto it = index.find(uid);
        return it == index.end() ? -1 : it->second;
    }
    void queueChanged() {
        indexDirty = true;
        pending.queue = true;
        pending.queueSerial = ++queueSerial;
        markStatus();  // the serial is in the status
        if (mpris) mpris->trackListChanged();
    }
    void markStatus() {
        pending.status = true;
        pending.statusSerial = ++statusSerial;
        if (mpris) mpris->statusChanged();
    }
    void trackChanged() {
        setPosition(0);
        markStatus();
        if (mpris) {
            mpris->metadataChanged();
            mpris->trackListChanged();
        }
    }

    // The index that plays after `cur`: by the queue, or the shuffled order; wraps with repeat all.
    // `honorOne`: repeat one gives none (mpv loops the file itself).
    int following(int cur, bool honorOne) const {
        const int n = int(m.items_.size());
        if (cur < 0 || n == 0) return -1;
        if (honorOne && m.repeat_ == 2) return -1;
        if (!m.shuffle_) {
            if (cur + 1 < n) return cur + 1;
            return m.repeat_ == 1 ? 0 : -1;
        }
        const uint64_t uid = m.items_[size_t(cur)].uid;
        auto pos = std::find(order.begin(), order.end(), uid);
        if (pos != order.end() && pos + 1 != order.end()) return idx(*(pos + 1));
        return m.repeat_ == 1 && !order.empty() ? idx(order.front()) : -1;
    }
    void reshuffle(uint64_t first) {
        order.clear();
        for (const auto &it : m.items_)
            if (it.uid != first) order.push_back(it.uid);
        std::shuffle(order.begin(), order.end(), rng);
        if (first && idx(first) >= 0) order.insert(order.begin(), first);
    }
    int firstToPlay() const {
        if (m.shuffle_ && !order.empty()) return idx(order.front());
        return m.items_.empty() ? -1 : 0;
    }
    void pushHistory(uint64_t uid) {
        if (!uid) return;
        history.push_back(uid);
        if (history.size() > 500) history.erase(history.begin(), history.begin() + 100);
    }

    // ---- mpv ----
    bool init() {
        const char *missing = nullptr;
        if (!stillwater::video::mpvApi(&missing)) return mpvWhy = std::string("no playback: ") + (missing ? missing : "libmpv not found"), false;
        mpv = mpvLib().create();
        if (!mpv) return mpvWhy = "libmpv couldn't start", false;
        auto opt = [&](const char *k, const char *v) { mpvLib().set_option_string(mpv, k, v); };
        opt("config", "no");
        opt("terminal", "no");
        opt("idle", "yes");
        opt("vid", "no");
        opt("video", "no");
        opt("audio-display", "no");
        opt("input-default-bindings", "no");
        opt("input-vo-keyboard", "no");
        opt("osc", "no");
        opt("ytdl", "no");
        opt("load-scripts", "no");
        opt("resume-playback", "no");
        opt("save-position-on-quit", "no");
        opt("keep-open", "no");
        opt("gapless-audio", "weak");
        opt("prefetch-playlist", "yes");
        opt("audio-client-name", m.identity_.c_str());
        if (const std::string via = m.outside_.proxyUrl(); !via.empty()) opt("http-proxy", via.c_str());
        if (const char *ao = std::getenv("STILLWATER_MEDIA_AO"); ao && *ao) opt("ao", ao);  // tests: null
        if (mpvLib().initialize(mpv) < 0) {
            mpvLib().terminate_destroy(mpv);
            mpv = nullptr;
            return mpvWhy = "libmpv couldn't start", false;
        }
        mpvLib().observe_property(mpv, 1, "pause", MPV_FORMAT_FLAG);
        mpvLib().observe_property(mpv, 2, "duration", MPV_FORMAT_DOUBLE);
        mpvLib().observe_property(mpv, 3, "time-pos", MPV_FORMAT_DOUBLE);
        mpvLib().observe_property(mpv, 4, "mute", MPV_FORMAT_FLAG);
        mpvFd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        mpvLib().set_wakeup_callback(mpv, [](void *d) { wake(*static_cast<int *>(d)); }, &mpvFd);
        return true;
    }

    void cmd(std::initializer_list<const char *> args) {
        std::vector<const char *> a(args);
        a.push_back(nullptr);
        mpvLib().command(mpv, a.data());
    }
    void setFlag(const char *name, bool v) {
        int f = v ? 1 : 0;
        mpvLib().set_property(mpv, name, MPV_FORMAT_FLAG, &f);
    }
    int64_t getInt(const std::string &name) const {
        int64_t v = 0;
        return mpv && mpvLib().get_property(mpv, name.c_str(), MPV_FORMAT_INT64, &v) >= 0 ? v : -1;
    }
    int entryIndex(int64_t id) const {
        if (id <= 0) return -1;
        const int64_t n = getInt("playlist/count");
        for (int64_t i = 0; i < n; ++i)
            if (getInt("playlist/" + std::to_string(i) + "/id") == id) return int(i);
        return -1;
    }
    void removeEntry(int64_t id) {
        if (const int i = entryIndex(id); i >= 0) {
            const std::string s = std::to_string(i);
            cmd({"playlist-remove", s.c_str()});
        }
    }

    // Opens the item beneath its folder (or prepares stream URL/headers) and hands it to mpv;
    // its playlist entry id, or -1 and why not.
    int64_t load(const Item &it, const char *mode, std::string &why) {
        std::string target;
        int fd = -1;
        if (it.isStream) {
            if (it.url.empty()) {
                why = "stream url is empty";
                return -1;
            }
            if (!validateNetUrl(m.outside_.hosts(), it.url, why)) return -1;
            std::string ua, referer, fields;
            for (const auto &[k, v] : it.headers) {
                std::string lk = k;
                for (char &ch : lk) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (lk == "user-agent") ua = v;
                else if (lk == "referer") referer = v;
                else if (lk != "host" && lk != "connection" && !k.empty()) {
                    if (!fields.empty()) fields += ',';
                    fields += k + ": " + v;
                }
            }
            mpvLib().set_property_string(mpv, "user-agent", ua.empty() ? "stillwater-app" : ua.c_str());
            mpvLib().set_property_string(mpv, "referrer", referer.c_str());
            mpvLib().set_property_string(mpv, "http-header-fields", fields.c_str());
            if (!it.cookies.empty() && !streamDir.empty()) {
                const std::string cpath = streamDir + "/cookies-" + std::to_string(it.uid) + ".txt";
                std::ofstream out(cpath, std::ios::binary | std::ios::trunc);
                if (out) {
                    out.write(it.cookies.data(), std::streamsize(it.cookies.size()));
                    out.close();
                    ::chmod(cpath.c_str(), 0600);
                    mpvLib().set_property_string(mpv, "cookies", "yes");
                    mpvLib().set_property_string(mpv, "cookies-file", cpath.c_str());
                }
            } else {
                mpvLib().set_property_string(mpv, "cookies", "no");
                mpvLib().set_property_string(mpv, "cookies-file", "");
            }
            target = it.url;
        } else {
            fd = m.folders_.openFile(it.folder, it.path, why);
            if (fd < 0) return -1;
            target = "fdclose://" + std::to_string(fd);
        }
        const char *args[] = {"loadfile", target.c_str(), mode, nullptr};
        mpv_node res{};
        const int r = mpvLib().command_ret(mpv, args, &res);
        if (r < 0) {
            if (fd >= 0) ::close(fd);
            why = mpvLib().error_string(r);
            return -1;
        }
        int64_t id = 0;
        if (res.format == MPV_FORMAT_NODE_MAP && res.u.list)
            for (int i = 0; i < res.u.list->num; ++i)
                if (!std::strcmp(res.u.list->keys[i], "playlist_entry_id") && res.u.list->values[i].format == MPV_FORMAT_INT64)
                    id = res.u.list->values[i].u.int64;
        mpvLib().free_node_contents(&res);
        if (id <= 0) {  // an mpv that doesn't say: the last entry's
            const int64_t n = getInt("playlist/count");
            id = n > 0 ? getInt("playlist/" + std::to_string(n - 1) + "/id") : -1;
        }
        return id;
    }

    void askNeedUrl(int index) {
        if (index < 0 || index >= int(m.items_.size())) return;
        const Item &it = m.items_[size_t(index)];
        if (!it.isStream || !it.url.empty() || needUrlAskedUid == it.uid) return;
        needUrlAskedUid = it.uid;
        pending.needUrl.push_back(uint32_t(index));
    }

    void applyLoop() {
        if (mpv) mpvLib().set_property_string(mpv, "loop-file", m.repeat_ == 2 ? "inf" : "no");
    }

    // The next item in mpv's playlist, again (after the queue, shuffle or repeat changed).
    void appendNext() {
        if (nextEntry) removeEntry(nextEntry);
        nextEntry = 0;
        nextUidQ = 0;
        const int c = idx(curUid);
        if (c < 0 || waitingUrlUid == curUid) return;
        int nx = following(c, true);
        for (size_t tries = 0; nx >= 0 && tries < m.items_.size(); ++tries) {
            const Item &nextIt = m.items_[size_t(nx)];
            if (nextIt.isStream && nextIt.url.empty()) {
                askNeedUrl(nx);
                return;
            }
            std::string why;
            const int64_t e = load(nextIt, "append", why);
            if (e > 0) {
                nextEntry = e;
                nextUidQ = nextIt.uid;
                return;
            }
            error = (nextIt.title.empty() ? baseName(nextIt.path) : nextIt.title) + ": " + why;
            nx = following(nx, true);
            if (nx == c) break;
        }
    }
    void refreshNext() {
        const int c = idx(curUid);
        if (c < 0 || waitingUrlUid == curUid) return;
        const int nx = following(c, true);
        const uint64_t want = nx >= 0 ? m.items_[size_t(nx)].uid : 0;
        if (want != nextUidQ) appendNext();
    }

    void startAt(int i, bool play, bool remember = true) {
        if (!mpv) return;
        const int n = int(m.items_.size());
        const int first = i;
        for (int tries = 0; i >= 0 && i < n && tries < n; ++tries) {
            const Item &it = m.items_[size_t(i)];
            if (it.isStream && it.url.empty()) {
                if (remember && curUid && curUid != it.uid) pushHistory(curUid);
                cmd({"stop"});
                curUid = lastUid = it.uid;
                waitingUrlUid = it.uid;
                curEntry = nextEntry = 0;
                nextUidQ = 0;
                paused = !play;
                error.clear();
                duration = it.durationMs / 1000.0;
                applyLoop();
                trackChanged();
                askNeedUrl(i);
                return;
            }
            std::string why;
            const int64_t e = load(it, "replace", why);
            if (e > 0) {
                const uint64_t uid = it.uid;
                if (remember && curUid && curUid != uid) pushHistory(curUid);
                curUid = lastUid = uid;
                waitingUrlUid = 0;
                curEntry = e;
                nextEntry = 0;
                nextUidQ = 0;
                paused = !play;
                setFlag("pause", !play);
                error.clear();
                duration = it.durationMs / 1000.0;
                applyLoop();
                appendNext();
                trackChanged();
                return;
            }
            error = (it.title.empty() ? baseName(it.path) : it.title) + ": " + why;
            i = following(i, false);
            if (i == first) break;
        }
        stopNow();
    }

    void stopNow() {
        if (mpv) cmd({"stop"});
        const bool was = curUid != 0;
        curUid = 0;
        waitingUrlUid = 0;
        needUrlAskedUid = 0;
        curEntry = nextEntry = 0;
        nextUidQ = 0;
        if (was) trackChanged();
        else markStatus();
    }

    void processMpv() {
        if (!mpv) return;
        drain(mpvFd);
        for (;;) {
            mpv_event *ev = mpvLib().wait_event(mpv, 0);
            if (!ev || ev->event_id == MPV_EVENT_NONE) break;
            switch (ev->event_id) {
            case MPV_EVENT_START_FILE: {
                const int64_t entry = static_cast<mpv_event_start_file *>(ev->data)->playlist_entry_id;
                if (entry && entry == nextEntry) {  // gapless: on to the next
                    pushHistory(curUid);
                    const int64_t old = curEntry;
                    curUid = lastUid = nextUidQ;
                    waitingUrlUid = 0;
                    curEntry = entry;
                    nextEntry = 0;
                    nextUidQ = 0;
                    if (old) removeEntry(old);
                    if (const int c = idx(curUid); c >= 0) duration = m.items_[size_t(c)].durationMs / 1000.0;
                    appendNext();
                    trackChanged();
                }
                break;
            }
            case MPV_EVENT_END_FILE: {
                const auto *e = static_cast<mpv_event_end_file *>(ev->data);
                if (e->playlist_entry_id != curEntry) break;
                if (e->reason == MPV_END_FILE_REASON_ERROR) {
                    const int c = idx(curUid);
                    const std::string label = c >= 0 ? (m.items_[size_t(c)].title.empty() ? baseName(m.items_[size_t(c)].path) : m.items_[size_t(c)].title) : std::string();
                    error = (label.empty() ? std::string() : label + ": ") + mpvLib().error_string(e->error);
                    markStatus();
                }
                if ((e->reason == MPV_END_FILE_REASON_EOF || e->reason == MPV_END_FILE_REASON_ERROR) && !nextEntry) {
                    const int c = idx(curUid);
                    const int nx = following(c, true);
                    if (e->reason == MPV_END_FILE_REASON_EOF && nx >= 0 && m.items_[size_t(nx)].isStream && m.items_[size_t(nx)].url.empty()) {
                        startAt(nx, !paused, true);
                        break;
                    }
                    // The end of the queue: stopped, ready to start again from the top.
                    if (c >= 0 && m.items_.size()) lastUid = m.shuffle_ && !order.empty() ? order.front() : m.items_.front().uid;
                    curUid = 0;
                    curEntry = 0;
                    trackChanged();
                }
                break;
            }
            case MPV_EVENT_PROPERTY_CHANGE: {
                const auto *p = static_cast<mpv_event_property *>(ev->data);
                if (ev->reply_userdata == 1 && p->format == MPV_FORMAT_FLAG) {
                    const bool now = *static_cast<int *>(p->data) != 0;
                    if (now != paused) {
                        setPosition(position());  // the clock stops or starts here
                        paused = now;
                        markStatus();
                    }
                } else if (ev->reply_userdata == 3) {
                    // NONE between files: the new one starts at 0.
                    setPosition(p->format == MPV_FORMAT_DOUBLE ? *static_cast<double *>(p->data) : 0.0);
                } else if (ev->reply_userdata == 4 && p->format == MPV_FORMAT_FLAG) {
                    muted = *static_cast<int *>(p->data) != 0;
                } else if (ev->reply_userdata == 2 && p->format == MPV_FORMAT_DOUBLE) {
                    const double d = *static_cast<double *>(p->data);
                    if (d > 0 && std::abs(d - duration) > 0.5) {
                        duration = d;
                        markStatus();
                        if (mpris) mpris->metadataChanged();
                    }
                }
                break;
            }
            case MPV_EVENT_SHUTDOWN: mpvWhy = "libmpv stopped"; break;
            default: break;
            }
        }
    }

    // ---- covers ----
    void coverLoop() {
        for (;;) {
            CoverJob job;
            {
                std::unique_lock lock(cmu);
                ccv.wait(lock, [&] { return cquit || !cjobs.empty(); });
                if (cquit) return;
                job = std::move(cjobs.front());
                cjobs.pop_front();
            }
            CoverResult r;
            std::string bytes;
            r.ok = readCover(job.fd, job.dir, bytes, r.err);
            closeFd(job.fd);
            closeFd(job.dir);
            if (r.ok) {
                r.bytes = scaleCover(bytes, job.size);
                if (r.bytes.empty()) r.ok = false, r.err = "not a picture";
            }
            {
                std::lock_guard lock(cmu);
                if (!job.artPath.empty()) {
                    bool wrote = false;
                    if (r.ok) {
                        const std::string tmp = job.artPath + ".tmp";
                        if (FILE *f = std::fopen(tmp.c_str(), "wb")) {
                            wrote = std::fwrite(r.bytes.data(), 1, r.bytes.size(), f) == r.bytes.size();
                            wrote = (std::fclose(f) == 0) && wrote && std::rename(tmp.c_str(), job.artPath.c_str()) == 0;
                        }
                    }
                    artDone.emplace_back(job.uid, wrote ? job.artPath : std::string());
                } else {
                    results[job.id] = std::move(r);
                    while (results.size() > kMaxCoverResults) results.erase(results.begin());
                    coversDone.push_back(job.id);
                }
            }
            wake(wakeFd);
        }
    }
    // The fds of `path` and its folder, opened here (Folders is the app thread's).
    bool openFor(const std::string &folder, const std::string &path, int &fd, int &dir, std::string &why) {
        fd = m.folders_.openFile(folder, path, why);
        if (fd < 0) return false;
        const auto slash = path.rfind('/');
        const std::string parent = slash == std::string::npos ? "" : path.substr(0, slash);
        std::string w2;
        const int root = m.folders_.openFolder(folder, w2);
        dir = root >= 0 ? openBeneath(root, parent, O_RDONLY | O_DIRECTORY) : -1;
        // A disc folder without a cover of its own: the album folder's ("Album/CD1/01.flac").
        if (dir >= 0 && !parent.empty() && isDiscFolder(lastName(parent)) && !folderHasCover(dir)) {
            const auto s2 = parent.rfind('/');
            const int up = openBeneath(root, s2 == std::string::npos ? "" : parent.substr(0, s2), O_RDONLY | O_DIRECTORY);
            if (up >= 0) ::close(dir), dir = up;
        }
        if (root >= 0) ::close(root);
        return true;
    }
    bool queueCover(CoverJob job) {
        std::lock_guard lock(cmu);
        if (cjobs.size() >= kMaxCoverJobs) {
            closeFd(job.fd);
            closeFd(job.dir);
            return false;
        }
        if (!coverTh.joinable()) coverTh = std::thread([this] { coverLoop(); });
        if (job.id) cjobs.push_back(std::move(job));
        else cjobs.push_front(std::move(job));  // the system's controls first
        ccv.notify_one();
        return true;
    }
    void askArt(const Item &it) {
        if (artDir.empty() || artAsked.count(it.uid)) return;
        artAsked.insert(it.uid);
        CoverJob job;
        job.uid = it.uid;
        job.size = kArtSize;
        job.artPath = artDir + "/" + std::to_string(it.uid) + ".jpg";
        std::string why;
        if (!openFor(it.folder, it.path, job.fd, job.dir, why)) return;
        queueCover(std::move(job));
    }

    void collect() {
        drain(wakeFd);
        for (auto &[id, job] : scans) {
            std::lock_guard lock(job->mu);
            if (job->fresh && !job->announced) {
                job->announced = true;
                pending.scans.push_back(id);
            }
        }
        std::vector<std::pair<uint64_t, std::string>> arts;
        {
            std::lock_guard lock(cmu);
            for (uint32_t id : coversDone) pending.covers.push_back(id);
            coversDone.clear();
            arts.swap(artDone);
        }
        for (auto &[uid, path] : arts) {
            if (path.empty()) continue;
            art[uid] = path;
            if (!mpris) continue;
            if (uid == curUid) mpris->metadataChanged();
            mpris->trackListChanged();
        }
    }

    void endScan(ScanJob &job) {
        job.cancel = true;
        if (job.th.joinable()) job.th.join();
        closeFd(job.root);
    }
};

// ---- Media ----

Media::Media(Folders &folders, const stillwater::plugins::Manifest &m, Outside &outside, Hooks hooks)
    : d(std::make_unique<Impl>(*this)), folders_(folders), outside_(outside), hooks_(std::move(hooks)) {
    identity_ = m.name.empty() ? m.id : m.name;
    desktop_ = m.apps.empty() ? std::string() : "sw." + m.id + "." + m.apps.front().id;
    d->wakeFd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (const char *rt = std::getenv("XDG_RUNTIME_DIR"); rt && *rt) {
        const std::string base = std::string(rt) + "/stillwater";
        ::mkdir(base.c_str(), 0700);
        ::mkdir((base + "/art").c_str(), 0700);
        d->artDir = base + "/art/" + m.id + "-" + std::to_string(::getpid());
        if (::mkdir(d->artDir.c_str(), 0700) != 0 && errno != EEXIST) d->artDir.clear();
        ::mkdir((base + "/media").c_str(), 0700);
        d->streamDir = base + "/media/" + m.id + "-" + std::to_string(::getpid());
        if (::mkdir(d->streamDir.c_str(), 0700) != 0 && errno != EEXIST) d->streamDir.clear();
    }
    d->init();
    std::string bus = "sw_" + m.id;
    for (char &c : bus)
        if (!std::isalnum((unsigned char)c)) c = '_';
    d->mpris = std::make_unique<Mpris>(*this, "org.mpris.MediaPlayer2." + bus);
}

Media::~Media() {
    d->mpris.reset();
    for (auto &[id, job] : d->scans) d->endScan(*job);
    {
        std::lock_guard lock(d->cmu);
        d->cquit = true;
        for (auto &j : d->cjobs) closeFd(j.fd), closeFd(j.dir);
        d->cjobs.clear();
    }
    d->ccv.notify_all();
    if (d->coverTh.joinable()) d->coverTh.join();
    if (d->mpv) mpvLib().terminate_destroy(d->mpv);
    closeFd(d->mpvFd);
    closeFd(d->wakeFd);
    if (!d->artDir.empty()) {
        for (auto &[uid, path] : d->art) ::unlink(path.c_str());
        if (DIR *dir = ::opendir(d->artDir.c_str())) {  // tmp files of a job cut short
            while (dirent *de = ::readdir(dir))
                if (de->d_name[0] != '.') ::unlinkat(::dirfd(dir), de->d_name, 0);
            ::closedir(dir);
        }
        ::rmdir(d->artDir.c_str());
    }
    if (!d->streamDir.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(d->streamDir, ec);
    }
}

std::vector<int> Media::fds() const {
    std::vector<int> out = {d->wakeFd, d->mpvFd};
    if (d->mpris && d->mpris->fd() >= 0) out.push_back(d->mpris->fd());
    return out;
}

int Media::timeoutMs() const { return d->mpris ? d->mpris->timeoutMs() : -1; }

void Media::dispatch() {
    d->processMpv();
    d->collect();
    if (d->mpris) d->mpris->process();
}

void Media::flush() {
    if (d->mpris) d->mpris->flush();
}

bool Media::playing() const { return d->curUid && !d->paused; }
bool Media::active() const { return d->curUid != 0; }

Media::Events Media::takeEvents() {
    Events e = std::move(d->pending);
    d->pending = Events{};
    return e;
}

bool Media::hasEvents() const { return d->pending.any(); }

int Media::currentIndex() const { return d->idx(d->curUid); }
int Media::indexOf(uint64_t uid) const { return d->idx(uid); }

std::vector<int> Media::upcoming(size_t n) const {
    std::vector<int> out;
    int c = currentIndex();
    if (c < 0) return out;
    std::set<int> seen = {c};
    while (out.size() < n) {
        c = d->following(c, false);
        if (c < 0 || seen.count(c)) break;
        seen.insert(c);
        out.push_back(c);
    }
    return out;
}

std::string Media::artUrl(uint64_t uid) {
    if (const int i = d->idx(uid); i >= 0 && items_[size_t(i)].isStream) return items_[size_t(i)].artUrl;
    if (auto it = d->art.find(uid); it != d->art.end()) return "file://" + it->second;
    if (const int i = d->idx(uid); i >= 0) d->askArt(items_[size_t(i)]);
    return {};
}

int64_t Media::positionUs() const { return int64_t(d->position() * 1e6); }

void Media::play() {
    d->processMpv();
    if (d->curUid) {
        if (d->waitingUrlUid == d->curUid) {
            d->paused = false;
            d->markStatus();
            d->askNeedUrl(currentIndex());
        } else {
            d->setFlag("pause", false);
        }
        return;
    }
    if (items_.empty()) return;
    int i = d->idx(d->lastUid);
    if (i < 0) i = d->firstToPlay();
    d->startAt(i, true);
}

void Media::pause() {
    if (d->curUid) {
        if (d->waitingUrlUid == d->curUid) {
            d->paused = true;
            d->markStatus();
        } else {
            d->setFlag("pause", true);
        }
    }
}

void Media::toggle() {
    if (d->curUid) {
        if (d->waitingUrlUid == d->curUid) {
            d->paused = !d->paused;
            d->markStatus();
        } else {
            d->setFlag("pause", !d->paused);
        }
    } else {
        play();
    }
}

void Media::stop() {
    d->processMpv();
    if (d->curUid) d->lastUid = d->curUid;
    d->stopNow();
}

void Media::next() {
    d->processMpv();
    const int c = currentIndex();
    if (c < 0) return;
    const int nx = d->following(c, false);
    if (nx >= 0) d->startAt(nx, !d->paused);
}

void Media::previous() {
    d->processMpv();
    const int c = currentIndex();
    if (c < 0) return;
    if (positionUs() > 3000000) {
        seekMs(0);
        return;
    }
    while (!d->history.empty()) {
        const uint64_t uid = d->history.back();
        d->history.pop_back();
        if (const int i = d->idx(uid); i >= 0 && uid != d->curUid) {
            d->startAt(i, !d->paused, false);
            return;
        }
    }
    if (!shuffle_ && c > 0) d->startAt(c - 1, !d->paused, false);
    else if (!shuffle_ && repeat_ == 1 && !items_.empty()) d->startAt(int(items_.size()) - 1, !d->paused, false);
    else seekMs(0);
}

void Media::jump(int index) {
    d->processMpv();
    if (index >= 0 && index < int(items_.size())) d->startAt(index, true);
}

void Media::seekMs(int64_t ms) {
    if (!d->curUid || !d->mpv || d->waitingUrlUid == d->curUid) return;
    double s = double(std::max<int64_t>(ms, 0)) / 1000.0;
    if (d->duration > 0) s = std::min(s, std::max(0.0, d->duration - 0.25));
    mpvLib().set_property(d->mpv, "time-pos", MPV_FORMAT_DOUBLE, &s);
    d->setPosition(s);
    if (d->mpris) d->mpris->seeked(int64_t(s * 1e6));
    d->markStatus();
}

void Media::setVolume(double v) {
    v = std::clamp(std::isfinite(v) ? v : 1.0, 0.0, 1.0);
    volume_ = v;
    double mv = v * 100.0;
    if (d->mpv) mpvLib().set_property(d->mpv, "volume", MPV_FORMAT_DOUBLE, &mv);
    d->markStatus();
}

void Media::setShuffle(bool on) {
    if (on == shuffle_) return;
    shuffle_ = on;
    if (on) d->reshuffle(d->curUid);
    else d->order.clear();
    d->refreshNext();
    d->markStatus();
    if (d->mpris) d->mpris->trackListChanged();
}

void Media::setRepeat(int mode) {
    mode = std::clamp(mode, 0, 2);
    if (mode == repeat_) return;
    repeat_ = mode;
    d->applyLoop();
    d->refreshNext();
    d->markStatus();
    if (d->mpris) d->mpris->trackListChanged();
}

// ---- the calls ----

int32_t Media::call(const swr_media_call &c, swr_out *out, swr_out *err) {
    auto fail = [&](const std::string &why) {
        swr_out_str(err, S(why));
        return -1;
    };
    const bool needsPlayer = c.op >= SWR_MEDIA_SET_QUEUE && c.op != SWR_MEDIA_QUEUE && c.op != SWR_MEDIA_STATUS && c.op != SWR_MEDIA_UPCOMING;
    if (needsPlayer && !d->mpv) return fail(d->mpvWhy.empty() ? "playback isn't available" : d->mpvWhy);
    if (d->mpv) d->processMpv();

    switch (c.op) {
    case SWR_MEDIA_SCAN: {
        const std::string folder = str(c.folder);
        for (auto it = d->scans.begin(); it != d->scans.end();) {  // one per folder: a new one stops the old
            if (it->second->folder == folder) {
                d->endScan(*it->second);
                it = d->scans.erase(it);
            } else {
                ++it;
            }
        }
        if (d->scans.size() >= kMaxScans) return fail("too many scans at once");
        std::string why;
        const int root = folders_.openFolder(folder, why);
        if (root < 0) return fail(why);
        auto job = std::make_unique<ScanJob>();
        job->id = d->nextId++;
        job->folder = folder;
        job->root = root;
        job->known.reserve(c.n_known);
        for (size_t i = 0; i < c.n_known; ++i) job->known[str(c.known_paths[i])] = c.known_mtimes[i];
        ScanJob *raw = job.get();
        const int wakeFd = d->wakeFd;
        job->th = std::thread([raw, wakeFd] {
            std::unordered_set<std::string> seen;
            uint64_t lastWake = 0;
            walk(*raw, raw->root, "", 0, seen, lastWake, wakeFd);
            std::lock_guard lock(raw->mu);
            if (!raw->cancel)
                for (const auto &[path, mtime] : raw->known)
                    if (!seen.count(path)) raw->removed.push_back(path);
            raw->done = true;
            raw->fresh = true;
            wake(wakeFd);
        });
        const uint32_t id = job->id;
        d->scans[id] = std::move(job);
        return int32_t(id);
    }
    case SWR_MEDIA_SCAN_TAKE: {
        auto it = d->scans.find(c.id);
        if (it == d->scans.end()) return 0;
        ScanJob &job = *it->second;
        std::vector<Tags> found;
        std::vector<std::string> removed;
        uint32_t seen;
        bool done;
        {
            std::lock_guard lock(job.mu);
            found.swap(job.found);
            removed.swap(job.removed);
            seen = job.seen;
            done = job.done;
            job.fresh = false;
            job.announced = false;
        }
        for (const Tags &t : found) {
            swr_media_tags o{};
            o.path = S(t.path), o.title = S(t.title), o.artist = S(t.artist), o.album = S(t.album);
            o.album_artist = S(t.albumArtist), o.genre = S(t.genre), o.composer = S(t.composer), o.codec = S(t.codec);
            o.year = t.year, o.track = t.track, o.disc = t.disc, o.duration_ms = t.durationMs;
            o.bitrate = t.bitrate, o.sample_rate = t.sampleRate, o.size = t.size, o.modified = t.modified;
            o.has_cover = t.hasCover;
            swr_out_tags(out, &o);
        }
        std::vector<swr_str> rs;
        for (const auto &r : removed) rs.push_back(S(r));
        const swr_media_scan sc{rs.data(), rs.size(), seen, done ? 1 : 0};
        swr_out_scan(out, &sc);
        if (done) {
            d->endScan(job);
            d->scans.erase(it);
        }
        return 1;
    }
    case SWR_MEDIA_SCAN_CANCEL: {
        if (auto it = d->scans.find(c.id); it != d->scans.end()) {
            d->endScan(*it->second);
            d->scans.erase(it);
        }
        return 0;
    }
    case SWR_MEDIA_PROBE: {
        std::string why;
        const int fd = folders_.openFile(str(c.folder), str(c.path), why);
        if (fd < 0) return fail(why);
        Tags t;
        struct stat st {};
        ::fstat(fd, &st);
        const bool ok = readTags(fd, t, why);
        ::close(fd);
        if (!ok) return fail(why);
        const std::string path = str(c.path);
        swr_media_tags o{};
        o.path = S(path), o.title = S(t.title), o.artist = S(t.artist), o.album = S(t.album);
        o.album_artist = S(t.albumArtist), o.genre = S(t.genre), o.composer = S(t.composer), o.codec = S(t.codec);
        o.year = t.year, o.track = t.track, o.disc = t.disc, o.duration_ms = t.durationMs;
        o.bitrate = t.bitrate, o.sample_rate = t.sampleRate, o.size = uint64_t(st.st_size), o.modified = int64_t(st.st_mtim.tv_sec);
        o.has_cover = t.hasCover;
        swr_out_tags(out, &o);
        return 0;
    }
    case SWR_MEDIA_COVER: {
        CoverJob job;
        std::string why;
        if (!d->openFor(str(c.folder), str(c.path), job.fd, job.dir, why)) return fail(why);
        job.id = d->nextId++;
        job.size = std::min<uint32_t>(c.index, 4096);
        const uint32_t id = job.id;
        if (!d->queueCover(std::move(job))) return fail("too many pictures asked for at once");
        return int32_t(id);
    }
    case SWR_MEDIA_COVER_TAKE: {
        std::lock_guard lock(d->cmu);
        auto it = d->results.find(c.id);
        if (it == d->results.end()) return 0;
        CoverResult r = std::move(it->second);
        d->results.erase(it);
        if (!r.ok) return fail(r.err);
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(r.bytes.data()), r.bytes.size()});
        return 1;
    }
    case SWR_MEDIA_SET_QUEUE:
    case SWR_MEDIA_INSERT:
    case SWR_MEDIA_SET_STREAM_QUEUE:
    case SWR_MEDIA_INSERT_STREAM: {
        const bool isStream = (c.op == SWR_MEDIA_SET_STREAM_QUEUE || c.op == SWR_MEDIA_INSERT_STREAM);
        const bool isReplace = (c.op == SWR_MEDIA_SET_QUEUE || c.op == SWR_MEDIA_SET_STREAM_QUEUE);
        const size_t count = isStream ? c.n_stream_items : c.n_items;
        if (count > kMaxQueue || (!isReplace && items_.size() + count > kMaxQueue))
            return fail("more than 20000 items");
        std::vector<Item> add;
        add.reserve(count);
        if (isStream) {
            for (size_t i = 0; i < count; ++i) {
                const swr_media_stream_item &s = c.stream_items[i];
                Item it;
                it.isStream = true;
                it.url = str(s.url);
                it.cookies = str(s.cookies);
                it.artUrl = str(s.art_url);
                it.title = str(s.title);
                it.artist = str(s.artist);
                it.album = str(s.album);
                it.durationMs = s.duration_ms;
                it.uid = d->nextUid++;
                it.path = it.url;
                std::string why;
                if (!it.url.empty() && !validateNetUrl(outside_.hosts(), it.url, why)) return fail(why);
                if (!it.artUrl.empty() && !validateNetUrl(outside_.hosts(), it.artUrl, why)) return fail(why);
                for (size_t h = 0; h < s.n_headers; ++h) {
                    const std::string k = str(s.headers[h].key), v = str(s.headers[h].value);
                    if (!validateNetHeader(k, v, why)) return fail(why);
                    it.headers.emplace_back(k, v);
                }
                add.push_back(std::move(it));
            }
        } else {
            for (size_t i = 0; i < count; ++i) {
                const swr_media_item &s = c.items[i];
                Item it{str(s.folder), str(s.path), str(s.title), str(s.artist), str(s.album), s.duration_ms, d->nextUid++};
                if (it.folder.empty() || it.path.empty()) return fail("an item without a folder or a path");
                add.push_back(std::move(it));
            }
        }
        if (isReplace) {
            d->stopNow();
            items_ = std::move(add);
            d->history.clear();
            d->indexDirty = true;
            const int start = items_.empty() ? -1 : int(std::min<size_t>(c.index, items_.size() - 1));
            if (shuffle_) d->reshuffle(start >= 0 ? items_[size_t(start)].uid : 0);
            d->lastUid = start >= 0 ? items_[size_t(start)].uid : 0;
            d->queueChanged();
            if (start >= 0) d->startAt(start, c.flag != 0);
            return 0;
        }
        const size_t at = std::min<size_t>(c.index, items_.size());
        const int cur = currentIndex();
        std::vector<uint64_t> uids;
        for (const auto &it : add) uids.push_back(it.uid);
        items_.insert(items_.begin() + long(at), std::make_move_iterator(add.begin()), std::make_move_iterator(add.end()));
        d->indexDirty = true;
        if (shuffle_) {
            auto pos = std::find(d->order.begin(), d->order.end(), d->curUid);
            if (pos == d->order.end()) {
                for (uint64_t u : uids) d->order.push_back(u);
            } else if (cur >= 0 && at == size_t(cur) + 1) {  // play next: right after the current one
                d->order.insert(pos + 1, uids.begin(), uids.end());
            } else {
                for (uint64_t u : uids) {
                    pos = std::find(d->order.begin(), d->order.end(), d->curUid);
                    const long after = long(pos - d->order.begin()) + 1;
                    const long span = long(d->order.size()) - after;
                    const long k = span > 0 ? long(d->rng() % uint64_t(span + 1)) : 0;
                    d->order.insert(d->order.begin() + after + k, u);
                }
            }
        }
        d->queueChanged();
        d->refreshNext();
        return 0;
    }
    case SWR_MEDIA_UPDATE_STREAM: {
        if (c.index >= items_.size()) return fail("queue index out of range");
        if (!c.stream_items || c.n_stream_items != 1) return fail("missing stream item");
        Item &it = items_[c.index];
        if (!it.isStream) return fail("item is not a stream");
        const swr_media_stream_item &s = c.stream_items[0];
        const std::string url = str(s.url);
        if (url.empty()) return fail("stream url must not be empty");
        std::string why;
        if (!validateNetUrl(outside_.hosts(), url, why)) return fail(why);
        std::vector<std::pair<std::string, std::string>> hdrs;
        hdrs.reserve(s.n_headers);
        for (size_t h = 0; h < s.n_headers; ++h) {
            const std::string k = str(s.headers[h].key), v = str(s.headers[h].value);
            if (!validateNetHeader(k, v, why)) return fail(why);
            hdrs.emplace_back(k, v);
        }
        it.url = url;
        it.path = url;
        it.headers = std::move(hdrs);
        it.cookies = str(s.cookies);
        if (d->needUrlAskedUid == it.uid) d->needUrlAskedUid = 0;
        if (d->curUid == it.uid && d->waitingUrlUid == it.uid) {
            d->waitingUrlUid = 0;
            d->startAt(int(c.index), !d->paused, false);
        } else if (d->curUid != 0) {
            d->refreshNext();
        }
        return 0;
    }
    case SWR_MEDIA_REMOVE: {
        const size_t at = c.index, n = items_.size();
        if (at >= n || c.count == 0) return 0;
        const size_t end = std::min<size_t>(n, at + c.count);
        const int cur = currentIndex();
        const bool hitCurrent = cur >= 0 && size_t(cur) >= at && size_t(cur) < end;
        const bool wasPlaying = playing();
        std::set<uint64_t> gone;
        for (size_t i = at; i < end; ++i) gone.insert(items_[i].uid);
        items_.erase(items_.begin() + long(at), items_.begin() + long(end));
        d->indexDirty = true;
        auto drop = [&](std::vector<uint64_t> &v) { v.erase(std::remove_if(v.begin(), v.end(), [&](uint64_t u) { return gone.count(u) > 0; }), v.end()); };
        drop(d->order);
        drop(d->history);
        if (gone.count(d->lastUid)) d->lastUid = 0;
        if (gone.count(d->nextUidQ)) {  // the next one went: mpv mustn't play it
            if (d->nextEntry) d->removeEntry(d->nextEntry);
            d->nextEntry = 0;
            d->nextUidQ = 0;
        }
        d->queueChanged();
        if (hitCurrent) {
            d->curUid = 0;
            if (at < items_.size()) d->startAt(int(at), wasPlaying, false);
            else if (repeat_ == 1 && !items_.empty()) d->startAt(0, wasPlaying, false);
            else d->stopNow();
        } else {
            d->refreshNext();
        }
        return 0;
    }
    case SWR_MEDIA_MOVE: {
        const size_t n = items_.size(), from = c.index;
        if (from >= n) return 0;
        const size_t to = std::min<size_t>(c.count, n - 1);
        if (from == to) return 0;
        Item it = std::move(items_[from]);
        items_.erase(items_.begin() + long(from));
        items_.insert(items_.begin() + long(to), std::move(it));
        d->indexDirty = true;
        d->queueChanged();
        d->refreshNext();
        return 0;
    }
    case SWR_MEDIA_QUEUE:
        for (const Item &it : items_) {
            const swr_media_item o{S(it.folder), S(it.path), S(it.title), S(it.artist), S(it.album), it.durationMs};
            swr_out_media_item(out, &o);
        }
        return 0;
    case SWR_MEDIA_UPCOMING: {
        std::vector<uint32_t> v;
        for (int i : upcoming(std::min<uint32_t>(c.index, 500))) v.push_back(uint32_t(i));
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(v.data()), v.size() * sizeof(uint32_t)});
        return 0;
    }
    case SWR_MEDIA_PLAY: play(); return 0;
    case SWR_MEDIA_PAUSE: pause(); return 0;
    case SWR_MEDIA_TOGGLE: toggle(); return 0;
    case SWR_MEDIA_STOP: stop(); return 0;
    case SWR_MEDIA_NEXT: next(); return 0;
    case SWR_MEDIA_PREVIOUS: previous(); return 0;
    case SWR_MEDIA_JUMP: jump(int(c.index)); return 0;
    case SWR_MEDIA_SEEK: seekMs(int64_t(std::min<uint64_t>(c.number, uint64_t(INT64_MAX)))); return 0;
    case SWR_MEDIA_VOLUME:
        setVolume(c.real);
        if (d->mpris) d->mpris->volumeChanged();
        return 0;
    case SWR_MEDIA_MUTE:
        if (d->mpv) d->setFlag("mute", c.flag != 0), d->muted = c.flag != 0;
        d->markStatus();
        return 0;
    case SWR_MEDIA_SHUFFLE: setShuffle(c.flag != 0); return 0;
    case SWR_MEDIA_REPEAT: setRepeat(int(c.index)); return 0;
    case SWR_MEDIA_STATUS: {
        swr_media_status s{};
        s.state = !d->curUid ? 0 : d->paused ? 2 : 1;
        s.current = currentIndex();
        s.position_ms = uint64_t(std::max<int64_t>(positionUs() / 1000, 0));
        const int cur = currentIndex();
        const double dur = d->duration > 0 ? d->duration : (cur >= 0 ? items_[size_t(cur)].durationMs / 1000.0 : 0);
        s.duration_ms = uint64_t(dur * 1000);
        s.volume = float(volume_);
        s.muted = d->muted;
        s.shuffle = shuffle_;
        s.repeat = uint32_t(repeat_);
        s.queue_serial = d->queueSerial;
        s.error = S(d->error);
        swr_out_media_status(out, &s);
        return 0;
    }
    default: return fail("unknown media call");
    }
}

}  // namespace swapp
