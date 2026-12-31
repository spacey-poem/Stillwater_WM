// The volume and brightness keys (the original's shortcuts.cpp): the
// shell's, once it claimed them (CLAIM_MEDIA_KEYS: it steps by its own
// curves and shows the OSD), as `EVENT:MEDIA_KEY <kind> <action>`.
// Without a claim: steps here by the account's curves (Settings > Desktop > OSD, osdPrefsLoad), and EVENT:OSD_REFRESH; while
// adaptive brightness runs, the screen's step is its (the level on screen,
// boosted or normal, never a script write that shows the bare level).
// Either way the shell then sends the values back as SHELL_OSD show and the
// plugin draws them, centred or over the built-in keys (shell_ui/prompts/builtin_display_osd.cpp),
// unless it hasn't said skia_builtin_osd (Skia bar off): the shell's own OSD.
// With no shell the plugin reads them itself (osdKeyArm: the audio status,
// the backlights' sysfs levels).
// Not ported: the headset button (needs the input device's name).
//
// The power button (the original's seat.cpp): the shell holds logind's
// handle-power-key inhibitor and opens its power menu on
// `EVENT:MEDIA_KEY power press`; never reaches clients, even over a
// shortcut-inhibiting window (the core hands it here anyway). One press
// arrives from two devices (ACPI Power Button + Intel Virtual Buttons) and
// a second press < 2 s steps the menu to shut down, so presses closer than
// 400 ms count once. A press in [2 s, 5 s) after an intercepted press is not
// intercepted (the regular power key passes through so a frozen UI still lets
// the machine shut down). Unclaimed while another account is on screen: back to
// the primary (its shell isn't there to take it). While locked the core
// keeps it from the plugin: the press only wakes the screen.
//
// The lock key (XF86ScreenSaver: the Chromebook's lock key, F13, which
// input-remapper turns into KEY_SCREENLOCK) locks the screen when held for
// kLockHoldMs; a tap does nothing, and neither reaches clients. The hold
// is timed from the press to its key_up (a core without key_up locks at
// once). Pressed by a remap or a shortcut (onKey from policy/shortcuts.cpp)
// it locks at once: the key held is another one, its release isn't this.
//
// The Chromebook top row (the mychromebook keymap): XF86FullScreen toggles
// the focused window's fullscreen, XF86LaunchA the overview (not over a
// fullscreen window).
//
// The launcher: Super tapped alone opens it (EVENT:TOGGLE_LAUNCHER),
// Super+Tab the app grid (EVENT:TOGGLE_APPS); neither over a fullscreen
// window. A pointer click with Super held cancels the tap (onButton).
// With sticky modifiers (input.conf sticky_keys; the core holds a tapped
// modifier for the next key) a tap holds Super instead and a double tap
// opens the launcher; the Caps Lock key can open it too (caps_key 1).

#include "interface.hpp"
#include "util/kbd_backlight.hpp"
#include "util/qsettings_ini.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sys/eventfd.h>
#include <sstream>
#include <unistd.h>
#if defined(MYSHELL_HAVE_SDBUS)
#include <systemd/sd-bus.h>
#endif

