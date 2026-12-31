#include "app.hpp"
#include "single_instance.hpp"
#include "../files-neo/prefs.hpp"
#include "util/i18n.hpp"
#include "util/map_provider.hpp"
#include "include/core/SkCanvas.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <cerrno>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <stdexcept>
namespace settings {
using namespace kit;
using stillwater::svc::monoMs;
namespace {
void timer(int fd, int ms, bool repeat = false) {
    itimerspec t{}; if (ms) t.it_value = {ms / 1000, (ms % 1000) * 1000000L};
    if (repeat) t.it_interval = t.it_value;
    timerfd_settime(fd, 0, &t, nullptr);
}
void drain(int fd) { uint64_t n; while (read(fd, &n, sizeof(n)) > 0) {} }

bool isAllowedFanCmd(const std::string &cmd) {
    if (cmd == "auto" || cmd == "use-curve" || cmd == "live on" ||
        cmd == "live off" || cmd == "stop-learning") {
        return true;
    }
    if (cmd.rfind("learn ", 0) == 0) {
        char *end = nullptr;
        const long h = std::strtol(cmd.c_str() + 6, &end, 10);
        return end && *end == '\0' && h >= 1 && h <= 24;
    }
    if (cmd.rfind("curve ", 0) == 0 && cmd.size() < 32768) {
        return cmd[6] == '{';
    }
    return false;
}
} // namespace

class App::PluginHostImpl final : public SettingsHost {
public:
    explicit PluginHostImpl(App &app) : app_(app) {}

    bool isReadOnly() const override { return app_.readOnly_; }
    bool hasCap(uint32_t cap) const override {
        if (app_.readOnly_ && (cap & (CapWritePower | CapWriteFan | CapKbdBacklight | CapPowerProfile | CapIdleConfig))) {
            return false;
        }
        return true;
    }

    void wake() override { app_.dirty_ = true; }
    void notify(bool isError, const std::string &msg) override {
        app_.notify({isError ? Notice::Error : Notice::Info, msg});
    }
    void openTerminal(const std::string &cmd) override { app_.openTerminal(cmd); }
    void section(const std::string &id, const std::string &title, float x, float &y, float w) override {
        app_.section(id, title, x, y, w);
    }
    void card(kit::Box b) override { app_.card(b); }

    const stillwater::svc::Battery &batteryInfo() const override { return app_.status_.battery; }
    const PowerIdleConfig &powerIdle() const override { return app_.powerIdle_; }
    bool savePowerIdle(const PowerIdleConfig &cfg) override {
        if (app_.readOnly_) return false;
        if (!writePowerConf(cfg)) return false;
        app_.powerIdle_ = app_.powerIdleSaved_ = cfg;
        return true;
    }
    bool transferHold() const override { return app_.transferHold_; }
    bool setTransferHold(bool on) override {
        if (app_.readOnly_) {
            notify(false, "Read-only mode: no system setting was changed.");
            return false;
        }
        if (!writeTransferHoldEnabled(on)) {
            notify(true, "Could not save TelemetryService.conf");
            return false;
        }
        app_.transferHold_ = on;
        return true;
    }
    const KbdBacklightState &kbdBacklight() const override { return app_.kbdBacklight_; }
    const std::vector<stillwater::util::KbdBacklightDevice> &kbdBacklights() const override { return app_.kbdBacklights_; }
    bool setKbdBacklightPercent(int pct, const std::string &deviceId) override {
        if (app_.readOnly_) return false;
        const int v = std::clamp(pct, 0, 100);
        if (!settings::setKbdBacklightPercent(v, deviceId)) return false;
        if (deviceId.empty()) {
            app_.kbdBacklight_.percent = app_.kbdSavedPercent_ = v;
            if (!app_.kbdBacklights_.empty()) app_.kbdBacklights_.front().percent = v;
        } else {
            for (auto &d : app_.kbdBacklights_) {
                if (d.id == deviceId) d.percent = v;
            }
            if (!app_.kbdBacklights_.empty() && app_.kbdBacklights_.front().id == deviceId)
                app_.kbdBacklight_.percent = app_.kbdSavedPercent_ = v;
        }
        return true;
    }
    bool setPowerProfile(const std::string &profile) override {
        if (app_.readOnly_) return false;
        if (profile != "power-saver" && profile != "balanced" && profile != "performance") return false;
        app_.send({Command::PowerProfile, {}, profile});
        return true;
    }
    bool setFanProfileLimit(const std::string &profile, double watts) override {
        if (app_.readOnly_) return false;
        if (profile != "power-saver" && profile != "balanced" && profile != "performance") return false;
        app_.send({Command::FanProfileLimit, profile, {}, watts});
        return true;
    }
    bool setFanClampBursts(bool on) override {
        if (app_.readOnly_) return false;
        app_.send({Command::FanClampBursts, {}, {}, 0, on});
        return true;
    }
    bool setFanTurbo(bool on) override {
        if (app_.readOnly_) return false;
        app_.send({Command::FanTurbo, {}, {}, 0, on});
        return true;
    }
    bool setFanMaxPerfPct(int pct) override {
        if (app_.readOnly_) return false;
        app_.send({Command::FanMaxPerfPct, {}, {}, double(std::clamp(pct, 30, 100))});
        return true;
    }

    const TimersState &timers() const override { return app_.settingsd_.timers(); }
    void openTimerDialog(const std::string &timerKey) override { app_.openTimerEditor(timerKey); }

