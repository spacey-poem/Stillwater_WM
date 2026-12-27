// The hosts an app may reach (docs/plugins.md, "Access"; WIT sdk/wit/http.wit):
//
//   Net   the http interface's host side. The app's thread checks each request (the method, the
//         headers, the URL against the hosts the manifest lists AND the person approved) and queues
//         it; one worker thread runs them all on a libcurl multi handle. Redirects are followed here,
//         not by curl, so every hop is checked against the list too; and each connection's address
//         is checked before connecting (CURLOPT_OPENSOCKETFUNCTION, plugins::netAddressAllowed): an
//         internet name never reaches this computer, nor the local network unless listed "lan:". When a request ends the worker
//         writes the eventfd; the app's loop wakes, calls finished() and tells the plugin
//         (setting-changed "http:<id>"), which then takes the answer (SWR_HTTP_TAKE).
#pragma once

#include "net/client.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace swapp {

// Shared URL/header validation against approved manifest `net` rules.
bool validateNetUrl(const std::vector<stillwater::plugins::NetRule> &rules, const std::string &url, std::string &why);
// Its scheme, host (lower case, IPv6 without brackets) and port, or why not.
bool splitNetUrl(const std::string &url, std::string &scheme, std::string &host, uint16_t &port, std::string &why);
// curl's socket for `a`, if `rule` may connect there (plugins::netAddressAllowed); else CURL_SOCKET_BAD, and why.
curl_socket_t openAllowed(const stillwater::plugins::NetRule &rule, const std::string &host, const curl_sockaddr &a, std::string &error);
bool validateNetHeader(const std::string &name, const std::string &value, std::string &why);

class Net {
public:
    // `pkgId`: whose requests these are, for the network broker (libs/net). Where there is one it connects, and checks the
    // address too; else curl does.
    Net(std::vector<stillwater::plugins::NetRule> rules, std::string pkgId, std::string cacheDir = {});
    ~Net();  // stops the worker, drops what is in flight
    Net(const Net &) = delete;
    Net &operator=(const Net &) = delete;

    // One http call (swr_http_op); its return as swr_host.http's.
    int32_t call(const swr_http_call &c, swr_out *out, swr_out *err);
    // Readable when requests have ended.
    int fd() const { return wake_; }
    // The requests that ended since the last call: (id, an answer came).
    std::vector<std::pair<uint32_t, bool>> finished();

    // Limits (http.wit).
    static constexpr size_t kMaxActive = 8;
    static constexpr size_t kMaxAnswer = 16u << 20;
    static constexpr uint32_t kDefaultTimeoutMs = 30000, kMaxTimeoutMs = 120000;
    static constexpr int kMaxRedirects = 5;
    static constexpr uint64_t kMaxCacheBytes = 256ull << 20;

    struct Job;

private:
    // The rule that allows `url`, or nullptr with why not.
    const stillwater::plugins::NetRule *check(const std::string &url, std::string &host, std::string &why) const;
    bool tryCacheRead(Job &j) const;
    void writeCache(const Job &j) const;
    uint64_t cacheBytes() const;
    void clearCache() const;
    void worker();
    bool start(Job &j);       // worker: sets up and adds its easy handle
    void ended(Job *j, int code);  // worker: a transfer ended: redirect, or publish it

    std::vector<stillwater::plugins::NetRule> rules_;
    std::string pkgId_;
    std::string cacheDir_;
    int wake_ = -1;
    void *multi_ = nullptr;   // CURLM*
    void *testResolve_ = nullptr;  // curl_slist* from STILLWATER_TEST_RESOLVE (probes only)
    std::thread thread_;

    std::mutex mu_;           // guards everything below
    bool stop_ = false;
    std::vector<std::unique_ptr<Job>> queued_;            // sent, not yet given to curl
    std::vector<uint32_t> cancels_;                       // cancelled while queued or running
    std::map<uint32_t, std::unique_ptr<Job>> done_;       // ended, not yet taken
    std::vector<std::pair<uint32_t, bool>> told_;         // ended, not yet told to the app
    size_t active_ = 0;                                   // sent and not ended
    uint32_t nextId_ = 1;

    std::map<uint32_t, std::unique_ptr<Job>> running_;    // worker only
};

}  // namespace swapp
