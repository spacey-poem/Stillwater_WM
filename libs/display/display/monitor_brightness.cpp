// See monitor_brightness.hpp.

#include "display/monitor_brightness.hpp"

#include "display/ddc.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <sstream>
#include <sys/eventfd.h>
#include <unistd.h>

namespace stillwater::iface {

MonitorBrightness::MonitorBrightness(Env env) : env_(std::move(env)) {
    efd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    thread_ = std::thread([this] { run(); });
}

MonitorBrightness::~MonitorBrightness() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    if (efd_ >= 0) ::close(efd_);
}

BrightnessEntry *MonitorBrightness::find(const std::string &name) {
    for (auto &e : entries_)
        if (e.name == name) return &e;
    return nullptr;
}

const BrightnessEntry *MonitorBrightness::find(const std::string &name) const {
    for (auto &e : entries_)
        if (e.name == name) return &e;
    return nullptr;
}

void MonitorBrightness::merge(Job &q, const Job &j) {
    if (j.forget) {
        q = j;
        return;
    }
    q.forget = false;
    q.probe |= j.probe;
    q.read |= j.read;
    if (j.set >= 0) q.set = j.set;  // the latest wins
    q.attempt = std::max(q.attempt, j.attempt);
}

void MonitorBrightness::queue(const std::string &name, const Job &j) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        Job q = jobs_[name];
        // A retry waiting: its level comes along; asked now, it's no retry any more (counting anew).
        if (auto r = retries_.find(name); r != retries_.end()) {
            if (!j.forget && r->second.job.set >= 0 && q.set < 0) q.set = r->second.job.set;
            retries_.erase(r);
        }
        merge(q, j);
        if (!j.forget) q.attempt = j.attempt;
        jobs_[name] = q;
    }
    cv_.notify_all();
}

bool MonitorBrightness::usable(const BrightnessEntry &e) const {
    return e.state == BrightnessEntry::Ready || (e.state == BrightnessEntry::Probing && !e.internal && e.percent >= 0);
}

void MonitorBrightness::setOutputs(const std::vector<std::string> &names) {
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (std::find(names.begin(), names.end(), it->name) == names.end()) {
            if (!it->internal) {
                queue(it->name, Job{.forget = true});
                if (it->percent >= 0) remembered_[it->name] = it->percent;  // back after a wake or a replug
            }
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto &n : names) {
        if (find(n)) continue;
        BrightnessEntry e;
        e.name = n;
        e.internal = env_.isInternal && env_.isInternal(n);
        if (e.internal) {
            e.percent = env_.internalPercent ? env_.internalPercent() : -1;
            e.state = e.percent >= 0 ? BrightnessEntry::Ready : BrightnessEntry::Unsupported;
            if (e.percent < 0) e.note = "no backlight device";
        } else {
            e.state = BrightnessEntry::Probing;
            if (auto r = remembered_.find(n); r != remembered_.end()) e.percent = r->second;
            queue(n, Job{.probe = true});
        }
        entries_.push_back(std::move(e));
    }
    // The main thread's order: as the outputs were given (the main one first).
    std::stable_sort(entries_.begin(), entries_.end(), [&](const BrightnessEntry &a, const BrightnessEntry &b) {
        return std::find(names.begin(), names.end(), a.name) < std::find(names.begin(), names.end(), b.name);
    });
}

bool MonitorBrightness::set(const std::string &name, int percent) {
    BrightnessEntry *e = find(name);
    if (!e || !usable(*e)) return false;
    percent = std::clamp(percent, 1, 100);
    if (e->internal) {
        if (!env_.setInternal || !env_.setInternal(percent)) return false;
        e->percent = percent;
        return true;
    }
    e->percent = percent;
    queue(name, Job{.set = percent});
    return true;
}

int MonitorBrightness::percent(const std::string &name) const {
    const BrightnessEntry *e = find(name);
    if (!e || !usable(*e)) return -1;
    if (e->internal && env_.internalPercent) return env_.internalPercent();
    return e->percent;
}

