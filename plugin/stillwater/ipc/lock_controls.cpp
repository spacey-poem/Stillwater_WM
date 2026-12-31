// What the lock screen (tools/lock) shows and does through the plugin, and the palette's Session
// group. Only a connection of the compositor's own account that said HELLO lock is served.
//
//   GET_LOCK_MEDIA                     EVENT:LOCK_MEDIA {...} now, and after each change: the one
//                                      player that's on (playing; else the last one told of while
//                                      it's paused, so what was paused from the lock can go on),
//                                      {} for none. `art` is a small PNG written here: the lock
//                                      decodes no picture a player chose.
//   LOCK_MEDIA play|next|previous|goto <track>   for that player only
//   LOCK_MEDIA seek <seconds>
//   LOCK_APPS count|names|off          EVENT:LOCK_APPS {...} now, and after each change: how many apps have
//                                      windows; `names` (asked for once the password was right): which. The
//                                      lock draws them, or its plugin does (tools/lock/view.cpp).
//   LOCK_APPS close <id>|all           asks their windows to close, as their close buttons do.
//   POWER suspend|reboot|off           systemctl as this account (the greeter's own go through
//                                      the helper: ipc/session.cpp). Never asks for a password,
//                                      nobody could see the card: EVENT:POWER failed instead.
//   LOCK_SAYS now|after <words>        for the screen reader (glue/speech_glue.cpp), while EVENT:READER is on. Never what is typed
//   LOCK_READER                        Super+Alt+S on the lock: the reader on or off
//   SCREEN_OFF / SCREEN_ON             every output through wlopm. The core turns them on itself
//                                      at the first input; ON puts the backlights back, which some
//                                      panels lose with their power (data/stillwater-autostart).
#include "interface.hpp"

#include "services/palette_native.hpp"
#include "util/config.hpp"
#include "util/icons.hpp"

#if defined(MYSHELL_HAVE_SKIA)
#include "ui/draw_util.hpp"

