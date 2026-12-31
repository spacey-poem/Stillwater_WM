#include "engine.hpp"

#include "ext/swr_dl.hpp"
#include "plugins/image.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pl = stillwater::plugins;

namespace spatial {
namespace {

constexpr uint32_t kStartMs = 15'000, kOtherMs = 100;
constexpr uint32_t kHungMs = 30;        // a call this long will not come back: heard once as a gap, and it is left
constexpr float kMostOfTime = 0.6f;     // of what it has: slower than that now and then is let pass
constexpr int kTries = 3;
constexpr int64_t kForgiven = 60'000;   // ms

int64_t nowMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1'000'000;
}
double threadSeconds() {
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return double(t.tv_sec) + double(t.tv_nsec) / 1e9;
}
swr_str str(const std::string &s) { return {s.data(), s.size()}; }
std::string taken(swr_buf &b) {
    std::string s(reinterpret_cast<const char *>(b.ptr), b.ptr ? b.len : 0);
    swr_buf_free(&b);
    for (char &c : s)
        if (static_cast<unsigned char>(c) < 0x20) c = ' ';
    return s.substr(0, 200);
}
swr_value valueOf(const pl::Value &v) {
    static const uint32_t kinds[] = {SWR_VALUE_BOOLEAN, SWR_VALUE_INTEGER, SWR_VALUE_NUMBER, SWR_VALUE_TEXT, SWR_VALUE_CHOICE};
    return {kinds[v.kind], v.b, v.i, v.n, str(v.s)};
}
std::string stampOf(const pl::Package &p) {
    struct stat st{};
    const std::string wasm = p.dir + "/" + p.manifest.spatialPart;
    ::stat(wasm.c_str(), &st);
    return p.dir + "@" + std::to_string(st.st_ino) + "." + std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec) + "." + std::to_string(st.st_size);
}
}  // namespace

void Live::put(Values v) {
    if (const Values *had = now.load(); had && had->of == v.of) return;
    const int64_t t = nowMs();
    all.push_back({t, std::make_unique<const Values>(std::move(v))});
    now.store(all.back().second.get(), std::memory_order_release);
    while (all.size() > 2 && all[1].first < t - 30'000) all.pop_front();
}

// ---------- one ----------

struct Calls {
    static Engine &of(void *ctx) { return *static_cast<Engine *>(ctx); }
    static void log(void *ctx, uint32_t, swr_str text) {
        Engine &e = of(ctx);
        if (e.logged_++ < 50) std::fprintf(stderr, "spatial: %s: %.*s\n", e.id.c_str(), int(std::min<size_t>(text.len, 500)), text.ptr);
    }
    static int32_t get(void *ctx, swr_str key, swr_out *out) {
        const Engine &e = of(ctx);
        if (!e.has_) return 0;
        const auto it = e.has_->of.find(std::string(key.ptr, key.len));
        if (it == e.has_->of.end()) return 0;
        const swr_value v = valueOf(it->second);
        swr_out_value(out, &v);
        return 1;
    }
    static int32_t ears(void *ctx, float azimuth, float elevation, swr_out *out) {
        Engine &e = of(ctx);
        if (!e.ears_ || !std::isfinite(azimuth) || !std::isfinite(elevation)) return 0;
        auto it = e.ears_->find(e.rate);
        if (it == e.ears_->end()) {
            const char *own = std::getenv("STILLWATER_EARS");  // other ears: a .sofa file
            auto one = Ears::open(own && *own ? own : kUsualEars, e.earsWhy_, e.rate);
            if (!one) return 0;  // (asked again the next time: it may have been installed)
            it = e.ears_->emplace(e.rate, std::move(one)).first;
        }
        Pair p;
        it->second->at(std::remainder(azimuth, 360.f), std::clamp(elevation, -90.f, 90.f), p);
        std::vector<float> both = p.l;
        both.insert(both.end(), p.r.begin(), p.r.end());
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(both.data()), both.size() * sizeof(float)});
        return 1;
    }
};