void MonitorBrightness::refresh() {
    for (auto &e : entries_) {
        if (e.internal) {
            e.percent = env_.internalPercent ? env_.internalPercent() : -1;
            e.state = e.percent >= 0 ? BrightnessEntry::Ready : BrightnessEntry::Unsupported;
            e.note = e.percent >= 0 ? "" : "no backlight device";
        } else if (e.state == BrightnessEntry::Ready) {
            queue(e.name, Job{.read = true});
        } else {
            // Unsupported, or between retries: probed now, its retries counted anew.
            if (e.state == BrightnessEntry::Unsupported) e.state = BrightnessEntry::Probing;
            queue(e.name, Job{.probe = true});
        }
    }
}

bool MonitorBrightness::drain() {
    uint64_t v = 0;
    if (efd_ >= 0) (void)!::read(efd_, &v, sizeof v);
    std::vector<Result> got;
    {
        std::lock_guard<std::mutex> lk(mu_);
        got.swap(results_);
    }
    bool changed = false;
    for (auto &r : got) {
        BrightnessEntry *e = find(r.name);
        if (!e || e->internal) continue;
        switch (r.kind) {
        case Result::Probed:
            e->state = BrightnessEntry::Ready, e->percent = r.percent, e->note = r.note;
            break;
        case Result::Failed:  // retries spent
            e->state = BrightnessEntry::Unsupported, e->note = r.note;
            remembered_.erase(e->name);
            break;
        case Result::Retrying:  // probed again soon: a level it had stays usable; one never known is unsupported meanwhile
            e->state = e->percent >= 0 ? BrightnessEntry::Probing : BrightnessEntry::Unsupported, e->note = r.note;
            break;
        case Result::Read:
            if (e->state == BrightnessEntry::Ready) e->percent = r.percent;
            break;
        }
        changed = true;
    }
    return changed;
}

void MonitorBrightness::post(Result r) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        results_.push_back(std::move(r));
    }
    const uint64_t one = 1;
    if (efd_ >= 0) (void)!::write(efd_, &one, sizeof one);
}

