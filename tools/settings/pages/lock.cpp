// Settings > Lock screen (ported from the Qt Settings): the PIN and the fingerprint. How the
// machine signs in is its own page (signin.cpp). Everything goes to the plugin over myshell-wm.sock:
//   GET_LOCK_PIN / SET_LOCK_PIN <pin> <password> / CLEAR_LOCK_PIN   (EVENT:LOCK_PIN, _RESULT)
//   GET_AUTOLOGIN                                                  (EVENT:AUTOLOGIN <-1|0|1> <admin|user>; for signin.cpp)
//   RETURN_TO_GDM                                                  (EVENT:RETURN_TO_GDM ok|...)
// The PIN is this account's own: a person's lives in their home (the plugin writes it through
// their mirror); the lock offers it once they've signed in with their password this boot.
//
// Fingerprint: fprintd's, straight over the system bus (util/fprint.hpp, a worker thread whose fd
// is in run()'s poll): the reader, this user's prints, adding one (fprintd's enrollment: a scan per
// stage, polkit may ask for the password first) and removing one. The lock verifies with them;
// the polkit prompt does when pam_fprintd is in the system's PAM stack
// (stillwater-system-setup fingerprint on). Below the card, for someone new to it: where the
// finger works (the lock; sudo and permission prompts, read from the PAM stack by
// fingerprint_pam.hpp, with a switch that pkexecs the distribution's tool; never the first sign-in)
// and what to do when the reader misbehaves.
#include "app.hpp"
#include "plugins/preview.hpp"
#include "command_link.hpp"
#include "pointer_prefs.hpp"
#include "util/i18n.hpp"

#include <algorithm>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <unistd.h>