namespace stillwater::iface {

namespace {
struct MediaKey {
    uint32_t sym;
    const char *kind, *action, *fallback;
};
constexpr MediaKey kKeys[] = {
    {0x1008ff02, "brightness", "up", "screen-backlight set 5%+"},  // XF86MonBrightnessUp
    {0x1008ff03, "brightness", "down", "screen-backlight set 5%-"},
    {0x1008ff05, "kbd_backlight", "up", "kbd-backlight set 5%+"},  // XF86KbdBrightnessUp
    {0x1008ff06, "kbd_backlight", "down", "kbd-backlight set 5%-"},
    {0x1008ff12, "volume", "mute", "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle 2>/dev/null || pactl set-sink-mute @DEFAULT_SINK@ toggle"},
    {0x1008ff11, "volume", "down", "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ 5%- 2>/dev/null || pactl set-sink-volume @DEFAULT_SINK@ -5%"},
    {0x1008ff13, "volume", "up", "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ 5%+ 2>/dev/null || pactl set-sink-volume @DEFAULT_SINK@ +5%"},
};
// A sysfs level in percent: the first device under `cls` whose name has `match` ("" any), or
// `dir` when set; -1 without one.
int levelPercent(const char *cls, const char *match, const char *dir) {
    auto readInt = [](const std::string &p) {
        std::ifstream f(p);
        long v = -1;
        f >> v;
        return v;
    };
    std::string d = dir && *dir ? dir : "";
    if (d.empty())
        if (DIR *dp = ::opendir(cls)) {
            while (dirent *e = ::readdir(dp)) {
                const std::string n = e->d_name;
                if (n[0] == '.' || (*match && n.find(match) == std::string::npos)) continue;
                d = std::string(cls) + "/" + n;
                break;
            }
            ::closedir(dp);
        }
    if (d.empty()) return -1;
    const long cur = readInt(d + "/brightness"), max = readInt(d + "/max_brightness");
    return cur < 0 || max <= 0 ? -1 : int(std::lround(100.0 * double(cur) / double(max)));
}

// Settings' curves (tools/settings/pages/desktop.cpp's, the old shell's OsdManager): "u:s,u:s",
// a step of s up to level u; the last one reaches 100.
std::vector<std::pair<int, int>> parseCurve(std::string s, std::vector<std::pair<int, int>> fallback) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    std::vector<std::pair<int, int>> c;
    std::istringstream in(s);
    for (std::string part; std::getline(in, part, ',');) {
        const size_t colon = part.find(':');
        if (colon == std::string::npos) continue;
        c.push_back({std::clamp(std::atoi(part.substr(0, colon).c_str()), 1, 100), std::clamp(std::atoi(part.substr(colon + 1).c_str()), 1, 100)});
    }
    if (c.empty()) return fallback;
    std::stable_sort(c.begin(), c.end(), [](auto &a, auto &b) { return a.first < b.first; });
    c.back().first = 100;
    return c;
}

// The step from `level`: up, the step of the first segment the level is below; down, of the
// first one it is at or below (so up then down comes back to the same level).
int curveStep(const std::vector<std::pair<int, int>> &c, int level, bool up) {
    if (c.empty() || level < 0) return 5;
    for (const auto &[u, st] : c)
        if (up ? level < u : level <= u) {
            // Not past the segment's end going up, nor below the one before going down.
            return std::max(1, up ? std::min(st, u - level) : st);
        }
    return c.back().second;
}
}  // namespace

void Interface::osdPrefsLoad() {
    const std::string conf = qs::shellConfPath();
    auto get = [&](const char *key) { return qs::rawValue(conf, "Osd", key).value_or(""); };
    int key = osdKeySize_, left = osdLeft_;
    const bool align = get("alignToKeys") == "true";
    if (const std::string v = get("keySizePx"); !v.empty()) key = std::clamp(std::atoi(v.c_str()), 24, 160);
    if (const std::string v = get("leftOffsetPx"); !v.empty()) left = std::max(-1, std::atoi(v.c_str()));
    osdSteps_[0] = parseCurve(get("steps\\screen"), {{10, 1}, {30, 3}, {100, 5}});
    osdSteps_[1] = parseCurve(get("steps\\keyboard"), {{20, 2}, {100, 10}});
    osdSteps_[2] = parseCurve(get("steps\\volume"), {{10, 1}, {30, 2}, {100, 5}});
    if (key != osdKeySize_ || left != osdLeft_ || align != osdAlignToKeys_) {
        osdKeySize_ = key, osdLeft_ = left, osdAlignToKeys_ = align;
        skiaBarSync();
    }
}

