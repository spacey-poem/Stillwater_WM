// What was looked at every second or two by five timers (the settings files, the plugins' packages, the app list, the desktop,
// the bar, notifications, the login screen's look), on one timer that rests: a file that changed is told by the kernel
// (parts/file_watch.hpp), and only while something is unfinished (kBusy) does it go every second. At rest it looks every 10 s all
// the same, for what nobody tells: a link's target, a folder on the network. While another's desk is on screen (policy/coming_going.cpp)
// every 30 s, and at once on return; a changed file is followed then too (the login screen shows their look).
// Each of the looks compares its own stamps: one too many costs little. A new one goes into houseTick(), what it reads into
// houseWatch(), and what it waits for without a hook of ours into houseBusy().

#include "interface.hpp"

#include "plugins/image.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "util/config.hpp"
#include "util/lock_theme.hpp"
#include "util/qsettings_ini.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "glue/picture_program.hpp"
#include "shell_ui/desktop/desktop.hpp"
#endif

#include <algorithm>
#include <utility>

namespace stillwater::iface {

namespace {
constexpr uint64_t kBusy = 1000, kRest = 10000, kAway = 30000;
constexpr uint64_t kAfter = 4000;     // a change has others in its train: this long every second
constexpr uint64_t kAtStart = 10000;  // and the start many
}  // namespace

void Interface::houseStart() {
    houseOn_ = true;
    houseLast_ = host.timeMs();
    houseUntil_ = houseLast_ + kAtStart;
    if (files_.fd() >= 0) houseFiles_ = host.fdWatch(files_.fd());
    if (files_.blind() || !houseFiles_) host.log(1, "housekeeping: no word of changed files (inotify): looking every second");
}

void Interface::houseStop() {
    houseOn_ = false;
    if (houseTimer_) host.timerCancel(std::exchange(houseTimer_, 0));
    if (houseFiles_) host.fdUnwatch(std::exchange(houseFiles_, 0));
}

// Something the looks go by is another now: one in `ms`, though never more than one a second, and some after it.
void Interface::houseSoon(uint32_t ms) {
    const uint64_t now = host.timeMs(), at = std::max(now + ms, houseLast_ + kBusy);
    houseAsked_ = houseAsked_ ? std::min(houseAsked_, at) : at;
    houseUntil_ = std::max(houseUntil_, now + kAfter);
}

bool Interface::houseFdReady(ms_handle watch) {
    if (!watch || watch != houseFiles_) return false;
    if (files_.read()) houseChanged_ = true, houseSoon(100);  // (a file is often written in several goes)
    else quiet_ = true;
    return true;
}

// Unfinished: something the next look does or finds, with no hook of ours in between. Asked after every hook while at rest: cheap.
bool Interface::houseBusy() const {
    if (!captureJobs_.empty() || !captureGone_.empty()) return true;
    if (loginLookLater_) return true;
    if (!deskShown_) return false;
    if (files_.blind() || !houseFiles_) return true;
    if (greeterMode() || ownerUid() != primaryUid()) return true;  // the greeter; another account's files, by its agent
    if (reminderSig_.empty()) return true;
    if (ext_ && ext_->busy()) return true;
#ifdef MYSHELL_HAVE_SKIA
    if (pictures::waiting()) return true;
    if (desktop_ && (desktopRedraws_ > 0 || desktop_->widgetsTick())) return true;
    if (appsIconPending_ && gpu_) return true;
    if (skiaBar_ && !skiaBar_.drawn() && skiaBarMayDraw() && skiaBar_.waiting()) return true;
#endif
    if (apps_ && (apps_->scanning() || apps_->version() != paletteAppsVersion_)) return true;
    return false;
}

// After every hook: the timer is where it should be.
void Interface::houseSync() {
    if (!houseOn_) return;
    if (houseTimer_ && houseDue_ <= houseLast_ + kBusy) return;  // as soon as it gets
    const uint64_t now = host.timeMs();
    uint64_t due = houseLast_ + (houseBusy() || (deskShown_ && now < houseUntil_) ? kBusy : deskShown_ ? kRest : kAway);
    if (houseAsked_) due = std::min(due, houseAsked_);
    if (houseTimer_ && houseDue_ <= due) return;
    if (houseTimer_) host.timerCancel(houseTimer_);
    houseDue_ = std::max(due, now);
    houseTimer_ = host.timerStart(uint32_t(houseDue_ - now), false);
}

bool Interface::houseTimer(ms_handle t) {
    if (!t || t != houseTimer_) return false;
    houseTimer_ = 0;  // (houseSync() has the next one, also if a look throws)
    const uint64_t now = host.timeMs();
    const bool rested = now - houseLast_ >= kRest;
    houseLast_ = now;
    houseAsked_ = 0;
    if (std::exchange(houseChanged_, false) || rested) houseWatch();  // before the looks: nothing falls in between
    houseTick();
    return true;
}

void Interface::houseTick() {
    if (!captureGone_.empty() || !captureJobs_.empty()) captureTick();
#ifdef MYSHELL_HAVE_SKIA
    pictures::tick();
#endif
    appearanceApply(false);   // an edited TelemetryService.conf: the look follows
    extPoll();                // the plugins' enabled list and settings files
    packageStyleLook();       // a style from a package goes with it
    appIconsLook();           // and a bar's icons for the apps
    themeWatch();             // and app_theme.json's palette keys stay the plugin's
    autocorrectWatch();       // input.conf: the autocorrect daemon follows it (protocols/autocorrect.cpp)
    speechLook();             // speech.conf: the screen reader on or off (glue/speech_glue.cpp)
    langWatch();              // languages.json / enabled packs: live keymap & IM mode sync (policy/languages.cpp)
    if (!captureAppsKnown_) castClientsPush();  // the capture list, sealed: storage was not open yet
    if (reminderSig_.empty()) reminderSync();  // a ring that found no overlay yet
    notifyLook();
    desktopLook();
    skiaBarTick();            // the theme, the tray, the app list
    paletteNativeAppsPoll();  // a rescanned app list goes to the palette
    loginLookSync();
}

void Interface::houseWatch() {
    std::vector<FileWatch::Want> w;
    const auto file = [&](const std::string &p) { w.push_back({p, false}); };
    const auto folder = [&](const std::string &p) { w.push_back({p, true}); };
    file(qs::shellConfPath());
    file(accountConfigPath("app_theme.json"));
    file(inputConfPath());
    file(accountConfigPath("speech.conf"));
    file(plugins::LanguageConfig::path());
    file(plugins::enabledPath());
    file(plugins::settingsPath("any"));  // (its folder)
    for (const std::string &p : plugins::image::folders()) folder(p);
    for (const std::string &p : plugins::packageRoots()) folder(p);
    if (ext_) ext_->watched(file, folder);
#ifdef MYSHELL_HAVE_SKIA
    if (const std::string p = ui::style::file(); !p.empty()) file(p);
    file(trayStore_.path());
#endif
    if (const std::string p = notifyIni(); !p.empty()) file(p);
    if (apps_)
        for (const std::string &p : apps_->folders()) folder(p);
    if (canSwitchScreen()) {
        file(locktheme::choicePath());
        file(locktheme::pathOf(locktheme::chosen()));
    }
    files_.set(w);
}

}  // namespace stillwater::iface
