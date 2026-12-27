#include "sockets.hpp"

#include "net/client.hpp"
#include "net.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <poll.h>
#include <set>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

namespace swapp {

namespace plugins = stillwater::plugins;
namespace net = stillwater::net;

namespace {

constexpr size_t kMaxOpen = 16, kBuffer = 1 << 20, kChunk = 64 << 10;
constexpr long kConnectSeconds = 20;
constexpr auto kLinger = std::chrono::seconds(5);

swr_str S(const std::string &s) { return {s.data(), s.size()}; }
void ring(int fd) {
    const uint64_t one = 1;
    [[maybe_unused]] const ssize_t n = ::write(fd, &one, sizeof one);
}
void hush(int fd) {
    uint64_t n;
    [[maybe_unused]] const ssize_t r = ::read(fd, &n, sizeof n);
}

}  // namespace

// What the threads reach of Sockets, which may be gone before the last of them.
struct Sockets::Shared {
    int wake = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    std::mutex mu;
    std::set<uint32_t> changed;
    size_t threads = 0;
    std::condition_variable ended;
    ~Shared() { ::close(wake); }
    void tell(uint32_t id) {
        {
            std::lock_guard l(mu);
            changed.insert(id);
        }
        ring(wake);
    }
};

struct Sockets::Conn {
    uint32_t id = 0;
    std::string endpoint;
    plugins::NetRule rule;
    bool tls = false;
    net::App app;
    std::shared_ptr<Shared> shared;
    int wake = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    std::atomic<bool> stop{false};  // now, whatever waits
    ~Conn() { ::close(wake); }

    std::mutex mu;  // the rest
    enum State { Connecting, Open, Closed } state = Connecting;
    std::string why;
    std::string in, out;
    bool closing = false;  // the app closed it: what waits still goes out
    bool wanted = false;   // a write found no room: say when there is some
};

Sockets::Sockets(const plugins::Manifest &m, const Outside &outside) : m_(m), outside_(outside), shared_(std::make_shared<Shared>()) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    refresh();
}

Sockets::~Sockets() {
    for (auto &[id, c] : conns_) {
        c->stop = true;
        ring(c->wake);
    }
    conns_.clear();
    std::unique_lock l(shared_->mu);  // (those the app closed just now still say goodbye)
    shared_->ended.wait_for(l, kLinger + std::chrono::seconds(1), [&] { return shared_->threads == 0; });
}

int Sockets::fd() const { return shared_->wake; }

std::vector<std::pair<uint32_t, bool>> Sockets::changed() {
    hush(shared_->wake);
    std::set<uint32_t> ids;
    {
        std::lock_guard l(shared_->mu);
        ids.swap(shared_->changed);
    }
    std::vector<std::pair<uint32_t, bool>> out;
    for (uint32_t id : ids)
        if (const auto c = conns_.find(id); c != conns_.end()) {
            std::lock_guard l(c->second->mu);
            out.emplace_back(id, c->second->state == Conn::Open);
        }
    return out;
}

std::vector<std::pair<std::string, bool>> Sockets::refresh() {
    list_.load();
    std::vector<std::pair<std::string, bool>> out;
    for (const auto &e : m_.endpoints) {
        const std::string now = list_.endpoint(m_, e.id);
        std::string &was = seen_[e.id];
        if (was == now) continue;
        was = now;
        out.emplace_back(e.id, !now.empty());
        for (auto &[id, c] : conns_) {
            if (c->endpoint != e.id) continue;
            c->stop = true;
            ring(c->wake);
        }
    }
    return out;
}

std::unique_ptr<net::Search> Sockets::search(const plugins::EndpointDecl &e) const {
    if (e.find.empty()) return nullptr;
    return std::make_unique<net::Search>(outside_.as({}), e.find);
}

std::string Sockets::give(const std::string &endpoint, const std::string &address) {
    plugins::EnabledList list;  // fresh: Settings may have written it since
    list.load();
    list.setEndpoint(m_, endpoint, address);
    if (list.endpoint(m_, endpoint) != address) return "not allowed any more";
    return list.save() ? "" : "couldn't write " + plugins::enabledPath();
}

