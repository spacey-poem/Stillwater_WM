// See adaptive_brightness.hpp.

#include "display/adaptive_brightness.hpp"
#include "util/machine_config.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::iface {

namespace {
bool parseDouble(const std::string &s, double &out) {
    char *end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str()) return false;
    out = v;
    return true;
}

int readIntFile(const std::string &path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[32];
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    char *end = nullptr;
    const long v = std::strtol(buf, &end, 10);
    return end == buf ? -1 : static_cast<int>(v);
}

}  // namespace

bool AdaptivePrefs::set(const std::string &key, const std::string &value) {
    if (key == "points") {
        points = BacklightModel::format(BacklightModel::parse(value));
        return true;
    }
    double v = 0.0;
    if (!parseDouble(value, v)) return false;
    if (key == "enabled") enabled = v != 0.0;
    else if (key == "shroud_alpha") shroudAlpha = std::clamp(v, 0.0, 0.6);
    else if (key == "fade_ms") fadeMs = static_cast<int>(std::clamp(v, 0.0, 2000.0));
    else if (key == "delay_ms") delayMs = static_cast<int>(std::clamp(v, 0.0, 300.0));
    else if (key == "curve") curve = std::clamp(v, 0.5, 2.5);
    else if (key == "model") model = v != 0.0;
    else if (key == "video_boost") videoBoost = v != 0.0;
    else return false;
    return true;
}

std::string AdaptivePrefs::serialize() const {
    std::ostringstream o;
    o << "enabled=" << (enabled ? 1 : 0) << " shroud_alpha=" << shroudAlpha << " fade_ms=" << fadeMs << " delay_ms=" << delayMs
      << " curve=" << curve << " model=" << (model ? 1 : 0) << " video_boost=" << (videoBoost ? 1 : 0) << " points=" << points;
    return o.str();
}

AdaptiveBrightness::AdaptiveBrightness(Env env) : env_(std::move(env)) {
    load();
    model_.setPoints(BacklightModel::parse(prefs_.points));
    if (!openDevice() || (adoptHardware(), !active())) {
        clearShrouds();
        return;
    }
    pollTimer_ = env_.host->timerStart(kPollMs, true);
    openWatch();
    scheduleTick();
}

// A reload: the core keeps the shroud as it is, matching the backlight
// (dropping it would flash everything bright for a frame); the next
// version sends its own on its first tick.
AdaptiveBrightness::~AdaptiveBrightness() {
    if (watchFd_ >= 0) ::close(watchFd_);
}

// ---- the device ---------------------------------------------------------
bool AdaptiveBrightness::openDevice() {
    // The device screen-backlight drives: the first backlight-class entry by
    // name. MYSHELL_BACKLIGHT_DIR points elsewhere for tests.
    if (const char *dir = std::getenv("MYSHELL_BACKLIGHT_DIR"); dir && *dir) {
        sysfsDir_ = dir;
    } else if (DIR *d = ::opendir("/sys/class/backlight")) {
        std::vector<std::string> names;
        while (struct dirent *e = ::readdir(d))
            if (e->d_name[0] != '.') names.emplace_back(e->d_name);
        ::closedir(d);
        std::sort(names.begin(), names.end());
        if (!names.empty()) sysfsDir_ = "/sys/class/backlight/" + names.front();
    }
    if (sysfsDir_.empty()) return false;
    maxRaw_ = std::max(0, readIntFile(sysfsDir_ + "/max_brightness"));
    if (maxRaw_ <= 0) return false;
    if (::access((sysfsDir_ + "/brightness").c_str(), W_OK) != 0) env_.host->error("adaptive brightness: " + sysfsDir_ + "/brightness not writable");
    // screen-backlight's STATE_FILE: $HOME/.config, not $XDG_CONFIG_HOME, to match it.
    if (const char *o = std::getenv("MYSHELL_BACKLIGHT_STATE_OVERRIDE"); o && *o) stateFile_ = o;
    else if (const char *home = std::getenv("HOME"); home && *home) stateFile_ = std::string(home) + "/.config/myshell/screen_brightness_last";
    if (!stateFile_.empty()) boostedFile_ = stateFile_.substr(0, stateFile_.rfind('/')) + "/screen_brightness_boosted";
    return true;
}