namespace settings {
using namespace kit;
using stillwater::svc::monoMs;

namespace {
// One request; the lines that came back until one starts with each of `want` (or the timeout).
std::vector<std::string> wmAsk(const std::string &line, std::vector<std::string> want, int timeoutMs) {
    std::vector<std::string> got;
    const int fd = connectWm();
    if (fd < 0) return got;
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (sendLine(fd, line + "\n")) {
        std::string buf;
        char chunk[4096];
        while (!want.empty()) {
            const ssize_t n = ::recv(fd, chunk, sizeof chunk, 0);
            if (n <= 0) break;
            buf.append(chunk, size_t(n));
            for (size_t nl; (nl = buf.find('\n')) != std::string::npos;) {
                const std::string l = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                for (auto it = want.begin(); it != want.end(); ++it)
                    if (l.rfind(*it, 0) == 0) {
                        got.push_back(l);
                        want.erase(it);
                        break;
                    }
            }
        }
    }
    ::close(fd);
    return got;
}
std::string after(const std::vector<std::string> &lines, const std::string &prefix) {
    for (const auto &l : lines)
        if (l.rfind(prefix, 0) == 0) return l.substr(prefix.size());
    return "";
}
}  // namespace

void App::lockQuery() {
    lockQueried_ = true;
    const auto pin = wmAsk("GET_LOCK_PIN", {"EVENT:LOCK_PIN "}, 1000);
    lockPinSet_ = pin.empty() ? -1 : after(pin, "EVENT:LOCK_PIN ") == "1";
    const auto al = wmAsk("GET_AUTOLOGIN", {"EVENT:AUTOLOGIN "}, 4000);
    const std::string v = after(al, "EVENT:AUTOLOGIN ");
    autologin_ = v.empty() ? -1 : std::atoi(v.c_str());
    lockGreeter_ = v.find("greeter") != std::string::npos;
}

// How the lock looks: Horizon (built in), or a plugin's (docs/plugins.md "Lock screens"). The lock reads the choice
// itself (plugins::lockChoice) and falls back to Horizon when that one can't run.
void App::lockLooks(float x, float &y, float w) {
    const auto &P = ui_.pal();
    namespace pl = stillwater::plugins;
    struct Row {
        std::string key, title, sub, package;
        const char *icon = "lock";
        bool on = true, asks = false, bad = false, chosen = false;
    };
    pkgRefresh(false);
    const pl::LockChoice now = pl::lockChoice();
    std::vector<Row> rows{{"", "Horizon", "Built in", "", "lock"}};
    bool found = false, runs = false;
    for (const auto &p : pkgs_) {
        const auto &m = p.manifest;
        for (const auto &s : m.lockScreens) {
            Row r{m.id + "/" + s.id, s.title.empty() ? s.id : s.title, "", m.id, "lock_clock"};
            const bool see = m.permissions & pl::PermWmRead;
            r.bad = !p.error.empty();
            r.on = !r.bad && pkgEnabled_.enabled(m.id);
            r.asks = r.on && (m.permissions & ~pkgEnabled_.granted(m.id)) != 0;
            r.chosen = now == pl::LockChoice{m.id, s.id};
            r.sub = "From " + (m.name.empty() ? m.id : m.name) + " \u00b7 ";
            r.sub += r.bad ? "it can't run" : !r.on ? "the plugin is turned off" : r.asks ? "it waits for your permission"
                     : see ? "Private: it sees what you type and your open apps, and can't send anything out"
                           : "Private: it sees what you type, and can't send anything out";
            if (r.chosen) found = true, runs = r.on && !r.bad;
            if (r.chosen && !runs) r.sub += ", so Horizon shows";
            rows.push_back(std::move(r));
        }
    }
    rows.front().chosen = !found;
    section("locklook", "Look", x, y, w);
    label(ui_, rows.size() > 1 ? "The system checks your password, whichever is used. If a plugin's fails, Horizon takes over."
                               : "Lock screens from plugins show here once installed.",
          {x + 4, y - 6, w - 8, 22}, type::bodyMedium, P.colorOnSurfaceVariant);
    y += 24;
    constexpr float kRowH = 72;
    card({x, y, w, kRowH * float(rows.size())});
    for (size_t i = 0; i < rows.size(); ++i) {
        const Row &r = rows[i];
        if (i) fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.6f));
        const bool usable = r.on && !r.asks && !r.bad, inUse = r.chosen && r.on && !r.asks;
        const PillSpec pill{.text = inUse ? "In use" : r.bad ? "Details" : r.asks ? "Allow..." : usable ? "Use" : "Turn on",
                            .variant = inUse || r.bad ? PillVariant::Tonal : PillVariant::Filled, .compact = true, .enabled = !inUse && !readOnly_};
        const float pw = pillWidth(ui_, pill);
        const Box slot = listRow(ui_, "lock/look/row/" + r.package, {x + 4, y + 4, w - 8, kRowH - 8}, {
            .text = r.title,
            .supportingText = r.sub,
            .leftPadding = pl::preview::kRowLead,
            .trailingWidth = pw,
            .flags = r.package.empty() ? kNoHover : kClick,
        });
        const Box square = pl::preview::rowSquare({x + 4, y + 4, w - 8, kRowH - 8});
        const float seen = r.bad || !r.on ? 0.5f : 1.f;
        if (const auto *p = r.package.empty() ? nullptr : pkgFind(r.package)) pl::preview::tile(ui_, square, p->manifest, p->dir, seen);
        else pl::preview::tile(ui_, square, r.icon, seen);
        pillButton(ui_, r.bad ? "lock/look/row/" + r.package : usable ? "lock/look/use/" + r.key : "lock/look/on/" + r.package,
                   slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
        y += kRowH;
    }
    y += 24;
}

// "" is Horizon, else <package>/<screen>.
void App::lockUse(const std::string &key) {
    const size_t at = key.find('/');
    if (at == std::string::npos ? stillwater::plugins::setLockChoice({}) : stillwater::plugins::setLockChoice({key.substr(0, at), key.substr(at + 1)})) return;
    notify({Notice::Info, "Couldn't save the choice (" + stillwater::plugins::lockChoicePath() + ")."});
}