int64_t Sockets::call(uint32_t op, uint32_t id, uint32_t n, swr_bytes in, swr_out *out) {
    const auto fail = [&](const std::string &why) { return swr_out_str(out, S(why)), int64_t(-1); };
    if (op <= SWR_SOCKET_CONNECT) {
        const std::string name(reinterpret_cast<const char *>(in.ptr), in.len);
        const plugins::EndpointDecl *e = m_.endpoint(name);
        if (!e) return fail("no endpoint '" + name + "' in the manifest");
        const std::string at = list_.endpoint(m_, name);
        if (op == SWR_SOCKET_ADDRESS) {
            if (at.empty()) return 0;
            swr_out_str(out, S(at.rfind("lan:", 0) == 0 ? at.substr(4) : at));
            return 1;
        }
        if (op == SWR_SOCKET_ASK) {
            if (!e->address.empty()) return fail("its address is the manifest's: nothing to ask");
            request = name;
            return 0;
        }
        const auto rule = list_.endpointRule(m_, name);
        if (!rule) return fail(e->address.empty() ? "no address yet: sockets.ask" : "not approved: turn the plugin off and on in Settings");
        if (conns_.size() >= kMaxOpen) return fail("more than 16 sockets: close those that are over");
        auto c = std::make_shared<Conn>();
        while (!next_ || conns_.count(next_)) ++next_;
        c->id = next_++, c->endpoint = name, c->rule = *rule, c->tls = e->tls, c->app = outside_.as(*rule), c->shared = shared_;
        {
            std::lock_guard l(shared_->mu);
            if (shared_->threads >= 2 * kMaxOpen) return fail("too many sockets are still closing");
            ++shared_->threads;
        }
        conns_[c->id] = c;
        std::thread([c] {
            run(c);
            const std::shared_ptr<Shared> s = c->shared;
            std::lock_guard l(s->mu);
            --s->threads;
            s->ended.notify_all();
        }).detach();
        return c->id;
    }
    const auto it = conns_.find(id);
    if (it == conns_.end()) return fail("no such socket");
    Conn &c = *it->second;
    std::unique_lock l(c.mu);
    switch (op) {
    case SWR_SOCKET_STATUS:
        if (c.state == Conn::Closed) swr_out_str(out, S(c.why));
        return c.state;
    case SWR_SOCKET_READ: {
        const size_t take = std::min<size_t>(n, c.in.size());
        const bool full = c.in.size() >= kBuffer;
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(c.in.data()), take});
        c.in.erase(0, take);
        if (full && take) ring(c.wake);
        return int64_t(take);
    }
    case SWR_SOCKET_WRITE: {
        if (c.state == Conn::Closed) return fail(c.why.empty() ? "it is closed" : c.why);
        const size_t take = std::min<size_t>(in.len, kBuffer - std::min(kBuffer, c.out.size()));
        c.out.append(reinterpret_cast<const char *>(in.ptr), take);
        if (take < in.len) c.wanted = true;
        if (take) ring(c.wake);
        return int64_t(take);
    }
    case SWR_SOCKET_CLOSE:
        c.closing = true;
        c.in.clear();
        if (c.state == Conn::Connecting) c.stop = true;
        ring(c.wake);
        l.unlock();
        conns_.erase(it);
        return 0;
    }
    return fail("no such call");
}

namespace {

// Without a broker: may it connect to what the name turned out to be?
struct Check {
    const plugins::NetRule &rule;
    std::string why;
};
curl_socket_t onSocket(void *p, curlsocktype purpose, curl_sockaddr *a) {
    auto &c = *static_cast<Check *>(p);
    return purpose == CURLSOCKTYPE_IPCXN && a ? openAllowed(c.rule, c.rule.host, *a, c.why) : CURL_SOCKET_BAD;
}

}  // namespace