// The worker: one job at a time, the monitors taken in turn (one dragged
// fast never starves another).
void MonitorBrightness::run() {
    struct Open {
        std::unique_ptr<ddc::Bus> bus;
        uint16_t max = 0;
    };
    std::map<std::string, Open> open;
    std::string last;
    auto toPercent = [](uint16_t cur, uint16_t max) { return max ? std::clamp(int(std::lround(cur * 100.0 / max)), 0, 100) : -1; };
    for (;;) {
        std::string name;
        Job job;
        {
            std::unique_lock<std::mutex> lk(mu_);
            for (;;) {
                if (stop_) return;
                // Retries that are due join the queue.
                const auto now = std::chrono::steady_clock::now();
                auto next = std::chrono::steady_clock::time_point::max();
                for (auto r = retries_.begin(); r != retries_.end();) {
                    if (r->second.at <= now) {
                        merge(jobs_[r->first], r->second.job);
                        r = retries_.erase(r);
                    } else {
                        next = std::min(next, r->second.at);
                        ++r;
                    }
                }
                if (!jobs_.empty()) break;
                if (next == std::chrono::steady_clock::time_point::max()) cv_.wait(lk);
                else cv_.wait_until(lk, next);
            }
            auto it = jobs_.upper_bound(last);
            if (it == jobs_.end()) it = jobs_.begin();
            name = last = it->first;
            job = it->second;
            jobs_.erase(it);
        }
        if (job.forget) {
            open.erase(name);
            std::lock_guard<std::mutex> lk(mu_);
            retries_.erase(name);
            continue;
        }
        // Not answering: probed again later (the level wanted kept), or given up.
        auto retry = [&](std::string why) {
            static constexpr int kDelays[] = {1, 2, 4, 8, 15, 30};
            open.erase(name);
            if (job.attempt >= int(std::size(kDelays))) {
                post({name, Result::Failed, -1, std::move(why)});
                return;
            }
            Job again{.probe = true, .set = job.set, .attempt = job.attempt + 1};
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (jobs_.count(name)) {  // asked again meanwhile: that goes first, this rides along
                    if (again.set >= 0 && jobs_[name].set < 0) jobs_[name].set = again.set;
                    jobs_[name].probe = true;
                } else {
                    retries_[name] = Retry{std::chrono::steady_clock::now() + std::chrono::seconds(kDelays[job.attempt]), again};
                }
            }
            post({name, Result::Retrying, -1, std::move(why) + " (trying again)"});
        };
        Open &o = open[name];
        if (job.probe || !o.bus) {
            o = Open{};
            std::string why;
            const std::string path = ddc::findBus(name, &why);
            auto bus = std::make_unique<ddc::Bus>();
            uint16_t cur = 0, max = 0;
            if (path.empty() || !bus->open(path, &why) || !bus->getVcp(ddc::kVcpBrightness, cur, max, &why) || max == 0) {
                if (why.empty()) why = "doesn't answer DDC/CI";
                retry(why);
                continue;
            }
            o.bus = std::move(bus);
            o.max = max;
            post({name, Result::Probed, job.set >= 0 ? std::clamp(job.set, 1, 100) : toPercent(cur, max), path});  // a level wanted is on its way
        }
        if (job.set >= 0) {
            const uint16_t value = uint16_t(std::max<long>(1, std::lround(job.set * double(o.max) / 100.0)));
            std::string why;
            if (!o.bus->setVcp(ddc::kVcpBrightness, value, &why)) {
                retry(why.empty() ? "the write failed" : why);
                continue;
            }
        }
        if (job.read) {
            uint16_t cur = 0, max = 0;
            std::string why;
            if (!o.bus->getVcp(ddc::kVcpBrightness, cur, max, &why) || max == 0) {
                // Keep what was shown; the bus may be stale (a wake): open it again next time.
                open.erase(name);
                continue;
            }
            o.max = max;
            bool superseded = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = jobs_.find(name);
                superseded = it != jobs_.end() && it->second.set >= 0;  // a newer level is on its way
            }
            if (!superseded) post({name, Result::Read, toPercent(cur, max), {}});
        }
    }
}

std::string MonitorBrightness::json() const {
    std::ostringstream o;
    o << R"({"type":"brightness","monitors":[)";
    bool first = true;
    for (const auto &e : entries_) {
        const int pct = e.internal && e.state == BrightnessEntry::Ready && env_.internalPercent ? env_.internalPercent() : e.percent;
        const char *state = e.state == BrightnessEntry::Ready ? "ready" : e.state == BrightnessEntry::Probing ? "probing" : "unsupported";
        o << (first ? "" : ",") << R"({"name":)" << json::quote(e.name) << R"(,"kind":")" << (e.internal ? "backlight" : "ddc") << R"(","state":")" << state
          << R"(","percent":)" << pct << R"(,"note":)" << json::quote(e.note) << "}";
        first = false;
    }
    o << "]}";
    return o.str();
}

std::string MonitorBrightness::describe() const {
    std::ostringstream o;
    for (const auto &e : entries_) {
        const char *state = e.state == BrightnessEntry::Ready ? "ready" : e.state == BrightnessEntry::Probing ? "probing" : "unsupported";
        o << e.name << ": " << (e.internal ? "backlight" : "ddc") << " " << state;
        const int pct = percent(e.name);
        if (pct >= 0) o << " " << pct << "%";
        if (!e.note.empty()) o << " (" << e.note << ")";
        o << "\n";
    }
    std::string s = o.str();
    if (s.empty()) s = "no outputs\n";
    return s;
}

}  // namespace stillwater::iface
