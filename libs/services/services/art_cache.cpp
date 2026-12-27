#include "services/art_cache.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <filesystem>
#include <functional>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef MYSHELL_HAVE_CURL
#include <curl/curl.h>
#include "net/client.hpp"
#include "util/curl_compat.hpp"
#endif

namespace stillwater::svc {

namespace {
constexpr size_t kMaxBytes = 6u << 20;
constexpr size_t kKeep = 24;

bool isHttp(const std::string &u) { return u.rfind("http://", 0) == 0 || u.rfind("https://", 0) == 0; }

#ifdef MYSHELL_HAVE_CURL
struct Sink {
    FILE *f;
    const std::atomic<bool> *quit;
    size_t bytes = 0;
};
int progress(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<Sink *>(ud)->quit->load() ? 1 : 0;  // stop at once on unload
}
size_t write(char *data, size_t sz, size_t n, void *ud) {
    auto *s = static_cast<Sink *>(ud);
    s->bytes += sz * n;
    if (s->bytes > kMaxBytes) return 0;
    return fwrite(data, sz, n, s->f);
}
#endif
}  // namespace

ArtCache::ArtCache(std::function<void()> done) : done_(std::move(done)) {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    dir_ = std::string(rt && *rt ? rt : "/tmp") + "/myshell-art";
    mkdir(dir_.c_str(), 0700);
#ifdef MYSHELL_HAVE_CURL
    thread_ = std::thread([this] { run(); });
#endif
}

ArtCache::~ArtCache() {
    quit_ = true;
    {
        std::lock_guard lk(mu_);  // the thread is waiting or fetching
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::string ArtCache::pathFor(const std::string &url) const {
    return dir_ + "/" + std::to_string(std::hash<std::string>{}(url));
}

std::string ArtCache::resolve(const std::string &url) {
    if (url.rfind("file://", 0) == 0) return url;
    if (!isHttp(url)) return "";
    const std::string path = pathFor(url);
    struct stat s{};
    if (stat(path.c_str(), &s) == 0 && s.st_size > 0) return "file://" + path;
#ifdef MYSHELL_HAVE_CURL
    std::lock_guard lk(mu_);
    if (!failed_.count(url) && pending_.insert(url).second) {
        queue_.push_back(url);
        cv_.notify_one();
    }
#endif
    return "";
}

bool ArtCache::fetch(const std::string &url, const std::string &path) {
#ifdef MYSHELL_HAVE_CURL
    const std::string tmp = path + ".part";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    Sink sink{f, &quit_};
    CURL *c = curl_easy_init();
    if (!c) {
        fclose(f);
        return false;
    }
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 4L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    stillwater::curl::httpOnly(c);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "myshell-art/1");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &sink);
    const stillwater::net::Via via(c, "media.art");
    const CURLcode rc = curl_easy_perform(c);
    via.done(rc);
    curl_easy_cleanup(c);
    fclose(f);
    if (rc != CURLE_OK || sink.bytes == 0) {
        unlink(tmp.c_str());
        return false;
    }
    return rename(tmp.c_str(), path.c_str()) == 0;
#else
    (void)url, (void)path;
    return false;
#endif
}

void ArtCache::run() {
    for (;;) {
        std::string url;
        {
            std::unique_lock lk(mu_);
            cv_.wait(lk, [&] { return quit_ || !queue_.empty(); });
            if (quit_) return;
            url = queue_.front();
            queue_.pop_front();
        }
        // The newest kKeep stay.
        namespace fs = std::filesystem;
        std::error_code ec;
        std::vector<std::pair<fs::file_time_type, fs::path>> files;
        for (const auto &e : fs::directory_iterator(dir_, ec))
            if (e.is_regular_file(ec)) files.emplace_back(e.last_write_time(ec), e.path());
        if (files.size() >= kKeep) {
            std::sort(files.begin(), files.end());
            for (size_t i = 0; i + kKeep / 2 < files.size(); ++i) fs::remove(files[i].second, ec);
        }
        const bool ok = fetch(url, pathFor(url));
        {
            std::lock_guard lk(mu_);
            pending_.erase(url);
            if (!ok) failed_.insert(url);
        }
        if (ok && done_) done_();
    }
}

}  // namespace stillwater::svc
