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

void MonitorBrightness::queue(const std::string &name, const Job &j) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        Job &q = jobs_[name];
        if (j.forget) {
            q = j;
        } else {
            q.forget = false;
            q.probe |= j.probe;
            q.read |= j.read;
            if (j.set >= 0) q.set = j.set;  // the latest wins
        }
    }
    cv_.notify_all();
}

void MonitorBrightness::setOutputs(const std::vector<std::string> &names) {
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (std::find(names.begin(), names.end(), it->name) == names.end()) {
            if (!it->internal) queue(it->name, Job{.forget = true});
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
    if (!e || e->state != BrightnessEntry::Ready) return false;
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
    if (!e || e->state != BrightnessEntry::Ready) return -1;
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
        } else if (e.state == BrightnessEntry::Unsupported) {
            e.state = BrightnessEntry::Probing;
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
        case Result::Failed:
        case Result::SetFailed:
            e->state = BrightnessEntry::Unsupported, e->note = r.note;
            break;
        case Result::Read:
            e->percent = r.percent;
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
            cv_.wait(lk, [&] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            auto it = jobs_.upper_bound(last);
            if (it == jobs_.end()) it = jobs_.begin();
            name = last = it->first;
            job = it->second;
            jobs_.erase(it);
        }
        if (job.forget) {
            open.erase(name);
            continue;
        }
        Open &o = open[name];
        if (job.probe || !o.bus) {
            o = Open{};
            std::string why;
            const std::string path = ddc::findBus(name, &why);
            auto bus = std::make_unique<ddc::Bus>();
            uint16_t cur = 0, max = 0;
            if (path.empty() || !bus->open(path, &why) || !bus->getVcp(ddc::kVcpBrightness, cur, max, &why) || max == 0) {
                if (why.empty()) why = "doesn't answer DDC/CI";
                open.erase(name);
                post({name, Result::Failed, -1, why});
                continue;
            }
            o.bus = std::move(bus);
            o.max = max;
            post({name, Result::Probed, toPercent(cur, max), path});
        }
        if (job.set >= 0) {
            const uint16_t value = uint16_t(std::max<long>(1, std::lround(job.set * double(o.max) / 100.0)));
            std::string why;
            if (!o.bus->setVcp(ddc::kVcpBrightness, value, &why)) {
                open.erase(name);
                post({name, Result::SetFailed, -1, why.empty() ? "the write failed" : why});
                continue;
            }
        }
        if (job.read) {
            uint16_t cur = 0, max = 0;
            std::string why;
            if (!o.bus->getVcp(ddc::kVcpBrightness, cur, max, &why) || max == 0) continue;  // keep what was shown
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