void Sockets::run(std::shared_ptr<Conn> c) {
    CURL *e = curl_easy_init();
    curl_slist *resolve = nullptr;
    char text[CURL_ERROR_SIZE] = "";
    Check check{c->rule, {}};
    std::string why;
    {
        const std::string &h = c->rule.host;
        const std::string url = std::string(c->tls ? "https://" : "http://") + (h.find(':') != std::string::npos ? "[" + h + "]" : h) + ":" + std::to_string(c->rule.port);
        curl_easy_setopt(e, CURLOPT_URL, url.c_str());
        curl_easy_setopt(e, CURLOPT_CONNECT_ONLY, 1L);
        curl_easy_setopt(e, CURLOPT_PROXY, "");  // none of the environment's
        curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(e, CURLOPT_SSL_ENABLE_ALPN, 0L);  // what is spoken over it isn't HTTP
        curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, kConnectSeconds);
        curl_easy_setopt(e, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(e, CURLOPT_ERRORBUFFER, text);
        curl_easy_setopt(e, CURLOPT_OPENSOCKETFUNCTION, onSocket);
        curl_easy_setopt(e, CURLOPT_OPENSOCKETDATA, &check);
        curl_easy_setopt(e, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(e, CURLOPT_XFERINFODATA, &c->stop);
        curl_easy_setopt(e, CURLOPT_XFERINFOFUNCTION, +[](void *p, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int { return *static_cast<std::atomic<bool> *>(p); });
#ifdef MYSHELL_DEV_OVERRIDES
        // Tests only, as in net.cpp and fetch.cpp: a name's address, and who may sign its certificate.
        if (const char *t = std::getenv("STILLWATER_TEST_RESOLVE"); t && *t) curl_easy_setopt(e, CURLOPT_RESOLVE, resolve = curl_slist_append(nullptr, t));
        if (const char *ca = std::getenv("STILLWATER_TEST_CA"); ca && *ca) curl_easy_setopt(e, CURLOPT_CAINFO, ca);
#endif
        std::unique_ptr<net::Via> via;
        if (net::brokered()) via = std::make_unique<net::Via>(e, c->app);
        const CURLcode rc = curl_easy_perform(e);
        if (rc != CURLE_OK) {
            why = via ? via->refusal() : std::string();
            if (why.empty()) why = !check.why.empty() ? check.why : *text ? text : curl_easy_strerror(rc);
        }
        curl_socket_t s = CURL_SOCKET_BAD;
        if (rc == CURLE_OK && (curl_easy_getinfo(e, CURLINFO_ACTIVESOCKET, &s) != CURLE_OK || s == CURL_SOCKET_BAD)) why = "no connection";
        if (why.empty()) {
            {
                std::lock_guard l(c->mu);
                c->state = Conn::Open;
            }
            c->shared->tell(c->id);
            std::string buf(kChunk, '\0');
            auto until = std::chrono::steady_clock::time_point::max();
            for (bool over = false; !over && !c->stop;) {
                bool full, waits, news = false;
                // Out, as far as it goes.
                for (;;) {
                    std::string some;
                    {
                        std::lock_guard l(c->mu);
                        some = c->out.substr(0, kChunk);
                        waits = !c->out.empty();
                    }
                    if (some.empty()) break;
                    size_t n = 0;
                    const CURLcode r = curl_easy_send(e, some.data(), some.size(), &n);
                    if (r == CURLE_AGAIN || (r == CURLE_OK && !n)) break;
                    if (r != CURLE_OK) {
                        why = "the connection broke";
                        over = true;
                        break;
                    }
                    std::lock_guard l(c->mu);
                    c->out.erase(0, n);
                    if (c->wanted && c->out.size() <= kBuffer / 2) c->wanted = false, news = true;
                }
                // In, until there is no more now (TLS may hold some that poll() doesn't see) or no room.
                for (;;) {
                    {
                        std::lock_guard l(c->mu);
                        full = c->in.size() >= kBuffer;
                        if (c->closing) full = false;  // nobody reads it: drop it
                    }
                    if (full) break;
                    size_t n = 0;
                    const CURLcode r = curl_easy_recv(e, buf.data(), buf.size(), &n);
                    if (r == CURLE_AGAIN) break;
                    if (r != CURLE_OK || !n) {
                        if (r != CURLE_OK) why = "the connection broke";
                        over = true;
                        break;
                    }
                    std::lock_guard l(c->mu);
                    if (c->closing) continue;
                    news = news || c->in.empty();
                    c->in.append(buf, 0, n);
                }
                if (news) c->shared->tell(c->id);
                if (over) break;
                int ms = -1;
                {
                    std::lock_guard l(c->mu);
                    if (c->closing) {
                        const auto now = std::chrono::steady_clock::now();
                        if (until == std::chrono::steady_clock::time_point::max()) until = now + kLinger;
                        if (c->out.empty() || now >= until) break;
                        ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(until - now).count()) + 1;
                    }
                }
                pollfd p[2] = {{s, short((full ? 0 : POLLIN) | (waits ? POLLOUT : 0)), 0}, {c->wake, POLLIN, 0}};
                // (Full and the server gone: POLLHUP comes whatever is asked; wait for the app to read.)
                if (full && !waits) p[0].fd = -1;
                if (::poll(p, 2, ms) < 0 && errno != EINTR) break;
                if (p[1].revents) hush(c->wake);
            }
        }
        curl_easy_cleanup(e);
    }
    curl_slist_free_all(resolve);
    {
        std::lock_guard l(c->mu);
        c->state = Conn::Closed;
        c->why = c->stop && !c->closing ? "its address was changed or taken back" : why;
        c->out.clear();
    }
    c->shared->tell(c->id);
}

}  // namespace swapp
