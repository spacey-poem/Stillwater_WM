// The settings timers in the interface: myshell-settingsd's "timers" service
// (tools/settingsd, docs/settingsd.md) owns them: what can be timed (dark
// mode, Do Not Disturb, Stay awake, the idle steps, ...), the running timers,
// the repeating schedules, SettingsTimers.conf, and putting each value back.
// The plugin is a client of it (services/settingsd_client.hpp, the same one
// the Settings app uses): one connection to myshell-settings.sock, SUBSCRIBE
// timers, its state shown where the plugin draws timers:
//   - the command palette's Settings Timer entries (a provider of the
//     plugin's own: one per setting, one per schedule) and its timer card;
//   - the clock popout's Timers column (ui/topbar_glue.cpp fills both).
// What they decide goes back as "DO timers <verb> <args>".
//
//   msg plugin timers [list]                       the settings, timers, schedules
//   msg plugin timers <verb> <args>                any of the daemon's verbs, e.g.
//     start darkMode 1 +3600                       dark for an hour
//     cancel <id|key>   keep <id|key>
//     schedule add darkMode 0 127 420 660          light every day 07:00-18:00
//
// Without the daemon (a nested run without it) there are no settings timers:
// the palette lists none and the clock popout's column says why.

#include "interface.hpp"

#include "services/settingsd_client.hpp"

#include <cctype>
#include <sstream>
#include <unistd.h>

namespace stillwater::iface {
namespace {

constexpr const char kPid[] = "plugin.timers";
constexpr const char kGroup[] = "Settings Timer";
constexpr uint32_t kRetryMs = 2000;

std::string enc(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += char(c);
        else o += '%', o += hex[c >> 4], o += hex[c & 15];
    }
    return o;
}

}  // namespace

void Interface::timersInit() {
    // The daemon of whoever is on screen: this account's by its path; another's (phase 7: every
    // person) through the switch helper, which connects as them and hands the socket over.
    timers_ = std::make_unique<settingsd::SettingsdClient>("plugin", [this]() -> int {
        const uint32_t owner = ownerUid();
        if (owner == primaryUid()) return -2;
        std::vector<std::string> lines;
        std::vector<int> fds;
        const bool ok = helperCall(helperRequest("SETTINGSD", owner), lines, &fds, 3000) && !lines.empty() && lines[0].rfind("OK", 0) == 0;
        if (ok && !fds.empty()) {
            for (size_t i = 1; i < fds.size(); ++i) ::close(fds[i]);
            return fds[0];
        }
        for (int fd : fds) ::close(fd);
        return -1;
    });
    timersService();
}

// Reads what came, follows the fd (a reconnect is a new one), retries while it's away.
void Interface::timersService() {
    if (!timers_) return;
    const bool changed = timers_->service();
    if (timers_->fd() != timersFd_) {
        if (timersWatch_) host.fdUnwatch(timersWatch_);
        timersWatch_ = 0;
        timersFd_ = timers_->fd();
        if (timersFd_ >= 0) timersWatch_ = host.fdWatch(timersFd_);
    }
    // Reconnecting: a timer while there's no connection.
    if (timersFd_ < 0 && !timersTimer_) timersTimer_ = host.timerStart(kRetryMs, false);
    for (const std::string &e : timers_->takeErrors()) host.error("timers: " + e);
    if (changed) timersChanged();
}

bool Interface::timersFdReady(ms_handle watch) {
    if (!watch || watch != timersWatch_) return false;
    timersService();
    return true;
}

bool Interface::timersTimer(ms_handle t) {
    if (!t || t != timersTimer_) return false;
    timersTimer_ = 0;
    timersService();
    return true;
}

void Interface::timersChanged() {
    timersFeedPalette();
    if (palette_) paletteNativeRefresh("plugin.settings");  // a timer now holds (or let go of) a setting
    skiaBarSync();  // the clock popout's column and the palette's card
    if (ext_) ext_->systemChanged({"timers"});  // a plugin bar's indicator and its calendar
}