int AdaptiveBrightness::readRaw() const { return readIntFile(sysfsDir_ + "/brightness"); }
int AdaptiveBrightness::readStateLevel() const { return stateFile_.empty() ? -1 : readIntFile(stateFile_); }
int AdaptiveBrightness::readBoostedLevel() const { return boostedFile_.empty() ? -1 : readIntFile(boostedFile_); }

bool AdaptiveBrightness::writeRaw(int raw) {
    const std::string path = sysfsDir_ + "/brightness";
    // O_TRUNC is a no-op on sysfs; it keeps plain-file test doubles honest.
    const int fd = ::open(path.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0) return false;
    const std::string s = std::to_string(raw);
    const bool ok = ::write(fd, s.data(), s.size()) == static_cast<ssize_t>(s.size());
    ::close(fd);
    if (ok) lastWritten_ = raw;
    return ok;
}

// Replaced whole (rename), so a reader never sees half a number.
static bool writeIntFile(const std::string &pathIn, int v) {
    if (pathIn.empty()) return false;
    const std::string path = stillwater::writeTarget(pathIn);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << v << "\n";
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

bool AdaptiveBrightness::writeBoostedLevel(int raw) {
    if (!writeIntFile(boostedFile_, raw)) return false;
    boostedSet_ = raw;
    return true;
}

// screen-backlight's own state file (what `set` remembers), raw.
bool AdaptiveBrightness::writeStateLevel(int raw) {
    if (!writeIntFile(stateFile_, raw)) return false;
    lastStateLevel_ = raw;
    return true;
}

// Unless someone else moved it since: then that's theirs, and this pauses.
void AdaptiveBrightness::writeLevel(int raw) {
    if (paused_ || raw == lastWritten_) return;
    if (readRaw() != lastWritten_) {
        setPaused(true);
        return;
    }
    writeRaw(raw);
}

void AdaptiveBrightness::adoptHardware() {
    const int cur = readRaw();
    const int level = readStateLevel();
    lastStateLevel_ = level;
    base_ = level > 0 ? std::min(level, maxRaw_) : std::max(1, cur);
    lastWritten_ = cur;
    boostedSet_ = readBoostedLevel();
    // Left boosted (a reload, a crash): ease down from there rather than jump.
    setLevelNow(cur > 0 ? std::clamp(static_cast<double>(cur) / base_, 1.0, boostLevel()) : 1.0);
}

// ---- levels -------------------------------------------------------------
double AdaptiveBrightness::currentAlpha() const {
    if (following() && model_.canFitShroud() && maxRaw_ > 0)
        return model_.shroudAlpha(static_cast<double>(base_) / maxRaw_, static_cast<double>(boostedRaw()) / maxRaw_);
    return prefs_.shroudAlpha;
}

int AdaptiveBrightness::boostedRaw() const {
    if (following() && maxRaw_ > 0)
        return std::clamp(static_cast<int>(std::lround(model_.boosted(static_cast<double>(base_) / maxRaw_) * maxRaw_)), 1, maxRaw_);
    if (boostedSet_ > 0) return std::min(boostedSet_, maxRaw_);
    return std::min(maxRaw_, static_cast<int>(std::lround(base_ * kDefaultBoost)));
}

double AdaptiveBrightness::boostLevel() const {
    if (base_ <= 0) return 1.0;
    return std::max(1.0, static_cast<double>(boostedRaw()) / base_);
}

bool AdaptiveBrightness::shownOnPanel(const Window &w) const {
    const World &world = *env_.world;
    // A PiP is on the screen, not a workspace.
    if (!w.mapped() || w.minimized() || (w.workspace != world.workspaces.active && !env_.isVideo(w))) return false;
    const ms_rect &p = world.output.rect, &r = w.rect;
    return r.x < p.w && r.y < p.h && r.x + r.w > 0 && r.y + r.h > 0;
}

// Some of the UI shows: a shell surface above the windows, or the desktop
// (no window covering the panel).
bool AdaptiveBrightness::uiExposed() const {
    const World &world = *env_.world;
    const ms_rect &p = world.output.rect;
    auto onPanel = [&](const ms_rect &r) { return r.w > 0 && r.h > 0 && r.x < p.w && r.y < p.h && r.x + r.w > 0 && r.y + r.h > 0; };
    for (auto &[h, l] : world.layers)
        if (l.layer >= 2 && l.nameSpace.rfind("myshell-desktop-backdrop", 0) != 0 && onPanel(l.rect)) return true;
    for (auto &[id, w] : world.windows) {
        if (!shownOnPanel(w)) continue;
        const ms_rect &r = w.rect;
        if (r.x <= 0 && r.y <= 0 && r.x + r.w >= p.w && r.y + r.h >= p.h) return false;
    }
    return true;
}

bool AdaptiveBrightness::wantBoost() const {
    if (!active() || paused_) return false;
    // A core without the shroud: never boosted (nothing could hold back).
    if (!env_.host->canShroud()) return false;
    if (testUntilMs_) return testBoost_;
    if (env_.overviewOpen()) return false;
    bool anyDark = false;
    for (auto &[id, w] : env_.world->windows) {
        if (!shownOnPanel(w)) continue;
        auto it = wins_.find(id);
        const bool dark = forcedDark(w) || (it != wins_.end() && it->second.dark);
        if (w.fullscreen()) return dark;  // the panel is its alone
        anyDark = anyDark || dark;
    }
    return anyDark || (darkUi_ && uiExposed());
}

double AdaptiveBrightness::shroudLevel() const {
    // What the panel shows now: the level written delay_ms ago.
    if (prefs_.delayMs <= 0 || levelHistory_.empty()) return level_;
    const uint64_t now = env_.host->timeMs();
    const uint64_t at = now > static_cast<uint64_t>(prefs_.delayMs) ? now - prefs_.delayMs : 0;
    if (at <= levelHistory_.front().first) return levelHistory_.front().second;
    for (size_t i = 1; i < levelHistory_.size(); ++i) {
        const auto &[t1, l1] = levelHistory_[i];
        if (t1 < at) continue;
        const auto &[t0, l0] = levelHistory_[i - 1];
        const double u = t1 > t0 ? static_cast<double>(at - t0) / (t1 - t0) : 1.0;
        return l0 + (l1 - l0) * u;
    }
    return level_;
}

// Transmission of a full shroud now: none at base, the user's at the
// boosted level, in proportion (log domain) between.
double AdaptiveBrightness::shroudT() const {
    const double b = boostLevel(), level = shroudLevel();
    if (b <= 1.0001 || level <= 1.0) return 1.0;
    const double f = std::clamp(std::log(level) / std::log(b), 0.0, 1.0);
    return std::pow(std::pow(1.0 - std::clamp(currentAlpha(), 0.0, 0.95), 2.2), f);
}

// ---- measuring ----------------------------------------------------------
void AdaptiveBrightness::onGrid(const float *grid, uint32_t gw, uint32_t gh, uint32_t, uint32_t) {
    if (!gw || !gh) return;
    // The picture level (EVENT:LUMINANCE): mean, centre-weighted, 90th percentile.
    std::vector<float> all(grid, grid + gw * gh);
    double sum = 0, wsum = 0, csum = 0;
    for (uint32_t y = 0; y < gh; ++y)
        for (uint32_t x = 0; x < gw; ++x) {
            const double v = grid[y * gw + x];
            const double nx = (x + 0.5) / gw * 2.0 - 1.0, ny = (y + 0.5) / gh * 2.0 - 1.0;
            const double wgt = std::max(0.25, std::exp(-(nx * nx + ny * ny) / 0.5));
            sum += v;
            csum += v * wgt;
            wsum += wgt;
        }
    mean_ = sum / all.size();
    centre_ = csum / wsum;
    std::nth_element(all.begin(), all.begin() + all.size() * 9 / 10, all.end());
    p90_ = all[all.size() * 9 / 10];
    if (!active()) return;

    // Each window by the cells under the part of it that shows, top first
    // (floating over tiled, the focused one first).
    const World &world = *env_.world;
    const double W = std::max(1, world.output.rect.w), H = std::max(1, world.output.rect.h);
    std::vector<char> claimed(gw * gh, 0);
    std::vector<const Window *> stack;
    for (auto &[id, w] : world.windows)
        if (shownOnPanel(w)) stack.push_back(&w);
    std::stable_sort(stack.begin(), stack.end(), [this](const Window *a, const Window *b) {
        if (env_.isVideo(*a) != env_.isVideo(*b)) return env_.isVideo(*a);  // PiP over everything
        if (a->floating() != b->floating()) return a->floating();
        return a->focused() && !b->focused();
    });
    const double t = shroudT();
    for (const Window *w : stack) {
        const ms_rect &r = w->rect;
        const bool whole = r.x >= 0 && r.y >= 0 && r.x + r.w <= W && r.y + r.h <= H;
        const int x0 = std::clamp(static_cast<int>(std::floor(r.x * gw / W)), 0, int(gw) - 1);
        const int y0 = std::clamp(static_cast<int>(std::floor(r.y * gh / H)), 0, int(gh) - 1);
        const int x1 = std::clamp(static_cast<int>(std::ceil((r.x + r.w) * gw / W)) - 1, 0, int(gw) - 1);
        const int y1 = std::clamp(static_cast<int>(std::ceil((r.y + r.h) * gh / H)) - 1, 0, int(gh) - 1);
        double s = 0;
        int n = 0, total = 0;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const size_t i = static_cast<size_t>(y) * gw + x;
                ++total;
                if (claimed[i]) continue;
                claimed[i] = 1;
                s += grid[i];
                ++n;
            }
        // Partly off the panel, or mostly covered: keep the last reading.
        // A video is dark whatever it shows: its cells taken, not read.
        if (!whole || n == 0 || n * 4 < total || forcedDark(*w)) continue;
        WinState &st = wins_[w->id];
        const double trans = std::pow(t, std::clamp(st.cover, 0.0, 1.0));
        const double yv = s / n / std::max(trans, 0.05);
        st.yTargetLog = std::log(std::max(yv, kFloorY));
        if (!st.haveY) {
            st.yLog = st.yTargetLog;
            st.haveY = true;
            st.dark = yv < kDarkY;
        }
    }
    scheduleTick();
}

