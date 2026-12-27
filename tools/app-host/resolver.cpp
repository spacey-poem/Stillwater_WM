#include "resolver.hpp"

#include "outside.hpp"

#include "util/json.hpp"

#include <curl/curl.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace swapp {

namespace {

constexpr size_t kMaxActive = 4;
constexpr uint32_t kDefaultTimeoutMs = 90000;
constexpr uint32_t kMaxTimeoutMs = 300000;

std::string str(swr_str s) { return s.ptr && s.len ? std::string(s.ptr, s.len) : std::string(); }

std::string lower(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

int fail(swr_out *err, const std::string &why) {
    if (err) swr_out_str(err, {why.data(), why.size()});
    return -1;
}

bool parseHttpsUrl(const std::string &url, std::string &host, uint16_t &port, std::string &why) {
    CURLU *u = curl_url();
    if (!u) return why = "out of memory", false;
    bool ok = false;
    char *sch = nullptr, *h = nullptr, *p = nullptr, *user = nullptr;
    if (curl_url_set(u, CURLUPART_URL, url.c_str(), 0) != CURLUE_OK) {
        why = "not a URL";
    } else if (curl_url_get(u, CURLUPART_SCHEME, &sch, 0) != CURLUE_OK ||
               curl_url_get(u, CURLUPART_HOST, &h, 0) != CURLUE_OK ||
               curl_url_get(u, CURLUPART_PORT, &p, CURLU_DEFAULT_PORT) != CURLUE_OK) {
        why = "not a URL with a host";
    } else if (curl_url_get(u, CURLUPART_USER, &user, 0) == CURLUE_OK) {
        why = "a user name in the URL";
    } else {
        const std::string scheme = lower(sch);
        host = lower(h);
        if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
        const long n = std::strtol(p, nullptr, 10);
        port = n > 0 && n < 65536 ? uint16_t(n) : 0;
        if (scheme != "https") why = "only https:// is allowed";
        else if (!port) why = "a bad port";
        else ok = true;
    }
    curl_free(sch), curl_free(h), curl_free(p), curl_free(user);
    curl_url_cleanup(u);
    return ok;
}

std::string findHelper(const char *envName, const char *fileName) {
    if (const char *env = std::getenv(envName); env && *env && ::access(env, R_OK) == 0) return env;
    const std::string candidates[] = {
        std::string("/usr/local/share/stillwater/") + fileName,
        std::string("/usr/share/stillwater/") + fileName,
        std::string(MYSHELL_SOURCE_DIR "/tools/app-host/") + fileName,
    };
    for (const std::string &p : candidates)
        if (::access(p.c_str(), R_OK) == 0) return p;
    return {};
}

}  // namespace

std::string resolverHelper() { return findHelper("STILLWATER_WEB_RESOLVER", "stillwater-web-resolver"); }
std::string extractHelper() { return findHelper("STILLWATER_MEDIA_EXTRACT", "stillwater-media-extract"); }

struct Resolver::Job {
    uint32_t id = 0;
    Resolver::Kind kind = Resolver::Kind::Resolve;
    pid_t pid = -1;
    int fd = -1;
    std::string cookieFile;
    std::string raw;
    bool ok = false;
    std::string error;
    std::string streamUrl;
    std::string audioUrl;
    std::string cookies;
    std::string cookieHeader;
    std::string thumbnails;
    std::string codec;
    int64_t expiresAt = 0;
    uint32_t durationSeconds = 0;
    uint32_t bitrateKbps = 0;
    std::vector<std::pair<std::string, std::string>> headers;
    struct Sub {
        std::string lang, name, url;
        bool isAuto = false;
    };
    struct Sb {
        std::string url;
        uint32_t width = 0, height = 0, cols = 0, rows = 0, frames = 0;
        float interval = 0.0f;
    };
    std::vector<Sub> subtitles;
    std::vector<Sb> storyboards;