    const FanState &fan() const override { return app_.settingsd_.fan(); }
    bool fanDo(const std::string &cmd, const std::string &label) override {
        if (!isAllowedFanCmd(cmd)) {
            std::fprintf(stderr, "stillwater-settings: blocked disallowed fan command\n");
            return false;
        }
        if (app_.readOnly_ && cmd != "live on" && cmd != "live off") return false;
        app_.settingsd_.fanDo(cmd, label);
        return true;
    }

private:
    App &app_;
};
App::App(const std::string &page, bool debug, bool readOnly) : egl_(wl_), input_(wl_), debug_(debug), readOnly_(readOnly) {
    ui_.setSliderOrigins(true);
    if (const char *n = getenv("SETTINGS_RIM_BENCH")) benchCards_ = std::clamp(atoi(n), 0, 32);
    benchScroll_ = benchCards_ > 0 || getenv("SETTINGS_BENCH_SCROLL");
    caretFd_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    noticeFd_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    pickerFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    termWakeFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (caretFd_ < 0 || noticeFd_ < 0) throw std::runtime_error("Cannot create UI timers");
    wpPresets_ = discoverWallpaperPresets();
    if (!service_.start()) throw std::runtime_error("Cannot start UiService");
    netUsage_.start();
    netBroker_.start();
    playerSaved_ = stillwater::video::readPlayerPrefs();
    playerDraftPreset_ = playerSaved_.preset;
    playerDraftValues_ = playerSaved_.custom;
    powerIdleSaved_ = powerIdle_ = readPowerConf();
    transferHold_ = readTransferHoldEnabled();
    kbdBacklight_ = readKbdBacklight();
    kbdBacklights_ = readKbdBacklights();
    kbdSavedPercent_ = kbdBacklight_.percent;
    if (const char *home = std::getenv("HOME"); home && *home) {
        const std::string dir = std::string(home) + "/.config/myshell/kbd_brightness";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        kbdInotifyFd_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (kbdInotifyFd_ >= 0)
            ::inotify_add_watch(kbdInotifyFd_, dir.c_str(), IN_MOVED_TO | IN_CLOSE_WRITE | IN_CREATE);
    }
    appearSaved_ = appearCfg_ = readAppearanceConfig();
    mapProviderId_ = stillwater::util::loadSystemMapProvider();
    colorEditDark_ = appearCfg_.isDarkMode;
    bloomTabDark_ = bloomSavedDark_ = appearCfg_.isDarkMode;
    startWallpaperThumbWorker();
    syncAppearanceHsv();
    displaySaved_ = displayCfg_ = readDisplayConfig();
    monitors_ = fetchWmMonitors();
    if (!monitors_.empty()) selectedMonitor_ = monitors_.front().name;
    const float wmScale = fetchWmScale();
    if (wmScale >= 1.0f) {
        displayCfg_.scale = std::clamp(float(std::lround(wmScale * 100.f)) / 100.f, 1.0f, 2.0f);
        displaySaved_.scale = displayCfg_.scale;
    } else if (wl_.scale > 1.0f) {
        displayCfg_.scale = std::clamp(float(std::lround(wl_.scale * 100.f)) / 100.f, 1.0f, 2.0f);
        displaySaved_.scale = displayCfg_.scale;
    }
    pushDisplayToCompositor();
    pushLens(true);
    stillwater::ui::loadTheme(theme_); themeStamp_ = stillwater::ui::themeStamp();
    nextTheme_ = monoMs() + 2000;
    for (const auto &g : groups()) expanded_[g.id] = g.id == "appearance" || g.id == "system";
    wl_.changed = [this] {
        if (displayDragKey_.empty() && wl_.scale >= 1.0f) {
            const float s = std::clamp(float(std::lround(wl_.scale * 100.f)) / 100.f, 1.0f, 2.0f);
            if (std::fabs(displayCfg_.scale - s) >= 0.01f) {
                displayCfg_.scale = s;
                displaySaved_.scale = s;
            }
        }
        dirty_ = true;
    };
    input_.motion = [this](double x, double y) {
        onMotion(x, y, true);
    };
    input_.leave = [this] {
        ui_.pointerLeave(); sidebarSuppressHover_ = false;
        if (sidebarHover_) sidebarHover_ = false;
        dirty_ = true;
    };
    input_.button = [this](uint32_t b, bool down, uint32_t serial) {
        if (Ui::setTouchOnly(false)) dirty_ = true;
        if (down) nav_->pointer();
        onButton(b, down, serial);
    };
    input_.scroll = [this](double p, int v, uint32_t src, bool stop) { scroll(p, v, src, stop); };
    input_.touchDown = [this](int32_t id, double x, double y, uint32_t serial) {
        if (Ui::setTouchOnly(true)) dirty_ = true;
        if (sidebarHover_) { sidebarHover_ = false; dirty_ = true; }
        applyTouch(touchHand_.down(id, x, y, monoMs(), serial, touchGrabAt(x, y)));
    };
    input_.touchMotion = [this](int32_t id, double x, double y) {
        applyTouch(touchHand_.motion(id, x, y, monoMs()));
    };
    input_.touchUp = [this](int32_t id) {
        applyTouch(touchHand_.up(id, monoMs()));
    };
    input_.touchCancel = [this] {
        applyTouch(touchHand_.cancel());
    };
    input_.key = [this](uint32_t sym, uint32_t mods, const std::string &s) { key(sym, mods, s); };
    input_.edit = [this](const std::string &s, const std::string &pre, uint32_t before, uint32_t after) {
        if (!focus_ && plugUi_ && plugUi_->typing()) { plugUi_->ime(s, pre, before, after); return; }
        if (!focus_) return;
        auto &e = editFor(focus_);
        const size_t start = e.cursor - std::min(size_t(before), e.cursor);
        const size_t end = std::min(e.text.size(), e.cursor + size_t(after));
        e.text.erase(start, end - start); e.cursor = start;
        if (!s.empty()) e.insert(s, monoMs());
        preedit_ = pre; searchIndex_ = 0; dirty_ = true; syncText();
    };
    pluginHost_ = std::make_unique<PluginHostImpl>(*this);
    plugins_.loadTrustedPlugins(*pluginHost_);
    pkgRefresh(true);  // plugin packages' pages, before the page is looked up
    langRefresh();
    if (!resolve(page)) throw std::runtime_error("Unknown settings page: " + page);
    navigate(page);
    wmMenu_.setCallbacks(
        [this](const std::string &id) { runInternalMenuAction(id); },
        [this](const std::string &query) {
            query_.text = query;
            query_.cursor = query.size();
            query_.all = false;
            searchIndex_ = 0;
            dirty_ = true;
        });
}
App::~App() {
    if (page_ && page_->id == "bluetooth") {
        dismissNoticeTag("bt_scanning");
        send({Command::BtScan, {}, {}, 0, false});
        if (status_.bluetooth.pairingRequest.active) send({Command::BtPairReject, status_.bluetooth.pairingRequest.path});
    }
    restoreBloomPreviewIfNeeded();
    desktopPageShown(false);
    stopWallpaperThumbWorker();
    fetch_.reset();
    mapTileQuit_ = true;
    if (mapTileThread_.joinable()) mapTileThread_.join();
    if (pickerThread_.joinable()) pickerThread_.detach();
    netUsage_.stop(); netBroker_.stop(); service_.stop();
    term_.reset();
    if (termWakeFd_ >= 0) close(termWakeFd_);
    if (caretFd_ >= 0) close(caretFd_);
    if (noticeFd_ >= 0) close(noticeFd_);
    if (pickerFd_ >= 0) close(pickerFd_);
    if (instanceFd_ >= 0) close(instanceFd_);
    if (kbdInotifyFd_ >= 0) close(kbdInotifyFd_);
}
int App::run() {
    accessStart();
    while (wl_.running) {
        if (wl_display_dispatch_pending(wl_.display) < 0) return 1;
        const uint64_t now = monoMs();
        if (now >= nextTheme_) {
            nextTheme_ = now + 2000; const auto stamp = stillwater::ui::themeStamp();
            if (page_->id == "ime" && ime_.refresh()) dirty_ = true;
            if (page_->id == "keys" || page_->id == "accessibility") refreshShortcuts(), refreshPointerPrefs();
            if (page_->id == "accessibility")  // Super+Alt+S turns the reader on too
                if (auto c = stillwater::speech::load(); c.reader != speech_.cfg.reader) speech_.cfg = c, dirty_ = true;
            if (page_->id == "capture") refreshCapture();  // shares start and stop
            if (page_->id == "permissions") refreshPermissions();  // new answers come in
            pkgRefresh(false);  // plugins turned on or off, installed, their status and settings files
            if (page_->id == "language" || page_->id == "ime") langRefresh();
    if (page_->id == "desktop") trayStore_.load();
    if (page_->id == "notifications" && notifyStore_.reloadIfChanged()) dirty_ = true;
            if (page_->id == "app_menus") refreshRunningWindows();  // apps open and close
            if (page_->id == "agent") agentPastRefresh();
            if (page_->id == "appearance" && styleRefresh()) dirty_ = true;  // a style written, changed
            if (page_->id == "sound" && spatial_.there && soundDragId_.empty()) refreshSpatial();  // what plays, or the media card's toggle
    if (page_->id == "assign_workspaces") refreshWorkspaceAssignments();  // Desktop > Tray icons: edited by hand or by another Settings
            if (page_->id == "pointer" || page_->id == "desktop") refreshPointerPrefs();  // the Qt page or another client changed them  // the daemon, the shell or a browser changed a list
            if (stamp != themeStamp_) {
                themeStamp_ = stamp; stillwater::ui::Theme t; stillwater::ui::loadTheme(t); theme_ = t;
                if (appearDragKey_.empty()) { appearSaved_ = appearCfg_ = readAppearanceConfig(); syncAppearanceHsv(); }
                dirty_ = true;
            }
        }
        if (page_->id == "display" && now >= nextBrightness_ && displayDragKey_.empty()) refreshBrightness(false), refreshRotation();
        if (page_->id == "wifi" && now >= nextWifi_) { send({Command::WifiList, {}, {}, 0, true}); nextWifi_ = now + 90000; }
        if (page_->id == "bluetooth" && now >= nextBtPing_) {
            send({Command::BtScan, {}, {}, 0, true});
            nextBtPing_ = now + 5000;
        }
        if (activePlugin_) activePlugin_->tick(now);
        if (plugUi_) plugUi_->tick(now);
        if (page_->id == "battery" && now >= nextEnergyHistory_) requestBatteryHistory();
        if (page_->id == "screen_time" && now >= nextScreenUsage_) refreshScreenTime();
        if (blurTraceAt_ && now >= blurTraceAt_) {
            // Experiments > Blur call trace: ask until the core has finished it.
            blurTrace_ = fetchBlurTrace();
            blurTraceAt_ = blurTrace_.state == "recording" ? now + std::min<uint64_t>(blurTrace_.leftMs + 150, 1000) : 0;
            dirty_ = true;
        }
        if (lastScroll_ && now >= lastScroll_ + 800) { dirty_ = true; lastScroll_ = 0; }
        if (touchHand_.active()) applyTouch(touchHand_.tick(now));
        if (dirty_ && wl_.configured && wl_.ready) paint();
        access_->window("Settings", wl_.width, wl_.height, wl_.activated);
        while (wl_display_prepare_read(wl_.display) != 0) if (wl_display_dispatch_pending(wl_.display) < 0) return 1;
        const int flushed = wl_display_flush(wl_.display);
        if (flushed < 0 && errno != EAGAIN) { wl_display_cancel_read(wl_.display); return 1; }
        pollfd fds[] = {{wl_display_get_fd(wl_.display), short(POLLIN | (flushed < 0 ? POLLOUT : 0)), 0},
            {service_.fd(), POLLIN, 0}, {input_.repeatFd(), POLLIN, 0}, {caretFd_, POLLIN, 0}, {noticeFd_, POLLIN, 0},
            {netUsage_.fd(), POLLIN, 0}, {pickerFd_, POLLIN, 0}, {settingsd_.fd(), POLLIN, 0}, {ime_.fd(), POLLIN, 0},
            {keyCapture_.fd(), POLLIN, 0}, {instanceFd_, POLLIN, 0}, {fpWorker_.fd(), POLLIN, 0},
            {fpPamFd_, POLLIN, 0}, {kbdInotifyFd_, POLLIN, 0}, {termWakeFd_, POLLIN, 0},
            {localCleanup_ ? localCleanup_->fd() : -1, POLLIN, 0}, {wmMenu_.fd(), POLLIN, 0},
            {netBroker_.fd(), POLLIN, 0}, {access_->fd(), POLLIN, 0}};
        uint64_t deadline = nextTheme_;
        if (page_->id == "wifi") deadline = std::min(deadline, nextWifi_);
        if (page_->id == "bluetooth") deadline = std::min(deadline, nextBtPing_);
        if (activePlugin_) {
            if (const uint64_t t = activePlugin_->nextTickMs()) deadline = std::min(deadline, t);
        }
        if (plugUi_) deadline = std::min(deadline, plugUi_->nextMs());
        if (page_->id == "battery") deadline = std::min(deadline, nextEnergyHistory_);
        if (page_->id == "screen_time") deadline = std::min(deadline, nextScreenUsage_);
        if (page_->id == "display") deadline = std::min(deadline, nextBrightness_);
        if (blurTraceAt_) deadline = std::min(deadline, blurTraceAt_);
        if (fpPamPid_ > 0 && fpPamFd_ < 0) deadline = std::min(deadline, monoMs() + 250);  // no pidfd: waitpid
        if (lastScroll_) deadline = std::min(deadline, lastScroll_ + 800);
        if (const uint64_t t = touchHand_.nextMs(); t && t < deadline) deadline = t;
        if (const uint64_t r = settingsd_.nextRetryMs()) deadline = std::min(deadline, r);
        const auto beforePoll = monoMs();
        const int wait = int(std::min(uint64_t(2000), deadline > beforePoll ? deadline - beforePoll : 0));
        wmMenu_.ensureConnected(beforePoll);
        wmMenu_.publish(buildInternalMenuState());
        const int result = poll(fds, std::size(fds), wait);
        if (result < 0) { wl_display_cancel_read(wl_.display); if (errno == EINTR) continue; return 1; }
        if (fds[0].revents & POLLIN) { if (wl_display_read_events(wl_.display) < 0) return 1; }
        else wl_display_cancel_read(wl_.display);
        if (fds[0].revents & (POLLERR | POLLHUP)) return 1;
        if (fds[1].revents & POLLIN) updateStatus();
        if (fds[18].revents & POLLIN && access_->take()) dirty_ = true;
        if (fds[2].revents & POLLIN) input_.repeat();
        if (fds[3].revents & POLLIN) { drain(caretFd_); if (focus_) dirty_ = true; }
        if (fds[4].revents & POLLIN) { drain(noticeFd_); expireNotices(); }
        if (fds[5].revents & POLLIN && netUsage_.take(net_)) dirty_ = true;
        if (fds[17].revents & POLLIN && netBroker_.take(netView_)) dirty_ = true;
        if ((fds[8].revents & POLLIN) && ime_.take()) dirty_ = true;
        if (fds[9].revents & (POLLIN | POLLHUP | POLLERR)) keyCaptureInput();
        if (fds[10].revents & POLLIN) instanceRequest();
        if (fds[11].revents & POLLIN) fingerprintTake();
        if ((fds[12].revents & POLLIN) || (fpPamPid_ > 0 && fpPamFd_ < 0)) fingerprintPamDone();
        if ((fds[7].revents & (POLLIN | POLLHUP | POLLERR)) || (settingsd_.fd() < 0 && settingsd_.nextRetryMs() <= monoMs())) {
            if (settingsd_.service()) {
                dirty_ = true;
                followCompositorDark();
            }
            for (const auto &err : settingsd_.takeErrors()) notify({Notice::Error, err});
        }
        if (fds[6].revents & POLLIN) {
            uint64_t val = 0;
            if (::read(pickerFd_, &val, sizeof(val)) > 0) {
                handlePickedWallpaper();
                drainWallpaperThumbs();
                drainMapTiles();
                pkgFetched();
                agentDone();
                speechDone();
            }
        }
        if (fds[15].revents & POLLIN && localCleanup_) {
            drain(localCleanup_->fd());
            if (localCleanup_->take(localCleanupSnap_)) dirty_ = true;
        }
        if (fds[16].revents & (POLLIN | POLLERR | POLLHUP)) {
            wmMenu_.pump();
            dirty_ = true;
        }
        if (fds[13].revents & POLLIN) {
            char buf[1024];
            while (::read(kbdInotifyFd_, buf, sizeof(buf)) > 0) {}
            if (pluginDragId_.empty()) {
                kbdBacklight_ = readKbdBacklight();
                kbdBacklights_ = readKbdBacklights();
                kbdSavedPercent_ = kbdBacklight_.percent;
                if (page_ && page_->id == "power") dirty_ = true;
            }
        }
        if (fds[14].revents & POLLIN) {
            uint64_t val = 0;
            while (::read(termWakeFd_, &val, sizeof(val)) > 0) {}
            if (term_ && term_->pump()) dirty_ = true;
            signinTerminal();
        }
    }
    return 0;
}
static double threadMs() { timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static double wallMs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
void App::benchReport(double cpu, double wall) {
    const double now = wallMs();
    if (benchLast_ > 0) benchGap_.push_back(now - benchLast_);
    benchLast_ = now;
    benchCpu_.push_back(cpu); benchWall_.push_back(wall);
    if (benchCpu_.size() < 120) return;
    auto stat = [](std::vector<double> v) {
        std::sort(v.begin(), v.end()); double m = 0; for (double x : v) m += x;
        char b[96]; snprintf(b, sizeof b, "mean %.2f p90 %.2f max %.2f", v.empty() ? 0 : m / v.size(), v.empty() ? 0 : v[v.size() * 9 / 10], v.empty() ? 0 : v.back());
        return std::string(b);
    };
    double gaps = 0; for (double g : benchGap_) gaps += g;
    fprintf(stderr, "rimbench skia rim=on cards=%d: fps %.1f | paint cpu ms %s | paint wall ms %s\n", benchCards_,
            benchGap_.empty() ? 0 : 1000.0 * benchGap_.size() / gaps, stat(benchCpu_).c_str(), stat(benchWall_).c_str());
    benchCpu_.clear(); benchWall_.clear(); benchGap_.clear();
}
void App::paint() {
    const double cpu0 = threadMs(), wall0 = wallMs();
    floatingN_ = 0;
    egl_.gpu().setUiFamily(theme_.font);
    const auto now = monoMs();
    auto *c = frameDamage_.begin(wl_.width, wl_.height, wl_.scale);
    ui_.begin(c, egl_.gpu(), theme_, now, radiusLg, wl_.width, wl_.height);
    ui_.setPixelScale(float(wl_.scale));  // the frame records in logical px; snaps aim at device px
    nav_->sync();
    const bool shadeShown = sidebarOpen_ || sidebarHover_ || focus_ == 1 || nav_->in("sidebar");
    contentLeft_ = ui_.ease("sidebar/content", sidebarOpen_ ? kSidebarFull : kSidebarRail, "emphasized", true);
    sidebarW_ = ui_.ease("sidebar/width", shadeShown ? kSidebarFull : kSidebarRail, "emphasized", true);
    bottom_ = ui_.ease("notice/bottom", notices_.targetBottomMargin(float(wl_.height), noticeTrayHeight()), "emphasized", true);
    if (std::abs(velocity_) > 5) {
        const float dt = std::min(0.05f, (now - lastPaint_) / 1000.f);
        const float decay = std::exp(-dt / .325f);
        scrollTarget_ = std::clamp(scrollTarget_ + velocity_ * .325f * (1 - decay), 0.f, maxScroll_);
        velocity_ *= decay; ui_.snap("scroll", scrollTarget_); ui_.wake();
        if (scrollTarget_ <= 0 || scrollTarget_ >= maxScroll_) velocity_ = 0;
    } else velocity_ = 0;
    lastPaint_ = now;
    if (benchScroll_) {
        // Content scrolling under the cards the whole time.
        scrollTarget_ = maxScroll_ * (0.5f + 0.5f * std::sin(float(now % 100000) * 0.0011f));
        ui_.snap("scroll", scrollTarget_);
    }
    content();
    for (int i = 0; i < benchCards_; ++i) {
        const float ph = float(i) * 1.7f, f = float(now % 1000000) * 0.06f;
        const float W = float(wl_.width), H = float(wl_.height);
        const kit::Box b{(W - 360.f) * (0.5f + 0.5f * std::sin(f * 0.011f + ph)), (H - 72.f) * (0.5f + 0.5f * std::sin(f * 0.017f + ph * 1.3f)), 360.f, 72.f};
        floating(b, ui_.pal().windowCard);
    }
    sidebar();
    titlebar();
    notices();
    terminalOverlay();
    if (page_ && page_->id == "bluetooth") bluetoothOverlay();
    if (page_ && page_->id == "keys") keysOverlay();
    ui_.end();
    wl_.touch(ui_);
    access_->painted(ui_.moving() || plugUiFrame_, now);
    dirty_ = ui_.moving() || benchScroll_ || plugUiFrame_;
    plugUiFrame_ = false;
    if (plugUi_ && !plugUi_->paintedSince()) plugUi_.reset(), plugUiKey_.clear();
    rim_.sweep();
    const float dockedT = std::clamp((contentLeft_ - kSidebarRail) / (kSidebarFull - kSidebarRail), 0.f, 1.f);
    wl_.geometry(glass() && dockedT > 0.001f, int(std::ceil(contentLeft_)), glass(), int(kTitlebarH));

    const int age = egl_.bufferAge();
    const SkRegion &repaint = frameDamage_.end(age);

    std::vector<EGLint> damageRects;
    if (!repaint.isEmpty() || !frameDamage_.enabled()) {
        auto *surface = egl_.begin();
        frameDamage_.paint(surface, damageRects);
        wl_.frame();
        if (!egl_.swap(surface, damageRects)) {
            frameDamage_.invalidate();
            dirty_ = true;
        }
    }
    syncText(); cursor();
    nav_->painted();
    if (benchScroll_) benchReport(threadMs() - cpu0, wallMs() - wall0);
}
// Another launch of Settings (single_instance.cpp): its page here, this window raised.
void App::instanceRequest() {
    settings::instance::Request req;
    if (!settings::instance::accept(instanceFd_, req)) return;
    if (!req.page.empty()) {
        if (resolve(req.page)) navigate(req.page);
        else notify({Notice::Error, "Unknown settings page: " + req.page});
    }
    wl_.activate(req.token);
    dirty_ = true;
}

void App::navigate(const std::string &target, bool record) {
    const auto dest = resolve(target); if (!dest) return;
    // "plugins/<package id>": that plugin's details (pages/packages.cpp).
    const bool isPkgDetail = target.rfind("plugins/", 0) == 0;
    if (isPkgDetail) { pkgDetail_ = target.substr(8); pkgConfirm_.clear(); }
    if (page_ == dest.page && !isPkgDetail) {
        if (!dest.section.empty()) jump(dest.section);
        else if (!dest.page->sections.empty()) jump(dest.page->sections.front().id);
        else { scrollTarget_ = 0; velocity_ = 0; lastScroll_ = monoMs(); dirty_ = true; }
        if (record) {
            if (!history_.empty()) history_.resize(historyIndex_ + 1);
            if (history_.empty() || history_.back() != target) history_.push_back(target);
            historyIndex_ = history_.size() - 1;
        }
        return;
    }
    if (page_ && page_->id == "wifi" && dest.page->id != "wifi") send({Command::WifiList, {}, {}, 0, false});
    if (page_ && page_->id == "bluetooth" && dest.page->id != "bluetooth") {
        send({Command::BtScan, {}, {}, 0, false});
        dismissNoticeTag("bt_scanning");
        if (status_.bluetooth.pairingRequest.active) send({Command::BtPairReject, status_.bluetooth.pairingRequest.path});
        pairPath_.clear();
        forgetPath_.clear();
        forgetName_.clear();
    }
    if (page_ && page_->id == "windows" && dest.page->id != "windows") restoreBloomPreviewIfNeeded();
    if ((!page_ || page_->id != "windows") && dest.page->id == "windows") {
        bloomSavedDark_ = appearCfg_.isDarkMode;
        bloomTabDark_ = appearCfg_.isDarkMode;
        bloomPreviewActive_ = false;
    }
    if (activePlugin_) activePlugin_->onPageLeave();
    if (page_ && page_->id == "disk_cleanup" && dest.page->id != "disk_cleanup") {
        settingsd_.cleanupDo("viewing 0");
    }
    if (page_ && page_->id == "lock" && fpWorker_.running()) fpWorker_.stop();  // an enrollment ends with the page
    page_ = dest.page; pendingSection_ = dest.section; sectionY_.clear();
    if (page_ && std::string(page_->id) == "screen_time") nextScreenUsage_ = 0;
    if (page_ && std::string(page_->id) == "ime") {
        const auto &c = settingsd_.cleanup();
        const std::string cmd = c.connected ? c.customCommand : stillwater::svc::DiskCleanup::loadAgentConfig().customCommand;
        if (cleanupCmdEdit_.text.empty() && !cmd.empty()) cleanupCmdEdit_.set(cmd, monoMs());
    }
    if (page_ && std::string(page_->id) == "disk_cleanup") {
        settingsd_.cleanupDo("viewing 1");
        settingsd_.cleanupDo("refresh");
        const auto &c = cleanupView();
        if (cleanupCmdEdit_.text.empty() && !c.customCommand.empty()) {
            cleanupCmdEdit_.set(c.customCommand, monoMs());
        }
    }
    if (page_ && std::string(page_->id) == "display") {
        refreshBrightness(true);
        refreshPointerPrefs();
        rotation_ = fetchWmRotation();
        monitors_ = fetchWmMonitors();
        if (!monitors_.empty()) {
            const bool found = std::any_of(monitors_.begin(), monitors_.end(), [&](const MonitorInfo &m) { return m.name == selectedMonitor_; });
            if (!found) selectedMonitor_ = monitors_.front().name;
        }
    }
    if (page_ && std::string(page_->id) == "power") {
        kbdBacklight_ = readKbdBacklight();
        kbdBacklights_ = readKbdBacklights();
        kbdSavedPercent_ = kbdBacklight_.percent;
    }
    activePlugin_ = plugins_.findByPageId(page_->id);
    if (activePlugin_) activePlugin_->onPageEnter();
    if (page_ && page_->id == "lock") {  // asked afresh
        lockQueried_ = false; gdmConfirm_ = false; lockNote_.clear();
        fpQueried_ = false; fpPicking_ = false; fpConfirm_.clear(); fpMsg_.clear(); fpEnrolling_.clear();
    }
    if (page_->id == "pointer" || page_->id == "desktop") refreshPointerPrefs();
    if (page_->id == "keys") refreshShortcuts(), refreshPointerPrefs();
    if (page_->id == "desktop") trayStore_.load();
    if (page_->id == "notifications" && notifyStore_.reloadIfChanged()) dirty_ = true;
    if (page_->id == "assign_workspaces") refreshWorkspaceAssignments();
    if (page_->id == "app_menus") refreshRunningWindows();
    if (page_->id == "agent") agentShown();
    if (page_->id == "accessibility") refreshShortcuts(), refreshPointerPrefs(), speechShown();
    if (page_->id == "speech") speechShown();
    else agentKey_.clear(monoMs());
    if (page_->id == "sound") refreshSpatial();
    if (page_->id == "signin") signin_ = {}, lockQueried_ = false, gdmConfirm_ = false;
    if (page_->id == "capture") refreshCapture(), captureNote_.clear();
    if (page_->id == "permissions") refreshPermissions();
    netBroker_.show(page_->id == "system_network"), netClear_ = false, snEditing_.clear();
    desktopPageShown(page_->id == "desktop");
    passwordSsid_.clear(); password_.clear(monoMs());
    netCfgPath_.clear(); netCfgDevicePath_.clear(); netCfgError_.clear(); netForgetConfirm_.clear(); netFieldKey_.clear();
    if (focus_ >= 2) focus(0);
    scrollTarget_ = scrollValue_ = maxScroll_ = contentH_ = 0; velocity_ = 0; ui_.snap("scroll", 0);
    if (nav_) nav_->restart("content");
    if (record) {
        if (!history_.empty()) history_.resize(historyIndex_ + 1);
        if (history_.empty() || history_.back() != target) history_.push_back(target);
        historyIndex_ = history_.size() - 1;
    }
    if (words(query_.text).empty()) for (const auto &g : groups()) for (const auto &p : g.pages) if (&p == page_) expanded_[g.id] = true;
    if (page_->id == "wifi") { send({Command::WifiList, {}, {}, 0, true}); nextWifi_ = monoMs() + 90000; }
    settingsd_.wantEnergy(page_->id == "battery");  // its state comes every 5 s: only while the page shows
    if (page_->id == "battery") nextEnergyHistory_ = 0;  // readings at once; the draft restarts from the saved steps
    if (page_->id == "bluetooth") {
        send({Command::BtScan, {}, {}, 0, true});
        nextBtPing_ = monoMs() + 5000;
        if (status_.bluetooth.powered) {
            notify({
                .kind = Notice::Info,
                .text = "Scanning for nearby devices in pairing mode…",
                .action = "Stop",
                .invoke = [this] {
                    send({Command::BtScan, {}, {}, 0, false});
                    dismissNoticeTag("bt_scanning");
                },
                .persistent = true,
                .tag = "bt_scanning"
            });
        }
    }
    dirty_ = true;
}
void App::history(int delta) {
    const auto n = static_cast<int64_t>(historyIndex_) + delta;
    if (n < 0 || n >= static_cast<int64_t>(history_.size())) return;
    historyIndex_ = size_t(n); navigate(history_[historyIndex_], false);
}
void App::jump(const std::string &section) {
    if (const auto it = sectionY_.find(section); it != sectionY_.end()) scrollTarget_ = std::clamp(it->second, 0.f, maxScroll_);
    else pendingSection_ = section;
    velocity_ = 0; lastScroll_ = monoMs(); dirty_ = true;
}
uint32_t App::edges() const {
    return 0;
}
void App::cursor() {
    uint32_t shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
    switch (edges()) {
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP: case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE; break;
    case XDG_TOPLEVEL_RESIZE_EDGE_LEFT: case XDG_TOPLEVEL_RESIZE_EDGE_RIGHT: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE; break;
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT: case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE; break;
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT: case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT: shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE; break;
    default:
        if (ui_.over("search") || ui_.over("password") || ui_.over("assign/app") || ui_.over("assign/title") || ui_.over("capture/path") || ui_.over("term/grid") || ui_.over().rfind("net/field/", 0) == 0) shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT;
        else if (!ui_.over().empty() && ui_.hovered(ui_.over()) && !ui_.over("scrollbar")) shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER;
    }
    input_.cursor(shape);
}
void App::onMotion(double x, double y, bool fromPointer) {
    if (fromPointer && Ui::setTouchOnly(false)) dirty_ = true;
    const double prevPx = px_;
    px_ = x; py_ = y; dirty_ |= ui_.pointerMove(x, y);
    if (fromPointer) {
        const float guardW = std::max(kSidebarRail, sidebarW_);
        if (sidebarSuppressHover_ && (prevPx >= guardW || px_ >= guardW || py_ < kTitlebarH || py_ >= wl_.height)) sidebarSuppressHover_ = false;
        const bool hover = !sidebarOpen_ && !sidebarSuppressHover_ && px_ >= 0 && px_ < sidebarW_ && py_ >= kTitlebarH && py_ < wl_.height;
        if (hover != sidebarHover_) { sidebarHover_ = hover; dirty_ = true; }
    }
    const auto e = ui_.drag();
    std::string tail;
    if (e.is("scrollbar")) {
        const float thumb = std::max(32.f, e.h * e.h / std::max(e.h, contentH_));
        scrollTarget_ = std::clamp((e.y - thumb / 2) / std::max(1.f, e.h - thumb) * maxScroll_, 0.f, maxScroll_);
        ui_.snap("scroll", scrollTarget_); dirty_ = true; lastScroll_ = monoMs();
    } else if (term_ && ui_.pressed("term/grid")) {
        term_->drag(float(x) - termGrid_.x, float(y) - termGrid_.y);
        dirty_ = true;
    } else if (activePlugin_ && activePlugin_->handleSliderDrag(e.id, e.ratio())) {
        pluginDragId_ = e.id;
        dirty_ = true;
    } else if (e.under("appear/slider/", &tail)) {
        appearDragKey_ = tail;
        updateAppearSliderDraft(tail, kit::sliderValue(e, appearSliderRange(tail)));
        dirty_ = true;
    } else if (e.under("cursor/slider/", &tail)) {
        cursorDragKey_ = tail;
        updateCursorSliderDraft(tail, kit::sliderValue(e, cursorSliderRange(tail)));
        dirty_ = true;
    } else if (e.under("win/slider/", &tail)) {
        winDragKey_ = tail;
        updateWinSliderDraft(tail, kit::sliderValue(e, winSliderRange(tail)));
        pushWindowsToCompositor();
        dirty_ = true;
    } else if (e.under("display/slider/", &tail)) {
        displayDragKey_ = tail;
        updateDisplaySliderDraft(tail, kit::sliderValue(e, displaySliderRange(tail)));
        if (tail != "scale" && tail.rfind("bright/", 0) != 0) pushDisplayToCompositor();
        dirty_ = true;
    } else if (e.under("desktop/slider/", &tail)) {
        desktopSlider(tail, e);
    } else if (plugUi_ && plugUi_->event(e)) {
    } else if (pkgSlider(e, false)) {
    } else if (e.under("ptr/slider/", &tail)) {
        dragPointerSlider(tail, e);
    } else if (e.under("battery/energy/slider/", &tail) && tail.find("/tick/") == std::string::npos) {
        dragEnergySlider(tail, e, false);
    }
    if (fromPointer) cursor();
}
kit::TouchHand::Grab App::touchGrabAt(double x, double y) const {
    auto &ui = const_cast<kit::Ui &>(ui_);
    ui.pointerMove(x, y);
    const bool isTitle = ui.over("titlebar") || ui.over("side/drag");
    const auto kind = ui.touchGrabAt(x, y, 0);
    ui.pointerLeave();
    if (isTitle) return kit::TouchHand::Grab::TitleBar;
    if (kind == Ui::TouchArea::Sideways) return kit::TouchHand::Grab::Sideways;
    if (kind == Ui::TouchArea::Any) return kit::TouchHand::Grab::Any;
    return kit::TouchHand::Grab::No;
}
void App::applyTouch(const kit::TouchHand::Out &actions) {
    for (const auto &a : actions) {
        switch (a.kind) {
        case kit::TouchHand::Action::Tap:
            px_ = a.x; py_ = a.y;
            ui_.pointerMove(a.x, a.y);
            onButton(Ui::kLeftButton, true, a.serial);
            onButton(Ui::kLeftButton, false, a.serial);
            ui_.pointerLeave();
            break;
        case kit::TouchHand::Action::RightClick:
            px_ = a.x; py_ = a.y;
            ui_.pointerMove(a.x, a.y);
            onButton(Ui::kRightButton, true, a.serial);
            onButton(Ui::kRightButton, false, a.serial);
            ui_.pointerLeave();
            break;
        case kit::TouchHand::Action::DragStart:
            if (a.titleBar) {
                touchDragging_ = false;
                wl_.move(a.serial);
            } else {
                touchDragging_ = true;
                px_ = a.fromX; py_ = a.fromY;
                ui_.pointerMove(a.fromX, a.fromY);
                onButton(Ui::kLeftButton, true, a.serial);
                onMotion(a.x, a.y, false);
            }
            break;
        case kit::TouchHand::Action::DragMove:
            if (touchDragging_) onMotion(a.x, a.y, false);
            break;
        case kit::TouchHand::Action::DragEnd:
            if (touchDragging_) {
                touchDragging_ = false;
                if (a.cancelled) {
                    ui_.cancelPress();
                } else {
                    onMotion(a.x, a.y, false);
                    onButton(Ui::kLeftButton, false, 0);
                }
                ui_.pointerLeave();
                dirty_ = true;
            }
            break;
        case kit::TouchHand::Action::Scroll:
            px_ = a.x; py_ = a.y;
            ui_.pointerMove(a.x, a.y);
            scroll(a.dy, 0, WL_POINTER_AXIS_SOURCE_FINGER, false);
            samples_.clear();  // TouchHand drives the fling glide
            ui_.pointerLeave();
            break;
        case kit::TouchHand::Action::ScrollStop:
            samples_.clear();
            lastScroll_ = monoMs();
            dirty_ = true;
            break;
        case kit::TouchHand::Action::PinchBegin:
        case kit::TouchHand::Action::PinchUpdate:
        case kit::TouchHand::Action::PinchEnd:
            break;
        }
    }
}
void App::onButton(uint32_t b, bool down, uint32_t serial) {
    dirty_ = true;
    if (down && b == 0x113) { history(-1); return; }
    if (down && b == 0x114) { history(1); return; }
    if (down && b == Ui::kLeftButton && !access_->acting() && edges()) { wl_.resize(serial, edges()); return; }
    const auto e = down ? ui_.press(b) : ui_.release(b);
    if (down && !e.under("term/")) termFocus_ = false;
    if (termButton(e, b, down)) return;
    if (plugUi_) {  // a plugin's own page: its controls, and its field lets go of the keyboard for a press elsewhere
        if (plugUi_->event(e)) { if (down) focus(0); return; }
        if (down) plugUi_->stopTyping();
    }
    if (down) {
        if (e.is("titlebar") || e.is("side/drag")) {
            const auto now = monoMs();
            if (now - lastClick_ < 350) { wl_.maximize(); lastClick_ = 0; }
            else { wl_.move(serial); lastClick_ = now; }
            ui_.release(b); return;
        }
        if (e.is("search") || e.is("password") || e.is("win/appId") || e.is("ime/search") || e.is("ime/add") || e.is("keys/cmd") || e.is("lock/pin") ||
            e.is("lock/pw") || e.is("assign/app") || e.is("assign/title") || e.is("capture/path")) {
            const bool secret = e.is("password") || e.is("lock/pin") || e.is("lock/pw");
            const int nf = e.is("password") ? 2 : e.is("lock/pin") ? 9 : e.is("lock/pw") ? 10 : e.is("win/appId") ? 3 : e.is("ime/search") ? 4 : e.is("ime/add") ? 5 : e.is("keys/cmd") ? 6 : e.is("assign/app") ? 12 : e.is("assign/title") ? 13 : e.is("capture/path") ? 14 : 1;
            focus(nf);
            auto &edit = editFor(nf);
            edit.all = false; edit.cursor = 0;
            std::string prefix;
            const float at = std::max(0.f, e.x - (secret ? 12 : 40));
            for (size_t i = 0; i < edit.text.size();) {
                size_t end = i + 1;
                while (end < edit.text.size() && (static_cast<unsigned char>(edit.text[end]) & 0xc0) == 0x80) ++end;
                const auto next = prefix + (secret ? "•" : edit.text.substr(i, end - i));
                if (textWidth(ui_, next, type::bodyMedium) > at) break;
                prefix = next; edit.cursor = end; i = end;
            }
            syncText();
        } else if (pkgTextPress(e) || netFieldPress(e)) {
        } else if (!e.is("search/clear") && !e.is("win/appId/clear") && !e.is("ime/search/clear") && !e.is("ime/add/clear") &&
                   !e.is("assign/app/clear") && !e.is("assign/title/clear") && !e.is("capture/path/clear")) focus(0);
        if (e.is("scrollbar")) {
            const float thumb = std::max(32.f, e.h * e.h / std::max(e.h, contentH_));
            scrollTarget_ = std::clamp((e.y - thumb / 2) / std::max(1.f, e.h - thumb) * maxScroll_, 0.f, maxScroll_);
            velocity_ = 0; ui_.snap("scroll", scrollTarget_); lastScroll_ = monoMs();
        }
        std::string tail;
        if (activePlugin_ && activePlugin_->handleSliderDrag(e.id, e.ratio())) {
            pluginDragId_ = e.id;
        } else if (e.under("appear/slider/", &tail) && tail.find("/tick/") == std::string::npos) {
            appearDragKey_ = tail;
            updateAppearSliderDraft(tail, kit::sliderValue(e, appearSliderRange(tail)));
        } else if (e.under("cursor/slider/", &tail) && tail.find("/tick/") == std::string::npos) {
            cursorDragKey_ = tail;
            updateCursorSliderDraft(tail, kit::sliderValue(e, cursorSliderRange(tail)));
        } else if (e.under("win/slider/", &tail) && tail.find("/tick/") == std::string::npos) {
            winDragKey_ = tail;
            updateWinSliderDraft(tail, kit::sliderValue(e, winSliderRange(tail)));
        } else if (e.under("ptr/slider/", &tail) && tail.find("/tick/") == std::string::npos) {
            dragPointerSlider(tail, e);
        } else if (e.under("display/slider/", &tail) && tail.find("/tick/") == std::string::npos) {
            displayDragKey_ = tail;
            updateDisplaySliderDraft(tail, kit::sliderValue(e, displaySliderRange(tail)));
            if (tail != "scale" && tail.rfind("bright/", 0) != 0) pushDisplayToCompositor();
        } else if (e.under("battery/energy/slider/", &tail) && tail.find("/tick/") == std::string::npos) {
            dragEnergySlider(tail, e, false);
        } else if (activePlugin_ && activePlugin_->handleSliderDrag(e.id, e.ratio())) {
            pluginDragId_ = e.id;
        } else if (e.under("desktop/slider/", &tail) && tail.find("/tick/") == std::string::npos) {
            desktopSlider(tail, e);
        } else if (soundSlider(e, false)) {
        } else if (speechSlider(e, false)) {
        } else pkgSlider(e, false);
    } else {
        std::string tail;
        if (e.kind == Event::Release && !pluginDragId_.empty() && activePlugin_ && activePlugin_->handleSliderCommit(pluginDragId_, e.ratio())) {
            pluginDragId_.clear();
        } else if (e.kind == Event::Release && e.under("appear/slider/", &tail)) {
            commitAppearSlider(tail, kit::sliderValue(e, appearSliderRange(tail)));
            appearDragKey_.clear();
        } else if (e.kind == Event::Release && e.under("cursor/slider/", &tail)) {
            commitCursorSlider(tail, kit::sliderValue(e, cursorSliderRange(tail)));
            cursorDragKey_.clear();
        } else if (e.kind == Event::Release && e.under("win/btn/")) {
            windowButtonsEvent(e);
        } else if (e.kind == Event::Release && e.under("win/slider/", &tail)) {
            commitWinSlider(tail, kit::sliderValue(e, winSliderRange(tail)));
            winDragKey_.clear();
        } else if (e.kind == Event::Release && e.under("ptr/slider/", &tail)) {
            if (tail.find("/tick/") == std::string::npos) dragPointerSlider(tail, e);
            pointerDragKey_.clear();
        } else if (e.kind == Event::Release && e.under("display/slider/", &tail)) {
            commitDisplaySlider(tail, kit::sliderValue(e, displaySliderRange(tail)));
            displayDragKey_.clear();
        } else if (e.kind == Event::Release && e.under("display/arrange/", &tail)) {
            commitArrangement();  // pages/display.cpp
        } else if (e.kind == Event::Release && e.under("battery/energy/slider/", &tail)) {
            if (tail.find("/tick/") == std::string::npos) dragEnergySlider(tail, e, true);
            energyDragKey_.clear();
        } else if (e.kind == Event::Release && e.under("desktop/slider/", &tail)) {
            desktopDragKey_.clear();
        } else if (e.kind == Event::Release && soundSlider(e, true)) {
        } else if (e.kind == Event::Release && speechSlider(e, true)) {
        } else if (e.kind == Event::Release && pkgSlider(e, true)) {
        } else {
            soundDragId_.clear();
            pkgDrag_.clear();
            pluginDragId_.clear();
            pointerDragKey_.clear();
            energyDragKey_.clear();
            if (!appearDragKey_.empty()) {
                appearDragKey_.clear();
                appearCfg_ = appearSaved_;
                syncAppearanceHsv();
            }
            if (!winDragKey_.empty()) {
                winDragKey_.clear();
                appearCfg_ = appearSaved_;
                pushWindowsToCompositor();
                pushLens(true);
            }
            if (!displayDragKey_.empty()) {
                const std::string prevDrag = displayDragKey_;
                displayDragKey_.clear();
                displayCfg_ = displaySaved_;
                if (prevDrag.rfind("bright/", 0) == 0) refreshBrightness(false);  // where it was left
                else if (prevDrag == "scale") sendWmScale(displayCfg_.scale);
                else pushDisplayToCompositor();
            }
            desktopDragKey_.clear();
        }
    }
    if (e.kind == Event::Click) event(e);
}
void App::event(const Event &e) {
    std::string tail;
    if (e.is("page/plugins")) pkgDetail_.clear();  // the sidebar's Plugins: the list, not the last details
    if (e.is("search/clear")) { query_.clear(monoMs()); searchIndex_ = 0; focus(1); }
    else if (e.under("group/", &tail)) expanded_[tail] = !expanded_[tail];
    else if (e.under("page/", &tail)) navigate(tail);
    else if (e.under("section/", &tail)) jump(tail);
    else if (e.is("back")) history(-1);
    else if (e.is("forward")) history(1);
    else if (e.is("sidebar/close")) {
        if (sidebarOpen_) { sidebarOpen_ = false; sidebarHover_ = false; sidebarSuppressHover_ = true; }
        else { sidebarOpen_ = true; sidebarHover_ = false; sidebarSuppressHover_ = false; }
    } else if (e.is("sidebar/open")) { sidebarOpen_ = true; sidebarHover_ = false; sidebarSuppressHover_ = false; }
    else if (e.is("minimize")) xdg_toplevel_set_minimized(wl_.toplevel);
    else if (e.is("maximize")) wl_.maximize();
    else if (e.is("close")) wl_.running = false;
    else if (e.is("notice/tray/clear")) { notices_.clearDismissible(); armNoticeTimer(); dirty_ = true; }
    else if (e.under("notice/close/", &tail)) dismiss(std::strtoull(tail.c_str(), nullptr, 10));
    else if (e.under("notice/action/", &tail)) {
        const uint64_t nid = std::strtoull(tail.c_str(), nullptr, 10);
        for (const auto &it : notices_.items()) {
            if (it.id == nid) {
                auto action = it.notice.invoke;
                if (!it.notice.persistent) dismiss(nid);
                if (action) action();
                break;
            }
        }
    }
    else if (wifiEvent(e)) {}
    else if (screenTimeEvent(e)) {}
    else if (diskCleanupEvent(e)) {}
    else if (e.is("data/range/1")) dataRange_ = "1";
    else if (e.is("data/range/7")) dataRange_ = "7";
    else if (e.is("data/range/30")) dataRange_ = "30";
    else if (e.is("data/clear")) {
        if (!readOnly_) {
            netUsage_.clear();
            notify({Notice::Info, "Cleared network data usage history."});
        }
    }
    else if (e.is("bt/power")) {
        const bool next = !status_.bluetooth.powered;
        if (!next) {
            send({Command::BtScan, {}, {}, 0, false});
            dismissNoticeTag("bt_scanning");
        }
        send({Command::BtPower, {}, {}, 0, next});
        if (next && page_->id == "bluetooth") {
            send({Command::BtScan, {}, {}, 0, true});
            nextBtPing_ = monoMs() + 5000;
            notify({
                .kind = Notice::Info,
                .text = "Scanning for nearby devices in pairing mode…",
                .action = "Stop",
                .invoke = [this] {
                    send({Command::BtScan, {}, {}, 0, false});
                    dismissNoticeTag("bt_scanning");
                },
                .persistent = true,
                .tag = "bt_scanning"
            });
        }
    }
    else if (e.is("bt/scan") || e.is("bt/scan/toggle")) {
        const bool next = !status_.bluetooth.discovering;
        send({Command::BtScan, {}, {}, 0, next});
        if (next) {
            nextBtPing_ = monoMs() + 5000;
            notify({
                .kind = Notice::Info,
                .text = "Scanning for nearby devices in pairing mode…",
                .action = "Stop",
                .invoke = [this] {
                    send({Command::BtScan, {}, {}, 0, false});
                    dismissNoticeTag("bt_scanning");
                },
                .persistent = true,
                .tag = "bt_scanning"
            });
        } else {
            dismissNoticeTag("bt_scanning");
        }
    }
    else if (e.under("bt/dev/pair/", &tail)) {
        send({Command::BtPair, tail});
    } else if (e.under("bt/dev/cancel/", &tail)) {
        send({Command::BtPairReject, tail});
    } else if (e.is("bt/dialog/pair/cancel") || e.is("bt/pair/cancel") || e.is("bt/pair/reject")) {
        if (status_.bluetooth.pairingRequest.active) {
            send({Command::BtPairReject, status_.bluetooth.pairingRequest.path});
            status_.bluetooth.pairingRequest.active = false;
        }
        password_.clear(monoMs());
        focus(0);
        dirty_ = true;
    } else if (e.is("bt/dialog/pair/ok") || e.is("bt/dialog/pair/confirm") || e.is("bt/pair/ok") || e.is("bt/pair/confirm") || e.is("bt/pair/accept")) {
        if (status_.bluetooth.pairingRequest.active) {
            send({Command::BtPairAccept, status_.bluetooth.pairingRequest.path, password_.text});
            status_.bluetooth.pairingRequest.active = false;
        }
        password_.clear(monoMs());
        focus(0);
        dirty_ = true;
    } else if (e.under("bt/forget/prompt/", &tail)) {
        forgetPath_ = tail;
        forgetName_ = "Bluetooth device";
        for (const auto &d : status_.bluetooth.devices) {
            if (d.path == tail) {
                forgetName_ = d.name;
                break;
            }
        }
        dirty_ = true;
    } else if (e.is("bt/forget/confirm")) {
        if (!forgetPath_.empty()) {
            send({Command::BtForget, forgetPath_});
            forgetPath_.clear();
            forgetName_.clear();
            dirty_ = true;
        }
    } else if (e.is("bt/forget/cancel")) {
        forgetPath_.clear();
        forgetName_.clear();
        dirty_ = true;
    } else if (e.is("bt/overlay/scrim")) {
        if (!forgetPath_.empty()) {
            forgetPath_.clear();
            forgetName_.clear();
            dirty_ = true;
        } else if (status_.bluetooth.pairingRequest.active) {
            send({Command::BtPairReject, status_.bluetooth.pairingRequest.path});
            status_.bluetooth.pairingRequest.active = false;
            password_.clear(monoMs());
            focus(0);
            dirty_ = true;
        }
    } else if (e.is("bt/overlay/dialog")) {
        // Intercepted to prevent scrim dismiss
    } else if (e.under("bt/forget/", &tail)) {
        event({Event::Click, "bt/forget/prompt/" + tail});
    } else if (e.under("bt/device/", &tail)) {
        for (const auto &d : status_.bluetooth.devices) if (d.path == tail && d.state.empty()) send({d.connected ? Command::BtDisconnect : Command::BtConnect, d.path});
    } else if (e.is("loc/toggle") || e.is("loc/toggle/switch")) {
        send({Command::LocationEnable, {}, {}, 0, !status_.location.enabled});
    } else if (e.is("loc/coarse") || e.is("loc/coarse/switch")) {
        send({Command::LocationCoarseEnable, {}, {}, 0, !status_.location.coarseEnabled});
    } else if (e.is("loc/fine") || e.is("loc/fine/switch")) {
        if (status_.location.gps.present) {
            send({Command::LocationFineEnable, {}, {}, 0, !status_.location.gps.enabled});
        }
    } else if (e.is("loc/refresh")) {
        send({Command::LocationRefresh});
    } else if (e.under("loc/map/", &tail)) {
        if (!readOnly_) {
            mapProviderId_ = stillwater::util::findMapProvider(tail).id;
            stillwater::util::saveSystemMapProvider(mapProviderId_);
            mapBatchKey_.clear();
            mapTiles_.clear();
            mapTilesFailed_.clear();
            dirty_ = true;
        }
    }
    else if (e.under("startup/sw/", &tail) || e.under("startup/row/", &tail)) {
        const auto &st = settingsd_.startup();
        for (const auto &e2 : st.entries) if (e2.id == tail) {
            if (!readOnly_) settingsd_.startupDo("enable " + tail + (e2.enabled ? " off" : " on"), "Startup apps");
            dirty_ = true;
            break;
        }
    }
    else if (e.is("opt/files/select") || e.is("opt/files/select/sw")) {
        if (!readOnly_) { auto p = files::Prefs::load(); p.toggleSelect = !p.toggleSelect; p.save(); }
        dirty_ = true;
    }
    else if (e.is("calendar/add")) {
        if (!readOnly_) addCalendarFeed();
        else { /* read-only */ }
    }
    else if (e.under("calendar/sw/", &tail)) {
        if (!readOnly_) toggleCalendarFeed(std::atoi(tail.c_str()));
    }
    else if (e.under("calendar/del/", &tail)) {
        if (!readOnly_) removeCalendarFeed(std::atoi(tail.c_str()));
    }
    else if (e.under("desktop/") && desktopClick(e)) {}
    else if (activePlugin_ && activePlugin_->handleEvent(e)) {}
    else if (e.under("appear/slider/", &tail)) {
        if (const size_t tk = tail.find("/tick/"); tk != std::string::npos) {
            char *end = nullptr;
            const float val = std::strtof(tail.substr(tk + 6).c_str(), &end);
            if (end && *end == '\0') commitAppearSlider(tail.substr(0, tk), val);
        }
    } else if (e.under("timer/", &tail)) {
        openTimerEditor(tail);
    } else if (styleEvent(e)) {
    } else if (lockEvent(e)) {
    } else if (cursorEvent(e)) {
    } else if (languageEvent(e)) {
    } else if (imeEvent(e)) {
    } else if (pointerEvent(e)) {
    } else if (keysEvent(e)) {
    } else if (captureEvent(e)) {
    } else if (systemNetworkEvent(e)) {
    } else if (permissionsEvent(e)) {
    } else if (timerEvent(e)) {
    } else if (timeEvent(e)) {
    } else if (pkgEvent(e)) {
    } else if (pluginsEvent(e)) {
    } else if (trayEvent(e)) {
    } else if (notificationsEvent(e)) {
    } else if (batteryEvent(e)) {
    } else if (e.under("appear/dark/", &tail)) {
        // The compositor's flag: SET_DARK (applyDesktopDarkMode); myshell-settingsd then
        // brings app_theme.json and the shell's cached flag along.
        appearCfg_.isDarkMode = (tail == "1");
        colorEditDark_ = appearCfg_.isDarkMode;
        syncAppearanceHsv();
        saveAppearanceNow(true, false);
    } else if (e.under("appear/seed/", &tail)) {
        appearCfg_.seedFromWallpaper = false;
        appearCfg_.seedColor = tail;
        appearCfg_.colorOverridesLight.clear();
        appearCfg_.colorOverridesDark.clear();
        syncAppearanceHsv();
        saveAppearanceNow();
    } else if (e.under("appear/variant/", &tail)) {
        appearCfg_.paletteVariant = std::clamp(std::atoi(tail.c_str()), 0, 4);
        appearCfg_.colorOverridesLight.clear();
        appearCfg_.colorOverridesDark.clear();
        syncAppearanceHsv();
        saveAppearanceNow();
    } else if (e.is("appear/seedWall")) {
        if (!appearCfg_.wallpaperSeedColor.empty()) {
            appearCfg_.seedFromWallpaper = !appearCfg_.seedFromWallpaper;
            appearCfg_.colorOverridesLight.clear();
            appearCfg_.colorOverridesDark.clear();
            syncAppearanceHsv();
            saveAppearanceNow();
        }
    } else if (e.under("appear/colorTab/", &tail)) {
        colorEditDark_ = (tail == "dark");
        syncAppearanceHsv();
    } else if (e.under("appear/role/", &tail)) {
        colorRole_ = tail;
        colorSurface_.clear();
        syncAppearanceHsv();
    } else if (e.under("appear/pv/", &tail)) {
        if (const size_t sl = tail.find('/'); sl != std::string::npos) {
            const std::string rest = tail.substr(sl + 1);
            if (const size_t bar = rest.find('|'); bar != std::string::npos) {
                colorRole_ = rest.substr(0, bar);
                colorSurface_ = rest.substr(bar + 1);
            } else {
                colorRole_ = rest;
                colorSurface_.clear();
            }
            syncAppearanceHsv();
        }
    } else if (e.is("appear/resetRole")) {
        (colorEditDark_ ? appearCfg_.colorOverridesDark : appearCfg_.colorOverridesLight).erase(colorRole_);
        syncAppearanceHsv();
        saveAppearanceNow();
    } else if (e.is("appear/resetMode")) {
        (colorEditDark_ ? appearCfg_.colorOverridesDark : appearCfg_.colorOverridesLight).clear();
        syncAppearanceHsv();
        saveAppearanceNow();
    } else if (e.is("exp/damage") || e.is("exp/damage/sw")) {
        appearCfg_.experimentalDamageOverlay = !appearCfg_.experimentalDamageOverlay;
        saveAppearanceNow();
    } else if (e.is("exp/boxes") || e.is("exp/boxes/sw")) {
        appearCfg_.experimentalBlurBoxes = !appearCfg_.experimentalBlurBoxes;
        saveAppearanceNow();
    } else if (e.under("exp/trace/record/", &tail)) {
        const double secs = tail == "1" ? 1.0 : tail == "10" ? 10.0 : 3.0;
        if (startBlurTrace(secs)) {
            blurTrace_ = BlurTrace{.state = "recording", .secs = secs, .leftMs = uint64_t(secs * 1000)};
            blurTraceAt_ = monoMs() + uint64_t(secs * 1000) + 150;
        } else {
            blurTrace_ = BlurTrace{.state = "unreachable"};
        }
        dirty_ = true;
    } else if (e.is("exp/trace/copy")) {
        copyBlurTrace();
    } else if (e.under("exp/trace/view/", &tail)) {
        blurTraceCalls_ = tail == "calls";
        dirty_ = true;
    } else if (e.under("appear/surfAuto/", &tail)) {
        if (appearCfg_.surfaceOpacity.contains(tail)) appearCfg_.surfaceOpacity.erase(tail);
        else appearCfg_.surfaceOpacity[tail] = int(std::lround(effectiveSurfaceOpacity(appearCfg_, tail) * 100.0));
        saveAppearanceNow();
    } else if (e.is("appear/surfResetAll")) {
        appearCfg_.surfaceOpacity.clear();
        saveAppearanceNow();
    } else if (e.is("appear/wpClear")) {
        appearCfg_.wallpaperPath.clear();
        saveAppearanceNow();
        std::string activeWall = appearCfg_.isDarkMode ? appearCfg_.darkWallpaperPath : "";
        sendWmWallpaper(activeWall);
        notify({Notice::Info, "Default wallpaper cleared"});
        dirty_ = true;
    } else if (e.is("appear/dwpClear")) {
        appearCfg_.darkWallpaperPath.clear();
        saveAppearanceNow();
        std::string activeWall = appearCfg_.wallpaperPath;
        sendWmWallpaper(activeWall);
        notify({Notice::Info, "Dark mode wallpaper cleared"});
        dirty_ = true;
    } else if (e.is("appear/wpGenerate")) {
        // The generator's own window: it previews at the monitor's size and, when saved, sets
        // both wallpapers itself (app_theme.json and the shell's INI, which this page reloads).
        if (openWallpaperGenerator()) notify({Notice::Info, "Opening the wallpaper generator"});
        else notify({Notice::Error, "The wallpaper generator isn't installed"});
    } else if (e.is("appear/wpChoose") || e.is("appear/wpTile")) {
        openWallpaperChooser(false);
    } else if (e.is("appear/dwpChoose") || e.is("appear/dwpTile")) {
        openWallpaperChooser(true);
    } else if (e.under("appear/preset/", &tail)) {
        try {
            size_t idx = std::stoul(tail);
            if (idx < wpPresets_.size()) {
                const auto &p = wpPresets_[idx];
                appearCfg_.wallpaperPath = p.path;
                if (!p.darkPath.empty()) {
                    appearCfg_.darkWallpaperPath = p.darkPath;
                } else {
                    appearCfg_.darkWallpaperPath.clear();
                }
                auto img = getWallpaperThumb(p.path, 320, 180);
                if (!img) img = loadFileImage(p.path);
                if (img) {
                    std::string seed = extractWallpaperSeed(img);
                    if (!seed.empty()) {
                        appearCfg_.wallpaperSeedColor = seed;
                        if (appearCfg_.seedFromWallpaper) {
                            appearCfg_.seedColor = seed;
                            syncAppearanceHsv();
                        }
                    }
                }
                saveAppearanceNow();
                std::string activeWall = (appearCfg_.isDarkMode && !appearCfg_.darkWallpaperPath.empty())
                    ? appearCfg_.darkWallpaperPath : appearCfg_.wallpaperPath;
                sendWmWallpaper(activeWall);
                notify({Notice::Success, "Wallpaper set to " + p.name});
                dirty_ = true;
            }
        } catch (...) {}
    } else if (windowButtonsEvent(e)) {
    } else if (e.under("win/slider/", &tail)) {
        if (const size_t tk = tail.find("/tick/"); tk != std::string::npos) {
            char *end = nullptr;
            const float val = std::strtof(tail.substr(tk + 6).c_str(), &end);
            if (end && *end == '\0') commitWinSlider(tail.substr(0, tk), val);
        }
    } else if (e.under("win/bloomTab/", &tail)) {
        const bool targetDark = (tail == "dark");
        if (!bloomPreviewActive_) {
            bloomSavedDark_ = appearCfg_.isDarkMode;
            bloomPreviewActive_ = true;
        }
        bloomTabDark_ = targetDark;
        if (!readOnly_) {
            appearCfg_.isDarkMode = targetDark;
            colorEditDark_ = targetDark;
            syncAppearanceHsv();
            saveAppearanceNow(true, false);
        } else {
            notify({Notice::Info, "Read-only mode: previewing " + std::string(targetDark ? "dark" : "light") + " edge bloom settings without switching the system theme."});
        }
    } else if (e.is("win/bloomAllSides")) {
        appearCfg_.bloomAllSides = !appearCfg_.bloomAllSides;
        saveAppearanceNow();
    } else if (e.is("win/lensRgbSplit")) {
        appearCfg_.lensRgbSplit = !appearCfg_.lensRgbSplit;
        saveAppearanceNow();
        pushLens(true);
    } else if (e.under("win/blur/", &tail)) {
        if (tail == "windows") appearCfg_.blurWindows = !appearCfg_.blurWindows;
        else if (tail == "popouts") appearCfg_.blurPopouts = !appearCfg_.blurPopouts;
        else if (tail == "dock") appearCfg_.blurDock = !appearCfg_.blurDock;
        else if (tail == "bar") appearCfg_.blurBar = !appearCfg_.blurBar;
        saveAppearanceNow();
    } else if (e.under("win/passes/", &tail)) {
        appearCfg_.blurPasses = std::clamp(std::atoi(tail.c_str()), 1, 4);
        saveAppearanceNow();
    } else if (e.under("win/glass/", &tail)) {
        if (tail == "droplet" || tail == "islands" || tail == "sheet") {
            appearCfg_.glassStyle = tail;
            saveAppearanceNow();
        }
    } else if (e.under("win/ruleBlur/", &tail)) {
        const size_t idx = size_t(std::atoi(tail.c_str()));
        if (idx < appearCfg_.windowRules.size()) {
            appearCfg_.windowRules[idx].blur = !appearCfg_.windowRules[idx].blur;
            saveAppearanceNow();
        }
    } else if (e.under("win/ruleAppBlur/", &tail)) {
        const size_t idx = size_t(std::atoi(tail.c_str()));
        if (idx < appearCfg_.windowRules.size() && !appearCfg_.windowRules[idx].blur) {
            appearCfg_.windowRules[idx].appBlur = !appearCfg_.windowRules[idx].appBlur;
            saveAppearanceNow();
        }
    } else if (e.under("win/ruleDel/", &tail)) {
        const size_t idx = size_t(std::atoi(tail.c_str()));
        if (idx < appearCfg_.windowRules.size()) {
            appearCfg_.windowRules.erase(appearCfg_.windowRules.begin() + ptrdiff_t(idx));
            saveAppearanceNow();
        }
    } else if (e.is("win/appId/clear")) {
        appIdEdit_.clear(monoMs());
        focus(3);
    } else if (e.is("win/ruleAdd")) {
        std::string id = appIdEdit_.text;
        while (!id.empty() && id.front() == ' ') id.erase(0, 1);
        while (!id.empty() && id.back() == ' ') id.pop_back();
        if (!id.empty()) {
            auto lowerStr = [](std::string s) {
                for (char &ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
                return s;
            };
            const std::string want = lowerStr(id);
            bool found = false;
            for (auto &r : appearCfg_.windowRules) {
                if (lowerStr(r.appId) == want) {
                    r.blur = true;
                    r.opacity = 90;
                    found = true;
                    break;
                }
            }
            if (!found) appearCfg_.windowRules.push_back({id, true, 90, 0, true});
            appIdEdit_.clear(monoMs());
            focus(0);
            saveAppearanceNow();
        }
    } else if (e.under("display/slider/", &tail)) {
        if (const size_t tk = tail.find("/tick/"); tk != std::string::npos) {
            char *end = nullptr;
            const float val = std::strtof(tail.substr(tk + 6).c_str(), &end);
            if (end && *end == '\0') commitDisplaySlider(tail.substr(0, tk), val);
        }
    } else if (e.is("display/invertColors") || e.is("display/invertColors/sw")) {
        if (MonitorInfo *m = activeMonitor()) {
            if (m->colorSupported && sendWmMonitorColor(m->name, m->colorTemperatureK, m->contrastPct, m->gammaPct, !m->invertColors, m->saturationPct)) {
                monitors_ = fetchWmMonitors();
            }
        } else {
            displayCfg_.invertColors = !displayCfg_.invertColors;
            saveDisplayNow();
            pushDisplayToCompositor();
        }
    } else if (e.is("display/resetColor")) {
        if (MonitorInfo *m = activeMonitor()) {
            if (m->colorSupported && sendWmMonitorColor(m->name, 6500, 100, 100, false, 100)) {
                monitors_ = fetchWmMonitors();
            }
        } else {
            displayCfg_.colorTemperatureK = 6500;
            displayCfg_.contrastPct = 100;
            displayCfg_.gammaPct = 100;
            displayCfg_.invertColors = false;
            saveDisplayNow();
            pushDisplayToCompositor();
        }
    } else if (rotationEvent(e.id)) {
    } else if (e.is("display/adaptiveBrightness") || e.is("display/adaptiveBrightness/sw")) {
        if (adaptiveBrightness_ >= 0 && sendWmAdaptiveBrightness(adaptiveBrightness_ == 0)) adaptiveBrightness_ = adaptiveBrightness_ == 0 ? 1 : 0;
        refreshBrightness(false);
    } else if (e.is("display/brightness/refresh")) {
        refreshBrightness(true);
    } else if (e.is("display/grainEnabled") || e.is("display/grainEnabled/sw")) {
        displayCfg_.paperGrainEnabled = !displayCfg_.paperGrainEnabled;
        saveDisplayNow();
        pushDisplayToCompositor();
    } else if (e.under("display/grainSize/", &tail)) {
        const int sz = std::atoi(tail.c_str());
        if (sz >= 1 && sz <= 3) {
            displayCfg_.paperGrainSizePx = sz;
            saveDisplayNow();
            pushDisplayToCompositor();
        }
    } else if (e.under("display/grainTexture/", &tail)) {
        const int tex = std::atoi(tail.c_str());
        if (tex >= 0 && tex <= 100) {
            displayCfg_.paperGrainTexturePct = tex;
            saveDisplayNow();
            pushDisplayToCompositor();
        }
    } else if (e.is("display/monitors/refresh")) {
        monitors_ = fetchWmMonitors();
        if (!monitors_.empty()) {
            const bool found = std::any_of(monitors_.begin(), monitors_.end(), [&](const MonitorInfo &m) { return m.name == selectedMonitor_; });
            if (!found) selectedMonitor_ = monitors_.front().name;
        }
    } else if (e.under("display/monitor/", &tail)) {
        selectedMonitor_ = tail;
    } else if (e.under("display/virtualPreset/", &tail)) {
        virtualPreset_ = tail;
    } else if (e.under("display/virtualHz/", &tail)) {
        const int hz = std::atoi(tail.c_str());
        if (hz >= 1000 && hz <= 240000) virtualRefreshMhz_ = hz;
    } else if (e.is("display/addVirtual")) {
        int vw = 1920, vh = 1080;
        std::sscanf(virtualPreset_.c_str(), "%dx%d", &vw, &vh);
        std::vector<std::string> before;
        for (const auto &m : monitors_) before.push_back(m.name);
        std::string err;
        if (sendWmCreateVirtualOutput(vw, vh, virtualRefreshMhz_, 0.f, {}, &err)) {
            monitors_ = fetchWmMonitors();
            std::string added;
            for (const auto &m : monitors_) {
                if (std::find(before.begin(), before.end(), m.name) == before.end()) {
                    added = m.name;
                    break;
                }
            }
            if (!added.empty()) selectedMonitor_ = added;
            notify({Notice::Info, added.empty() ? "Added virtual screen." : ("Added virtual screen " + added + ".")});
        } else {
            monitors_ = fetchWmMonitors();
            notify({Notice::Error, err.empty() ? "Could not create virtual screen." : err});
        }
    } else if (e.under("display/removeVirtual/", &tail)) {
        std::string err;
        if (sendWmRemoveVirtualOutput(tail, &err)) {
            monitors_ = fetchWmMonitors();
            const bool stillThere = std::any_of(monitors_.begin(), monitors_.end(), [&](const MonitorInfo &m) { return m.name == selectedMonitor_; });
            if (!stillThere) selectedMonitor_ = monitors_.empty() ? std::string() : monitors_.front().name;
            notify({Notice::Info, "Removed virtual screen " + tail + "."});
        } else {
            monitors_ = fetchWmMonitors();
            notify({Notice::Error, err.empty() ? ("Could not remove virtual screen " + tail + ".") : err});
        }
    } else if (e.is("display/makeMain")) {
        if (!selectedMonitor_.empty() && sendWmMonitorPrimary(selectedMonitor_)) monitors_ = fetchWmMonitors();
    } else if (e.under("display/maxWindows/", &tail)) {
        if (!selectedMonitor_.empty() && sendWmMonitorMaxWindows(selectedMonitor_, std::atoi(tail.c_str()))) monitors_ = fetchWmMonitors();
    } else if (e.under("display/workspace/", &tail)) {
        if (!selectedMonitor_.empty() && sendWmMonitorWorkspace(selectedMonitor_, std::atoi(tail.c_str()))) monitors_ = fetchWmMonitors();
    } else if (e.under("display/orient/", &tail)) {
        if (!selectedMonitor_.empty() && sendWmMonitorTransform(selectedMonitor_, tail)) {
            monitors_ = fetchWmMonitors();
        }
    } else if (e.under("display/vrr/", &tail)) {
        if (const MonitorInfo *m = activeMonitor()) {
            sendWmMonitorVrr(m->name, tail);
            monitors_ = fetchWmMonitors();
        }
    } else if (e.under("display/tearing/", &tail)) {
        if (const MonitorInfo *m = activeMonitor()) {
            sendWmMonitorTearing(m->name, tail);
            monitors_ = fetchWmMonitors();
        }
    } else if (e.under("display/res/", &tail)) {
        int mw = 0, mh = 0, mr = 0;
        if (!selectedMonitor_.empty() && std::sscanf(tail.c_str(), "%dx%d@%d", &mw, &mh, &mr) >= 2) {
            if (sendWmMonitorMode(selectedMonitor_, mw, mh, mr)) {
                monitors_ = fetchWmMonitors();
            }
        }
    } else if (e.is("battery/full")) send({Command::ChargeFullOnce, {}, {}, 0, !status_.battery.fullOnce});
    else if (e.under("player/preset/", &tail)) {
        if (tail == "custom" && playerDraftPreset_ != "custom") playerDraftValues_ = playerShown();
        playerDraftPreset_ = tail;
    } else if (e.under("player/opt/", &tail)) {
        if (const size_t slash = tail.find('/'); slash != std::string::npos) {
            auto next = playerShown();
            next[tail.substr(0, slash)] = tail.substr(slash + 1);
            playerDraftValues_ = std::move(next);
            playerDraftPreset_ = "custom";
        }
    } else if (e.is("player/revert/top") || e.is("player/revert/bottom")) {
        playerDraftPreset_ = playerSaved_.preset;
        playerDraftValues_ = playerSaved_.custom;
    } else if (e.is("player/apply/top") || e.is("player/apply/bottom")) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: no system setting was changed."});
        } else {
            const auto active = playerShown();
            if (stillwater::video::writePlayerPrefs(playerDraftPreset_, playerDraftValues_, active)) {
                playerSaved_.preset = playerDraftPreset_;
                playerSaved_.custom = playerDraftValues_;
                playerSaved_.active = active;
                send({Command::PlayerApply});
            } else {
                notify({Notice::Error, "Could not save player.conf"});
            }
        }
    } else if (soundEvent(e)) {
    } else if (appMenusEvent(e)) {
    } else if (speechEvent(e)) {
    } else if (accessibilityEvent(e)) {
    } else if (agentEvent(e)) {
    } else if (signinEvent(e)) {
    } else if (assignWorkspacesEvent(e)) {
    }
    syncText();
}
void App::focus(int value) {
    if (focus_ != value) preedit_.clear();
    if (value && nav_) nav_->typing();
    focus_ = value; timer(caretFd_, focus_ ? 500 : 0, bool(focus_)); syncText(); dirty_ = true;
}
kit::LineEdit &App::editFor(int f) {
    switch (f) {
    case 2: return password_;
    case 3: return appIdEdit_;
    case 4: return imeSearch_;
    case 5: return imeAdd_;
    case 6: return keyCmd_;
    case 7: return calendarName_;
    case 8: return calendarUrl_;
    case 9: return lockPin_;
    case 10: return lockPw_;
    case 11: return pkgEdit_;
    case 12: return wsAssignAppEdit_;
    case 13: return wsAssignTitleEdit_;
    case 14: return captureEdit_;
    case 15: return tzSearch_;
    case 16: return netFieldEdit_;
    case 17: return stSearch_;
    case 18: return cleanupCmdEdit_;
    case 19: return snEdit_;
    case 20: return agentUrl_;
    case 21: return agentModel_;
    case 22: return agentKey_;
    case 26: return agentName_;
    case 23: return speechEngine_;
    case 24: return speechModel_;
    case 25: return speechLanguage_;
    default: return query_;
    }
}
void App::syncText() {
    auto &e = editFor(focus_);
    const kit::Box field = focus_ == 3 ? appIdBox_ : focus_ == 4 ? imeSearchBox_ : focus_ == 6 ? keyCmdBox_ : focus_ == 7 ? calendarNameBox_ : focus_ == 8 ? calendarUrlBox_ : focus_ == 9 ? lockPinBox_ : focus_ == 10 ? lockPwBox_ : focus_ == 11 ? pkgEditBox_ : focus_ == 12 ? wsAssignAppBox_ : focus_ == 13 ? wsAssignTitleBox_ : focus_ == 14 ? captureBox_ : focus_ == 15 ? tzSearchBox_ : focus_ == 16 ? netFieldBoxes_[netFieldKey_] : focus_ == 17 ? stSearchBox_ : focus_ == 18 ? cleanupCmdBox_ : focus_ == 19 ? snEditBox_ : focus_ == 20 ? agentUrlBox_ : focus_ == 21 ? agentModelBox_ : focus_ == 22 ? agentKeyBox_ : focus_ == 26 ? agentNameBox_ : focus_ == 23 ? speechEngineBox_ : focus_ == 24 ? speechModelBox_ : focus_ == 25 ? speechLanguageBox_ : imeAddBox_;
    const int ax = focus_ == 2 ? int(passwordBox_.x + 12) : focus_ >= 9 ? int(field.x + 12) : focus_ >= 3 ? int(field.x + 40) : 52;
    const int ay = focus_ == 2 ? int(passwordBox_.y + 4) : focus_ >= 3 ? int(field.y + 4) : 80;
    if (focus_ == 11) pkgTextCommit();  // a plugin's text setting is stored as it is typed
    if (focus_ == 16) netFieldCommit();
    if (stillwater::plugins::draw::TextState ts; !focus_ && plugUi_ && plugUi_->textState(ts)) {
        input_.textFocus(true, false, ts.surrounding, ts.cursor, int(ts.caret.x), int(ts.caret.y));
        return;
    }
    const bool secret = focus_ == 2 || focus_ == 9 || focus_ == 10 || focus_ == 22;  // no input method is told these
    input_.textFocus(focus_ != 0, secret, secret ? "" : e.text, secret ? 0 : e.cursor, ax, ay);
}
void App::key(uint32_t sym, uint32_t mods, const std::string &utf8) {
    if (nav_->key(sym, mods, utf8)) return;
    if (termKey(sym, mods, utf8)) return;
    if (!focus_ && plugUi_ && plugUi_->typing()) {
        if (!plugUi_->key(sym, mods, utf8) && sym == XKB_KEY_Escape) plugUi_->stopTyping();
        return;
    }
    if ((mods & MS_MOD_ALT) && sym == XKB_KEY_Left) { history(-1); return; }
    if ((mods & MS_MOD_ALT) && sym == XKB_KEY_Right) { history(1); return; }
    if ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_f || sym == XKB_KEY_F)) { focus(1); query_.all = true; return; }