void App::lockPage(float x, float &y, float w) {
    if (!lockQueried_) lockQuery();
    const auto &P = ui_.pal();
    lockLooks(x, y, w);
    section("lock", stillwater::i18n::tr("settings.section.lock.lock", "Lock screen"), x, y, w);
    label(ui_, stillwater::i18n::tr("settings.lock.pinInfo", "A PIN unlocks the lock screen once you've signed in with your password. After a restart, or two wrong PINs, the password is asked again."),
          {x + 4, y, w - 8, 32}, type::bodyMedium, P.colorOnSurfaceVariant);
    y += 44;

    // The PIN.
    const float pad = 16.f, btnW = 88.f;
    const float pinBottom = y + (lockNote_.empty() ? 156.f : 184.f);
    card({x, y, w, pinBottom - y});
    float yy = y + 8;
    listRow(ui_, "lock/status", {x + 4, yy, w - 8, 52},
            {.icon = "pin",
             .text = lockPinSet_ == 1 ? stillwater::i18n::tr("settings.lock.pinSet", "A PIN is set")
                                      : lockPinSet_ == 0 ? stillwater::i18n::tr("settings.lock.noPin", "No PIN")
                                                         : stillwater::i18n::tr("settings.lock.noAnswer", "The compositor didn't answer"),
             .supportingText = lockPinSet_ == 1 ? stillwater::i18n::tr("settings.lock.pinChangeHint", "Type a new one below to change it")
                                                : stillwater::i18n::tr("settings.lock.pinDigits", "4 to 8 digits"),
             .trailingWidth = lockPinSet_ == 1 ? btnW + 8 : 0, .flags = kNoHover});
    if (lockPinSet_ == 1)
        pillButton(ui_, "lock/clear", x + w - pad - btnW, yy + 10,
                   {.text = stillwater::i18n::tr("common.remove", "Remove"), .icon = "delete", .variant = PillVariant::Tonal, .destructive = true, .zoomHover = true, .width = btnW});
    yy += 60;
    const float fieldW = (w - 2 * pad - btnW - 16) / 2;
    lockPinBox_ = {x + pad, yy, fieldW, 38};
    lockPwBox_ = {x + pad + fieldW + 8, yy, fieldW, 38};
    textField(ui_, "lock/pin", lockPinBox_, lockPin_, {.placeholder = stillwater::i18n::tr("settings.lock.newPin", "New PIN"), .password = true, .focused = focus_ == 9});
    textField(ui_, "lock/pw", lockPwBox_, lockPw_, {.placeholder = stillwater::i18n::tr("settings.lock.yourPassword", "Your password"), .password = true, .revealable = true, .focused = focus_ == 10});
    const bool can = lockPin_.text.size() >= 4 && !lockPw_.text.empty();
    pillButton(ui_, "lock/set", x + w - pad - btnW, yy + 3,
               {.text = lockPinSet_ == 1 ? stillwater::i18n::tr("common.change", "Change") : stillwater::i18n::tr("common.set", "Set"), .icon = "check", .variant = PillVariant::Filled, .zoomHover = true, .enabled = can, .width = btnW});
    yy += 50;
    if (!lockNote_.empty()) {
        glyph(ui_, lockNoteOk_ ? "check_circle" : "error", x + pad + 6, yy + 8, 14, lockNoteOk_ ? P.primary : P.errorColor);
        label(ui_, lockNote_, {x + pad + 20, yy, w - 2 * pad - 20, 20}, type::bodyMedium, lockNoteOk_ ? P.colorOnSurfaceVariant : P.errorColor);
        yy += 28;
    }
    y = std::max(yy, pinBottom) + 24;  // below the card, which is taller than its rows

    fingerprintSection(x, y, w);
}