std::string AdaptiveBrightness::luminanceLine() const {
    if (mean_ < 0) return "";
    char buf[160];
    std::snprintf(buf, sizeof buf, "EVENT:LUMINANCE panel %.4f %.4f %.4f", mean_, centre_, p90_);
    return buf;
}

// ---- the controller -----------------------------------------------------
void AdaptiveBrightness::setDarkUi(bool dark) {
    if (darkUi_ == dark) return;
    darkUi_ = dark;
    scheduleTick();
}

void AdaptiveBrightness::setTesting(bool on) {
    if (on == (testUntilMs_ != 0) || !active()) return;
    const uint64_t now = env_.host->timeMs();
    testUntilMs_ = on ? now + kTestMaxMs : 0;
    testPhaseMs_ = now;
    testBoost_ = !boostWanted_;  // start by swapping away from where it is
    publishState();
    scheduleTick();
}

void AdaptiveBrightness::setPaused(bool paused) {
    if (paused_ == paused) return;
    paused_ = paused;
    if (paused) env_.host->debug("adaptive brightness: paused (the backlight was changed elsewhere)");
    publishState();
    scheduleTick();
}

void AdaptiveBrightness::scheduleTick() {
    if (!active() || tickTimer_) return;
    if (!lastTickMs_) lastTickMs_ = env_.host->timeMs();
    tickTimer_ = env_.host->timerStart(kTickMs, false);
}

