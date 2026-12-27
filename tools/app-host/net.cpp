#include "net.hpp"

#include <curl/curl.h>
#include "plugins/storage_client.hpp"
#include "util/curl_compat.hpp"
#include <arpa/inet.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace swapp {

namespace plugins = stillwater::plugins;

namespace {

swr_str S(const std::string &s) { return {s.data(), s.size()}; }
std::string str(swr_str s) { return s.ptr ? std::string(s.ptr, s.len) : std::string(); }

uint64_t nowMs() {
    using namespace std::chrono;
    return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

std::string lower(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

bool tokenChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::strchr("!#$%&'*+-.^_`|~", c);
}

// A header the app may set: a token name that isn't one of the transport's own, a value on one line.
bool headerAllowed(const std::string &name, const std::string &value, std::string &why) {
    if (name.empty() || !std::all_of(name.begin(), name.end(), tokenChar)) return why = "a bad header name", false;
    if (value.find_first_of("\r\n", 0) != std::string::npos || value.find('\0') != std::string::npos)
        return why = "header '" + name + "' has a line break", false;
    const std::string n = lower(name);
    static const char *kOwn[] = {"host", "content-length", "transfer-encoding", "connection", "upgrade", "te",
                                 "trailer", "keep-alive", "expect"};
    for (const char *k : kOwn)
        if (n == k) return why = "header '" + name + "' is set by the host", false;
    if (n.rfind("proxy-", 0) == 0) return why = "header '" + name + "' is set by the host", false;
    return true;
}

bool methodAllowed(const std::string &m) {
    static const char *kMethods[] = {"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE", "OPTIONS"};
    return std::any_of(std::begin(kMethods), std::end(kMethods), [&](const char *k) { return m == k; });
}

}  // namespace

bool splitNetUrl(const std::string &url, std::string &scheme, std::string &host, uint16_t &port, std::string &why) {
    CURLU *u = curl_url();
    if (!u) return why = "out of memory", false;
    bool ok = false;
    char *sch = nullptr, *h = nullptr, *p = nullptr, *user = nullptr;
    if (curl_url_set(u, CURLUPART_URL, url.c_str(), 0) != CURLUE_OK) {
        why = "not a URL";
    } else if (curl_url_get(u, CURLUPART_SCHEME, &sch, 0) != CURLUE_OK || curl_url_get(u, CURLUPART_HOST, &h, 0) != CURLUE_OK ||
               curl_url_get(u, CURLUPART_PORT, &p, CURLU_DEFAULT_PORT) != CURLUE_OK) {
        why = "not a URL with a host";
    } else if (curl_url_get(u, CURLUPART_USER, &user, 0) == CURLUE_OK) {
        why = "a user name in the URL";
    } else {
        scheme = lower(sch);
        host = lower(h);
        if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
        const long n = std::strtol(p, nullptr, 10);
        port = n > 0 && n < 65536 ? uint16_t(n) : 0;
        if (scheme != "https" && scheme != "http") why = "only https:// (or http:// to a local host)";
        else if (!port) why = "a bad port";
        else ok = true;
    }
    curl_free(sch), curl_free(h), curl_free(p), curl_free(user);
    curl_url_cleanup(u);
    return ok;
}

bool validateNetHeader(const std::string &name, const std::string &value, std::string &why) {
    return headerAllowed(name, value, why);
}

bool validateNetUrl(const std::vector<stillwater::plugins::NetRule> &rules, const std::string &url, std::string &why) {
    std::string scheme, host;
    uint16_t port = 0;
    if (!splitNetUrl(url, scheme, host, port, why)) return false;
    if (!plugins::netAllowed(rules, scheme, host, port)) {
        why = scheme + "://" + host + (port == (scheme == "https" ? 443 : 80) ? "" : ":" + std::to_string(port)) +
              " is not on the plugin's list";
        return false;
    }
    return true;
}

struct Net::Job {
    uint32_t id = 0;
    std::string method, url, body;
    std::vector<std::pair<std::string, std::string>> headers;
    uint64_t deadline = 0;  // steady ms
    int redirects = 0;
    plugins::NetRule rule;  // the rule that allowed the current hop
    std::string host;       // the current hop's host
    // the transfer
    void *easy = nullptr;   // CURL*
    curl_slist *sent = nullptr;
    std::unique_ptr<stillwater::net::Via> via;  // the hop's way through the broker
    char errbuf[CURL_ERROR_SIZE] = {};
    // the answer
    uint32_t cacheTtlS = 0;
    bool cacheable = false;
    std::string cacheUrl;
    long status = 0;
    std::vector<std::pair<std::string, std::string>> got;
    size_t gotBytes = 0;
    std::string answer;
    std::string error;      // set: it failed
    bool ok = false;