std::unique_ptr<Engine> Engine::start(const From &from, int rate, bool phones, std::string &why) {
    if (!stillwater::ext::runtimeLoaded()) return why = "the plugin runtime isn't installed: " + stillwater::ext::runtimeError(), nullptr;
    static const bool once = [] {
        constexpr std::string_view dir = "/var/cache/stillwater-wasm";  // what the compile service has made (system/wasm-compiler)
        swr_set_compiled_dir({dir.data(), dir.size()});
        return true;
    }();
    (void)once;
    static std::map<int, std::shared_ptr<Ears>> ears;  // by rate; only this thread's
    const pl::Manifest &m = from.package.manifest;
    std::unique_ptr<Engine> e(new Engine);
    e->id = m.id, e->stamp = from.stamp, e->rate = rate, e->phones = phones, e->live_ = from.settings;
    e->has_ = e->live_ ? e->live_->now.load(std::memory_order_acquire) : nullptr;
    swr_host host{};
    host.struct_size = sizeof host;
    host.log = Calls::log, host.settings_get = Calls::get, host.ears = Calls::ears;
    const std::string wasm = from.package.dir + "/" + m.spatialPart, data = pl::dataDir(m.id);  // (named only: it has no storage)
    swr_plugin_config cfg{};
    cfg.struct_size = sizeof cfg;
    cfg.id = str(m.id), cfg.world = SWR_WORLD_SPATIAL, cfg.wasm_path = str(wasm), cfg.data_dir = str(data), cfg.assets_dir = str(from.package.dir);
    cfg.memory_mib = m.memoryMiB ? std::min(m.memoryMiB, 256u) : 64;
    cfg.deadline_ms = kOtherMs, cfg.slow_ms = kOtherMs;
    swr_buf err{};
    e->plugin_ = swr_plugin_load(&cfg, &host, e.get(), &err);
    if (!e->plugin_ || swr_plugin_init(e->plugin_, nullptr, &err) != SWR_OK) return why = taken(err), nullptr;
    swr_buf_free(&err), err = {};
    e->ears_ = &ears;
    const swr_status did = swr_spatial_start(e->plugin_, uint32_t(rate), phones ? 1 : 0, kMostAtOnce, kStartMs, &e->late, &err);
    e->ears_ = nullptr;
    why = taken(err);
    if (did != SWR_OK) return why += e->earsWhy_.empty() || why.find(e->earsWhy_) != why.npos ? "" : " (" + e->earsWhy_ + ")", nullptr;
    if (e->late > uint32_t(rate) / 5) return why = "it is later than a fifth of a second", nullptr;
    // Its first calls touch what it has made for the first time: not while it is heard.
    std::vector<float> none(kMostAtOnce), l(kMostAtOnce), r(kMostAtOnce);
    for (int i = 0; i < 40; ++i) {
        const float x = float(i % 5) / 4 - 0.5f;
        if (!e->process({x - .5f, x + .5f, x, x - 1, 0, 0.6f, i == 20}, none.data(), none.data(), l.data(), r.data(), kMostAtOnce)) return why = e->why(), nullptr;
    }
    e->slow_ = 0;
    if (!e->reset()) return why = e->why(), nullptr;
    why.clear();
    return e;
}

Engine::~Engine() {
    if (plugin_) swr_plugin_free(plugin_);
}

std::string Engine::why() const {
    std::string s = why_ ? why_ : "";
    if (plugin_ && !swr_plugin_alive(plugin_)) {
        swr_buf b{};
        swr_plugin_last_error(plugin_, &b);
        const std::string t = taken(b);  // where in its code: the log has it
        s = t.find("trap: interrupt") != t.npos ? "it hung" : "it stopped on a fault of its own";
    }
    return s;
}

bool Engine::reset() {
    if (why_) return false;
    if (swr_spatial_reset(plugin_) != SWR_OK) why_ = "it stopped";
    return !why_;
}