#include "include/core/SkData.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkStream.h"
#include "include/encode/SkPngEncoder.h"
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::iface {

namespace {
constexpr int kLockArtPx = 384;
constexpr size_t kLockUpNext = 24;

const svc::Player *playerToShow(const svc::Media &media, const std::string &told) {
    const svc::Player *playing = nullptr, *last = nullptr;
    for (const svc::Player &p : media.players) {
        if (p.playing() && (!playing || p.bus == media.active)) playing = &p;
        if (p.bus == told && p.status == "Paused") last = &p;
    }
    return playing ? playing : last;
}

#if defined(MYSHELL_HAVE_SKIA)
std::string artPng(const sk_sp<SkImage> &image) {
    const sk_sp<SkImage> raster = image ? image->makeRasterImage(nullptr) : nullptr;
    SkPixmap pm;
    SkDynamicMemoryWStream out;
    SkPngEncoder::Options o;
    o.fZLibLevel = 4;
    if (!raster || !raster->peekPixels(&pm) || !SkPngEncoder::Encode(&out, pm, o)) return {};
    const sk_sp<SkData> d = out.detachAsData();
    return std::string(static_cast<const char *>(d->data()), d->size());
}
#endif
}  // namespace

void Interface::lockMediaSync(ms_handle only) {
    std::vector<ms_handle> locks;
    for (const auto &[c, cl] : clients_)
        if (cl.role == "lock" && cl.uid == primaryUid()) locks.push_back(c);
    if (locks.empty()) {  // unlocked: nothing is kept
        if (!lockArtFile_.empty()) ::unlink(lockArtFile_.c_str());
        lockMediaBus_.clear(), lockMediaLast_.clear(), lockArtUrl_.clear(), lockArtFile_.clear();
        return;
    }
    const svc::Player *p = playerToShow(uiStatus_.media, lockMediaBus_);
    std::ostringstream o;
    o << "EVENT:LOCK_MEDIA {";
    lockMediaBus_ = p ? p->bus : "";
    if (p) {
#if defined(MYSHELL_HAVE_SKIA)
        if (p->artUrl != lockArtUrl_) {
            if (!lockArtFile_.empty()) ::unlink(lockArtFile_.c_str());
            lockArtFile_.clear();
            lockArtUrl_ = p->artUrl;
            const char *rt = std::getenv("XDG_RUNTIME_DIR");
            const std::string png = rt && *rt && !p->artUrl.empty() ? artPng(ui::loadArt(p->artUrl, kLockArtPx)) : std::string();
            if (!png.empty()) {
                const std::string dir = std::string(rt) + "/myshell";
                ::mkdir(dir.c_str(), 0700);
                // A name of its own each time: the lock reads it again when the name changes.
                const std::string file = dir + "/lock-art-" + std::to_string(::getpid()) + "-" + std::to_string(++lockArtSeq_) + ".png";
                if (FILE *f = std::fopen(file.c_str(), "wbe")) {
                    const bool ok = std::fwrite(png.data(), 1, png.size(), f) == png.size();
                    if (std::fclose(f) == 0 && ok) lockArtFile_ = file;
                    else ::unlink(file.c_str());
                }
            }
        }
#endif
        auto text = [&](const char *k, const std::string &v) { o << '"' << k << "\":\"" << jsonEscape(v) << "\","; };
        auto flag = [&](const char *k, bool v) { o << '"' << k << "\":" << (v ? "true" : "false") << ','; };
        text("bus", p->bus);
        text("title", p->title);
        text("artist", p->artist);
        text("album", p->album);
        text("app", p->identity.empty() ? p->name : p->identity);
        text("art", lockArtFile_);
        flag("playing", p->playing());
        flag("toggle", p->playing() ? p->canPause : p->canPlay);
        flag("seek", p->canSeek && p->lengthUs > 0);
        flag("previous", p->canPrevious);
        flag("next", p->canNext);
        o << "\"positionUs\":" << p->positionUs << ",\"lengthUs\":" << p->lengthUs << ",\"stampMs\":" << p->positionStamp << ",\"upNext\":[";
        for (size_t i = 0; i < p->upNext.size() && i < kLockUpNext; ++i) {
            const auto &n = p->upNext[i];
            o << (i ? "," : "") << "{\"id\":\"" << jsonEscape(n.id) << "\",\"title\":\"" << jsonEscape(n.title) << "\",\"artist\":\"" << jsonEscape(n.artist)
              << "\"}";
        }
        o << ']';
    }
    o << '}';
    const std::string line = o.str();
    const bool changed = line != lockMediaLast_;
    lockMediaLast_ = line;
    for (ms_handle c : locks)
        if (changed || c == only) host.sendLine(c, line);
}

// The apps with windows, by app id, as the bars group them.
void Interface::lockAppsSync(ms_handle only) {
    for (auto it = lockApps_.begin(); it != lockApps_.end();) {
        if (const auto c = clients_.find(it->first); c != clients_.end() && c->second.role == "lock") ++it;
        else lockAppsLast_.erase(it->first), it = lockApps_.erase(it);
    }
    if (lockApps_.empty()) return;
    std::map<std::string, int> apps;
    int windows = 0;
    for (const auto &[id, w] : world.windows) {
        if (!w.mapped()) continue;
        ++apps[w.appId];
        ++windows;
    }
    const auto cat = apps_ ? apps_->get() : nullptr;
    for (const auto &[conn, names] : lockApps_) {
        std::ostringstream o;
        o << "EVENT:LOCK_APPS {\"count\":" << apps.size() << ",\"windows\":" << windows;
        if (names) {
            struct Row { std::string name, id, icon; int windows; };
            std::vector<Row> rows;
            for (const auto &[app, n] : apps) {
                const svc::AppEntry *a = cat ? cat->findLoose(app) : nullptr;
                rows.push_back({a && !a->name.empty() ? a->name : app.empty() ? "An app" : app, sysId("app " + app), iconPathLocal(app), n});
            }
            std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.name < b.name; });
            o << ",\"apps\":[";
            for (size_t i = 0; i < rows.size(); ++i)
                o << (i ? "," : "") << "{\"id\":\"" << rows[i].id << "\",\"name\":\"" << jsonEscape(rows[i].name) << "\",\"icon\":\"" << jsonEscape(rows[i].icon)
                  << "\",\"windows\":" << rows[i].windows << '}';
            o << ']';
        }
        o << '}';
        const std::string line = o.str();
        std::string &last = lockAppsLast_[conn];
        if (line != last || conn == only) host.sendLine(conn, line);
        last = line;
    }
}