    ~Job() {
        if (easy) curl_easy_cleanup(static_cast<CURL *>(easy));
        via.reset();  // after the handle that points into it
        curl_slist_free_all(sent);
    }
};

namespace {

size_t onBody(char *data, size_t size, size_t n, void *p) {
    auto *j = static_cast<Net::Job *>(p);
    const size_t len = size * n;
    if (j->answer.size() + len > Net::kMaxAnswer) {
        j->error = "the answer is larger than 16 MiB";
        return 0;  // CURLE_WRITE_ERROR
    }
    j->answer.append(data, len);
    return len;
}

size_t onHeader(char *data, size_t size, size_t n, void *p) {
    auto *j = static_cast<Net::Job *>(p);
    const size_t len = size * n;
    std::string line(data, len);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    if (line.rfind("HTTP/", 0) == 0) {  // a new response (after a 100 Continue): start again
        j->got.clear();
        j->gotBytes = 0;
        return len;
    }
    const size_t colon = line.find(':');
    if (colon == std::string::npos || colon == 0) return len;
    j->gotBytes += line.size();
    if (j->got.size() >= 200 || j->gotBytes > 65536) {
        j->error = "too many response headers";
        return 0;
    }
    std::string value = line.substr(colon + 1);
    const size_t b = value.find_first_not_of(" \t"), e = value.find_last_not_of(" \t");
    value = b == std::string::npos ? std::string() : value.substr(b, e - b + 1);
    j->got.emplace_back(lower(line.substr(0, colon)), std::move(value));
    return len;
}

// Before each connection: may the rule's host land on this address (plugins::netAddressAllowed)?
// Refused, no socket is made, so nothing reaches that address (not even a SYN); curl tries the
// host's next address, if any, then fails with j->error.
curl_socket_t onSocket(void *p, curlsocktype purpose, curl_sockaddr *a) {
    auto *j = static_cast<Net::Job *>(p);
    return purpose == CURLSOCKTYPE_IPCXN && a ? openAllowed(j->rule, j->host, *a, j->error) : CURL_SOCKET_BAD;
}

}  // namespace

curl_socket_t openAllowed(const plugins::NetRule &rule, const std::string &host, const curl_sockaddr &a, std::string &error) {
    char ip[INET6_ADDRSTRLEN] = "?";
    if (a.family == AF_INET) inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in *>(&a.addr)->sin_addr, ip, sizeof ip);
    else if (a.family == AF_INET6) inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6 *>(&a.addr)->sin6_addr, ip, sizeof ip);
    else return CURL_SOCKET_BAD;
    std::string why;
    if (!plugins::netAddressAllowed(rule, plugins::addressKind(ip), why)) {
        error = host + " resolved to " + ip + ", " + why;
        return CURL_SOCKET_BAD;
    }
    return ::socket(a.family, a.socktype | SOCK_CLOEXEC, a.protocol);
}

namespace {

std::string cacheKeyFor(const std::string &url) {
    uint64_t h1 = 14695981039346656037ull, h2 = 5381ull;
    for (unsigned char c : url) {
        h1 = (h1 ^ c) * 1099511628211ull;
        h2 = ((h2 << 5) + h2) ^ c;
    }
    char buf[33];
    std::snprintf(buf, sizeof buf, "%016llx%016llx", (unsigned long long)h1, (unsigned long long)h2);
    return std::string(buf) + ".bin";
}

bool readPod(std::istream &in, void *dst, size_t n) {
    return bool(in.read(reinterpret_cast<char *>(dst), std::streamsize(n)));
}

void writePod(std::ostream &out, const void *src, size_t n) {
    out.write(reinterpret_cast<const char *>(src), std::streamsize(n));
}

}  // namespace