// One step of a level nobody claimed: by the account's curve from where the level is now.
void Interface::mediaKeyStep(const char *kind, const char *action) {
    const std::string k = kind, a = action;
    const bool up = a == "up";
    if (k == "volume") {
        if (a == "mute") {
            host.spawn("wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle 2>/dev/null || pactl set-sink-mute @DEFAULT_SINK@ toggle");
            return;
        }
        const int st = curveStep(osdSteps_[2], uiStatus_.audio.present ? uiStatus_.audio.outVolume : -1, up);
        const std::string n = std::to_string(st);
        host.spawn("wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ " + n + (up ? "%+" : "%-") +
                   " 2>/dev/null || pactl set-sink-volume @DEFAULT_SINK@ " + (up ? "+" : "-") + n + "%");
    } else if (k == "brightness") {
        // The main monitor's (where the OSD is): by DDC/CI when that's an external one that answers.
        if (const std::string mon = keyBrightnessMonitor(); !mon.empty()) {
            const int now = brightness_->percent(mon);
            const int st = curveStep(osdSteps_[0], now, up);
            setMonitorBrightness(mon, now + (up ? st : -st));
            return;
        }
        const int st = curveStep(osdSteps_[0], levelPercent("/sys/class/backlight", "", std::getenv("MYSHELL_BACKLIGHT_DIR")), up);
        if (!(ab_ && ab_->stepScreen(up ? st : -st))) host.spawn("screen-backlight set " + std::to_string(st) + (up ? "%+" : "%-"));
    } else {
        const std::string builtinId = stillwater::util::kbdBacklightDeviceIdForRole(false);
        const int cur = stillwater::util::kbdBacklightPercent(builtinId);
        const int st = curveStep(osdSteps_[1], cur, up);
        if (!builtinId.empty()) {
            host.spawn("kbd-backlight --device '" + builtinId + "' set " + std::to_string(st) + (up ? "%+" : "%-"));
        } else {
            host.spawn("kbd-backlight set " + std::to_string(st) + (up ? "%+" : "%-"));
        }
    }
}

bool Interface::isSuper(uint32_t sym) {
    return sym == 0xffeb || sym == 0xffec || sym == 0xffe7 || sym == 0xffe8;  // Super_L/R, Meta_L/R
}

bool Interface::fullscreenShown() const {
    for (auto &[id, w] : world.windows)
        if (w.mapped() && !w.minimized() && w.fullscreen() && (w.workspace == world.workspaces.active || pipMatches(w))) return true;
    return false;
}

// Every press: Super starts a tap, anything else spoils it.
bool Interface::launcherKey(uint32_t sym, uint32_t mods) {
    if (isSuper(sym)) {
        superTap_ = true;
        return false;
    }
    superTap_ = false;
    constexpr uint32_t kTab = 0xff09, kIsoLeftTab = 0xfe20;
    if ((mods & MS_MOD_LOGO) && !(mods & (MS_MOD_ALT | MS_MOD_CTRL)) && (sym == kTab || sym == kIsoLeftTab)) {
        if (fullscreenShown()) return false;
        skiaToggleStart();
        return true;
    }
    return false;
}

void Interface::onKeyRelease(uint32_t sym, uint32_t mods) {
    kbdActivity();
    const bool captured = captureKeyRelease(sym, mods);
    lockKeyUp(sym);  // key_up in a session; `msg key ... release` arrives here
    paletteKeyUp(sym);
    shotKeyUp(sym);
    autocorrectKeyRelease(sym);
    switcherKeyRelease(sym);
    if (captured || !isSuper(sym)) return;
    const bool tap = superTap_;
    superTap_ = false;
    // With sticky modifiers a tapped Super is held for the next key; a double tap opens it then
    // (onKeyGesture). Its release comes late, when the hold ends: never a tap.
    if (!tap || stickyKeysOn()) return;
    launcherToggle();
}

void Interface::launcherToggle() {
    if (fullscreenShown()) return;
    // The palette is drawn here (EVENT:SHELL_FLAG skia_palette): ours to toggle, at once.
    if (paletteFlag_ && skiaPalette_) paletteToggle();
    else broadcast("EVENT:TOGGLE_LAUNCHER");
}

bool Interface::stickyKeysOn() const {
    auto it = settings_.input.find("sticky_keys");
    return it != settings_.input.end() && it->second != "0" && host.canKeyModes();
}

// The core's keyboard gestures (plugin.h ms_key_modes): the pill naming the modifiers it holds,
// Super double-tapped (the launcher, when a single tap holds Super), Shift's flipping Caps Lock,
// and the Caps Lock key made the launcher's (Settings > Keyboard > Caps Lock key).
void Interface::onKeyGesture(uint32_t what, uint32_t mods) {
    if (what == MS_KEY_LATCHED) {
        latchedMods_ = mods;
        modHintLatched(mods);
    } else if (what == MS_KEY_DOUBLE_TAP) {
        auto it = settings_.input.find("shift_caps");
        if ((mods & MS_MOD_SHIFT) && it != settings_.input.end() && it->second != "0") modHintCaps((mods & MS_MOD_CAPS) != 0);
        if ((mods & MS_MOD_LOGO) && stickyKeysOn()) launcherToggle();
    } else if (what == MS_KEY_CAPS) {
        superTap_ = false;
        launcherToggle();
    }
}