bool Interface::lockControlCommand(ms_handle conn, const std::string &cmd, const std::string &rest) {
    if (cmd == "GET_LOCK_MEDIA") {
        lockMediaSync(conn);
    } else if (cmd == "LOCK_MEDIA") {
        if (!uiService_ || lockMediaBus_.empty()) return true;
        svc::Command c;
        c.target = lockMediaBus_;
        if (rest == "play") c.kind = svc::Command::MediaPlayPause;
        else if (rest == "next") c.kind = svc::Command::MediaNext;
        else if (rest == "previous") c.kind = svc::Command::MediaPrevious;
        else if (rest.rfind("goto ", 0) == 0) c.kind = svc::Command::MediaGoTo, c.text = rest.substr(5);
        else if (rest.rfind("seek ", 0) == 0) {
            c.kind = svc::Command::MediaSeek, c.value = std::atof(rest.c_str() + 5);
            if (!(c.value >= 0)) return true;
        } else return true;
        uiService_->send(c);
    } else if (cmd == "LOCK_APPS") {
        if (rest == "count" || rest == "names") {
            lockApps_[conn] = rest == "names";
            lockAppsSync(conn);
        } else if (rest == "off") {
            lockApps_.erase(conn), lockAppsLast_.erase(conn);
        } else if (rest.rfind("close ", 0) == 0 && lockApps_.count(conn)) {
            const std::string what = rest.substr(6);
            std::vector<uint64_t> ids;
            for (const auto &[id, w] : world.windows)
                if (w.mapped() && (what == "all" || (lockApps_[conn] && sysId("app " + w.appId) == what))) ids.push_back(id);
            for (uint64_t id : ids) closeWindow(id);
        }
    } else if (cmd == "SCREEN_OFF") {
        // Not at once: letting go of the button or key that asked would light them again.
        host.spawn("sleep 0.6; command -v kbd-backlight >/dev/null && kbd-backlight --screen-off roll-down >/dev/null 2>&1; exec wlopm --off '*'");
    } else if (cmd == "SCREEN_ON") {
        const std::string restore = "command -v screen-backlight >/dev/null && screen-backlight roll-up >/dev/null 2>&1; "
                                    "command -v kbd-backlight >/dev/null && kbd-backlight roll-up >/dev/null 2>&1; ";
        host.spawn("wlopm --on '*'; sleep 0.4; " + restore + "sleep 1; " + restore + "true");
    } else if (cmd == "POWER") {
        const char *verb = rest == "suspend" ? "suspend" : rest == "reboot" ? "reboot" : rest == "off" ? "poweroff" : nullptr;
        if (!verb || lockPower_) return true;
        host.info(std::string("lock: ") + verb);
        lockPowerConn_ = conn;
        lockPower_ = host.processSpawn(std::string("exec systemctl --no-ask-password ") + verb, "lock-power");
        if (!lockPower_) reply(conn, "EVENT:POWER failed");
    }
    return true;
}

bool Interface::lockPowerProcessExit(ms_handle process, int32_t status) {
    if (!process || process != lockPower_) return false;
    lockPower_ = 0;
    if (status != 0) {
        host.error("lock: systemctl failed (" + std::to_string(status) + ")");
        if (clients_.count(lockPowerConn_)) host.sendLine(lockPowerConn_, "EVENT:POWER failed");
    }
    return true;
}

// ── the palette's Session group ──

svc::NativeRows Interface::paletteSessionRows() {
    svc::NativeRows r;
    r.items.push_back({"lock", "Lock the screen", "Sleeps after your usual time", "symbol:lock", "lock"});
    r.items.push_back({"lock-awake", "Lock and stay awake", "Screens turn off, nothing sleeps until you unlock", "symbol:coffee", "lock-awake"});
    if (canSwitchScreen()) r.items.push_back({"switch", "Switch user", "Your apps stay open", "symbol:group", "switch"});
    r.items.push_back({"sleep", "Sleep", "Suspend now", "symbol:bedtime", "sleep"});
    r.items.push_back({"power", "Log out, restart or shut down", "The power menu", "symbol:power_settings_new", "power"});
    return r;
}

void Interface::paletteSessionActivate(const std::string &action) {
    if (action == "lock") lockSession(0);
    else if (action == "lock-awake") lockSession(0, true);
    else if (action == "switch") switchScreen();
    else if (action == "sleep") host.spawn("exec systemctl suspend");
    else if (action == "power" && !runQuickAction("power", false, "")) host.error("palette: no power menu");
}

}  // namespace stillwater::iface