Net::Net(std::vector<plugins::NetRule> rules, std::string pkgId, std::string cacheDir)
    : rules_(std::move(rules)), pkgId_(std::move(pkgId)), cacheDir_(std::move(cacheDir)) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    if (const char *t = std::getenv("STILLWATER_TEST_RESOLVE"); t && *t) {
        std::string list = t;
        size_t at = 0;
        while (at <= list.size()) {
            const size_t end = list.find(',', at);
            const std::string one = list.substr(at, end == std::string::npos ? std::string::npos : end - at);
            if (!one.empty()) testResolve_ = curl_slist_append(static_cast<curl_slist *>(testResolve_), one.c_str());
            if (end == std::string::npos) break;
            at = end + 1;
        }
    }
    wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    multi_ = curl_multi_init();
    if (multi_) {
        curl_multi_setopt(static_cast<CURLM *>(multi_), CURLMOPT_MAX_TOTAL_CONNECTIONS, long(kMaxActive));
        thread_ = std::thread([this] { worker(); });
    }
}

Net::~Net() {
    {
        std::lock_guard<std::mutex> l(mu_);
        stop_ = true;
    }
    if (multi_) curl_multi_wakeup(static_cast<CURLM *>(multi_));
    if (thread_.joinable()) thread_.join();
    for (auto &[id, j] : running_)
        if (j->easy) curl_multi_remove_handle(static_cast<CURLM *>(multi_), static_cast<CURL *>(j->easy));
    running_.clear();
    if (multi_) curl_multi_cleanup(static_cast<CURLM *>(multi_));
    if (wake_ >= 0) ::close(wake_);
    curl_slist_free_all(static_cast<curl_slist *>(testResolve_));
}

const plugins::NetRule *Net::check(const std::string &url, std::string &host, std::string &why) const {
    std::string scheme;
    uint16_t port = 0;
    if (!splitNetUrl(url, scheme, host, port, why)) return nullptr;
    const plugins::NetRule *r = plugins::netAllowed(rules_, scheme, host, port);
    if (!r) why = scheme + "://" + host + (port == (scheme == "https" ? 443 : 80) ? "" : ":" + std::to_string(port)) + " is not on the plugin's list";
    return r;
}