// A key whose press was swallowed is let go.
void Interface::onKeyUp(uint32_t sym, uint32_t) {
    lockKeyUp(sym);
    paletteKeyUp(sym);
    shotKeyUp(sym);
}

bool Interface::topRowKey(uint32_t sym) {
    constexpr uint32_t kFullScreen = 0x1008ffb8, kLaunchA = 0x1008ff4a;
    if (sym == kFullScreen) {
        if (const Window *w = world.focused()) host.setFullscreen(w->id, !w->fullscreen());
        return true;
    }
    if (sym == kLaunchA) {
        if (!fullscreenShown()) toggleOverview();
        return true;
    }
    return false;
}

namespace {
constexpr uint32_t kScreenSaver = 0x1008ff2d;  // XF86ScreenSaver
constexpr uint32_t kLockHoldMs = 600;
}  // namespace

bool Interface::lockKey(uint32_t sym) {
    if (sym != kScreenSaver) return false;
    int32_t rate = 0, delay = 0;
    if (shortcutDepth_ > 0 || !host.keyRepeat(rate, delay)) {
        lockSession(0);
        return true;
    }
    if (!lockHoldTimer_) lockHoldTimer_ = host.timerStart(kLockHoldMs, false);
    return true;
}

void Interface::lockKeyUp(uint32_t sym) {
    if (sym != kScreenSaver || !lockHoldTimer_) return;
    host.timerCancel(lockHoldTimer_);  // let go too soon: a tap
    lockHoldTimer_ = 0;
}

bool Interface::lockHoldTimer(ms_handle t) {
    if (!t || t != lockHoldTimer_) return false;
    lockHoldTimer_ = 0;
    lockSession(0);
    return true;
}

void Interface::powerInhibitStart() {
#if defined(MYSHELL_HAVE_SDBUS)
    {
        std::lock_guard lock(powerInhibitMu_);
        powerInhibitStop_ = false;
        powerInhibitWindow_ = false;
    }
    powerInhibitThread_ = std::thread([this] {
        sd_bus *bus = nullptr;
        if (sd_bus_open_system(&bus) < 0) bus = nullptr;
        int fd = -1;
        auto acquire = [&] {
            if (!bus || fd >= 0) return;
            sd_bus_error err = SD_BUS_ERROR_NULL;
            sd_bus_message *reply = nullptr;
            const int r = sd_bus_call_method(
                bus, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Inhibit", &err, &reply, "ssss",
                "handle-power-key", "Stillwater", "Power button opens session menu", "block");
            if (r >= 0 && reply) {
                int raw = -1;
                if (sd_bus_message_read_basic(reply, 'h', &raw) >= 0 && raw >= 0) fd = fcntl(raw, F_DUPFD_CLOEXEC, 3);
            }
            if (reply) sd_bus_message_unref(reply);
            sd_bus_error_free(&err);
        };
        auto release = [&] {
            if (fd >= 0) {
                close(fd);
                fd = -1;
            }
        };
        acquire();
        std::unique_lock lock(powerInhibitMu_);
        while (!powerInhibitStop_) {
            if (!powerInhibitWindow_) {
                if (fd < 0 && bus) {
                    lock.unlock();
                    acquire();
                    lock.lock();
                    if (powerInhibitStop_) break;
                }
                powerInhibitCv_.wait(lock, [&] { return powerInhibitStop_ || powerInhibitWindow_; });
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now < powerInhibitReleaseAt_) {
                if (fd < 0 && bus) {
                    lock.unlock();
                    acquire();
                    lock.lock();
                    continue;
                }
                const uint64_t seq = powerInhibitSeq_;
                powerInhibitCv_.wait_until(lock, powerInhibitReleaseAt_, [&] { return powerInhibitStop_ || powerInhibitSeq_ != seq; });
                continue;
            }
            if (now < powerInhibitReacquireAt_) {
                release();
                const uint64_t seq = powerInhibitSeq_;
                powerInhibitCv_.wait_until(lock, powerInhibitReacquireAt_, [&] { return powerInhibitStop_ || powerInhibitSeq_ != seq; });
                continue;
            }
            powerInhibitWindow_ = false;
        }
        lock.unlock();
        release();
        if (bus) sd_bus_flush_close_unref(bus);
    });
#endif
}