#ifndef NDEBUG
    if (debug_ && (mods & (MS_MOD_CTRL | MS_MOD_SHIFT)) == (MS_MOD_CTRL | MS_MOD_SHIFT) && (sym == XKB_KEY_n || sym == XKB_KEY_N)) {
        notify({Notice::Info, "A notice floats above the page. The bottom inset follows its motion.", "Battery", [this] { navigate("battery"); }}); return;
    }
#endif
    if (sym == XKB_KEY_Escape && keySetter_.open) { closeKeySetter(); return; }
    if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && keySetter_.open) { event({Event::Click, "keys/dlg/save"}); return; }
    if (keySetter_.open && focus_ != 6) return;  // the popout is modal; its command field types
    if (sym == XKB_KEY_Escape) {
        if (!forgetPath_.empty()) { forgetPath_.clear(); forgetName_.clear(); dirty_ = true; return; }
        if (status_.bluetooth.pairingRequest.active) { event({Event::Click, "bt/dialog/pair/cancel"}); return; }
        if (!pairPath_.empty()) { pairPath_.clear(); password_.clear(monoMs()); focus(0); }
        else if (focus_ == 2) { passwordSsid_.clear(); password_.clear(monoMs()); focus(0); }
        else if (focus_ == 3) { appIdEdit_.clear(monoMs()); focus(0); }
        else if (focus_ == 4) { imeSearch_.clear(monoMs()); focus(0); }
        else if (focus_ == 5) { imeAdd_.clear(monoMs()); imeNote_.clear(); focus(0); }
        else if (focus_ == 7) { calendarName_.clear(monoMs()); focus(0); }
        else if (focus_ == 8) { calendarUrl_.clear(monoMs()); focus(0); }
        else if (focus_ == 9 || focus_ == 10) { lockPin_.clear(monoMs()); lockPw_.clear(monoMs()); focus(0); }
        else if (focus_ == 11) focus(0);
        else if (focus_ == 12) { wsAssignAppEdit_.clear(monoMs()); wsAssignDraftLabel_.clear(); focus(0); }
        else if (focus_ == 13) { wsAssignTitleEdit_.clear(monoMs()); focus(0); }
        else if (focus_ == 14) { captureEdit_.clear(monoMs()); focus(0); }
        else if (focus_ == 19) netEdit("", "");
        else if (focus_ == 15) { tzSearch_.clear(monoMs()); focus(0); }
        else if (focus_ >= 23 && focus_ <= 25) focus(0);
        else if ((focus_ >= 20 && focus_ <= 22) || focus_ == 26) { if (focus_ == 22) agentKey_.clear(monoMs()); focus(0); }
        else if (focus_ == 16) { netFieldCommit(); focus(0); }
        else if (focus_ == 17) { stSearch_.clear(monoMs()); focus(0); }
        else if (focus_ == 18) { settingsd_.cleanupDo("agent " + settingsd_.cleanup().selectedAgent + " " + cleanupCmdEdit_.text, "Disk cleanup"); focus(0); }
        else if (!sidebarOpen_ && focus_ == 1 && query_.text.empty()) focus(0);
        else { query_.clear(monoMs()); searchIndex_ = 0; focus(1); }
        return;
    }
    if (sym == XKB_KEY_Page_Up || sym == XKB_KEY_Page_Down) {
        const float page = std::max(40.f, wl_.height - 76 - bottom_ - 40);
        scrollTarget_ = std::clamp(scrollTarget_ + (sym == XKB_KEY_Page_Down ? page : -page), 0.f, maxScroll_);
        velocity_ = 0; lastScroll_ = monoMs(); dirty_ = true; return;
    }
    if (!focus_ && (sym == XKB_KEY_Up || sym == XKB_KEY_Down)) {  // no control is left that way (nav_)
        scrollTarget_ = std::clamp(scrollTarget_ + (sym == XKB_KEY_Down ? 80.f : -80.f), 0.f, maxScroll_);
        velocity_ = 0; lastScroll_ = monoMs(); dirty_ = true; return;
    }
    if (focus_ == 1 && (sym == XKB_KEY_Up || sym == XKB_KEY_Down)) {
        const auto results = filter(query_.text);
        if (!results.empty()) searchIndex_ = std::clamp(searchIndex_ + (sym == XKB_KEY_Down ? 1 : -1), 0, int(results.size()) - 1);
        revealSearch_ = true; dirty_ = true; return;
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        if (!forgetPath_.empty()) { event({Event::Click, "bt/forget/confirm"}); return; }
        if (status_.bluetooth.pairingRequest.active) {
            if (focus_ == 2 || pairingTypes()) event({Event::Click, "bt/dialog/pair/ok"});
            else event({Event::Click, "bt/dialog/pair/confirm"});
            return;
        }
        if (focus_ == 2) event({Event::Click, "password/connect"});
        else if (focus_ == 3) event({Event::Click, "win/ruleAdd"});
        else if (focus_ == 5) event({Event::Click, "ime/addWord"});
        else if (focus_ == 7 || focus_ == 8) event({Event::Click, "calendar/add"});
        else if (focus_ == 9) focus(10);
        else if (focus_ == 10) event({Event::Click, "lock/set"});
        else if (focus_ == 11) focus(0);
        else if (focus_ == 12 || focus_ == 13) event({Event::Click, "assign/add"});
        else if (focus_ == 14) event({Event::Click, "capture/add"});
        else if (focus_ == 19) netEditSave();
        else if ((focus_ >= 20 && focus_ <= 22) || focus_ == 26) event({Event::Click, "agent/save"});
        else if (focus_ >= 23 && focus_ <= 25) event({Event::Click, "speech/save"});
        else if (focus_ == 16) event({Event::Click, "net/cfg/save"});
        else if (focus_ == 4) {}
        else { const auto results = filter(query_.text); if (!results.empty()) { const auto *p = results[size_t(std::clamp(searchIndex_, 0, int(results.size()) - 1))]; const auto s = sectionFor(*p, query_.text); navigate(p->id + (s.empty() ? "" : "#" + s)); } }
        return;
    }
    if (!focus_ && !(mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_LOGO)) && !utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 32) {
        const bool dialog = !navRules().scope.empty();
        if (!dialog) focus(1);
        else if (pairingTypes()) focus(2);  // never to the search behind it
    }
    if (!focus_) return;
    auto &e = editFor(focus_);
    const auto old = e.text;
    const bool paste = ((mods & MS_MOD_CTRL) && (sym == XKB_KEY_v || sym == XKB_KEY_V)) || ((mods & MS_MOD_SHIFT) && sym == XKB_KEY_Insert);
    // The PIN takes digits only, up to 8.
    if (focus_ == 9 && !utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 32 && (utf8.size() != 1 || utf8[0] < '0' || utf8[0] > '9' || e.text.size() >= 8)) return;
    if (paste) {
        const std::string t = focus_ == 9 ? "" : pasteLine();
        if (!t.empty()) e.insert(t, monoMs());
    } else if (!(mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_LOGO)) && !utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 32 && utf8[0] != 127) e.insert(utf8, monoMs());
    else e.key(sym, mods, monoMs());
    if (focus_ == 1 && old != e.text) { searchIndex_ = 0; sideScroll_ = 0; }
    if (focus_ == 5 && old != e.text) imeNote_.clear();
    if (focus_ == 12 && old != e.text) wsAssignDraftLabel_.clear();
    preedit_.clear(); syncText(); dirty_ = true;
}
void App::scroll(double pixels, int value120, uint32_t source, bool stop) {
    const auto now = monoMs(); const bool touch = source == WL_POINTER_AXIS_SOURCE_FINGER || source == WL_POINTER_AXIS_SOURCE_CONTINUOUS;
    const double amount = touch ? pixels : kit::scrollDelta(pixels, value120, source);
    if (px_ < sidebarW_) { sideScroll_ = std::clamp(sideScroll_ + float(amount), 0.f, sideMax_); dirty_ = true; return; }
    if (termWheel(pixels, value120, source)) return;
    if (ui_.under(kWheel) == "notice/tray/list") {
        trayScroll_ = std::clamp(trayScroll_ + float(amount), 0.f, trayMaxScroll_);
        dirty_ = true;
        return;
    }
    if (ui_.under(kWheel) != "content") return;
    if (!stop && plugUi_ && plugUi_->scroll(float(px_), float(py_), float(amount))) { dirty_ = true; return; }
    if (!stop) {
        velocity_ = 0; scrollTarget_ = std::clamp(scrollTarget_ + float(amount), 0.f, maxScroll_);
        if (touch) {
            ui_.snap("scroll", scrollTarget_); samples_.push_back({now, amount});
            while (!samples_.empty() && now - samples_.front().first > 100) samples_.pop_front();
        } else samples_.clear();
    } else if (touch && samples_.size() > 1) {
        double total = 0; for (const auto &s : samples_) total += s.second;
        const auto ms = now - samples_.front().first;
        if (ms > 0 && ms <= 150) velocity_ = float(total * 1000 / ms);
        samples_.clear();
    }
    lastScroll_ = now; dirty_ = true;
}
void App::send(Command c) {
    if (readOnly_ && c.kind != Command::WifiList) { notify({Notice::Info, "Read-only mode: no system setting was changed."}); return; }
    // Listing sends RequestScan. In read-only tests do not queue that command either.
    if (readOnly_ && c.kind == Command::WifiList) return;
    service_.send(std::move(c));
}
void App::updateStatus() {
    stillwater::svc::Status next; if (!service_.take(next)) return;
    if (next.netErrorSeq != seenNetErrorSeq_) {
        seenNetErrorSeq_ = next.netErrorSeq;
        if (!next.netError.empty()) notify({Notice::Error, next.netError});
    }
    if (!next.network.failedReason.empty() && (next.network.failedReason != status_.network.failedReason || next.network.failedSsid != status_.network.failedSsid))
        notify({Notice::Error, next.network.failedSsid + ": " + next.network.failedReason});
    if (status_.network.connecting && next.network.wifiConnected) notify({Notice::Success, "Connected to " + next.network.ssid});
    if (status_.network.wifiConnected && !next.network.wifiConnected && !next.network.connecting) notify({Notice::Info, "Wi-Fi disconnected"});
    for (const auto &d : next.bluetooth.devices) {
        auto old = std::find_if(status_.bluetooth.devices.begin(), status_.bluetooth.devices.end(), [&](const auto &o) { return o.path == d.path; });
        if (!d.error.empty() && (old == status_.bluetooth.devices.end() || old->error != d.error)) {
            notify({Notice::Error, d.name + ": " + d.error});
            if (d.path == pairPath_) { pairPath_.clear(); password_.clear(monoMs()); focus(0); }
        }
        if (old != status_.bluetooth.devices.end() && !old->state.empty() && d.state.empty() && d.error.empty()) {
            notify({Notice::Success, d.name + (d.connected ? " connected" : d.paired ? " paired" : " disconnected")});
            if (d.path == pairPath_) { pairPath_.clear(); password_.clear(monoMs()); focus(0); }
        }
    }
    if (page_ && page_->id == "bluetooth") {
        if (next.bluetooth.discovering && !status_.bluetooth.discovering) {
            notify({
                .kind = Notice::Info,
                .text = "Scanning for nearby devices in pairing mode…",
                .action = "Stop",
                .invoke = [this] {
                    send({Command::BtScan, {}, {}, 0, false});
                    dismissNoticeTag("bt_scanning");
                },
                .persistent = true,
                .tag = "bt_scanning"
            });
        } else if (!next.bluetooth.discovering && status_.bluetooth.discovering) {
            dismissNoticeTag("bt_scanning");
        }
    }
    if (!status_.battery.profile.empty() && next.battery.profile != status_.battery.profile) notify({Notice::Success, "Power profile: " + next.battery.profile});
    if (next.fanErrorSeq != status_.fanErrorSeq && !next.fanError.empty()) notify({Notice::Error, next.fanError});
    if (next.battery.fullOnce != status_.battery.fullOnce) notify({Notice::Success, next.battery.fullOnce ? "Charging to 100% once" : "Charge limit restored"});
    if (next.playerNoticeSeq != status_.playerNoticeSeq && !next.playerNotice.empty()) {
        playerNotice_ = next.playerNotice;
        notify({Notice::Success, next.playerNotice});
    }
    status_ = std::move(next); dirty_ = true;
}
void App::notify(Notice n) {
    notices_.push(std::move(n), monoMs());
    armNoticeTimer();
    dirty_ = true;
}
void App::dismiss(uint64_t id) {
    if (notices_.dismiss(id)) {
        armNoticeTimer();
        dirty_ = true;
    }
}
void App::dismissNoticeTag(const std::string &tag) {
    if (notices_.dismissTag(tag)) {
        armNoticeTimer();
        dirty_ = true;
    }
}
void App::expireNotices() {
    if (notices_.expire(monoMs())) dirty_ = true;
    armNoticeTimer();
}
void App::armNoticeTimer() {
    const uint64_t earliest = notices_.nextExpiryMs();
    if (earliest == 0) {
        timer(noticeFd_, 0);
        return;
    }
    const uint64_t now = monoMs();
    const int ms = earliest <= now ? 1 : int(std::min<uint64_t>(earliest - now, 60000));
    timer(noticeFd_, ms);
}
MonitorInfo *App::activeMonitor() {
    for (auto &m : monitors_) {
        if (m.name == selectedMonitor_) return &m;
    }
    return monitors_.empty() ? nullptr : &monitors_.front();
}
const MonitorInfo *App::activeMonitor() const {
    for (const auto &m : monitors_) {
        if (m.name == selectedMonitor_) return &m;
    }
    return monitors_.empty() ? nullptr : &monitors_.front();
}
void App::refreshBrightness(bool askMonitors) {
    auto got = fetchWmBrightness(askMonitors);
    const int adaptive = fetchWmAdaptiveBrightness();
    if (got != brightness_ || adaptive != adaptiveBrightness_) dirty_ = true;
    brightness_ = std::move(got);
    adaptiveBrightness_ = adaptive;
    // A monitor still being asked: soon again; else now and then (the keys, its own menu).
    const bool probing = askMonitors || std::any_of(brightness_.begin(), brightness_.end(), [](const MonitorBrightnessInfo &b) { return b.state == "probing"; });
    nextBrightness_ = monoMs() + (probing ? 300 : 1500);
}
SliderRange App::displaySliderRange(const std::string &k) const {
    if (k.rfind("bright/", 0) == 0) {
        for (const auto &b : brightness_)
            if (b.name == k.substr(7)) return {1.f, 100.f, 1.f, float(std::clamp(b.percent, 1, 100))};
        return {1.f, 100.f, 1.f, 50.f};
    }
    const MonitorInfo *m = activeMonitor();
    if (k == "scale") {
        const float s = m ? std::clamp(float(m->scale), 1.0f, 2.0f) : displayCfg_.scale;
        return {1.0f, 2.0f, 0.05f, s};
    }
    if (k == "warmth") {
        const int tk = m ? m->colorTemperatureK : displayCfg_.colorTemperatureK;
        return {0.f, 5000.f, 100.f, float(std::clamp(6500 - tk, 0, 5000))};
    }
    if (k == "contrast") {
        const int ct = m ? m->contrastPct : displayCfg_.contrastPct;
        return {50.f, 150.f, 5.f, float(ct)};
    }
    if (k == "gamma") {
        const int gm = m ? m->gammaPct : displayCfg_.gammaPct;
        return {50.f, 200.f, 5.f, float(gm)};
    }
    if (k == "saturation") return {0.f, 200.f, 5.f, float(m ? m->saturationPct : 100)};
    if (k == "grainStrength") return {5.f, 100.f, 5.f, float(displayCfg_.paperGrainStrengthPct)};
    return {0.f, 100.f, 1.f, 0.f};
}
void App::updateDisplaySliderDraft(const std::string &k, float value) {
    if (k.rfind("bright/", 0) == 0) {
        // Live: the compositor coalesces (a monitor takes about 20 writes a second).
        const int pct = std::clamp(int(std::lround(value)), 1, 100);
        for (auto &b : brightness_)
            if (b.name == k.substr(7) && b.ready() && b.percent != pct) {
                b.percent = pct;
                sendWmMonitorBrightness(b.name, pct);
            }
        return;
    }
    if (k == "grainStrength") {
        displayCfg_.paperGrainStrengthPct = std::clamp(int(std::lround(value)), 5, 100);
        return;
    }
    if (MonitorInfo *m = activeMonitor()) {
        if (k == "scale") {
            const float s = std::clamp(float(std::lround(value * 100.f)) / 100.f, 1.0f, 2.0f);
            m->scale = s;
            sendWmMonitorScale(m->name, s);
        } else if (m->colorSupported) {
            if (k == "warmth") m->colorTemperatureK = std::clamp(6500 - int(std::lround(value)), 1000, 6500);
            else if (k == "contrast") m->contrastPct = std::clamp(int(std::lround(value)), 50, 150);
            else if (k == "gamma") m->gammaPct = std::clamp(int(std::lround(value)), 50, 200);
            else if (k == "saturation" && m->saturationSupported) m->saturationPct = std::clamp(int(std::lround(value)), 0, 200);
            sendWmMonitorColor(m->name, m->colorTemperatureK, m->contrastPct, m->gammaPct, m->invertColors, m->saturationPct);
        }
        return;
    }
    if (k == "scale") {
        displayCfg_.scale = std::clamp(float(std::lround(value * 100.f)) / 100.f, 1.0f, 2.0f);
        sendWmScale(displayCfg_.scale);
    }
    else if (k == "warmth") displayCfg_.colorTemperatureK = std::clamp(6500 - int(std::lround(value)), 1000, 6500);
    else if (k == "contrast") displayCfg_.contrastPct = std::clamp(int(std::lround(value)), 50, 150);
    else if (k == "gamma") displayCfg_.gammaPct = std::clamp(int(std::lround(value)), 50, 200);
}
void App::commitDisplaySlider(const std::string &k, float value) {
    updateDisplaySliderDraft(k, value);
    if (k.rfind("bright/", 0) == 0) {
        nextBrightness_ = monoMs() + 1500;  // the compositor's answer, once the monitor has it
        return;
    }
    if (k != "grainStrength" && activeMonitor()) {
        monitors_ = fetchWmMonitors();
        return;
    }
    saveDisplayNow();
    if (k == "scale") {
        sendWmScale(displayCfg_.scale);
    } else {
        pushDisplayToCompositor();
    }
}
void App::pushDisplayToCompositor() {
    wl_.pushColorAdjustment(uint32_t(displayCfg_.colorTemperatureK),
                            uint32_t(displayCfg_.contrastPct),
                            uint32_t(displayCfg_.gammaPct),
                            displayCfg_.invertColors);
    if (displayCfg_.paperGrainEnabled) {
        wl_.pushPaperGrain(uint32_t(displayCfg_.paperGrainStrengthPct),
                           uint32_t(displayCfg_.paperGrainSizePx),
                           uint32_t(displayCfg_.paperGrainTexturePct),
                           displayCfg_.paperGrainHideFullscreen);
    } else {
        wl_.pushPaperGrain(0, uint32_t(displayCfg_.paperGrainSizePx),
                           uint32_t(displayCfg_.paperGrainTexturePct),
                           displayCfg_.paperGrainHideFullscreen);
    }
}
void App::saveDisplayNow() {
    if (readOnly_) {
        notify({Notice::Info, "Read-only mode: display setting not written to disk"});
        return;
    }
    if (writeDisplayConfig(displayCfg_)) {
        displaySaved_ = displayCfg_;
    } else {
        notify({Notice::Error, "Could not save TelemetryService.conf"});
    }
}