int32_t Net::call(const swr_http_call &c, swr_out *out, swr_out *err) {
    const auto fail = [&](const std::string &why) {
        swr_out_str(err, S(why));
        return -1;
    };
    switch (c.op) {
    case SWR_HTTP_ALLOWED: {
        std::string host, why;
        return check(str(c.url), host, why) ? 1 : 0;
    }
    case SWR_HTTP_SEND: {
        if (!multi_) return fail("the network isn't available");
        auto j = std::make_unique<Job>();
        j->method = str(c.method);
        if (j->method.empty()) j->method = "GET";
        if (!methodAllowed(j->method)) return fail("method '" + j->method + "' isn't allowed");
        j->url = str(c.url);
        std::string why;
        if (!check(j->url, j->host, why)) return fail(why);
        for (size_t i = 0; i < c.n_headers; ++i) {
            std::string n = str(c.headers[2 * i]), v = str(c.headers[2 * i + 1]);
            if (!headerAllowed(n, v, why)) return fail(why);
            j->headers.emplace_back(std::move(n), std::move(v));
        }
        if (c.body.len && (j->method == "GET" || j->method == "HEAD")) return fail("a " + j->method + " has no body");
        if (c.body.len) j->body.assign(reinterpret_cast<const char *>(c.body.ptr), c.body.len);
        const uint32_t t = c.timeout_ms ? std::min(c.timeout_ms, kMaxTimeoutMs) : kDefaultTimeoutMs;
        j->deadline = nowMs() + t;
        j->cacheTtlS = c.cache_ttl_s;
        if (j->cacheTtlS > 0 && j->method == "GET" && !cacheDir_.empty()) {
            bool hasAuth = false;
            for (const auto &[hn, _] : j->headers) {
                const std::string lhn = lower(hn);
                if (lhn == "authorization" || lhn == "cookie") hasAuth = true;
            }
            if (!hasAuth) {
                j->cacheable = true;
                j->cacheUrl = j->url;
            }
        }
        std::lock_guard<std::mutex> l(mu_);
        if (active_ >= kMaxActive) return fail("8 requests at a time: wait for one to end");
        j->id = nextId_++;
        if (!nextId_ || nextId_ > 0x7fffffff) nextId_ = 1;
        const uint32_t id = j->id;
        queued_.push_back(std::move(j));
        ++active_;
        curl_multi_wakeup(static_cast<CURLM *>(multi_));
        return int32_t(id);
    }
    case SWR_HTTP_TAKE: {
        std::unique_ptr<Job> j;
        {
            std::lock_guard<std::mutex> l(mu_);
            auto it = done_.find(c.id);
            if (it == done_.end()) return 0;
            j = std::move(it->second);
            done_.erase(it);
        }
        if (!j->ok) return fail(j->error.empty() ? "failed" : j->error);
        std::vector<swr_str> hs;
        hs.reserve(j->got.size() * 2);
        for (const auto &[n, v] : j->got) hs.push_back(S(n)), hs.push_back(S(v));
        swr_http_response r{};
        r.status = uint32_t(j->status);
        r.url = S(j->url);
        r.headers = hs.data();
        r.n_headers = j->got.size();
        r.body = {reinterpret_cast<const uint8_t *>(j->answer.data()), j->answer.size()};
        swr_out_response(out, &r);
        return 1;
    }
    case SWR_HTTP_CANCEL: {
        std::lock_guard<std::mutex> l(mu_);
        std::erase_if(told_, [&](const auto &t) { return t.first == c.id; });
        if (done_.erase(c.id) || !c.id || c.id >= nextId_) return 0;
        cancels_.push_back(c.id);
        if (cancels_.size() > 64) cancels_.erase(cancels_.begin());  // ids already taken: never found
        if (multi_) curl_multi_wakeup(static_cast<CURLM *>(multi_));
        return 0;
    }
    case SWR_HTTP_CACHE_BYTES: {
        const uint64_t bytes = cacheBytes();
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(&bytes), sizeof(bytes)});
        return 0;
    }
    case SWR_HTTP_CLEAR_CACHE:
        clearCache();
        return 0;
    default: return fail("unknown http call");
    }
}

bool Net::tryCacheRead(Job &j) const {
    if (!j.cacheable || cacheDir_.empty()) return false;
    const std::string path = cacheDir_ + "/" + cacheKeyFor(j.cacheUrl);
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char magic[4];
    int64_t storedAt = 0;
    uint32_t status = 0, urlLen = 0, nHdr = 0, bodyLen = 0;
    if (!readPod(in, magic, 4) || std::memcmp(magic, "SWC1", 4) != 0) return false;
    if (!readPod(in, &storedAt, sizeof(storedAt)) || !readPod(in, &status, sizeof(status)) ||
        !readPod(in, &urlLen, sizeof(urlLen)) || !readPod(in, &nHdr, sizeof(nHdr)) ||
        !readPod(in, &bodyLen, sizeof(bodyLen)))
        return false;
    const int64_t now = int64_t(std::time(nullptr));
    if (now < storedAt || (now - storedAt) >= int64_t(j.cacheTtlS)) return false;
    if (urlLen > 8192 || nHdr > 200 || bodyLen > kMaxAnswer) return false;
    std::string url(urlLen, '\0');
    if (urlLen && !readPod(in, url.data(), urlLen)) return false;
    if (url != j.cacheUrl) return false;
    std::vector<std::pair<std::string, std::string>> hdrs;
    hdrs.reserve(nHdr);
    for (uint32_t i = 0; i < nHdr; ++i) {
        uint32_t kl = 0, vl = 0;
        if (!readPod(in, &kl, sizeof(kl)) || !readPod(in, &vl, sizeof(vl)) || kl > 512 || vl > 16384) return false;
        std::string k(kl, '\0'), v(vl, '\0');
        if ((kl && !readPod(in, k.data(), kl)) || (vl && !readPod(in, v.data(), vl))) return false;
        hdrs.emplace_back(std::move(k), std::move(v));
    }
    std::string body(bodyLen, '\0');
    if (bodyLen && !readPod(in, body.data(), bodyLen)) return false;
    j.status = long(status);
    j.got = std::move(hdrs);
    j.answer = std::move(body);
    j.ok = true;
    return true;
}

