// The shell's Reminder (AlarmManager.qml, one "quick notification" at a time), kept ringing with no
// shell: the Skia clock popout has no Reminder (it was dropped), so nothing new is set here, but one
// that is armed is never lost. TelemetryService.conf [Reminder] holds it as the shell left it:
// state "" | "active" | "finished", label, target (epoch ms).
//   - read at load and whenever the file changes (appearanceApply's tick);
//   - "active": a timer to its target; one whose time passed rings at once, marked missed;
//   - "finished" (rang and never dismissed): its card again.
// It rings only while no shell is connected (the shell's AlarmManager rings it otherwise): a card
// on the critical overlay (non-modal) and the alarm sound; Dismiss clears the state.
#include "interface.hpp"

#include "util/qsettings_ini.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>

#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/prompts/critical_overlay.hpp"
#endif

namespace stillwater::iface {

namespace {
int64_t nowMsWall() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
}  // namespace

void Interface::reminderSync() {
    const std::string conf = qs::shellConfPath();
    const std::string state = qs::textValue(conf, "Reminder", "state");
    const std::string label = qs::textValue(conf, "Reminder", "label");
    const int64_t target = int64_t(std::strtod(qs::textValue(conf, "Reminder", "target").c_str(), nullptr));
    const std::string sig = state + "|" + label + "|" + std::to_string(target);
    if (sig == reminderSig_) return;
    reminderSig_ = sig;
    if (reminderTimer_) host.timerCancel(reminderTimer_), reminderTimer_ = 0;
    reminderLabel_ = label;
    reminderTarget_ = target;
    if (state == "finished") {
        reminderRing(false);
    } else if (state == "active" && target > 0) {
        const int64_t left = target - nowMsWall();
        if (left <= 0) reminderRing(true);
        else reminderTimer_ = host.timerStart(uint32_t(std::min<int64_t>(left, int64_t(24) * 3600 * 1000)), false);
    } else {
        reminderClose();
    }
}

bool Interface::reminderTimerFired(ms_handle t) {
    if (!t || t != reminderTimer_) return false;
    reminderTimer_ = 0;
    const int64_t left = reminderTarget_ - nowMsWall();
    if (left > 1000) reminderTimer_ = host.timerStart(uint32_t(std::min<int64_t>(left, int64_t(24) * 3600 * 1000)), false);  // a long one, in legs
    else reminderRing(false);
    return true;
}

#ifdef MYSHELL_HAVE_SKIA

void Interface::reminderRing(bool missed) {
    if (shellPresent()) return;  // the shell's AlarmManager rings it
    if (reminderCard_) return;
    if (!overlay_) {  // no overlay yet (the Skia bar starts after the load): the next tick tries again
        reminderSig_.clear();
        return;
    }
    char when[16] = "";
    const std::time_t t = std::time_t(reminderTarget_ / 1000);
    std::tm tm{};
    localtime_r(&t, &tm);
    std::strftime(when, sizeof when, "%H:%M", &tm);
    ui::NoticeSpec spec;
    spec.icon = "alarm";
    spec.title = reminderLabel_.empty() ? "Reminder" : reminderLabel_;
    spec.body = missed ? std::string("Missed: it was set for ") + when + ", while the shell wasn't running." : std::string("Set for ") + when + ".";
    spec.buttons = {{"dismiss", "Dismiss"}};
    reminderContent_ = std::make_shared<ui::NoticeContent>(std::move(spec), [this](const std::string &a) {
        if (a == "hide") {
            if (overlay_) overlay_->hideNonModal();
            return;
        }
        reminderClose();
        // Dismissed: the shell's AlarmManager would write state "" (persist()).
        qs::setRaw(qs::shellConfPath(), "Reminder", "state", "");
        reminderSig_.clear();
    });
    reminderCard_ = overlay_->show(reminderContent_.get(), ui::Backdrop::Transparent, 0.f, ui::CriticalOverlay::kPriorityDefault, false);
    host.spawn("exec canberra-gtk-play -i alarm-clock-elapsed 2>/dev/null");
    // Rang: "finished" until dismissed, as the shell keeps it.
    qs::setRaw(qs::shellConfPath(), "Reminder", "state", "finished");
    host.info("reminder: " + reminderLabel_ + (missed ? " (missed)" : ""));
}

void Interface::reminderClose() {
    if (overlay_ && reminderCard_) overlay_->close(reminderCard_);
    reminderCard_ = 0;
}

#else

void Interface::reminderRing(bool) {}
void Interface::reminderClose() {}

#endif

}  // namespace stillwater::iface