// ---- the user's levels ----------------------------------------------------
void AdaptiveBrightness::openWatch() {
    if (watchFd_ >= 0 || stateFile_.empty()) return;
    const std::string dir = stateFile_.substr(0, stateFile_.rfind('/'));
    ::mkdir(dir.c_str(), 0755);
    watchFd_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (watchFd_ < 0) return;
    if (::inotify_add_watch(watchFd_, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO) < 0) {
        ::close(watchFd_);
        watchFd_ = -1;
        return;
    }
    watchTimer_ = env_.host->timerStart(kWatchMs, true);
}

void AdaptiveBrightness::readWatch() {
    if (watchFd_ < 0 || !active()) return;
    const std::string name = stateFile_.substr(stateFile_.rfind('/') + 1);
    const std::string boostedName = boostedFile_.substr(boostedFile_.rfind('/') + 1);
    bool normal = false, boosted = false;
    alignas(struct inotify_event) char buf[4096];
    for (;;) {
        const ssize_t n = ::read(watchFd_, buf, sizeof buf);
        if (n <= 0) break;
        for (char *p = buf; p < buf + n;) {
            auto *ev = reinterpret_cast<struct inotify_event *>(p);
            if (ev->len && name == ev->name) normal = true;
            if (ev->len && boostedName == ev->name) boosted = true;
            p += sizeof(struct inotify_event) + ev->len;
        }
    }
    // Our own writes come back too: only a value that differs counts.
    if (normal && readStateLevel() == lastStateLevel_) normal = false;
    if (boosted && readBoostedLevel() == boostedSet_) boosted = false;
    if (normal || boosted) levelsChanged(normal, boosted);
}