    ~Job() {
        if (fd >= 0) ::close(fd);
        if (pid > 0) {
            ::kill(pid, SIGTERM);
            ::waitpid(pid, nullptr, 0);
        }
        if (!cookieFile.empty()) {
            std::error_code ec;
            std::filesystem::remove(cookieFile, ec);
        }
    }
};

Resolver::Resolver(Outside &outside, std::string pkgId)
    : outside_(outside)
    , pkgId_(std::move(pkgId))
    , helperPath_(resolverHelper())
    , extractPath_(extractHelper()) {}

Resolver::~Resolver() {
    running_.clear();
    done_.clear();
}

std::vector<int> Resolver::fds() const {
    std::vector<int> out;
    out.reserve(running_.size());
    for (const auto &[id, j] : running_)
        if (j->fd >= 0) out.push_back(j->fd);
    return out;
}

void Resolver::finishJob(Job &j) {
    if (j.fd >= 0) {
        ::close(j.fd);
        j.fd = -1;
    }
    if (j.pid > 0) {
        ::waitpid(j.pid, nullptr, 0);
        j.pid = -1;
    }
    const stillwater::json::Value v = stillwater::json::parse(j.raw);
    if (!v.isObject()) {
        j.error = "resolver returned invalid output";
        j.ok = false;
    } else if (const std::string err = v.str("error"); !err.empty()) {
        j.error = err;
        j.ok = false;
    } else {
        j.streamUrl = v.str("url");
        if (j.streamUrl.empty()) {
            j.error = j.kind == Kind::Auth ? "sign-in returned no url" : "no stream url found";
            j.ok = false;
        } else {
            if (const auto *hdrs = v.get("headers"); hdrs && hdrs->isObject()) {
                for (const auto &[k, val] : hdrs->o)
                    if (val.kind == stillwater::json::Value::String) j.headers.emplace_back(k, val.s);
            }
            if (j.kind == Kind::Resolve || j.kind == Kind::Auth) {
                if (!j.cookieFile.empty()) {
                    std::ifstream in(j.cookieFile, std::ios::binary);
                    if (in) {
                        std::ostringstream ss;
                        ss << in.rdbuf();
                        j.cookies = ss.str();
                    }
                }
            }
            if (j.kind == Kind::Resolve) {
                j.thumbnails = v.str("thumbnails");
            } else if (j.kind == Kind::Auth) {
                j.cookieHeader = v.str("cookie_header");
            } else if (j.kind == Kind::Extract) {
                j.audioUrl = v.str("audio_url");
                j.codec = v.str("codec");
                j.expiresAt = int64_t(v.num("expires_at", 0));
                j.durationSeconds = uint32_t(std::max(0.0, v.num("duration_seconds", 0)));
                j.bitrateKbps = uint32_t(std::max(0.0, v.num("bitrate_kbps", 0)));
                if (const auto *subs = v.get("subtitles"); subs && subs->isArray()) {
                    for (const auto &it : subs->a) {
                        if (!it.isObject()) continue;
                        const std::string su = it.str("url");
                        if (su.empty()) continue;
                        const auto *autoV = it.get("auto");
                        j.subtitles.push_back({it.str("lang"), it.str("name"), su, autoV && autoV->kind == stillwater::json::Value::Bool && autoV->b});
                    }
                }
                if (const auto *sbs = v.get("storyboards"); sbs && sbs->isArray()) {
                    for (const auto &it : sbs->a) {
                        if (!it.isObject()) continue;
                        const std::string su = it.str("url");
                        if (su.empty()) continue;
                        j.storyboards.push_back({su,
                                                 uint32_t(std::max(0.0, it.num("width", 0))),
                                                 uint32_t(std::max(0.0, it.num("height", 0))),
                                                 uint32_t(std::max(0.0, it.num("cols", 0))),
                                                 uint32_t(std::max(0.0, it.num("rows", 0))),
                                                 uint32_t(std::max(0.0, it.num("frames", 0))),
                                                 float(std::max(0.0, it.num("interval_seconds", 0)))});
                    }
                }
            }
            j.ok = true;
            if (j.kind != Kind::Auth) {
                outside_.found(j.streamUrl), outside_.found(j.audioUrl), outside_.found(j.thumbnails);
                for (const auto &sub : j.subtitles) outside_.found(sub.url);
            }
        }
    }
    if (!j.cookieFile.empty()) {
        std::error_code ec;
        std::filesystem::remove(j.cookieFile, ec);
        j.cookieFile.clear();
    }
}

void Resolver::dispatch() {
    std::vector<uint32_t> doneIds;
    char buf[4096];
    for (auto &[id, j] : running_) {
        if (j->fd < 0) continue;
        while (true) {
            const ssize_t n = ::read(j->fd, buf, sizeof buf);
            if (n > 0) {
                if (j->raw.size() + size_t(n) <= (1u << 20)) j->raw.append(buf, size_t(n));
            } else if (n == 0) {
                doneIds.push_back(id);
                break;
            } else {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                doneIds.push_back(id);
                break;
            }
        }
    }
    for (uint32_t id : doneIds) {
        auto it = running_.find(id);
        if (it == running_.end()) continue;
        std::unique_ptr<Job> j = std::move(it->second);
        running_.erase(it);
        finishJob(*j);
        const bool ok = j->ok;
        const Kind kind = j->kind;
        done_[id] = std::move(j);
        told_.push_back({id, kind, ok});
    }
}

std::vector<Resolver::Finished> Resolver::finished() {
    auto out = std::move(told_);
    told_.clear();
    return out;
}

int32_t Resolver::call(const swr_resolve_call &c, swr_out *out, swr_out *err) {
    auto checkUrl = [&](const std::string &url) -> bool {
        std::string host, why;
        uint16_t port = 0;
        if (!parseHttpsUrl(url, host, port, why)) return fail(err, why), false;
        if (!stillwater::plugins::netAllowed(outside_.hosts(), "https", host, port))
            return fail(err, "host not approved in manifest net"), false;
        return true;
    };
    auto spawnHelper = [&](Kind kind, const std::vector<std::string> &args, std::string cookieFile) -> int32_t {
        if (running_.size() >= kMaxActive) return fail(err, "too many resolver tasks running");
        int pipefd[2];
        if (::pipe2(pipefd, O_CLOEXEC) < 0) return fail(err, "pipe failed");
        std::vector<std::string> argv = {"python3"};
        argv.insert(argv.end(), args.begin(), args.end());
        std::string why;
        const pid_t pid = outside_.start(argv, pipefd[1], why);
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            return fail(err, why);
        }
        ::close(pipefd[1]);
        ::fcntl(pipefd[0], F_SETFL, ::fcntl(pipefd[0], F_GETFL, 0) | O_NONBLOCK);
        const uint32_t id = nextId_++;
        auto j = std::make_unique<Job>();
        j->id = id;
        j->kind = kind;
        j->pid = pid;
        j->fd = pipefd[0];
        j->cookieFile = std::move(cookieFile);
        running_[id] = std::move(j);
        return int32_t(id);
    };
    auto makeCookiePath = [&](uint32_t tag) {
        const char *xdg = std::getenv("XDG_RUNTIME_DIR");
        const std::string dir = std::string((xdg && *xdg) ? xdg : "/tmp") + "/stillwater/resolve/" + pkgId_;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        return dir + "/cookies-" + std::to_string(tag) + ".txt";
    };

