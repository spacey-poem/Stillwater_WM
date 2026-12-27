#include "plugins/fetch.hpp"

#include "plugins/signature.hpp"

#include <curl/curl.h>
#include "net/client.hpp"
#include <zlib.h>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace stillwater::plugins {

namespace {

#ifdef MYSHELL_DEV_OVERRIDES
// Tests only: "name:port:address", as DNS would answer it, whether that may be this computer, and the certificate its server is checked by (scripts/probe/pack_download.sh).
const char *testing(const char *name) { return ::getuid() == ::geteuid() ? std::getenv(name) : nullptr; }
#else
const char *testing(const char *) { return nullptr; }
#endif

struct Sink {
    std::string *bytes;
    uint64_t max;
    std::atomic<uint64_t> *got;
    uint64_t before;
    std::atomic<bool> *quit;
    const std::function<void()> *wake;
    uint64_t told = 0;
    bool tooMuch = false, local = false;
};

size_t onData(char *p, size_t size, size_t n, void *ud) {
    auto &s = *static_cast<Sink *>(ud);
    n *= size;
    if (s.bytes->size() + n > s.max) return s.tooMuch = true, 0;
    s.bytes->append(p, n);
    *s.got = s.before + s.bytes->size();
    if (s.bytes->size() - s.told >= std::max<uint64_t>(s.max / 100, 16384)) s.told = s.bytes->size(), (*s.wake)();
    return n;
}

int onProgress(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) { return *static_cast<Sink *>(ud)->quit ? 1 : 0; }

// A name that leads to this computer or the local network is not what the person was shown.
curl_socket_t onSocket(void *ud, curlsocktype, curl_sockaddr *a) {
    char ip[INET6_ADDRSTRLEN] = "";
    if (a->family == AF_INET) ::inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in *>(&a->addr)->sin_addr, ip, sizeof ip);
    else if (a->family == AF_INET6) ::inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6 *>(&a->addr)->sin6_addr, ip, sizeof ip);
    if (!*ip || (addressIsLocal(ip) && !testing("STILLWATER_TEST_LOCAL"))) {
        static_cast<Sink *>(ud)->local = true;
        return CURL_SOCKET_BAD;
    }
    return ::socket(a->family, a->socktype | SOCK_CLOEXEC, a->protocol);
}

void httpsOnly(CURL *c) {
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    curl_easy_setopt(c, CURLOPT_PROTOCOLS, long(CURLPROTO_HTTPS));
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS, long(CURLPROTO_HTTPS));
#endif
}

}  // namespace

Fetch::Fetch(std::string pkg, DownloadDecl d, std::function<void()> wake) : pkg_(std::move(pkg)), d_(std::move(d)), wake_(std::move(wake)) {
    static const bool once = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    (void)once;
    thread_ = std::thread([this] {
        error_ = run();
        ended_ = true;
        wake_();
    });
}

Fetch::~Fetch() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
}

std::string Fetch::run() {
    std::vector<std::string> files;
    uint64_t before = 0;
    for (const DownloadFile &f : d_.files) {
        std::string bytes, inside;
        if (std::string e = get(f, before, bytes); !e.empty()) return e;
        before += f.size;
        if (signature::sha256Hex(bytes.data(), bytes.size()) != f.sha256) return "The file isn't the one this plugin was made with, so it wasn't kept.";
        if (f.member.empty()) files.push_back(std::move(bytes));
        else if (zipMember(bytes, f.member, kMaxDownloadBytes, inside)) files.push_back(std::move(inside));
        else return "The archive doesn't hold " + f.member + ".";
    }
    if (quit_) return "Cancelled";
    std::string err;
    return downloadInstall(pkg_, d_, files, err) ? std::string() : "It couldn't be saved: " + err;
}