// How far into the boost the panel is (0 normal, 1 boosted).
double AdaptiveBrightness::intoBoost() const {
    const double b = boostLevel();
    return b > 1.0001 ? std::clamp(std::log(level_) / std::log(b), 0.0, 1.0) : (boostWanted_ ? 1.0 : 0.0);
}

void AdaptiveBrightness::levelsChanged(bool normal, bool boosted) {
    // Kept: the state on screen just takes its new value.
    const double into = intoBoost();
    if (boosted) boostedSet_ = readBoostedLevel();
    if (normal) {
        // A deliberate set: the new normal level. The script has just put
        // the panel at exactly that; the boost goes straight back on.
        const int level = readStateLevel();
        lastStateLevel_ = level;
        if (level > 0) {
            base_ = std::min(level, maxRaw_);
            lastWritten_ = readRaw();
            paused_ = false;
        }
    }
    setLevelNow(std::pow(boostLevel(), into));
    applyNow();
    publishState();
    scheduleTick();
}

// The panel at base × level now (unless someone else holds it), the
// shroud with it in the same breath.
void AdaptiveBrightness::applyNow() {
    if (paused_) return;
    levelHistory_.clear();
    const int raw = std::clamp(static_cast<int>(std::lround(base_ * level_)), 1, maxRaw_);
    if (raw != lastWritten_) writeRaw(raw);
    syncShrouds();
}

bool AdaptiveBrightness::stepScreen(int percent) {
    if (!active() || base_ <= 0) return false;
    const int step = static_cast<int>(std::lround(maxRaw_ * percent / 100.0));
    if (boostedNow() && !following()) {
        writeBoostedLevel(std::clamp(boostedRaw() + step, 1, maxRaw_));
        levelsChanged(false, false);
        return true;
    }
    setNormalRaw(std::clamp(base_ + step, 1, maxRaw_));
    return true;
}

bool AdaptiveBrightness::setScreen(int percent) {
    if (!active() || base_ <= 0) return false;
    setNormalRaw(std::clamp(static_cast<int>(std::lround(maxRaw_ * percent / 100.0)), 1, maxRaw_));
    return true;
}

int AdaptiveBrightness::normalPercent() const {
    if (!active() || base_ <= 0) return -1;
    return static_cast<int>(std::lround(base_ * 100.0 / maxRaw_));
}

// The normal level (the boost, if on, kept on top): remembered as the
// script's `set` would, written here so the panel never shows it bare.
void AdaptiveBrightness::setNormalRaw(int raw) {
    writeStateLevel(raw);
    const double into = intoBoost();
    base_ = raw;
    paused_ = false;
    lastWritten_ = readRaw();
    setLevelNow(std::pow(boostLevel(), into));
    applyNow();
    publishState();
    scheduleTick();
}