void Interface::powerInhibitStop() {
    {
        std::lock_guard lock(powerInhibitMu_);
        powerInhibitStop_ = true;
    }
    powerInhibitCv_.notify_all();
    if (powerInhibitThread_.joinable()) powerInhibitThread_.join();
}

void Interface::powerInhibitSchedule(std::chrono::steady_clock::time_point pressTime) {
    {
        std::lock_guard lock(powerInhibitMu_);
        powerInhibitWindow_ = true;
        ++powerInhibitSeq_;
        powerInhibitReleaseAt_ = pressTime + std::chrono::seconds(2);
        powerInhibitReacquireAt_ = pressTime + std::chrono::seconds(5);
    }
    powerInhibitCv_.notify_all();
}

bool Interface::powerKey(uint32_t sym) {
    constexpr uint32_t kPowerOff = 0x1008ff2a;  // XF86PowerOff
    constexpr auto kDebounce = std::chrono::milliseconds(400);
    constexpr auto kPassMin = std::chrono::seconds(2);
    constexpr auto kPassMax = std::chrono::seconds(5);
    if (sym != kPowerOff) return false;
    const auto now = std::chrono::steady_clock::now();
    if (hasPowerPress_) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPowerPress_);
        host.debug("powerKey: elapsed=" + std::to_string(elapsed.count()) + "ms");
        if (elapsed < kDebounce) {
            lastPowerPress_ = now;
            powerInhibitSchedule(now);
            return true;
        }
        if (elapsed >= kPassMin && elapsed < kPassMax) return false;
    } else {
        host.debug("powerKey: first press");
    }
    hasPowerPress_ = true;
    lastPowerPress_ = now;
    powerInhibitSchedule(now);
    if (ownerUid() == primaryUid() && sessionPowerKey()) return true;  // ui/session_glue.cpp
    if (mediaKeyOwner_ && onScreen(mediaKeyOwner_) && host.sendLine(mediaKeyOwner_, "EVENT:MEDIA_KEY power press")) return true;
    if (ownerUid() != primaryUid()) requestSwitch(userName(primaryUid()));
    return true;
}

// One step of a level with nobody to claim it (a status icon's wheel): the key's fallback and
// its OSD, as an unclaimed key press.
void Interface::mediaStep(const char *kind, bool up) {
    for (const MediaKey &k : kKeys) {
        if (std::string(k.kind) != kind || std::string(k.action) != (up ? "up" : "down")) continue;
        mediaKeyStep(k.kind, k.action);
        const std::string kbdId = std::string(k.kind) == "kbd_backlight" ? stillwater::util::kbdBacklightDeviceIdForRole(false) : std::string{};
        osdKeyArm(k.kind, k.action, kbdId);
        return;
    }
}

namespace {
bool openrazerDaemonRunning() {
#if defined(MYSHELL_HAVE_SDBUS)
    sd_bus *bus = nullptr;
    if (sd_bus_open_user(&bus) < 0 || !bus) return false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    int owned = 0;
    const int r = sd_bus_call_method(
        bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "NameHasOwner", &err, &reply, "s", "org.razer");
    if (r >= 0 && reply) sd_bus_message_read_basic(reply, 'b', &owned);
    if (reply) sd_bus_message_unref(reply);
    sd_bus_error_free(&err);
    sd_bus_flush_close_unref(bus);
    return owned != 0;
#else
    return false;
#endif
}

int readHwInt(const std::string &path) {
    std::ifstream f(path);
    int v = -1;
    return (f >> v) ? v : -1;
}
}  // namespace