bool App::lockEvent(const Event &e) {
    if (fingerprintEvent(e)) {
        dirty_ = true;
        return true;
    }
    std::string rest;
    if (e.under("lock/look/use/", &rest) || e.is("lock/look/use/")) {
        if (!readOnly_) lockUse(rest);
    } else if (e.under("lock/look/on/", &rest)) {
        // Turned on as the Plugins page does: what it asks for comes first.
        if (const auto *p = pkgFind(rest); p && p->error.empty() && !readOnly_) {
            if (p->manifest.permissions == 0) pkgSetEnabled(rest, true, 0);
            else {
                pkgConsent_ = rest;
                pkgDetail_.clear();
                navigate("plugins");
            }
        }
    } else if (e.under("lock/look/row/", &rest)) {
        if (!rest.empty()) navigate("plugins/" + rest);
    } else if (e.is("lock/set")) {
        if (readOnly_ || lockPin_.text.size() < 4 || lockPw_.text.empty()) return true;
        const auto r = wmAsk("SET_LOCK_PIN " + lockPin_.text + " " + lockPw_.text, {"EVENT:LOCK_PIN_RESULT "}, 15000);
        const std::string v = after(r, "EVENT:LOCK_PIN_RESULT ");
        lockNoteOk_ = v == "set";
        lockNote_ = v == "set" ? "PIN saved." : v == "wrong_password" ? "That password isn't right." : v == "invalid" ? "A PIN is 4 to 8 digits." : v == "wait" ? "Too many wrong passwords. Wait a little."
                    : v == "unavailable" ? "The sign-in service that keeps PINs isn't running, or needs a restart after an update (./install.sh --system)."
                    : v.empty() ? "The compositor didn't answer." : "Couldn't save the PIN.";
        explicit_bzero(lockPw_.text.data(), lockPw_.text.size());
        lockPin_.clear(monoMs());
        lockPw_.clear(monoMs());
        focus(0);
        lockQuery();
    } else if (e.is("lock/clear")) {
        if (readOnly_) return true;
        const auto r = wmAsk("CLEAR_LOCK_PIN", {"EVENT:LOCK_PIN_RESULT "}, 3000);
        lockNoteOk_ = after(r, "EVENT:LOCK_PIN_RESULT ") == "cleared";
        lockNote_ = lockNoteOk_ ? "PIN removed: the password unlocks." : "Couldn't remove the PIN.";
        lockQuery();
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

// ---- Fingerprint ----------------------------------------------------------------------------

void App::fingerprintSection(float x, float &y, float w) {
    if (!fpQueried_) {
        fpQueried_ = true;
        fpReader_ = -1;
        fpWorker_.start(fprint::Worker::Op::List);
        if (fpPamPid_ < 0) fpPam_ = fpPamProbe();
    }
    const auto &P = ui_.pal();
    section("fingerprint", "Fingerprint", x, y, w);
    label(ui_, "An enrolled finger unlocks the lock screen and, turned on below, answers sudo and permission prompts.",
          {x + 4, y, w - 8, 32}, type::bodyMedium, P.colorOnSurfaceVariant);
    y += 44;
    const float pad = 16.f, btnW = 96.f;
    const bool enrolling = !fpEnrolling_.empty();
    const bool busy = fpWorker_.running();

    // The finger choices for "Add": the ones not enrolled, as pills that wrap.
    std::vector<std::string> free;
    for (const auto &f : fprint::fingerNames())
        if (std::find(fpFingers_.begin(), fpFingers_.end(), f) == fpFingers_.end()) free.push_back(f);
    struct Pill { std::string id; float x, y; PillSpec spec; };
    std::vector<Pill> pills;
    float pickH = 0;
    if (fpPicking_ && !enrolling) {
        float px = 0, py = 0;
        const float inner = w - 2 * pad;
        for (const auto &f : free) {
            PillSpec ps{.text = fprint::fingerLabel(f), .variant = PillVariant::Tonal, .zoomHover = true};
            const float pw = pillWidth(ui_, ps);
            if (px > 0 && px + pw > inner) px = 0, py += 40;
            pills.push_back({"fp/pick/" + f, px, py, ps});
            px += pw + 8;
        }
        pickH = 28 + py + 32 + 8 + 40;  // the label, the pills, the cancel row
    }

    // The card's height first.
    float h = 8 + 60;  // the reader row
    if (fpReader_ == 1) {
        h += float(fpFingers_.size()) * 52;
        if (enrolling) h += 116;
        else if (fpPicking_) h += pickH;
        else h += 48;
    }
    if (!fpMsg_.empty()) h += 28;
    h += 8;
    card({x, y, w, h});
    float yy = y + 8;

    const std::string readerText = fpReader_ < 0 ? "Looking for a fingerprint reader…" : fpReader_ == 0 ? "No fingerprint reader" : (fpName_.empty() ? "Fingerprint reader" : fpName_);
    const std::string readerSub = fpReader_ < 0  ? "Asking fprintd"
                                  : fpReader_ == 0 ? fpNone_
                                  : fpFingers_.empty() ? "No fingerprints enrolled yet"
                                  : fpFingers_.size() == 1 ? "1 fingerprint enrolled"
                                                           : std::to_string(fpFingers_.size()) + " fingerprints enrolled";
    listRow(ui_, "fp/reader", {x + 4, yy, w - 8, 52}, {.icon = "fingerprint", .text = readerText, .supportingText = readerSub, .flags = kNoHover});
    yy += 60;
    if (fpReader_ == 1) {
        for (const auto &f : fpFingers_) {
            const bool confirm = fpConfirm_ == f;
            listRow(ui_, "fp/row/" + f, {x + 4, yy, w - 8, 48},
                    {.icon = "check_circle", .text = fprint::fingerLabel(f), .trailingWidth = btnW + 8, .flags = kNoHover});
            pillButton(ui_, "fp/del/" + f, x + w - pad - btnW, yy + 8,
                       {.text = confirm ? "Sure?" : "Remove", .icon = "delete", .variant = PillVariant::Tonal, .destructive = true, .zoomHover = true,
                        .enabled = !busy && !readOnly_, .width = btnW});
            yy += 52;
        }
        if (enrolling) {
            // The enrollment: what to do, a bar of the stages, what the last scan said.
            const std::string what = !fpScanning_ ? "Waiting for permission…"
                                                  : (fpSwipe_ ? "Swipe your " : "Touch the reader with your ") + [&] {
                                                        std::string l = fprint::fingerLabel(fpEnrolling_);
                                                        if (!l.empty()) l[0] = char(std::tolower((unsigned char)l[0]));
                                                        return l;
                                                    }();
            glyph(ui_, "fingerprint", x + pad + 18, yy + 22, 32, P.primary);
            label(ui_, what, {x + pad + 48, yy + 4, w - 2 * pad - 48 - btnW - 8, 24}, type::titleSmall, P.colorOnSurface);
            label(ui_, fpScanMsg_.empty() ? (fpStages_ > 0 ? "Scan " + std::to_string(std::min(fpStage_ + 1, fpStages_)) + " of " + std::to_string(fpStages_) : "")
                                          : fpScanMsg_,
                  {x + pad + 48, yy + 28, w - 2 * pad - 48 - btnW - 8, 20}, type::bodyMedium, P.colorOnSurfaceVariant);
            pillButton(ui_, "fp/cancel", x + w - pad - btnW, yy + 8, {.text = "Cancel", .variant = PillVariant::Tonal, .zoomHover = true, .width = btnW});
            const Box bar{x + pad, yy + 64, w - 2 * pad, 8};
            fill(ui_, bar, 4, P.surfaceContainerHighest);
            const float k = fpStages_ > 0 ? std::clamp(float(fpStage_) / float(fpStages_), 0.f, 1.f) : 0.f;
            if (k > 0) fill(ui_, {bar.x, bar.y, std::max(8.f, bar.w * k), bar.h}, 4, P.primary);
            yy += 116;
        } else if (fpPicking_) {
            label(ui_, free.empty() ? "Every finger is enrolled." : "Which finger?", {x + pad, yy, w - 2 * pad, 20}, type::bodyMedium, P.colorOnSurfaceVariant);
            for (const Pill &p : pills) pillButton(ui_, p.id, x + pad + p.x, yy + 28 + p.y, p.spec);
            pillButton(ui_, "fp/pickcancel", x + w - pad - btnW, yy + pickH - 40, {.text = "Cancel", .variant = PillVariant::Text, .zoomHover = true, .width = btnW});
            yy += pickH;
        } else {
            pillButton(ui_, "fp/add", x + pad, yy + 4,
                       {.text = "Add a fingerprint", .icon = "add", .variant = PillVariant::Filled, .zoomHover = true,
                        .enabled = !busy && !readOnly_ && !free.empty()});
            yy += 48;
        }
    }
    if (!fpMsg_.empty()) {
        glyph(ui_, fpMsgOk_ ? "check_circle" : "error", x + pad + 6, yy + 8, 14, fpMsgOk_ ? P.primary : P.errorColor);
        label(ui_, fpMsg_, {x + pad + 20, yy, w - 2 * pad - 20, 20}, type::bodyMedium, fpMsgOk_ ? P.colorOnSurfaceVariant : P.errorColor);
        yy += 28;
    }
    y = yy + 8 + 24;
    fingerprintHelp(x, y, w);
}

// Where the finger works, then what to do when it doesn't.
void App::fingerprintHelp(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const float pad = 16.f;
    if (fpReader_ == 1) {
        label(ui_, "Where it works", {x + 4, y, w - 8, 24}, type::titleSmall, P.primary);
        y += 28;
        const bool running = fpPamPid_ > 0;
        const bool on = fpPam_.on();
        const bool can = fpPam_.module && fpPam_.tool != FpPam::Tool::None && !running && !readOnly_;
        const bool hasInstallCmd = !fpPam_.module && fpPam_.installHint.rfind("sudo ", 0) == 0;
        const std::string pamSub = running                         ? "Waiting for an administrator's password…"
                                   : hasInstallCmd                 ? "Needs pam_fprintd first"
                                   : !fpPam_.module                ? "Needs pam_fprintd first: " + fpPam_.installHint
                                   : fpPam_.sudo && fpPam_.polkit  ? "On: your finger first; a miss or a few seconds' wait brings the password"
                                   : fpPam_.polkit                 ? "On for permission prompts; sudo still asks for your password"
                                   : fpPam_.sudo                   ? "On for sudo; permission prompts still ask for your password"
                                   : fpPam_.tool != FpPam::Tool::None ? "Off: they ask for your password only"
                                                                      : "Off: add \"auth sufficient pam_fprintd.so\" to /etc/pam.d/polkit-1";
        std::vector<std::string> msg;
        if (!fpPamMsg_.empty()) msg = wrap(ui_, fpPamMsg_, type::bodyMedium, w - 2 * pad - 20, 3);
        const float pamExtraH = hasInstallCmd ? 22.f : 0.f;
        card({x, y, w, 8 + 3 * 64 + pamExtraH + (msg.empty() ? 0.f : 8 + 20 * float(msg.size())) + 8});
        float yy = y + 8;
        listRow(ui_, "fp/where/lock", {x + 4, yy, w - 8, 60},
                {.icon = "lock", .text = "Lock screen",
                 .supportingText = fpFingers_.empty() ? "Add a fingerprint first" : "On: touch the reader; after 5 misses, type your password",
                 .flags = kNoHover});
        yy += 64;
        listRow(ui_, "fp/pam", {x + 4, yy, w - 8, 60},
                {.icon = "admin_panel_settings", .text = "Permission prompts and sudo", .supportingText = pamSub, .zoomHover = true,
                 .enabled = can, .trailingWidth = 64, .flags = kClick});
        toggleSwitch(ui_, "fp/pam/sw", x + w - 64, yy + 16, running ? fpPamWant_ : on, can, false);
        if (hasInstallCmd) commandLink(ui_, "fp/cmd/pam", x + 48.f, yy + 54.f, w - 64.f, fpPam_.installHint);
        yy += 64 + pamExtraH;
        listRow(ui_, "fp/where/boot", {x + 4, yy, w - 8, 60},
                {.icon = "power_settings_new", .text = "Sign-in screen",
                 .supportingText = "Always your password: it also unlocks your keyring and app storage", .flags = kNoHover});
        yy += 64;
        if (!msg.empty()) {
            glyph(ui_, fpPamMsgOk_ ? "check_circle" : "error", x + pad + 6, yy + 18, 14, fpPamMsgOk_ ? P.primary : P.errorColor);
            lines(ui_, msg, x + pad + 20, yy + 22, 20, type::bodyMedium, fpPamMsgOk_ ? P.colorOnSurfaceVariant : P.errorColor);
        }
        y += 8 + 3 * 64 + pamExtraH + (msg.empty() ? 0.f : 8 + 20 * float(msg.size())) + 8 + 24;
    }
    if (fpReader_ < 0) return;

    // Trouble with the reader: closed to one row; each answer a title and a few wrapped lines.
    struct Tip { const char *title, *body; };
    static const Tip tips[] = {
        {"No reader found",
         "fprintd has to be installed and running, and libfprint has to support the reader. Some laptop readers need the "
         "maker's driver (a libfprint-tod package) before fprintd sees them."},
        {"\u201cNot allowed\u201d when adding a finger",
         "Adding a finger asks for your password first. Cancelling that prompt, or a wrong password, ends with this message: try again."},
        {"\u201cAnother program is using the reader\u201d",
         "One program at a time can use it, for example sudo waiting in a terminal. Finish or cancel that one. The lock screen "
         "takes the reader back by itself."},
        {"sudo or a prompt doesn't ask for a finger",
         "Turn on Permission prompts and sudo above. In a terminal, sudo then says \u201cPlace your finger on the "
         "fingerprint reader\u201d and waits; a miss or a few seconds' wait (10 on Ubuntu) brings the password prompt."},
        {"The lock screen doesn't react",
         "It uses the finger for your own account only: not on the sign-in screen, not when switching to someone else, and "
         "not after 5 misses until you type your password."},
        {"Often not recognised",
         "Remove the finger and add it again, moving it a little between scans so the whole pad is covered. A clean, dry finger "
         "helps, and a second finger gives you another way in."},
    };
    const float tw = w - 2 * pad;
    std::vector<std::vector<std::string>> bodies;
    float th = 0;
    if (fpHelp_) {
        for (const Tip &t : tips) {
            bodies.push_back(wrap(ui_, t.body, type::bodyMedium, tw, 5));
            th += 24 + 19 * float(bodies.back().size()) + 12;
        }
        th += 4;
    }
    card({x, y, w, 8 + 52 + th + 8});
    float yy = y + 8;
    listRow(ui_, "fp/help", {x + 4, yy, w - 8, 52},
            {.icon = "help", .text = "Trouble with the reader?",
             .supportingText = fpHelp_ ? "What usually goes wrong, and what to do" : "Show what usually goes wrong, and what to do",
             .zoomHover = true, .trailingWidth = 48, .flags = kClick});
    glyph(ui_, fpHelp_ ? "expand_less" : "expand_more", x + w - 32, yy + 26, 22, P.colorOnSurfaceVariant);
    yy += 52 + 4;
    for (size_t i = 0; fpHelp_ && i < std::size(tips); ++i) {
        label(ui_, tips[i].title, {x + pad, yy, tw, 22}, type::titleSmall, P.colorOnSurface);
        lines(ui_, bodies[i], x + pad, yy + 22 + 14, 19, type::bodyMedium, P.colorOnSurfaceVariant);
        yy += 24 + 19 * float(bodies[i].size()) + 12;
    }
    y += 8 + 52 + th + 8 + 24;
}

void App::fingerprintPamRun(bool on) {
    if (fpPamPid_ > 0) return;
    const auto argv = fpPamCommand(fpPam_, on);
    if (argv.empty()) return;
    fpPamMsg_.clear();
    fpPamMsgOk_ = false;
    if (!pkexecStart(argv, fpPamMsg_)) return;
    fpPamWant_ = on;
}

void App::lockReturnToGdm() { wmAsk("RETURN_TO_GDM", {"EVENT:RETURN_TO_GDM "}, 2000); }

// Runs argv as root behind the polkit prompt, not waiting for it: its end comes to
// fingerprintPamDone() through run()'s poll.
bool App::pkexecStart(const std::vector<std::string> &argv, std::string &error) {
    static const char *const kPkexec = "/usr/bin/pkexec";
    if (::access(kPkexec, X_OK) != 0) {
        error = "pkexec isn't installed (polkit's), so Settings can't ask for an administrator";
        return false;
    }
    int out[2];
    if (::pipe2(out, O_CLOEXEC) != 0) {
        error = "Couldn't start pkexec";
        return false;
    }
    // Everything the child needs, made before fork (the worker threads may hold malloc's lock).
    std::vector<char *> args{const_cast<char *>(kPkexec)};
    for (const auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
    args.push_back(nullptr);
    const pid_t pid = ::fork();
    if (pid == 0) {
        const int devnull = ::open("/dev/null", O_RDONLY);
        ::dup2(devnull, STDIN_FILENO);
        ::dup2(out[1], STDOUT_FILENO);
        ::dup2(out[1], STDERR_FILENO);
        for (int fd = 3; fd < 1024; ++fd) ::close(fd);
        ::signal(SIGPIPE, SIG_DFL);
        ::execv(kPkexec, args.data());
        ::_exit(127);
    }
    ::close(out[1]);
    if (pid < 0) {
        ::close(out[0]);
        error = "Couldn't start pkexec";
        return false;
    }
    ::fcntl(out[0], F_SETFL, ::fcntl(out[0], F_GETFL) | O_NONBLOCK);
    fpPamPid_ = pid;
    fpPamOut_ = out[0];
#ifdef SYS_pidfd_open
    fpPamFd_ = int(::syscall(SYS_pidfd_open, pid, 0));
#endif
    return true;
}

void App::fingerprintPamDone() {
    if (fpPamPid_ <= 0) return;
    int status = 0;
    const pid_t r = ::waitpid(fpPamPid_, &status, WNOHANG);
    if (r == 0) return;  // still asking
    std::string out;
    char buf[2048];
    for (ssize_t n; (n = ::read(fpPamOut_, buf, sizeof buf)) > 0;) out.append(buf, size_t(n));
    ::close(fpPamOut_);
    if (fpPamFd_ >= 0) ::close(fpPamFd_);
    fpPamOut_ = fpPamFd_ = -1;
    fpPamPid_ = -1;
    const int code = r > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    fpPam_ = fpPamProbe();
    // The stack decides, not the exit code: a tool can succeed and leave a hand-edited file alone.
    if (fpPam_.on() == fpPamWant_) {
        fpPamMsgOk_ = true;
        fpPamMsg_ = fpPamWant_ ? "Turned on. sudo and permission prompts now ask for your finger first."
                               : "Turned off. sudo and permission prompts ask for your password only.";
    } else {
        fpPamMsgOk_ = false;
        std::string last;
        for (size_t at = 0; at < out.size();) {
            size_t nl = out.find('\n', at);
            if (nl == std::string::npos) nl = out.size();
            std::string l = out.substr(at, nl - at);
            l.erase(0, l.find_first_not_of(" \t"));
            if (!l.empty()) last = l;
            at = nl + 1;
        }
        fpPamMsg_ = code == 126 ? "Cancelled: nothing changed."
                    : code == 127 && last.empty() ? "Not allowed: this needs an administrator's password."
                    : "Nothing changed" + (last.empty() ? std::string(".") : ": " + last);
    }
    dirty_ = true;
}

bool App::fingerprintEvent(const Event &e) {
    std::string rest;
    if (e.is("fp/cmd/pam")) {
        openTerminal(fpPam_.installHint);
        return true;
    }
    if (e.is("fp/add")) {
        if (readOnly_ || fpWorker_.running()) return true;
        fpPicking_ = true;
        fpConfirm_.clear();
        fpMsg_.clear();
    } else if (e.is("fp/pam") || e.is("fp/pam/sw")) {
        if (readOnly_ || fpPamPid_ > 0 || !fpPam_.module) return true;
        fingerprintPamRun(!fpPam_.on());
    } else if (e.is("fp/help")) {
        fpHelp_ = !fpHelp_;
    } else if (e.is("fp/pickcancel")) {
        fpPicking_ = false;
    } else if (e.under("fp/pick/", &rest)) {
        if (readOnly_ || fpWorker_.running()) return true;
        fpPicking_ = false;
        fpEnrolling_ = rest;
        fpStage_ = 0;
        fpScanning_ = false;
        fpScanMsg_.clear();
        fpMsg_.clear();
        fpWorker_.start(fprint::Worker::Op::Enroll, rest);
    } else if (e.is("fp/cancel")) {
        fpWorker_.stop();
        fpEnrolling_.clear();
        fpMsg_.clear();
        fpWorker_.start(fprint::Worker::Op::List);
    } else if (e.under("fp/del/", &rest)) {
        if (readOnly_ || fpWorker_.running()) return true;
        if (fpConfirm_ != rest) {
            fpConfirm_ = rest;
            return true;
        }
        fpConfirm_.clear();
        fpMsg_.clear();
        fpWorker_.start(fprint::Worker::Op::Delete, rest);
    } else {
        return false;
    }
    return true;
}

void App::fingerprintTake() {
    for (fprint::Event &ev : fpWorker_.take()) {
        switch (ev.kind) {
        case fprint::Event::Device:
            fpReader_ = 1;
            fpName_ = ev.name;
            fpSwipe_ = ev.scanType == "swipe";
            fpStages_ = ev.stages;
            break;
        case fprint::Event::NoDevice:
            fpReader_ = 0;
            fpNone_ = fprint::errorText(ev.error, ev.message);
            if (fpNone_ == "No fingerprint reader") fpNone_ = "Plug one in, or check that the laptop's reader is supported by libfprint";
            break;
        case fprint::Event::Fingers:
            fpFingers_ = std::move(ev.fingers);
            break;
        case fprint::Event::Scanning:
            fpScanning_ = ev.done;
            break;
        case fprint::Event::Status:
            if (fpEnrolling_.empty()) break;
            if (ev.result == "enroll-stage-passed") ++fpStage_;
            fpScanMsg_ = fprint::statusText(ev.result, fpSwipe_);
            if (ev.done) {
                fpMsgOk_ = ev.result == "enroll-completed";
                fpMsg_ = fpMsgOk_ ? fprint::fingerLabel(fpEnrolling_) + " added" : fpScanMsg_;
                fpEnrolling_.clear();
            }
            break;
        case fprint::Event::Error:
            fpMsgOk_ = false;
            fpMsg_ = fprint::errorText(ev.error, ev.message);
            fpEnrolling_.clear();
            break;
        case fprint::Event::Finished:
            fpEnrolling_.clear();
            fpScanning_ = false;
            break;
        }
    }
    dirty_ = true;
}

}  // namespace settings