bool AdaptiveBrightness::timer(ms_handle t) {
    if (t && t == watchTimer_) {
        readWatch();
        return true;
    }
    if (t && t == tickTimer_) {
        tickTimer_ = 0;
        tick();
        return true;
    }
    if (t && t == pollTimer_) {
        poll();
        return true;
    }
    return false;
}

void AdaptiveBrightness::tick() {
    if (!active()) {
        lastTickMs_ = 0;
        return;
    }
    const uint64_t now = env_.host->timeMs();
    const double dt = std::clamp((now - lastTickMs_) / 1000.0, 0.0, 0.2);
    lastTickMs_ = now;
    bool moving = false;

    // Windows: brightness (brighter at once, darker eased), class, coverage.
    // Unmeasured: bright (under the shroud until proven dark).
    for (auto &[id, w] : env_.world->windows)
        if (w.mapped()) wins_.try_emplace(id);
    for (auto &[id, st] : wins_) {
        double coverTarget = 1.0;
        auto wit = env_.world->windows.find(id);
        if (wit != env_.world->windows.end() && forcedDark(wit->second) && !testUntilMs_) {
            st.dark = true;
            coverTarget = 0.0;
        } else if (st.haveY && !testUntilMs_) {
            if (st.yTargetLog > st.yLog) st.yLog = st.yTargetLog;
            else st.yLog += (st.yTargetLog - st.yLog) * (1.0 - std::exp(-dt / kYFallTauS));
            if (std::fabs(st.yTargetLog - st.yLog) >= 0.01) moving = true;
            const double y = std::exp(st.yLog);
            if (st.dark && y > kBrightY) st.dark = false;
            else if (!st.dark && y < kDarkY) st.dark = true;
            coverTarget = st.dark ? 0.0 : 1.0;
        }
        const double tau = coverTarget > st.cover ? kLessLightTauS : kMoreLightTauS;
        st.cover += (coverTarget - st.cover) * (1.0 - std::exp(-dt / tau));
        if (std::fabs(coverTarget - st.cover) < kSettled) st.cover = coverTarget;
        else moving = true;
    }

    // The backlight.
    const bool want = wantBoost();
    if (want != boostWanted_) {
        boostWanted_ = want;
        publishState();
    }
    if (testUntilMs_) {
        moving = true;
        if (now >= testUntilMs_) {
            testUntilMs_ = 0;
            publishState();
        } else if (now - testPhaseMs_ >= static_cast<uint64_t>(prefs_.fadeMs + kTestHoldMs)) {
            testBoost_ = !testBoost_;
            testPhaseMs_ = now;
        }
    }
    if (!paused_) {
        // A crossfade of fade_ms toward the target, restarted from wherever
        // the level is when the target changes.
        const double target = want ? boostLevel() : 1.0;
        if (std::fabs(std::log(target) - std::log(rampTo_)) > 1e-6) {
            rampFrom_ = level_;
            rampTo_ = target;
            rampStartMs_ = now;
        }
        if (level_ != rampTo_) {
            const double p = prefs_.fadeMs <= 0 ? 1.0 : std::clamp(static_cast<double>(now - rampStartMs_) / prefs_.fadeMs, 0.0, 1.0);
            const double s = p * p * (3.0 - 2.0 * p);
            level_ = std::exp(std::log(rampFrom_) + (std::log(rampTo_) - std::log(rampFrom_)) * s);
            if (p >= 1.0) level_ = rampTo_;
            else moving = true;
        }
        writeLevel(std::clamp(static_cast<int>(std::lround(base_ * level_)), 1, maxRaw_));
    }
    levelHistory_.emplace_back(now, level_);
    const uint64_t keep = static_cast<uint64_t>(prefs_.delayMs) + 100;
    while (!levelHistory_.empty() && now - levelHistory_.front().first > keep) levelHistory_.pop_front();
    if (std::fabs(shroudLevel() - level_) > 1e-4) moving = true;
    syncShrouds();
    if (moving) scheduleTick();
    else lastTickMs_ = 0;
}

