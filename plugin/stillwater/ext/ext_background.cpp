#include "ext/ext_background.hpp"

#include "ext/ext_host.hpp"

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::ext {

namespace {

constexpr uint64_t kSettleMs = 5000;  // after the session (or this version) came up
constexpr uint32_t kFirstDelayMs = 5000, kMaxDelayMs = 600000;
constexpr uint64_t kSteadyMs = 600000;  // ran this long: the next crash counts as the first
constexpr uint64_t kHeldMs = 60000;
constexpr int32_t kHandedOver = 75;  // stillwater-app: the package's app runs already and has it now
constexpr int32_t kAgain = 76;       // stillwater-app: what it was granted changed, start it with that

// The file whose time says when an interval package last ran: it outlives a reload, not the session.
std::string markOf(const std::string &id) {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return {};
    const std::string base = std::string(rt) + "/stillwater", dir = base + "/background";
    ::mkdir(base.c_str(), 0700);
    ::mkdir(dir.c_str(), 0700);
    return dir + "/" + id;
}

}  // namespace

Background::Background(Env &env) : env_(env), bornMs_(env.nowMs()) {}

bool Background::due(const Job &j, uint64_t now) const {
    if (j.process || j.done || now < j.dueMs) return false;
    if (j.want.always) return true;
    struct stat st{};
    const std::string mark = markOf(j.want.id);
    if (mark.empty() || ::stat(mark.c_str(), &st) != 0) return true;
    const int64_t age = int64_t(std::time(nullptr)) - int64_t(st.st_mtime);  // wall time: a suspend counts
    return age < 0 || uint64_t(age) * 1000 >= j.want.everyMs;
}

void Background::sync(const std::vector<Want> &wants) {
    const uint64_t now = env_.nowMs();
    changed_ = false;
    for (auto it = jobs_.begin(); it != jobs_.end();) {
        Job &j = it->second;
        const auto w = std::find_if(wants.begin(), wants.end(), [&](const Want &x) { return x.id == it->first; });
        if (w != wants.end() && j.want.id.empty()) j.want = *w;  // back after a reload
        const bool same = w != wants.end() && w->dir == j.want.dir && w->always == j.want.always;
        if (same) j.want.everyMs = w->everyMs;
        if (!same && j.process && !j.leaving) env_.appServiceSignal(j.process, SIGUSR1), j.leaving = true;
        if (!same)
            if (const std::string mark = markOf(it->first); !mark.empty()) ::unlink(mark.c_str());  // turned on again: at once
        if (!same && !j.process) it = jobs_.erase(it);  // wanted in another way: made again below
        else ++it;
    }
    for (const Want &w : wants)
        if (!jobs_.count(w.id)) jobs_[w.id].want = w;
    if (now - bornMs_ < kSettleMs) return;
    for (auto &[id, j] : jobs_) {
        if (!due(j, now)) continue;
        if (const std::string mark = markOf(id); !mark.empty())
            if (const int fd = ::open(mark.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600); fd >= 0) {
                ::futimens(fd, nullptr);
                ::close(fd);
            }
        j.process = env_.appServiceStart(id);
        j.startedMs = now;
        ++j.runs;
        if (!j.process) j.dueMs = now + kMaxDelayMs;
        changed_ = true;  // the next one that is due
        return;
    }
}

bool Background::waiting() const {
    const uint64_t now = env_.nowMs();
    if (changed_ || (!jobs_.empty() && now - bornMs_ < kSettleMs + 1500)) return true;
    return std::any_of(jobs_.begin(), jobs_.end(), [&](const auto &p) {
        const Job &j = p.second;
        return !j.process && !j.done && j.dueMs <= now + 10000 && (j.want.always || j.dueMs > now);
    });
}

void Background::opened(ms_handle process, const std::string &id) {
    Job &j = jobs_[id];
    j.process = process;
    j.startedMs = env_.nowMs();
}

bool Background::exited(ms_handle process, int32_t status) {
    const auto it = std::find_if(jobs_.begin(), jobs_.end(), [&](const auto &p) { return p.second.process == process; });
    if (it == jobs_.end()) return false;
    Job &j = it->second;
    const uint64_t now = env_.nowMs();
    changed_ = true;
    j.process = 0;
    j.lastStatus = status;
    if (j.leaving) return jobs_.erase(it), true;
    if (status == kHandedOver) {
        if (j.want.always) j.dueMs = now + kHeldMs;  // looked at again: that one may have ended
    } else if (status == kAgain) {
        if (!j.want.always) ::unlink(markOf(it->first).c_str());
    } else if (status == 0) {
        j.done = j.want.always;
        j.delayMs = 0;
    } else {
        if (now - j.startedMs >= kSteadyMs) j.delayMs = 0;
        j.delayMs = j.delayMs ? std::min(j.delayMs * 2, kMaxDelayMs) : kFirstDelayMs;
        j.dueMs = now + j.delayMs;
        env_.log(2, "plugin " + it->first + ": its background run ended (" + std::to_string(status) + ")");
    }
    return true;
}

std::string Background::describe(const std::string &id) const {
    const auto it = jobs_.find(id);
    if (it == jobs_.end()) return "off";
    const Job &j = it->second;
    std::string s = j.want.always ? "always" : "every " + std::to_string(j.want.everyMs / 60000) + " min";
    s += j.process ? ", running" : j.done ? ", ended by itself" : j.want.always ? ", waiting to start" : ", waiting";
    return s + ", runs=" + std::to_string(j.runs) + " last=" + std::to_string(j.lastStatus);
}

}  // namespace stillwater::ext
