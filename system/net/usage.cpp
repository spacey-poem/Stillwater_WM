#include "usage.hpp"
#include "common.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <fcntl.h>
#include <fstream>
#include <iterator>

namespace netd {

namespace json = stillwater::json;

namespace {

long long wall() {
    timespec t{};
    clock_gettime(CLOCK_REALTIME, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

// This computer's date, `ago` days back. (Noon: a day of 23 or 25 hours doesn't matter.)
std::string dayKey(int ago) {
    ::tzset();  // the time zone may have been changed since
    const time_t now = ::time(nullptr);
    tm t{};
    localtime_r(&now, &t);
    t.tm_mday -= ago, t.tm_hour = 12, t.tm_min = t.tm_sec = 0, t.tm_isdst = -1;
    ::mktime(&t);
    char b[16];
    std::strftime(b, sizeof b, "%Y-%m-%d", &t);
    return b;
}

uint64_t count(const json::Value &v, const char *key) {
    const double n = v.num(key);
    return n > 0 && n < 1e18 ? uint64_t(n) : 0;
}

}  // namespace

std::string quoted(const std::string &s) {
    std::string o = "\"";
    for (const char ch : s) {
        if (ch == '"' || ch == '\\') o += '\\', o += ch;
        else if (static_cast<unsigned char>(ch) < 0x20 || static_cast<unsigned char>(ch) >= 0x7f) o += '?';
        else o += ch;
    }
    return o + "\"";
}

Usage::Days &Usage::person(uid_t uid) {
    const auto it = people_.find(uid);
    if (it != people_.end()) return it->second;
    Days days;
    std::ifstream in(state_ + "/" + std::to_string(uid) + "/usage.json", std::ios::binary);
    if (in) {
        const json::Value v = json::parse(std::string((std::istreambuf_iterator<char>(in)), {}));
        const std::string oldest = dayKey(kDays - 1);
        if (v.kind == json::Value::Array)
            for (const json::Value &r : v.a) {
                if (!r.isObject()) continue;
                const std::string day = r.str("day"), who = r.str("who");
                if (day.size() != 10 || day < oldest || who.empty()) continue;
                Row &o = days[day][{who, r.str("host")}];
                o.up = count(r, "up"), o.down = count(r, "down"), o.times = count(r, "times"), o.refused = count(r, "refused");
                o.last = static_cast<long long>(count(r, "last")), o.why = r.str("why");
            }
    }
    return people_[uid] = std::move(days);
}

Usage::Row &Usage::row(uid_t uid, const std::string &who, const std::string &host) {
    Day &d = person(uid)[dayKey(0)];
    changed_.insert(uid);
    auto it = d.find({who, host});
    if (it == d.end()) it = d.size() < kPairs ? d.emplace(std::pair{who, host}, Row{}).first : d.try_emplace({"other", ""}).first;
    it->second.last = wall();
    return it->second;
}

void Usage::bytes(uid_t uid, const std::string &who, const std::string &host, uint64_t up, uint64_t down) {
    if (!up && !down) return;
    std::lock_guard<std::mutex> l(mu_);
    Row &r = row(uid, who, host);
    r.up += up, r.down += down;
}

void Usage::connected(uid_t uid, const std::string &who, const std::string &host) {
    std::lock_guard<std::mutex> l(mu_);
    ++row(uid, who, host).times;
}

void Usage::refused(uid_t uid, const std::string &who, const std::string &host, const std::string &why) {
    std::lock_guard<std::mutex> l(mu_);
    Row &r = row(uid, who, host);
    ++r.refused, r.why = why;
}

std::string Usage::json(uid_t uid, int days) {
    const std::string oldest = dayKey(std::clamp(days, 1, kDays) - 1);
    std::lock_guard<std::mutex> l(mu_);
    const Days &all = person(uid);
    std::string o = "[";
    for (auto d = all.lower_bound(oldest); d != all.end(); ++d)
        for (const auto &[k, r] : d->second)
            o += (o.size() > 1 ? ",\n" : "") + std::string("{\"day\":") + quoted(d->first) + ",\"who\":" + quoted(k.first) + ",\"host\":" + quoted(k.second) + ",\"up\":" +
                 std::to_string(r.up) + ",\"down\":" + std::to_string(r.down) + ",\"times\":" + std::to_string(r.times) + ",\"refused\":" + std::to_string(r.refused) +
                 ",\"last\":" + std::to_string(r.last) + ",\"why\":" + quoted(r.why) + "}";
    return o + "]";
}

void Usage::clear(uid_t uid) {
    std::lock_guard<std::mutex> l(mu_);
    people_[uid].clear();
    changed_.insert(uid);
}

bool Usage::dirty() {
    std::lock_guard<std::mutex> l(mu_);
    return !changed_.empty();
}

bool Usage::save() {
    std::set<uid_t> which;
    {
        std::lock_guard<std::mutex> l(mu_);
        which.swap(changed_);
        const std::string oldest = dayKey(kDays - 1);
        for (const uid_t uid : which) {
            Days &d = people_[uid];
            d.erase(d.begin(), d.lower_bound(oldest));
        }
    }
    bool all = true;
    for (const uid_t uid : which) {
        const std::string text = json(uid, kDays) + "\n", dir = state_ + "/" + std::to_string(uid), path = dir + "/usage.json", tmp = path + ".new";
        ::mkdir(dir.c_str(), 0700);
        const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        size_t at = 0;
        while (fd >= 0 && at < text.size()) {
            const ssize_t n = ::write(fd, text.data() + at, text.size() - at);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            at += size_t(n);
        }
        if (fd >= 0) ::close(fd);
        if (fd >= 0 && at == text.size() && ::rename(tmp.c_str(), path.c_str()) == 0) continue;
        logf("%s couldn't be written: %s", path.c_str(), std::strerror(errno));
        all = false;
        std::lock_guard<std::mutex> l(mu_);
        changed_.insert(uid);
    }
    return all;
}

}  // namespace netd