void Net::writeCache(const Job &j) const {
    if (!j.cacheable || cacheDir_.empty() || !j.ok || j.status != 200 || j.answer.empty() || j.answer.size() > kMaxAnswer) return;
    std::error_code ec;
    std::filesystem::create_directories(cacheDir_, ec);
    const std::string path = cacheDir_ + "/" + cacheKeyFor(j.cacheUrl);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        const int64_t now = int64_t(std::time(nullptr));
        const uint32_t status = uint32_t(j.status);
        const uint32_t urlLen = uint32_t(j.cacheUrl.size());
        const uint32_t nHdr = uint32_t(std::min<size_t>(j.got.size(), 200));
        const uint32_t bodyLen = uint32_t(j.answer.size());
        writePod(out, "SWC1", 4);
        writePod(out, &now, sizeof(now));
        writePod(out, &status, sizeof(status));
        writePod(out, &urlLen, sizeof(urlLen));
        writePod(out, &nHdr, sizeof(nHdr));
        writePod(out, &bodyLen, sizeof(bodyLen));
        if (urlLen) writePod(out, j.cacheUrl.data(), urlLen);
        for (uint32_t i = 0; i < nHdr; ++i) {
            const uint32_t kl = uint32_t(std::min<size_t>(j.got[i].first.size(), 512));
            const uint32_t vl = uint32_t(std::min<size_t>(j.got[i].second.size(), 16384));
            writePod(out, &kl, sizeof(kl));
            writePod(out, &vl, sizeof(vl));
            if (kl) writePod(out, j.got[i].first.data(), kl);
            if (vl) writePod(out, j.got[i].second.data(), vl);
        }
        writePod(out, j.answer.data(), bodyLen);
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return;
    }
    // Evict oldest entries if cache grows past kMaxCacheBytes.
    uint64_t total = 0;
    struct Entry {
        std::filesystem::path p;
        std::filesystem::file_time_type t;
        uint64_t sz;
    };
    std::vector<Entry> entries;
    for (const auto &de : std::filesystem::directory_iterator(cacheDir_, ec)) {
        if (!de.is_regular_file(ec) || de.path().extension() != ".bin") continue;
        const uint64_t sz = de.file_size(ec);
        total += sz;
        entries.push_back({de.path(), de.last_write_time(ec), sz});
    }
    if (total > kMaxCacheBytes) {
        std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) { return a.t < b.t; });
        const uint64_t target = (kMaxCacheBytes * 3) / 4;
        for (const Entry &e : entries) {
            if (total <= target) break;
            std::filesystem::remove(e.p, ec);
            total -= std::min(total, e.sz);
        }
    }
}

uint64_t Net::cacheBytes() const {
    if (cacheDir_.empty()) return 0;
    std::error_code ec;
    uint64_t total = 0;
    for (const auto &de : std::filesystem::directory_iterator(cacheDir_, ec))
        if (de.is_regular_file(ec) && de.path().extension() == ".bin") total += de.file_size(ec);
    return total;
}

void Net::clearCache() const {
    if (cacheDir_.empty()) return;
    std::error_code ec;
    std::filesystem::remove_all(cacheDir_, ec);
}

std::vector<std::pair<uint32_t, bool>> Net::finished() {
    uint64_t n;
    while (::read(wake_, &n, sizeof n) == sizeof n) {
    }
    std::lock_guard<std::mutex> l(mu_);
    return std::exchange(told_, {});
}

// ---- the worker ----