void AdaptiveBrightness::poll() {
    if (!active()) return;
    const int cur = readRaw();
    // A `screen-backlight set` the watch missed (no inotify): the new base.
    readWatch();
    const int state = readStateLevel();
    if (state > 0 && state != lastStateLevel_) {
        levelsChanged(true, false);
        return;
    }
    if (paused_) {
        // Back at the user's level (a roll-up done): carry on from there.
        if (cur > 0 && cur == base_) {
            lastWritten_ = cur;
            setLevelNow(1.0);
            setPaused(false);
        }
        return;
    }
    if (cur > 0 && lastWritten_ > 0 && cur != lastWritten_) setPaused(true);
    // The overview or the theme changing comes with no grid: look again.
    if (wantBoost() != boostWanted_) scheduleTick();
}

void AdaptiveBrightness::publishState() {
    const std::string state = backlightState();
    if (state == sentState_) return;
    sentState_ = state;
    env_.broadcast("EVENT:BACKLIGHT_STATE " + state);
}

std::string AdaptiveBrightness::backlightState() const {
    std::ostringstream o;
    const bool on = active();
    const int pct = maxRaw_ > 0 && base_ > 0 ? static_cast<int>(std::lround(base_ * 100.0 / maxRaw_)) : -1;
    const int boostPct = maxRaw_ > 0 ? static_cast<int>(std::lround(boostedRaw() * 100.0 / maxRaw_)) : -1;
    o << "adaptive=" << (on ? 1 : 0) << " boosted=" << (boostedNow() ? 1 : 0) << " base=" << (on ? pct : -1) << " boost=" << (on ? boostPct : -1)
      << " test=" << (testUntilMs_ ? 1 : 0) << " model=" << (following() ? 1 : 0)
      << " alpha=" << (on ? static_cast<int>(std::lround(currentAlpha() * 100.0)) : -1);
    return o.str();
}

std::string AdaptiveBrightness::prefsReport() const {
    std::ostringstream o;
    o << prefs_.serialize();
    if (model_.canFitShroud()) o << " fit_gamma=" << model_.gamma() << " fit_floor=" << model_.floor() << " fit_rms=" << model_.rms();
    else o << " fit_gamma=-1";
    return o.str();
}

bool AdaptiveBrightness::setPref(const std::string &key, const std::string &value) {
    const bool was = active();
    const double into = intoBoost();
    if (!prefs_.set(key, value)) return false;
    if (key == "points") model_.setPoints(BacklightModel::parse(prefs_.points));
    save();
    if (maxRaw_ <= 0 && prefs_.enabled) openDevice();
    if (active() && !was) {
        start();
    } else if (!active() && was) {
        stop();
    } else if (active() && (key == "points" || key == "model" || key == "shroud_alpha")) {
        // Calibrating (a point added or fine-tuned, following turned on or
        // off): the new boosted level and opacity on screen at once, as far
        // into the boost as before, not faded to over fade_ms.
        setLevelNow(std::pow(boostLevel(), into));
        applyNow();
        scheduleTick();
    } else {
        scheduleTick();
    }
    publishState();
    return true;
}

void AdaptiveBrightness::away(bool on) {
    if (!active()) return;
    if (on) return stop();
    if (const int cur = readRaw(); cur > 0) writeStateLevel(cur);
    start();
}

void AdaptiveBrightness::start() {
    adoptHardware();
    paused_ = boostWanted_ = false;
    if (!pollTimer_) pollTimer_ = env_.host->timerStart(kPollMs, true);
    if (!watchTimer_ && watchFd_ >= 0) watchTimer_ = env_.host->timerStart(kWatchMs, true);
    openWatch();
    scheduleTick();
}

// Back to exactly the user's level, shrouds off in the same breath.
void AdaptiveBrightness::stop() {
    if (tickTimer_) env_.host->timerCancel(tickTimer_);
    if (pollTimer_) env_.host->timerCancel(pollTimer_);
    if (watchTimer_) env_.host->timerCancel(watchTimer_);
    tickTimer_ = pollTimer_ = watchTimer_ = 0;
    if (!paused_ && lastWritten_ != base_ && base_ > 0 && readRaw() == lastWritten_) writeRaw(base_);
    setLevelNow(1.0);
    testUntilMs_ = 0;
    paused_ = boostWanted_ = false;
    lastTickMs_ = 0;
    clearShrouds();
}