void App::openWallpaperChooser(bool dark) {
    if (readOnly_) {
        notify({Notice::Info, "Read-only mode: cannot change wallpaper."});
        return;
    }
    if (pickerThread_.joinable()) {
        pickerThread_.detach();
    }
    pickerThread_ = std::thread([this, dark] {
        std::string path;
        std::string cmd = "zenity --file-selection --title=\"Choose a wallpaper\" "
                          "--file-filter=\"Images | *.png *.jpg *.jpeg *.bmp *.webp *.svg\" "
                          "--file-filter=\"All files | *\" 2>/dev/null";
        FILE *fp = ::popen(cmd.c_str(), "r");
        if (fp) {
            char buf[4096];
            if (fgets(buf, sizeof(buf), fp)) {
                path = buf;
                while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) path.pop_back();
            }
            int status = ::pclose(fp);
            if (status != 0) path.clear();
        }
        if (path.empty()) {
            std::string kcmd = "kdialog --getopenfilename ~ \"Images (*.png *.jpg *.jpeg *.bmp *.webp *.svg)\" 2>/dev/null";
            FILE *kfp = ::popen(kcmd.c_str(), "r");
            if (kfp) {
                char buf[4096];
                if (fgets(buf, sizeof(buf), kfp)) {
                    path = buf;
                    while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) path.pop_back();
                }
                int status = ::pclose(kfp);
                if (status != 0) path.clear();
            }
        }
        if (!path.empty()) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(path, ec)) {
                {
                    std::lock_guard<std::mutex> lock(pickerMutex_);
                    pendingPickerResult_ = PickerResult{dark, path};
                }
                if (pickerFd_ >= 0) {
                    uint64_t one = 1;
                    [[maybe_unused]] auto n = ::write(pickerFd_, &one, sizeof(one));
                }
            }
        }
    });
}

