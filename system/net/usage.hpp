// What was used (docs/network.md): per account, day, asker and host the bytes, the connections and the refusals. Kept for
// kDays in <state>/<uid>/usage.json; never an address on a server, which the broker doesn't see.
#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <sys/types.h>

namespace netd {

// JSON's quotes; anything that isn't plain text is a "?".
std::string quoted(const std::string &s);

class Usage {
public:
    static constexpr int kDays = 35;
    // Askers with their hosts, a day and account: past that they are counted together, as "other".
    static constexpr size_t kPairs = 1000;

    explicit Usage(std::string stateDir) : state_(std::move(stateDir)) {}

    void bytes(uid_t uid, const std::string &who, const std::string &host, uint64_t up, uint64_t down);
    void connected(uid_t uid, const std::string &who, const std::string &host);
    void refused(uid_t uid, const std::string &who, const std::string &host, const std::string &why);

    // The last `days` days: [{"day":"2026-12-25","who","host","up","down","times","refused","last":ms,"why"}, ...]
    std::string json(uid_t uid, int days);
    void clear(uid_t uid);
    // Writes what changed. False: it couldn't (it stays to be written).
    bool save();
    bool dirty();

private:
    struct Row {
        uint64_t up = 0, down = 0, times = 0, refused = 0;
        long long last = 0;  // wall clock, ms
        std::string why;     // the last refusal's
    };
    using Day = std::map<std::pair<std::string, std::string>, Row>;  // (who, host)
    using Days = std::map<std::string, Day>;

    Days &person(uid_t uid);
    Row &row(uid_t uid, const std::string &who, const std::string &host);

    std::string state_;
    std::mutex mu_;
    std::map<uid_t, Days> people_;
    std::set<uid_t> changed_;
};

}  // namespace netd