std::string AdaptiveBrightness::status() const {
    std::ostringstream o;
    o << "base=" << base_ << " level=" << level_ << " shroud_level=" << shroudLevel() << " target=" << (boostWanted_ ? boostLevel() : 1.0)
      << " raw=" << lastWritten_ << " max=" << maxRaw_ << " paused=" << (paused_ ? 1 : 0) << " dark_ui=" << (darkUi_ ? 1 : 0);
    std::string wins;
    for (auto &[id, w] : env_.world->windows) {
        if (!w.mapped()) continue;
        auto it = wins_.find(id);
        char buf[64];
        const bool have = it != wins_.end() && it->second.haveY;
        std::snprintf(buf, sizeof buf, ":%c:%.2f:%.3f", have ? (it->second.dark ? 'D' : 'B') : '?', it != wins_.end() ? it->second.cover : 1.0,
                      have ? std::exp(it->second.yLog) : -1.0);
        if (!wins.empty()) wins += ',';
        wins += (w.appId.empty() ? "?" : w.appId) + buf;
    }
    if (!wins.empty()) o << " win=" << wins;
    return o.str();
}

// ---- shrouds --------------------------------------------------------------
// A window's cover (eased in tick(); 1 until it has a state).
double AdaptiveBrightness::coverOf(const Window &w) const {
    auto it = wins_.find(w.id);
    return it == wins_.end() ? 1.0 : it->second.cover;
}

void AdaptiveBrightness::windowSeen(const Window &w) {
    if (!active() || sentCover_.count(w.id)) return;
    auto [it, fresh] = wins_.try_emplace(w.id);
    if (fresh && forcedDark(w)) {
        it->second.dark = true;
        it->second.cover = 0.0;
    }
    const float cover = static_cast<float>(it->second.cover);
    env_.host->itemShroud(w.surface, cover);
    sentCover_[w.id] = cover;
    scheduleTick();
}

// The core's shroud: a full one's transmission now (1 = none), the UI's
// cover (1 light, 0 dark; all of it in the test), and each window's.
void AdaptiveBrightness::syncShrouds() {
    const Host &host = *env_.host;
    const float t = active() ? static_cast<float>(shroudT()) : 1.f;
    const float def = testUntilMs_ || !darkUi_ ? 1.f : 0.f;
    if (std::fabs(t - sentT_) > 1e-4f || def != sentDefault_) {
        host.shroudSet(t, def);
        sentT_ = t;
        sentDefault_ = def;
    }
    for (auto &[id, w] : env_.world->windows) {
        if (!w.mapped()) continue;
        const float cover = static_cast<float>(coverOf(w));
        auto it = sentCover_.find(id);
        if (it != sentCover_.end() && std::fabs(it->second - cover) < 1e-3f) continue;
        host.itemShroud(w.surface, cover);
        sentCover_[id] = cover;
    }
}

void AdaptiveBrightness::clearShrouds() {
    env_.host->shroudSet(1.f, 0.f);
    sentT_ = 1.f;
    sentDefault_ = 0.f;
}

// ---- settings -------------------------------------------------------------
std::string AdaptiveBrightness::configPath() const {
    if (std::string m = stillwater::machinePath("adaptive_brightness.conf"); !m.empty()) return m;  // phase 6
    const char *xdg = std::getenv("XDG_CONFIG_HOME");
    std::string dir;
    if (xdg && *xdg) dir = std::string(xdg) + "/myshell";
    else if (const char *home = std::getenv("HOME"); home && *home) dir = std::string(home) + "/.config/myshell";
    else return {};
    ::mkdir(dir.c_str(), 0755);
    return dir + "/adaptive_brightness.conf";
}

void AdaptiveBrightness::load() {
    std::ifstream in(configPath());
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq != std::string::npos) prefs_.set(line.substr(0, eq), line.substr(eq + 1));
    }
}

void AdaptiveBrightness::save() const {
    const std::string path = configPath();
    if (path.empty()) return;
    std::ofstream out(path, std::ios::trunc);
    std::istringstream fields(prefs_.serialize());
    std::string field;
    while (fields >> field) out << field << "\n";
}

}  // namespace stillwater::iface