    switch (c.op) {
    case SWR_RESOLVE_START: {
        if (helperPath_.empty()) return fail(err, "stillwater-web-resolver helper not found");
        const std::string url = str(c.url);
        if (!checkUrl(url)) return -1;
        const uint32_t timeoutMs = c.timeout_ms ? std::clamp(c.timeout_ms, 5000u, 180000u) : kDefaultTimeoutMs;
        const std::string cookieFile = makeCookiePath(nextId_);
        return spawnHelper(Kind::Resolve, {helperPath_, url, std::to_string(timeoutMs), cookieFile}, cookieFile);
    }
    case SWR_RESOLVE_SIGN_IN: {
        if (helperPath_.empty()) return fail(err, "stillwater-web-resolver helper not found");
        const std::string url = str(c.url);
        const std::string donePrefix = str(c.extra);
        if (!checkUrl(url)) return -1;
        if (!donePrefix.empty() && !checkUrl(donePrefix)) return -1;
        const uint32_t timeoutMs = c.timeout_ms ? std::clamp(c.timeout_ms, 5000u, kMaxTimeoutMs) : 180000u;
        const std::string cookieFile = makeCookiePath(nextId_);
        return spawnHelper(Kind::Auth, {helperPath_, "--auth", url, donePrefix, std::to_string(timeoutMs), cookieFile}, cookieFile);
    }
    case SWR_RESOLVE_EXTRACT_MEDIA: {
        if (extractPath_.empty()) return fail(err, "stillwater-media-extract helper not found");
        const std::string url = str(c.url);
        if (!checkUrl(url)) return -1;
        const uint32_t timeoutMs = c.timeout_ms ? std::clamp(c.timeout_ms, 5000u, 180000u) : 45000u;
        const std::string cookies = str(c.extra);
        std::string cookieFile;
        if (!cookies.empty()) {
            cookieFile = makeCookiePath(nextId_);
            std::ofstream outFile(cookieFile, std::ios::binary | std::ios::trunc);
            if (!outFile) return fail(err, "could not stage cookies");
            outFile.write(cookies.data(), std::streamsize(cookies.size()));
            outFile.close();
            ::chmod(cookieFile.c_str(), 0600);
        }
        return spawnHelper(Kind::Extract,
                           {extractPath_, url, std::to_string(timeoutMs), (c.flags & 1) ? "1" : "0", std::to_string(c.max_height), cookieFile},
                           cookieFile);
    }
    case SWR_RESOLVE_TAKE:
    case SWR_RESOLVE_TAKE_AUTH:
    case SWR_RESOLVE_TAKE_MEDIA: {
        auto it = done_.find(c.id);
        if (it == done_.end()) return 0;
        const Kind want = c.op == SWR_RESOLVE_TAKE ? Kind::Resolve : c.op == SWR_RESOLVE_TAKE_AUTH ? Kind::Auth : Kind::Extract;
        if (it->second->kind != want) return fail(err, "mismatched take operation");
        std::unique_ptr<Job> j = std::move(it->second);
        done_.erase(it);
        if (!j->ok) return fail(err, j->error.empty() ? "resolve failed" : j->error);
        std::vector<swr_str> hdrs;
        hdrs.reserve(j->headers.size() * 2);
        for (const auto &[k, v] : j->headers) {
            hdrs.push_back({k.data(), k.size()});
            hdrs.push_back({v.data(), v.size()});
        }
        if (want == Kind::Resolve) {
            swr_resolve_result r{};
            r.url = {j->streamUrl.data(), j->streamUrl.size()};
            r.cookies = {j->cookies.data(), j->cookies.size()};
            r.thumbnails = {j->thumbnails.data(), j->thumbnails.size()};
            r.headers = hdrs.data();
            r.n_headers = j->headers.size();
            swr_out_resolve(out, &r);
        } else if (want == Kind::Auth) {
            swr_resolve_auth r{};
            r.url = {j->streamUrl.data(), j->streamUrl.size()};
            r.cookies = {j->cookies.data(), j->cookies.size()};
            r.cookie_header = {j->cookieHeader.data(), j->cookieHeader.size()};
            r.headers = hdrs.data();
            r.n_headers = j->headers.size();
            swr_out_resolve_auth(out, &r);
        } else {
            std::vector<swr_resolve_subtitle> subs;
            subs.reserve(j->subtitles.size());
            for (const auto &s : j->subtitles)
                subs.push_back({{s.lang.data(), s.lang.size()}, {s.name.data(), s.name.size()}, {s.url.data(), s.url.size()}, s.isAuto ? 1 : 0});
            std::vector<swr_resolve_storyboard> sbs;
            sbs.reserve(j->storyboards.size());
            for (const auto &s : j->storyboards)
                sbs.push_back({{s.url.data(), s.url.size()}, s.width, s.height, s.cols, s.rows, s.frames, s.interval});
            swr_resolve_media r{};
            r.url = {j->streamUrl.data(), j->streamUrl.size()};
            r.audio_url = {j->audioUrl.data(), j->audioUrl.size()};
            r.headers = hdrs.data();
            r.n_headers = j->headers.size();
            r.expires_at = j->expiresAt;
            r.duration_seconds = j->durationSeconds;
            r.codec = {j->codec.data(), j->codec.size()};
            r.bitrate_kbps = j->bitrateKbps;
            r.subtitles = subs.empty() ? nullptr : subs.data();
            r.n_subtitles = subs.size();
            r.storyboards = sbs.empty() ? nullptr : sbs.data();
            r.n_storyboards = sbs.size();
            swr_out_resolve_media(out, &r);
        }
        return 1;
    }
    case SWR_RESOLVE_CANCEL:
        running_.erase(c.id);
        done_.erase(c.id);
        return 0;
    default:
        return fail(err, "unknown resolve op");
    }
}

}  // namespace swapp