// The palette's Settings Timer entries: one per setting (`settimer:<key>`, its card), one per
// schedule (`schedule:<id>`, the card on that schedule).
void Interface::timersFeedPalette() {
    if (!timers_) return;
    paletteEnsure();
    const settingsd::TimersState &st = timers_->timers();
    std::vector<std::string> items;
    auto item = [&](const std::string &id, const std::string &title, const std::string &desc, const std::string &icon,
                    const std::string &action) {
        items.push_back(enc(id) + "," + enc(title) + "," + enc(desc) + "," + enc("symbol:" + icon) + "," + enc(action) + ",0");
    };
    for (const settingsd::TimerSetting &s : st.catalog) {
        const settingsd::TimerRun *t = st.timerFor(s.key);
        const std::string desc = t ? t->valueLabel + " until " + t->endLabel + ", then " + t->restoreLabel
                                   : (s.currentLabel.empty() ? "" : "Now " + s.currentLabel + " · ") + s.description;
        item("timer:" + s.key, s.name, desc, s.icon.empty() ? "timer" : s.icon, "settimer:" + s.key);
    }
    for (const settingsd::TimerSchedule &s : st.schedules) {
        std::string desc = s.summary;
        if (!s.enabled) desc += " · paused";
        else if (s.active) desc += " · on now";
        else if (s.skipped) desc += " · skipping the next";
        else if (!s.nextLabel.empty()) desc += " · " + s.nextLabel;
        item("schedule:" + s.id, s.name + ": " + s.valueLabel, desc, "event_repeat", "schedule:" + s.id);
    }
    std::string line = std::string("provider ") + kPid + " " + enc(kGroup) + " ";
    for (size_t i = 0; i < items.size(); ++i) line += (i ? ";" : "") + items[i];
    if (items.empty()) line += "-";
    line += " - -";
    if (paletteModel_->feed(line)) {
        palette_->modelChanged();
        paletteUiRefresh();
    }
}

// A verb for the daemon ("start darkMode 1 1731772800000", "schedule skip <id>"); "sync" only
// redraws. The answer comes later (its ERR goes to the log); the state follows by itself.
std::string Interface::timersAct(const std::string &verb, const std::string &args) {
    if (!timers_) return "no timers";
    if (verb == "sync") {
        timersChanged();
        return "synced";
    }
    if (!timers_->timersDo(args.empty() ? verb : verb + " " + args, "Timer " + verb))
        return "myshell-settingsd isn't running: no settings timers";
    return "sent";
}

std::string Interface::timersMsg(std::string_view args) {
    if (!timers_) return "no timers";
    std::istringstream a{std::string(args)};
    std::string verb;
    a >> verb;
    if (!verb.empty() && verb != "list") {
        std::string rest;
        std::getline(a >> std::ws, rest);
        return timersAct(verb, rest);
    }
    const settingsd::TimersState &st = timers_->timers();
    if (!st.connected) return "myshell-settingsd isn't running (no settings timers)\n";
    std::ostringstream o;
    for (const settingsd::TimerSetting &s : st.catalog)
        o << s.key << "  " << s.name << ": " << (s.currentLabel.empty() ? "?" : s.currentLabel) << '\n';
    for (const settingsd::TimerRun &t : st.timers)
        o << "timer " << t.id << "  " << t.key << " " << t.valueLabel << " until " << t.endLabel << ", then " << t.restoreLabel << '\n';
    for (const settingsd::TimerSchedule &s : st.schedules)
        o << "schedule " << s.id << "  " << s.key << " " << s.valueLabel << ", " << s.summary << (s.enabled ? "" : " (paused)")
          << (s.skipped ? " (skipping the next)" : "") << '\n';
    if (st.timers.empty()) o << "no timers running\n";
    return o.str();
}

}  // namespace stillwater::iface