bool Net::start(Job &j) {
    CURL *e = static_cast<CURL *>(j.easy);
    if (!e) j.easy = e = curl_easy_init();
    else curl_easy_reset(e);
    j.via.reset();
    if (!e) return j.error = "out of memory", false;
    curl_slist_free_all(j.sent);
    j.sent = nullptr;
    j.status = 0, j.got.clear(), j.gotBytes = 0, j.answer.clear(), j.errbuf[0] = 0, j.error.clear();

    const uint64_t now = nowMs();
    if (now >= j.deadline) return j.error = "timed out", false;
    curl_easy_setopt(e, CURLOPT_URL, j.url.c_str());
    curl_easy_setopt(e, CURLOPT_PRIVATE, &j);
    stillwater::curl::httpOnly(e);
    curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 0L);  // followed in ended(), each hop checked
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_PROXY, "");          // no proxy: the address check needs the real peer
    curl_easy_setopt(e, CURLOPT_NOPROXY, "*");
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
    curl_easy_setopt(e, CURLOPT_TIMEOUT_MS, long(j.deadline - now));
    curl_easy_setopt(e, CURLOPT_USERAGENT, "stillwater-app");
    curl_easy_setopt(e, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(e, CURLOPT_MAXFILESIZE_LARGE, curl_off_t(kMaxAnswer));
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, j.errbuf);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, onBody);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, &j);
    curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, onHeader);
    curl_easy_setopt(e, CURLOPT_HEADERDATA, &j);
    curl_easy_setopt(e, CURLOPT_OPENSOCKETFUNCTION, onSocket);
    curl_easy_setopt(e, CURLOPT_OPENSOCKETDATA, &j);
    // Tests only: pin names to addresses ("name:port:address,..."), as DNS would answer them, so the
    // address rules can be tried without a DNS server (scripts/probe/plugin_net.sh).
    if (testResolve_) curl_easy_setopt(e, CURLOPT_RESOLVE, testResolve_);
    for (const auto &[n, v] : j.headers) j.sent = curl_slist_append(j.sent, (n + ": " + v).c_str());
    j.sent = curl_slist_append(j.sent, "Expect:");
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, j.sent);
    if (j.method == "HEAD") {
        curl_easy_setopt(e, CURLOPT_NOBODY, 1L);
    } else if (j.method != "GET") {
        curl_easy_setopt(e, CURLOPT_CUSTOMREQUEST, j.method.c_str());
        if (!j.body.empty() || j.method == "POST") {
            curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(j.body.size()));
            curl_easy_setopt(e, CURLOPT_POSTFIELDS, j.body.data());
        }
    }
    if (stillwater::net::brokered())
        j.via = std::make_unique<stillwater::net::Via>(e, stillwater::net::App{pkgId_, j.rule.text, stillwater::storage::passText()});
    if (curl_multi_add_handle(static_cast<CURLM *>(multi_), e) != CURLM_OK) return j.error = "could not start it", false;
    return true;
}