void App::handlePickedWallpaper() {
    PickerResult res;
    {
        std::lock_guard<std::mutex> lock(pickerMutex_);
        if (!pendingPickerResult_) return;
        res = *pendingPickerResult_;
        pendingPickerResult_.reset();
    }
    if (res.path.empty()) return;

    if (res.dark) {
        appearCfg_.darkWallpaperPath = res.path;
    } else {
        appearCfg_.wallpaperPath = res.path;
    }

    auto img = loadFileImage(res.path);
    if (img) {
        std::string seed = extractWallpaperSeed(img);
        if (!seed.empty()) {
            appearCfg_.wallpaperSeedColor = seed;
            if (appearCfg_.seedFromWallpaper) {
                appearCfg_.seedColor = seed;
                syncAppearanceHsv();
            }
        }
    }

    saveAppearanceNow();
    std::string activeWall = (appearCfg_.isDarkMode && !appearCfg_.darkWallpaperPath.empty())
        ? appearCfg_.darkWallpaperPath : appearCfg_.wallpaperPath;
    sendWmWallpaper(activeWall);

    std::string base = std::filesystem::path(res.path).filename().string();
    notify({Notice::Success, "Wallpaper set to " + base});
    dirty_ = true;
}

void App::startWallpaperThumbWorker() {
    thumbStop_.store(false);
    thumbThread_ = std::thread([this]() {
        const std::string cacheDir = wallpaperCacheDir();
        while (true) {
            ThumbJob job;
            {
                std::unique_lock<std::mutex> lock(thumbMutex_);
                thumbCv_.wait(lock, [this]() {
                    return thumbStop_.load() || !thumbQueue_.empty();
                });
                if (thumbStop_.load() && thumbQueue_.empty()) break;
                job = thumbQueue_.front();
                thumbQueue_.pop_front();
            }

            const std::string key = wallpaperCacheKey(job.path, job.targetW, job.targetH);
            const std::string lookupKey = job.path + "@" + std::to_string(job.targetW) + "x" + std::to_string(job.targetH);
            if (key.empty()) {
                std::lock_guard<std::mutex> lock(thumbMutex_);
                thumbPendingKeys_.erase(lookupKey);
                continue;
            }

            const std::string cachePath = cacheDir + "/" + key;
            sk_sp<SkImage> thumbImg;
            std::error_code ec;

            if (std::filesystem::is_regular_file(cachePath, ec)) {
                thumbImg = loadFileImage(cachePath);
            }

            if (!thumbImg) {
                auto srcImg = loadFileImage(job.path);
                if (srcImg) {
                    saveThumbnailToDisk(srcImg, cachePath, job.targetW, job.targetH);
                    thumbImg = loadFileImage(cachePath);
                }
            }

            {
                std::lock_guard<std::mutex> lock(thumbMutex_);
                thumbPendingKeys_.erase(lookupKey);
                if (thumbImg) {
                    thumbReady_.push_back({lookupKey, thumbImg});
                }
            }

            if (thumbImg && pickerFd_ >= 0) {
                uint64_t one = 1;
                [[maybe_unused]] auto n = ::write(pickerFd_, &one, sizeof(one));
            }
        }
    });
}