void Interface::kbdHwWatchStart() {
    struct Entry {
        std::string id;
        std::string hwPath;
        std::string maxPath;
        int lastPct = 0;
    };
    std::vector<Entry> targets;
    for (const auto &dev : stillwater::util::listKbdBacklightDevices()) {
        if (dev.external) continue;
        const std::string hw = dev.sysfsDir + "/brightness_hw_changed";
        if (::access(hw.c_str(), R_OK) == 0) {
            targets.push_back({dev.id, hw, dev.sysfsDir + "/max_brightness", dev.percent});
        }
    }
    if (targets.empty()) return;
    if (::pipe2(kbdHwWakePipe_, O_NONBLOCK | O_CLOEXEC) < 0) {
        kbdHwWakePipe_[0] = kbdHwWakePipe_[1] = -1;
        return;
    }
    kbdHwStop_ = false;
    kbdHwFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (kbdHwFd_ >= 0) kbdHwWatch_ = host.fdWatch(kbdHwFd_);
    kbdHwThread_ = std::thread([this, targets = std::move(targets)]() mutable {
        std::vector<int> fds;
        std::vector<pollfd> pfds;
        pfds.push_back({kbdHwWakePipe_[0], POLLIN, 0});
        for (const auto &t : targets) {
            const int fd = ::open(t.hwPath.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) continue;
            char buf[32];
            (void)::read(fd, buf, sizeof(buf));
            fds.push_back(fd);
            pfds.push_back({fd, POLLPRI | POLLERR, 0});
        }
        if (fds.empty()) return;
        while (!kbdHwStop_.load(std::memory_order_relaxed)) {
            const int rc = ::poll(pfds.data(), pfds.size(), -1);
            if (rc <= 0) {
                if (rc < 0 && errno == EINTR) continue;
                break;
            }
            if (pfds[0].revents & POLLIN) break;
            for (size_t i = 0; i < fds.size(); ++i) {
                if (!(pfds[i + 1].revents & (POLLPRI | POLLERR))) continue;
                char buf[32] = {};
                ::lseek(fds[i], 0, SEEK_SET);
                const ssize_t n = ::read(fds[i], buf, sizeof(buf) - 1);
                if (n <= 0) continue;
                const int raw = std::atoi(buf);
                const int maxV = readHwInt(targets[i].maxPath);
                if (raw < 0 || maxV <= 0) continue;
                const int pct = std::clamp(int(std::lround(raw * 100.0 / maxV)), 0, 100);
                const bool up = pct >= targets[i].lastPct;
                targets[i].lastPct = pct;
                {
                    std::lock_guard lock(kbdHwMu_);
                    kbdHwId_ = targets[i].id;
                    kbdHwPct_ = pct;
                    kbdHwUp_ = up;
                }
                kbdHwSeq_.fetch_add(1, std::memory_order_relaxed);
                (void)!::eventfd_write(kbdHwFd_, 1);
            }
        }
        for (int fd : fds) ::close(fd);
    });
}

void Interface::kbdHwWatchStop() {
    if (kbdHwWatch_) host.fdUnwatch(std::exchange(kbdHwWatch_, 0));
    if (kbdFnSyncTimer_) {
        host.timerCancel(kbdFnSyncTimer_);
        kbdFnSyncTimer_ = 0;
    }
    kbdHwStop_ = true;
    if (kbdHwWakePipe_[1] >= 0) {
        const char b = 1;
        (void)::write(kbdHwWakePipe_[1], &b, 1);
    }
    if (kbdHwThread_.joinable()) kbdHwThread_.join();
    if (kbdHwFd_ >= 0) ::close(std::exchange(kbdHwFd_, -1));
    for (int &fd : kbdHwWakePipe_) {
        if (fd >= 0) { ::close(fd); fd = -1; }
    }
}

// The thread saw the keyboard's own keys change its light.
bool Interface::kbdHwFdReady(ms_handle watch) {
    if (!watch || watch != kbdHwWatch_) return false;
    eventfd_t n = 0;
    (void)::eventfd_read(kbdHwFd_, &n);
    const uint64_t seq = kbdHwSeq_.load(std::memory_order_relaxed);
    if (seq == kbdHwHandledSeq_) return true;
    kbdHwHandledSeq_ = seq;
    std::string id;
    int pct = 0;
    bool up = true;
    {
        std::lock_guard lock(kbdHwMu_);
        id = kbdHwId_;
        pct = kbdHwPct_;
        up = kbdHwUp_;
    }
    host.spawn("kbd-backlight --device '" + id + "' sync >/dev/null 2>&1");
    const char *action = up ? "up" : "down";
    broadcast(std::string("EVENT:OSD_REFRESH kbd_backlight ") + action);
    if (!mediaKeyOwner_ || !onScreen(mediaKeyOwner_)) osdShowKbd(action, pct);
    return true;
}