bool Engine::process(const swr_spatial_place &at, const float *l, const float *r, float *ol, float *orr, uint32_t n) {
    if (why_) return false;
    if (!n) return true;
    const double from = threadSeconds();
    if (const Values *now = live_ ? live_->now.load(std::memory_order_acquire) : nullptr; now != has_) {
        const Values *had = has_;
        has_ = now;
        for (const auto &[key, v] : now->of) {
            const auto it = had ? had->of.find(key) : now->of.end();
            if (had && it != had->of.end() && it->second == v) continue;
            const swr_value to = valueOf(v);
            if (swr_plugin_setting_changed(plugin_, str(key), &to) != SWR_OK) return why_ = "it stopped", false;
        }
    }
    const swr_status did = swr_spatial_process(plugin_, &at, l, r, ol, orr, n, kHungMs);
    if (did != SWR_OK) return why_ = did == SWR_ERR ? "it gave back another number of samples" : "it stopped", false;
    float in = 0, sum = 0;
    for (uint32_t i = 0; i < n; ++i) in = std::max({in, std::fabs(l[i]), std::fabs(r[i])}), sum += ol[i] * 0 + orr[i] * 0;
    if (!(sum == 0)) return why_ = "it gave back what is no sound", false;  // a NaN or an infinity
    held_ = std::max({1.f, in, held_ - float(n) / float(rate)});
    for (uint32_t i = 0; i < n; ++i) ol[i] = std::clamp(ol[i], -held_, held_), orr[i] = std::clamp(orr[i], -held_, held_);
    const float took = float(threadSeconds() - from) / (float(n) / float(rate));
    slow_ = std::max(0.f, slow_ + (took > kMostOfTime ? 1.f : -0.2f));
    if (slow_ > 40) return why_ = "it is too slow for this machine", false;
    return true;
}

// ---------- which, and making them ----------

Engines::Engines(std::function<void()> wake) : wake_(std::move(wake)) {
    bell_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    watch_ = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    thread_ = std::thread([this] { run(); });
}
Engines::~Engines() {
    {
        std::lock_guard g(lock_);
        ending_ = true;
    }
    eventfd_write(bell_, 1);
    thread_.join();
    close(bell_), close(watch_);
}
void Engines::put(Job j) {
    {
        std::lock_guard g(lock_);
        jobs_.push_back(std::move(j));
    }
    eventfd_write(bell_, 1);
}
void Engines::choose(std::string id) { put({Job::Choose, 0, 0, false, std::move(id), {}}); }
void Engines::ask(uint32_t node, int rate, bool phones) { put({Job::Ask, node, rate, phones, {}, {}}); }
void Engines::failed(const Engine &e) { put({Job::Failed, 0, e.rate, e.phones, e.why(), e.stamp}); }
std::vector<Engines::Answer> Engines::take() {
    std::lock_guard g(lock_);
    return std::move(answers_);
}

void Engines::look(bool again) {
    std::vector<std::string> had;
    for (const auto &f : there_) had.push_back(f.stamp);
    const auto all = pl::discover();
    pl::EnabledList on;
    on.load();
    on.adoptDefaults(all);  // (not saved: that is the interface's)
    there_.clear(), missing_ = "it isn't installed";
    for (const std::string &id : {chosen_, std::string(kUsualEngine)}) {
        if (!there_.empty() && there_[0].package.manifest.id == id) break;
        for (const pl::Package &p : all) {
            if (p.manifest.id != id) continue;
            std::string no = !p.error.empty() ? p.error : !pl::hasSpatial(p.manifest) ? "it is no sound engine" : pl::classConflict(p.manifest);
            if (no.empty() && !on.enabled(id)) no = "it is turned off";
            if (id == chosen_) missing_ = no;
            if (no.empty()) {
                auto &live = live_[id];
                if (!live) live = std::make_shared<Live>();
                there_.push_back({p, stampOf(p), live});
            }
            break;
        }
    }
    settings();
    std::vector<std::string> now;
    for (const auto &f : there_) now.push_back(f.stamp);
    if (now == had && !again) return;
    faults_.clear();
    Answer a;
    a.renew = true;
    std::lock_guard g(lock_);
    answers_.push_back(std::move(a));
}

void Engines::settings() {
    for (const auto &f : there_) {
        const pl::Manifest &m = f.package.manifest;
        pl::SettingsStore store(m, pl::settingsPath(m.id));
        store.load();
        Values v;
        for (const auto &d : m.settings)
            if (auto now = store.get(d.key)) v.of[d.key] = *now;
        f.settings->put(std::move(v));
    }
}

