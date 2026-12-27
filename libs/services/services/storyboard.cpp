#include "services/storyboard.hpp"

#include "util/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef MYSHELL_HAVE_CURL
#include <curl/curl.h>
#include "net/client.hpp"
#include "util/curl_compat.hpp"
#endif

namespace stillwater::svc {

namespace {

constexpr size_t kMaxSheets = 400;       // as the old player's kMaxPrefetchSheets
constexpr size_t kMaxTrackBytes = 8u << 20;

uint64_t fnv(const std::string &s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}

// `ref` against the URL `base` (a VTT cue's sprite is usually relative to the track).
std::string resolve(const std::string &base, const std::string &ref) {
    if (ref.find("://") != std::string::npos) return ref;
    const size_t scheme = base.find("://");
    if (scheme == std::string::npos) return ref;
    if (ref.rfind("//", 0) == 0) return base.substr(0, scheme + 1) + ref;
    const size_t hostEnd = base.find('/', scheme + 3);
    const std::string origin = hostEnd == std::string::npos ? base : base.substr(0, hostEnd);
    if (!ref.empty() && ref[0] == '/') return origin + ref;
    std::string dir = base.substr(0, std::min(base.find_first_of("?#"), base.size()));
    const size_t slash = dir.rfind('/');
    dir = slash != std::string::npos && slash >= scheme + 3 ? dir.substr(0, slash + 1) : origin + "/";
    return dir + ref;
}

double seconds(std::string t) {
    std::replace(t.begin(), t.end(), ',', '.');
    double total = 0;
    size_t i = 0;
    while (i <= t.size()) {
        const size_t c = t.find(':', i);
        total = total * 60 + std::atof(t.substr(i, c == std::string::npos ? std::string::npos : c - i).c_str());
        if (c == std::string::npos) break;
        i = c + 1;
    }
    return total;
}

// WebVTT thumbnails: "00:00:00.000 --> 00:00:05.000\nsprite.jpg#xywh=0,0,160,90" (the old parseThumbnailTrack).
bool parseTrack(const std::string &data, Board &b) {
    std::map<std::string, int> index;
    size_t pos = 0;
    std::vector<std::string> lines;
    while (pos <= data.size()) {
        size_t nl = data.find('\n', pos);
        if (nl == std::string::npos) nl = data.size();
        std::string l = data.substr(pos, nl - pos);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        lines.push_back(std::move(l));
        pos = nl + 1;
    }
    for (size_t i = 0; i + 1 < lines.size(); ++i) {
        const std::string &l = lines[i];
        const size_t arrow = l.find("-->");
        if (arrow == std::string::npos) continue;
        auto trim = [](std::string s) {
            const size_t a = s.find_first_not_of(" \t"), z = s.find_last_not_of(" \t");
            return a == std::string::npos ? std::string() : s.substr(a, z - a + 1);
        };
        const std::string start = trim(l.substr(0, arrow));
        std::string end = trim(l.substr(arrow + 3));
        end = end.substr(0, end.find_first_of(" \t"));
        std::string target = trim(lines[++i]);
        if (target.empty()) continue;
        std::string url = resolve(b.trackUrl, target), frag;
        if (const size_t h = url.find('#'); h != std::string::npos) frag = url.substr(h + 1), url.resize(h);
        Board::Cue c;
        if (frag.rfind("xywh=", 0) == 0) {
            frag = frag.substr(5);
            if (frag.rfind("pixel:", 0) == 0) frag = frag.substr(6);
            std::sscanf(frag.c_str(), "%d,%d,%d,%d", &c.x, &c.y, &c.w, &c.h);
        }
        auto [it, fresh] = index.emplace(url, int(b.images.size()));
        if (fresh) b.images.push_back(url);
        if (!b.w && c.w > 0 && c.h > 0) b.w = c.w, b.h = c.h;
        c.s = seconds(start), c.e = seconds(end), c.i = it->second;
        b.cues.push_back(c);
    }
    if (b.cues.empty()) return false;
    std::stable_sort(b.cues.begin(), b.cues.end(), [](const Board::Cue &a, const Board::Cue &z) { return a.s < z.s; });
    return true;
}

#ifdef MYSHELL_HAVE_CURL
struct Sink {
    FILE *f = nullptr;
    std::string *body = nullptr;
    std::atomic<bool> *quit = nullptr;
    size_t bytes = 0;
};
size_t write(char *p, size_t sz, size_t n, void *ud) {
    auto *s = static_cast<Sink *>(ud);
    const size_t len = sz * n;
    s->bytes += len;
    if (s->body) {
        if (s->body->size() + len > kMaxTrackBytes) return 0;
        s->body->append(p, len);
        return len;
    }
    return s->f ? fwrite(p, 1, len, s->f) : 0;
}
int progress(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) { return static_cast<Sink *>(ud)->quit->load() ? 1 : 0; }
#endif

}  // namespace

Tile Board::at(double t) const {
    if (vtt) {
        if (cues.empty()) return {};
        // The last cue starting at or before t (the first before them all).
        size_t lo = 0, hi = cues.size() - 1;
        while (lo < hi) {
            const size_t mid = (lo + hi + 1) / 2;
            if (cues[mid].s <= t) lo = mid;
            else hi = mid - 1;
        }
        const Cue &c = cues[lo];
        return {c.i, c.x, c.y, c.w, c.h};
    }
    const int per = cols * rows;
    if (per <= 0 || frames <= 0 || interval <= 0) return {};
    const int frame = std::clamp(int(std::floor(t / interval)), 0, frames - 1);
    const int i = frame % per;
    return {frame / per, (i % cols) * w, (i / cols) * h, w, h};
}

bool Storyboards::start() {
    if (thread_.joinable()) return true;
#ifdef MYSHELL_HAVE_CURL
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    dir_ = std::string(rt && *rt ? rt : "/tmp") + "/myshell-storyboards";
    ::mkdir(dir_.c_str(), 0700);
    notify_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (notify_ < 0) return false;
    quit_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
#else
    return false;
#endif
}

void Storyboards::stop() {
    {
        std::lock_guard lock(mu_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    if (notify_ >= 0) ::close(notify_), notify_ = -1;
}

void Storyboards::clear() {
    std::vector<std::string> files;
    {
        std::lock_guard lock(mu_);
        ++generation_;
        queue_.clear();
        boards_.clear();
        files.swap(files_);
        key_.clear();
    }
    for (const std::string &f : files) ::unlink(f.c_str());
}

std::string Storyboards::fileFor(const std::string &url) const {
    char name[32];
    std::snprintf(name, sizeof name, "%016llx", static_cast<unsigned long long>(fnv(url)));
    return dir_ + "/" + name;
}

void Storyboards::set(const std::string &infoJson) {
    if (!thread_.joinable()) return;
    const json::Value info = json::parse(infoJson);
    const json::Value *list = info.get("storyboards");
    std::vector<std::shared_ptr<Board>> boards;
    std::string key;
    if (list && list->isArray()) {
        for (const json::Value &v : list->a) {
            if (!v.isObject()) continue;
            auto b = std::make_shared<Board>();
            if (const json::Value *h = v.get("headers"); h && h->isObject())
                for (const auto &[k, val] : h->o)
                    if (val.kind == json::Value::String) b->headers[k] = val.s;
            if (const std::string vtt = v.str("vtt"); !vtt.empty()) {
                b->vtt = true, b->ready = false, b->trackUrl = vtt;
                key += "v:" + vtt + "\n";
            } else {
                const std::string url = v.str("url");
                b->w = int(v.num("w")), b->h = int(v.num("h"));
                b->cols = int(v.num("cols")), b->rows = int(v.num("rows")), b->frames = int(v.num("frames")), b->interval = v.num("interval");
                const int per = b->cols * b->rows;
                if (per <= 0 || b->frames <= 0 || b->interval <= 0 || url.find("$M") == std::string::npos) continue;
                for (int i = 0; i < (b->frames + per - 1) / per; ++i) {
                    std::string u = url;
                    u.replace(u.find("$M"), 2, std::to_string(i));
                    b->images.push_back(std::move(u));
                }
                key += "g:" + url + "\n";
            }
            boards.push_back(std::move(b));
        }
    }
    std::vector<std::string> gone;
    {
        std::lock_guard lock(mu_);
        if (key == key_) return;  // the same boards: nothing to fetch again
        ++generation_;
        key_ = key;
        queue_.clear();
        gone.swap(files_);
        boards_ = boards;
        size_t sheets = 0;
        // The tracks first (their cues name the sheets), then the sheets of each board in turn.
        for (size_t i = 0; i < boards_.size(); ++i)
            if (boards_[i]->vtt) queue_.push_back({boards_[i]->trackUrl, true, i, generation_});
        for (size_t i = 0; i < boards_.size() && sheets < kMaxSheets; ++i)
            if (!boards_[i]->vtt)
                for (const std::string &u : boards_[i]->images) {
                    if (sheets++ >= kMaxSheets) break;
                    queue_.push_back({u, false, i, generation_});
                }
    }
    for (const std::string &f : gone) ::unlink(f.c_str());
    cv_.notify_all();
}

bool Storyboards::take() {
    uint64_t n;
    while (notify_ >= 0 && ::read(notify_, &n, sizeof n) > 0) {}
    return landed_.exchange(false);
}

void Storyboards::poke() {
    landed_ = true;
    if (notify_ < 0) return;
    const uint64_t one = 1;
    (void)!::write(notify_, &one, sizeof one);
}

std::shared_ptr<const Board> Storyboards::pick(double wantPx) const {
    std::lock_guard lock(mu_);
    std::shared_ptr<const Board> last;
    for (const auto &b : boards_) {
        if (!b->ready || b->images.empty()) continue;
        if (b->w >= wantPx) return b;
        last = b;
    }
    return last;
}

std::string Storyboards::sheetPath(const Board &b, int sheet) const {
    if (sheet < 0 || size_t(sheet) >= b.images.size()) return {};
    const std::string path = fileFor(b.images[size_t(sheet)]);
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && st.st_size > 0 ? path : std::string();
}

bool Storyboards::fetch(const std::string &url, const std::map<std::string, std::string> &headers, std::string *body, const std::string &file) {
#ifdef MYSHELL_HAVE_CURL
    const std::string tmp = file + ".part";
    Sink sink;
    sink.quit = &quit_;
    sink.body = body;
    if (!body) {
        sink.f = fopen(tmp.c_str(), "wb");
        if (!sink.f) return false;
    }
    CURL *c = curl_easy_init();
    if (!c) {
        if (sink.f) fclose(sink.f);
        return false;
    }
    curl_slist *hl = nullptr;
    for (const auto &[k, v] : headers) hl = curl_slist_append(hl, (k + ": " + v).c_str());
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 4L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    stillwater::curl::httpOnly(c);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Mozilla/5.0 (X11; Linux x86_64) myshell-player/1");
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    if (hl) curl_easy_setopt(c, CURLOPT_HTTPHEADER, hl);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &sink);
    const stillwater::net::Via via(c, "media.storyboards");
    const CURLcode rc = curl_easy_perform(c);
    via.done(rc);
    curl_slist_free_all(hl);
    curl_easy_cleanup(c);
    if (sink.f) fclose(sink.f);
    if (rc != CURLE_OK || sink.bytes == 0) {
        if (!body) ::unlink(tmp.c_str());
        return false;
    }
    return body ? true : ::rename(tmp.c_str(), file.c_str()) == 0;
#else
    (void)url, (void)headers, (void)body, (void)file;
    return false;
#endif
}

void Storyboards::run() {
    for (;;) {
        Job job;
        std::map<std::string, std::string> headers;
        {
            std::unique_lock lock(mu_);
            cv_.wait(lock, [&] { return quit_ || !queue_.empty(); });
            if (quit_) return;
            job = queue_.front();
            queue_.pop_front();
            if (job.generation != generation_ || job.board >= boards_.size()) continue;
            headers = boards_[job.board]->headers;
        }
        if (job.track) {
            std::string body;
            auto board = std::make_shared<Board>();
            const bool ok = fetch(job.url, headers, &body, {});
            std::lock_guard lock(mu_);
            if (job.generation != generation_ || job.board >= boards_.size()) continue;
            if (ok) {
                board->vtt = true, board->trackUrl = job.url, board->headers = headers;
                if (parseTrack(body, *board)) {
                    board->ready = true;
                    boards_[job.board] = board;
                    // The sheets its cues name, after the grids' (a track's few sprites are cheap).
                    for (const std::string &u : board->images) {
                        if (queue_.size() >= kMaxSheets) break;
                        queue_.push_back({u, false, job.board, job.generation});
                    }
                    cv_.notify_all();
                    poke();
                    continue;
                }
            }
            // Tried, and nothing: the seek bar shows just the time.
            boards_[job.board]->images.clear();
            continue;
        }
        const std::string file = fileFor(job.url);
        struct stat have{};
        const bool onDisk = ::stat(file.c_str(), &have) == 0 && have.st_size > 0;  // a reload kept it
        if (onDisk || fetch(job.url, headers, nullptr, file)) {
            std::lock_guard lock(mu_);
            if (job.generation != generation_) {
                ::unlink(file.c_str());
                continue;
            }
            files_.push_back(file);
            poke();
        }
    }
}

}  // namespace stillwater::svc