bool Interface::kbdFnSyncTimer(ms_handle t) {
    if (!t || t != kbdFnSyncTimer_) return false;
    kbdFnSyncTimer_ = 0;
    const std::string id = kbdFnExtId_;
    const char *action = kbdFnUp_ ? "up" : "down";
    if (!id.empty()) host.spawn("kbd-backlight --device '" + id + "' sync >/dev/null 2>&1");
    else host.spawn("kbd-backlight sync >/dev/null 2>&1");
    broadcast(std::string("EVENT:OSD_REFRESH kbd_backlight ") + action);
    if (!mediaKeyOwner_ || !onScreen(mediaKeyOwner_)) {
        const int pct = id.empty() ? stillwater::util::kbdBacklightPercentForRole(true)
                                   : stillwater::util::kbdBacklightPercent(id);
        osdShowKbd(action, pct);
    }
    return true;
}

bool Interface::razerFnKey(uint32_t sym) {
    constexpr uint32_t kRazerBrightUp = 0x100812aa, kRazerBrightDown = 0x100812ab;  // XF86Macro27/28
    if (sym != kRazerBrightUp && sym != kRazerBrightDown) return false;
    const std::string extId = stillwater::util::kbdBacklightDeviceIdForRole(true);
    if (extId.empty()) return false;
    const bool up = sym == kRazerBrightUp;
    const char *action = up ? "up" : "down";
    if (openrazerDaemonRunning()) {
        kbdFnUp_ = up;
        kbdFnExtId_ = extId;
        if (kbdFnSyncTimer_) host.timerCancel(kbdFnSyncTimer_);
        kbdFnSyncTimer_ = host.timerStart(90, false);
        return true;
    }
    const int cur = stillwater::util::kbdBacklightPercent(extId);
    const int st = curveStep(osdSteps_[1], cur, up);
    host.spawn("kbd-backlight --device '" + extId + "' set " + std::to_string(st) + (up ? "%+" : "%-"));
    broadcast(std::string("EVENT:OSD_REFRESH kbd_backlight ") + action);
    if (!mediaKeyOwner_ || !onScreen(mediaKeyOwner_)) osdKeyArm("kbd_backlight", action, extId);
    return true;
}

bool Interface::mediaKey(uint32_t sym) {
    if (razerFnKey(sym)) return true;
    switch (sym) {
    case 0x1008ff14:  // XF86AudioPlay
    case 0x1008ff31:  // XF86AudioPause
        runShortcutAction("play_pause");
        return true;
    case 0x1008ff17:  // XF86AudioNext
        runShortcutAction("next");
        return true;
    case 0x1008ff16:  // XF86AudioPrev
        runShortcutAction("previous");
        return true;
    case 0x1008ff15:  // XF86AudioStop
        runShortcutAction("stop");
        return true;
    case 0x1008ffb2:  // XF86AudioMicMute
        runShortcutAction("mic_mute");
        return true;
    default:
        break;
    }
    for (const MediaKey &k : kKeys) {
        if (k.sym != sym) continue;
        const std::string what = std::string(k.kind) + " " + k.action;
        if (mediaKeyOwner_ && onScreen(mediaKeyOwner_) && host.sendLine(mediaKeyOwner_, "EVENT:MEDIA_KEY " + what)) return true;
        mediaKeyStep(k.kind, k.action);
        broadcast("EVENT:OSD_REFRESH " + what);
        const std::string kbdId = std::string(k.kind) == "kbd_backlight" ? stillwater::util::kbdBacklightDeviceIdForRole(false) : std::string{};
        if (!mediaKeyOwner_ || !onScreen(mediaKeyOwner_)) osdKeyArm(k.kind, k.action, kbdId);  // no shell to answer: the values are read here
        return true;
    }
    return false;
}

}  // namespace stillwater::iface