void Net::ended(Job *j, int code) {
    CURL *e = static_cast<CURL *>(j->easy);
    curl_multi_remove_handle(static_cast<CURLM *>(multi_), e);
    if (j->via) j->via->done(CURLcode(code));
    if (code == CURLE_OK) {
        curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &j->status);
        char *next = nullptr;
        curl_easy_getinfo(e, CURLINFO_REDIRECT_URL, &next);
        const long s = j->status;
        if ((s == 301 || s == 302 || s == 303 || s == 307 || s == 308) && next && *next) {
            const std::string to = next, from = j->host;
            std::string why;
            const plugins::NetRule *r = nullptr;
            if (++j->redirects > kMaxRedirects) j->error = "more than 5 redirects";
            else if (!(r = check(to, j->host, why))) j->error = "redirected: " + why;
            if (r) {
                j->url = to;
                j->rule = *r;
                if ((s == 303 && j->method != "HEAD") || ((s == 301 || s == 302) && j->method == "POST")) {
                    j->method = "GET";
                    j->body.clear();
                }
                if (j->host != from)  // credentials stay with the host they were meant for
                    std::erase_if(j->headers, [](const auto &h) {
                        const std::string n = lower(h.first);
                        return n == "authorization" || n == "cookie";
                    });
                if (start(*j)) return;  // the next hop
            }
        } else {
            j->ok = true;
            writeCache(*j);
        }
    } else if (code == CURLE_FILESIZE_EXCEEDED) {
        j->error = "the answer is larger than 16 MiB";
    } else if (const std::string no = j->via ? j->via->refusal() : std::string(); j->error.empty() && !no.empty()) {
        j->error = j->host + ": " + no;
        if (no == stillwater::net::refusalText(403) && !j->rule.local && !j->rule.lan)
            j->error += " (one in the local network must be listed as \"lan:" + j->rule.text + "\")";
    } else if (j->error.empty()) {
        j->error = j->errbuf[0] ? j->errbuf : curl_easy_strerror(CURLcode(code));
    }
    // Publish it (unless it was cancelled meanwhile).
    std::unique_ptr<Job> owned = std::move(running_[j->id]);
    running_.erase(j->id);
    curl_easy_cleanup(e);
    owned->easy = nullptr;
    std::lock_guard<std::mutex> l(mu_);
    --active_;
    if (auto c = std::find(cancels_.begin(), cancels_.end(), owned->id); c != cancels_.end()) {
        cancels_.erase(c);
        return;
    }
    const uint32_t id = owned->id;
    const bool ok = owned->ok;
    done_[id] = std::move(owned);
    // Answers nobody takes: keep the newest 32.
    while (done_.size() > 32) done_.erase(done_.begin());
    told_.emplace_back(id, ok);
    const uint64_t one = 1;
    [[maybe_unused]] ssize_t w = ::write(wake_, &one, sizeof one);
}

void Net::worker() {
    CURLM *m = static_cast<CURLM *>(multi_);
    for (;;) {
        std::vector<std::unique_ptr<Job>> incoming;
        std::vector<uint32_t> cancels;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (stop_) return;
            incoming.swap(queued_);
            cancels = cancels_;
        }
        // Cancelled: dropped without a word (ones not found here are queued or already done).
        for (uint32_t id : cancels) {
            auto it = running_.find(id);
            if (it == running_.end()) continue;
            curl_multi_remove_handle(m, static_cast<CURL *>(it->second->easy));
            running_.erase(it);
            std::lock_guard<std::mutex> l(mu_);
            --active_;
            std::erase(cancels_, id);
        }
        for (auto &j : incoming) {
            {
                std::lock_guard<std::mutex> l(mu_);
                if (auto c = std::find(cancels_.begin(), cancels_.end(), j->id); c != cancels_.end()) {
                    cancels_.erase(c);
                    --active_;
                    continue;
                }
            }
            std::string why;
            const plugins::NetRule *r = check(j->url, j->host, why);
            if (r) j->rule = *r;
            Job *raw = j.get();
            running_[j->id] = std::move(j);
            if (r && tryCacheRead(*raw)) {
                std::unique_ptr<Job> owned = std::move(running_[raw->id]);
                running_.erase(raw->id);
                std::lock_guard<std::mutex> l(mu_);
                --active_;
                if (auto c = std::find(cancels_.begin(), cancels_.end(), owned->id); c != cancels_.end()) {
                    cancels_.erase(c);
                } else {
                    const uint32_t id = owned->id;
                    done_[id] = std::move(owned);
                    while (done_.size() > 32) done_.erase(done_.begin());
                    told_.emplace_back(id, true);
                    const uint64_t one = 1;
                    [[maybe_unused]] ssize_t w = ::write(wake_, &one, sizeof one);
                }
                continue;
            }
            if (!r || !start(*raw)) {
                if (raw->error.empty()) raw->error = why;
                if (raw->easy) curl_multi_add_handle(m, static_cast<CURL *>(raw->easy));  // so ended() can remove it
                ended(raw, CURLE_ABORTED_BY_CALLBACK);
            }
        }
        int still = 0;
        curl_multi_perform(m, &still);
        int left = 0;
        while (CURLMsg *msg = curl_multi_info_read(m, &left)) {
            if (msg->msg != CURLMSG_DONE) continue;
            Job *j = nullptr;
            curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &j);
            if (j) ended(j, msg->data.result);
        }
        curl_multi_poll(m, nullptr, 0, 1000, nullptr);
    }
}

}  // namespace swapp