std::string Fetch::get(const DownloadFile &f, uint64_t before, std::string &bytes) {
    CURL *c = curl_easy_init();
    if (!c) return "The download couldn't be started.";
    Sink s{&bytes, f.size, &got_, before, &quit_, &wake_};
    char why[CURL_ERROR_SIZE] = "";
    curl_slist *resolve = nullptr;
    curl_easy_setopt(c, CURLOPT_URL, f.url.c_str());
    httpsOnly(c);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_PROXY, "");  // as in stillwater-app's Net: the address check needs the real server
    curl_easy_setopt(c, CURLOPT_OPENSOCKETFUNCTION, onSocket);
    curl_easy_setopt(c, CURLOPT_OPENSOCKETDATA, &s);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 200L);  // no limit on the whole: a slow line may take its time
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "StillwaterSettings/1.0");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onData);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &s);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, onProgress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &s);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, why);
    if (const char *t = testing("STILLWATER_TEST_RESOLVE"); t && *t) {
        resolve = curl_slist_append(nullptr, t);
        curl_easy_setopt(c, CURLOPT_RESOLVE, resolve);
        if (const char *ca = testing("STILLWATER_TEST_CA")) curl_easy_setopt(c, CURLOPT_CAINFO, ca);
    }
    const stillwater::net::Via via(c, "packs.download");
    const CURLcode rc = curl_easy_perform(c);
    via.done(rc);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    const std::string refused = via.refusal();
    curl_easy_cleanup(c);
    curl_slist_free_all(resolve);
    if (quit_) return "Cancelled";
    if (s.tooMuch || (rc == CURLE_OK && bytes.size() != f.size)) return "The file isn't the one this plugin was made with, so it wasn't kept.";
    if (rc == CURLE_OK) return {};
    if (!refused.empty()) return "The download was refused: " + refused + ".";
    if (s.local) return "Its address leads into your own network, so it was refused.";
    if (rc == CURLE_HTTP_RETURNED_ERROR) return status == 404 || status == 410 ? "The server doesn't have the file any more." : "The server answered with an error (" + std::to_string(status) + ").";
    if (rc == CURLE_COULDNT_RESOLVE_HOST || rc == CURLE_COULDNT_CONNECT) return "The server can't be reached. Are you online?";
    if (rc == CURLE_OPERATION_TIMEDOUT) return "The server stopped answering.";
    if (rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CONNECT_ERROR || rc == CURLE_SSL_CACERT_BADFILE) return "The server couldn't prove it is the right one, so nothing was fetched.";
    if (rc == CURLE_RECV_ERROR || rc == CURLE_SEND_ERROR || rc == CURLE_PARTIAL_FILE || rc == CURLE_GOT_NOTHING) return "The connection was lost on the way.";
    if (rc == CURLE_UNSUPPORTED_PROTOCOL) return "It leads to an address without encryption, so it was refused.";
    return std::string("The download failed: ") + (*why ? why : curl_easy_strerror(rc));
}

bool zipMember(const std::string &z, const std::string &name, size_t max, std::string &out) {
    auto u16 = [&](size_t o) { return uint32_t(uint8_t(z[o])) | uint32_t(uint8_t(z[o + 1])) << 8; };
    auto u32 = [&](size_t o) { return u16(o) | u16(o + 2) << 16; };
    out.clear();
    if (z.size() < 22) return false;
    size_t end = z.size() - 22;
    const size_t first = end > 65535 ? end - 65535 : 0;
    while (u32(end) != 0x06054b50)
        if (end-- == first) return false;
    // (No zip64: a download is far smaller than what needs it.)
    for (uint64_t o = u32(end + 16); o + 46 <= z.size() && u32(o) == 0x02014b50;) {
        const uint32_t flags = u16(o + 8), method = u16(o + 10), crc = u32(o + 16), packed = u32(o + 20), size = u32(o + 24);
        const uint32_t nameLen = u16(o + 28), extra = u16(o + 30), comment = u16(o + 32);
        const uint64_t local = u32(o + 42);
        if (o + 46 + nameLen > z.size()) return false;
        if (nameLen != name.size() || z.compare(o + 46, nameLen, name) != 0) {
            o += 46 + nameLen + extra + comment;
            continue;
        }
        if (local + 30 > z.size() || u32(local) != 0x04034b50 || (flags & 1) || size > max) return false;
        const uint64_t data = local + 30 + u16(local + 26) + u16(local + 28);
        if (data + packed > z.size()) return false;
        if (method == 0 && packed == size) {
            out = z.substr(data, size);
        } else if (method == 8) {
            z_stream s{};
            if (inflateInit2(&s, -MAX_WBITS) != Z_OK) return false;
            out.resize(size_t(size) + 1);  // one more: longer than it says is damaged
            s.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(z.data() + data));
            s.avail_in = packed;
            s.next_out = reinterpret_cast<Bytef *>(out.data());
            s.avail_out = uInt(out.size());
            const int r = inflate(&s, Z_FINISH);
            const size_t have = s.total_out;
            inflateEnd(&s);
            if (r != Z_STREAM_END || have != size) return out.clear(), false;
            out.resize(size);
        } else {
            return false;
        }
        if (::crc32(0, reinterpret_cast<const Bytef *>(out.data()), uInt(out.size())) != crc) return out.clear(), false;
        return true;
    }
    return false;
}

}  // namespace stillwater::plugins