Engines::Answer Engines::make(const Job &j) {
    Answer a;
    a.node = j.node, a.rate = j.rate, a.phones = j.phones, a.note = missing_;
    for (const auto &from : there_) {
        const bool chosen = from.package.manifest.id == chosen_;
        Fault &f = faults_[from.stamp + (j.phones ? "/2" : "/1")];
        if (!f.given) {
            if ((a.engine = Engine::start(from, j.rate, j.phones, a.why))) {
                a.use = from.package.manifest.id;
                if (chosen) a.note.clear();
                return a;
            }
            f.given = true, f.why = a.why;
            std::fprintf(stderr, "spatial: %s can't be used: %s\n", from.package.manifest.id.c_str(), a.why.c_str());
        }
        a.why = f.why;
        if (chosen) a.note = f.why;
        if (j.phones && a.why.find("ears") != a.why.npos) f.given = false;  // (they may be installed meanwhile)
    }
    if (a.why.empty()) a.why = "no sound engine is on";
    return a;
}

void Engines::run() {
    prctl(PR_SET_NAME, "engines");
    const std::string config = std::filesystem::path(pl::enabledPath()).parent_path(), each = std::filesystem::path(pl::settingsPath("x")).parent_path();
    int wdAll = -1, wdEach = -1;
    std::map<int, std::string> packages;  // where they are, and those that are used
    auto watch = [&] {  // (the folders may not be there yet)
        constexpr uint32_t kWhat = IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE | IN_CREATE | IN_DELETE_SELF | IN_MOVE_SELF;
        if (wdAll < 0) wdAll = inotify_add_watch(watch_, config.c_str(), kWhat);
        if (wdEach < 0) wdEach = inotify_add_watch(watch_, each.c_str(), kWhat);
        std::vector<std::string> dirs = pl::packageRoots();
        for (const auto &f : pl::image::folders()) dirs.push_back(f);
        for (const auto &f : there_) dirs.push_back(f.package.dir);
        for (const auto &d : dirs)
            if (std::none_of(packages.begin(), packages.end(), [&](const auto &p) { return p.second == d; }))
                if (const int wd = inotify_add_watch(watch_, d.c_str(), kWhat); wd >= 0) packages[wd] = d;
    };
    look(true);
    watch();
    wake_();
    for (;;) {
        std::deque<Job> jobs;
        {
            std::lock_guard g(lock_);
            if (ending_) return;
            jobs.swap(jobs_);
        }
        for (size_t i = 0; i < jobs.size(); ++i) {
            const Job &j = jobs[i];
            if (j.what == Job::Choose) {
                const bool other = !j.text.empty() && j.text != chosen_;
                if (other) chosen_ = j.text;
                look(other);
            } else if (j.what == Job::Failed) {
                Fault &f = faults_[j.stamp + (j.phones ? "/2" : "/1")];
                const int64_t t = nowMs();
                f.times = t - f.last > kForgiven ? 1 : f.times + 1, f.last = t, f.why = j.text;
                f.given |= f.times >= kTries;
                std::fprintf(stderr, "spatial: an engine failed (%d of %d): %s\n", f.times, kTries, j.text.c_str());
            } else {
                Answer a = make(j);
                std::lock_guard g(lock_);
                if (ending_) return;
                answers_.push_back(std::move(a));
            }
            wake_();
        }
        if (!jobs.empty()) continue;
        pollfd on[2] = {{bell_, POLLIN, 0}, {watch_, POLLIN, 0}};
        if (poll(on, 2, -1) < 0 && errno != EINTR) return;
        eventfd_t rung;
        eventfd_read(bell_, &rung);
        if (!(on[1].revents & POLLIN)) continue;
        bool list = false, some = false;
        alignas(inotify_event) char part[8192];
        for (ssize_t n; (n = read(watch_, part, sizeof part)) > 0;)
            for (char *p = part; p < part + n;) {
                const auto *e = reinterpret_cast<const inotify_event *>(p);
                p += sizeof *e + e->len;
                if (packages.count(e->wd)) list = true;
                if (e->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                    if (e->wd == wdAll) wdAll = -1;
                    if (e->wd == wdEach) wdEach = -1;
                    packages.erase(e->wd);
                }
                const std::string name = e->len ? e->name : "";
                list |= e->wd == wdAll && name == "plugins.json" && !(e->mask & IN_CREATE);
                some |= e->wd == wdEach || name == "plugins";
            }
        if (list) usleep(300'000);  // (an install is many files)
        if (list) look(false), wake_();
        else if (some) settings();
        watch();
    }
}

}  // namespace spatial