void App::stopWallpaperThumbWorker() {
    {
        std::lock_guard<std::mutex> lock(thumbMutex_);
        thumbStop_.store(true);
    }
    thumbCv_.notify_all();
    if (thumbThread_.joinable()) {
        thumbThread_.join();
    }
}

void App::drainWallpaperThumbs() {
    std::vector<ThumbResult> ready;
    {
        std::lock_guard<std::mutex> lock(thumbMutex_);
        ready.swap(thumbReady_);
    }
    if (!ready.empty()) {
        for (auto &r : ready) {
            wpThumbCache_[r.key] = std::move(r.img);
        }
        dirty_ = true;
    }
}

sk_sp<SkImage> App::getWallpaperThumb(const std::string &path, int targetW, int targetH) {
    if (path.empty() || targetW <= 0 || targetH <= 0) return nullptr;
    const std::string lookupKey = path + "@" + std::to_string(targetW) + "x" + std::to_string(targetH);

    auto it = wpThumbCache_.find(lookupKey);
    if (it != wpThumbCache_.end()) return it->second;

    const std::string key = wallpaperCacheKey(path, targetW, targetH);
    if (!key.empty()) {
        const std::string cachePath = wallpaperCacheDir() + "/" + key;
        std::error_code ec;
        if (std::filesystem::is_regular_file(cachePath, ec)) {
            auto img = loadFileImage(cachePath);
            if (img) {
                wpThumbCache_[lookupKey] = img;
                return img;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(thumbMutex_);
        if (thumbPendingKeys_.find(lookupKey) == thumbPendingKeys_.end()) {
            thumbPendingKeys_.insert(lookupKey);
            thumbQueue_.push_back({path, targetW, targetH});
            thumbCv_.notify_one();
        }
    }
    return nullptr;
}
// Light/dark is the compositor's flag (the plugin's color_scheme), which
// myshell-settingsd follows (its timers' catalogue has it). The page shows it and a
// save writes it, whatever flipped it (a timer, a key, the shell): followed when it
// changes, so a click here isn't undone while its SET_DARK is on the way.
void App::followCompositorDark() {
    const TimerSetting *s = settingsd_.timers().setting("darkMode");
    const std::optional<int> now = s ? s->current : std::nullopt;
    if (now == seenDark_) return;
    seenDark_ = now;
    if (!now) return;
    const bool dark = *now == 1;
    if (appearCfg_.isDarkMode == dark && appearSaved_.isDarkMode == dark) return;
    appearCfg_.isDarkMode = appearSaved_.isDarkMode = dark;
    colorEditDark_ = dark;
    bloomTabDark_ = bloomSavedDark_ = dark;
    syncAppearanceHsv();
    dirty_ = true;  // app_theme.json follows from settingsd; the theme stamp reloads it
}

stillwater::svc::InternalMenuState App::buildInternalMenuState() const {
    using stillwater::svc::InternalMenuAction;
    using stillwater::svc::InternalMenuGroup;
    using stillwater::svc::InternalMenuState;
    InternalMenuState st;
    st.pid = uint32_t(::getpid());
    st.app = "stillwater-settings";
    st.context = "settings";
    st.title = page_ ? page_->title : "Settings";
    st.filter.supported = true;
    st.filter.value = query_.text;
    st.filter.placeholder = "Search settings…";

    // One menu group per Settings section group (including dynamically registered plugin pages).
    for (const Group &g : groups()) {
        InternalMenuGroup mg;
        mg.title = g.title;
        for (const Page &p : g.pages) {
            InternalMenuAction a;
            a.id = "page/" + p.id;
            a.label = p.title;
            a.icon = p.icon;
            a.toggleState = (&p == page_) ? 1 : -1;
            mg.items.push_back(std::move(a));
        }
        if (!mg.items.empty()) st.menus.push_back(std::move(mg));
    }

    InternalMenuGroup view;
    view.title = "View";
    view.items.push_back({"search/focus", "Search settings…", "search", "Ctrl+F"});
    if (!query_.text.empty()) {
        view.items.push_back({"search/clear", "Clear search", "filter_alt_off", ""});
    }
    InternalMenuAction sep;
    sep.separator = true;
    view.items.push_back(sep);
    view.items.push_back({"view/sidebar", sidebarOpen_ ? "Hide sidebar" : "Show sidebar",
                          sidebarOpen_ ? "left_panel_close" : "left_panel_open", ""});
    view.items.push_back({"view/close", "Close Settings", "close", ""});
    st.menus.push_back(std::move(view));
    return st;
}

void App::runInternalMenuAction(const std::string &id) {
    if (id.rfind("page/", 0) == 0) {
        navigate(id.substr(5));
        dirty_ = true;
        return;
    }
    if (id == "search/focus") {
        focus(1);
        query_.all = true;
        dirty_ = true;
        return;
    }
    if (id == "search/clear") {
        query_.clear(monoMs());
        searchIndex_ = 0;
        dirty_ = true;
        return;
    }
    if (id == "view/sidebar") {
        sidebarOpen_ = !sidebarOpen_;
        dirty_ = true;
        return;
    }
    if (id == "view/close") {
        wl_.running = false;
        return;
    }
}

}
