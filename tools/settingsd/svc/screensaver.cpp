// "screensaver": org.freedesktop.ScreenSaver on the session bus (the shell's
// ScreenSaverInhibitService). Firefox, Chromium and its PWAs call Inhibit()
// while a video plays; a bare compositor has nobody answering, so the
// screen would dim mid-video. While any cookie is held the compositor is
// told SCREENSAVER_INHIBIT 1 on myshell-wm.sock (the plugin holds the
// core's idle inhibit for the account on screen; the connection closing
// lets it go).
//
// A caller that drops off the bus (crashed, killed) loses its cookies. The
// cookies are kept in $XDG_RUNTIME_DIR/myshell/screensaver-inhibitors (the
// shell's format) so a restarted daemon takes back the ones whose caller
// is still there. The name is requested with queueing: while an older
// shell still owns it, this takes over the moment it lets go.
//
// State: { owner, inhibited, inhibitors: [{cookie, app, sender}] }
#include "daemon.hpp"
#include "jsonw.hpp"
#include "util.hpp"
#include "wm_client.hpp"

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

namespace settingsd {

namespace {

const char *kName = "org.freedesktop.ScreenSaver";
const char *kIface = "org.freedesktop.ScreenSaver";

class Screensaver : public Service {
public:
    explicit Screensaver(Daemon &d) : Service(d) {}
    ~Screensaver() override {
        for (sd_bus_slot *s : slots_) sd_bus_slot_unref(s);
    }
    const char *name() const override { return "screensaver"; }

    void start() override {
        statePath_ = myshellRuntimeDir() + "/screensaver-inhibitors";
        if (!d_.session || !*d_.session) return;
        sd_bus *bus = d_.session->get();
        for (const char *path : {"/ScreenSaver", "/org/freedesktop/ScreenSaver"}) {
            sd_bus_slot *slot = nullptr;
            if (sd_bus_add_object_vtable(bus, &slot, path, kIface, vtable(), this) >= 0) slots_.push_back(slot);
        }
        sd_bus_request_name_async(bus, nullptr, kName, SD_BUS_NAME_QUEUE | SD_BUS_NAME_ALLOW_REPLACEMENT,
                                  &Screensaver::onRequestName, this);
        d_.session->onSignal("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameAcquired",
                             [this](sd_bus_message *m) {
                                 const char *n = nullptr;
                                 if (sd_bus_message_read(m, "s", &n) >= 0 && n && std::string(n) == kName) setOwner(true);
                             });
        d_.session->onSignal("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameLost",
                             [this](sd_bus_message *m) {
                                 const char *n = nullptr;
                                 if (sd_bus_message_read(m, "s", &n) >= 0 && n && std::string(n) == kName) setOwner(false);
                             });
        d_.session->onSignal("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged",
                             [this](sd_bus_message *m) {
                                 const char *n = nullptr, *o = nullptr, *nw = nullptr;
                                 if (sd_bus_message_read(m, "sss", &n, &o, &nw) < 0 || !n) return;
                                 if (n[0] == ':' && (!nw || !*nw)) releaseFor(n);
                             });
        restore();
    }

    std::string state() const override {
        JsonW j;
        j.beginObj().boolean("owner", owner_).boolean("inhibited", !cookies_.empty()).beginArr("inhibitors");
        for (const auto &[c, e] : cookies_) j.beginObj().num("cookie", c).str("app", e.app).str("sender", e.sender).endObj();
        j.endArr().endObj();
        return j.done();
    }

private:
    struct Entry {
        std::string app, sender;
    };

    static const sd_bus_vtable *vtable() {
        static const sd_bus_vtable v[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_METHOD("Inhibit", "ss", "u", &Screensaver::mInhibit, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("UnInhibit", "u", "", &Screensaver::mUnInhibit, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("GetActive", "", "b", &Screensaver::mGetActive, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("SimulateUserActivity", "", "", &Screensaver::mNoop, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_VTABLE_END,
        };
        return v;
    }

    static int onRequestName(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<Screensaver *>(ud);
        if (sd_bus_message_is_method_error(m, nullptr)) {
            std::fprintf(stderr, "settingsd: cannot request %s: %s\n", kName, sd_bus_message_get_error(m)->message);
            return 0;
        }
        uint32_t r = 0;
        sd_bus_message_read(m, "u", &r);
        if (r == 1 || r == 4) self->setOwner(true);  // primary owner / already owner
        else std::fprintf(stderr, "settingsd: %s is taken; queued for it\n", kName);
        return 0;
    }

    static int mInhibit(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<Screensaver *>(ud);
        const char *app = nullptr, *reason = nullptr;
        if (sd_bus_message_read(m, "ss", &app, &reason) < 0) return -EINVAL;
        const char *sender = sd_bus_message_get_sender(m);
        const uint32_t cookie = self->next_++;
        self->cookies_[cookie] = Entry{app ? app : "", sender ? sender : ""};
        std::fprintf(stderr, "settingsd: screensaver inhibited by %s (%s), cookie %u\n", app ? app : "?", reason ? reason : "",
                     cookie);
        self->update();
        return sd_bus_reply_method_return(m, "u", cookie);
    }

    static int mUnInhibit(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<Screensaver *>(ud);
        uint32_t cookie = 0;
        if (sd_bus_message_read(m, "u", &cookie) < 0) return -EINVAL;
        if (self->cookies_.erase(cookie)) self->update();
        return sd_bus_reply_method_return(m, "");
    }

    // dims and locks are swayidle's; apps only ask to skip work
    static int mGetActive(sd_bus_message *m, void *, sd_bus_error *) { return sd_bus_reply_method_return(m, "b", 0); }
    static int mNoop(sd_bus_message *m, void *, sd_bus_error *) { return sd_bus_reply_method_return(m, ""); }

    void setOwner(bool on) {
        if (owner_ == on) return;
        owner_ = on;
        std::fprintf(stderr, "settingsd: %s %s\n", on ? "now own" : "lost", kName);
        changed();
    }

    void releaseFor(const std::string &sender) {
        bool any = false;
        for (auto it = cookies_.begin(); it != cookies_.end();) {
            if (it->second.sender == sender) {
                std::fprintf(stderr, "settingsd: %s (%s) left the bus; releasing cookie %u\n", it->second.app.c_str(),
                             sender.c_str(), it->first);
                it = cookies_.erase(it);
                any = true;
            } else {
                ++it;
            }
        }
        if (any) update();
    }

    void update() {
        save();
        if (d_.wm) d_.wm->setScreensaverInhibited(!cookies_.empty());
        changed();
    }

    // "next\t<cookie>" then "<cookie>\t<sender>\t<app>" per cookie.
    void restore() {
        std::ifstream f(statePath_);
        if (!f) return;
        std::string line;
        bool dropped = false;
        while (std::getline(f, line)) {
            const auto parts = splitOn(line, '\t', false);
            if (parts.size() == 2 && parts[0] == "next") {
                next_ = std::max<uint32_t>(next_, uint32_t(std::strtoul(parts[1].c_str(), nullptr, 10)));
                continue;
            }
            if (parts.size() != 3) continue;
            const uint32_t cookie = uint32_t(std::strtoul(parts[0].c_str(), nullptr, 10));
            if (!cookie) continue;
            next_ = std::max(next_, cookie + 1);
            // Unique names are never reused on one bus: one still there is the caller.
            if (!d_.session->nameHasOwner(parts[1])) {
                dropped = true;
                continue;
            }
            std::fprintf(stderr, "settingsd: keeping %s (%s) cookie %u from before\n", parts[2].c_str(), parts[1].c_str(), cookie);
            cookies_[cookie] = Entry{parts[2], parts[1]};
        }
        if (dropped || !cookies_.empty()) update();
    }

    void save() const {
        if (cookies_.empty()) {
            ::unlink(statePath_.c_str());
            return;
        }
        std::ostringstream out;
        out << "next\t" << next_ << '\n';
        for (const auto &[c, e] : cookies_) {
            std::string app = e.app;
            for (char &ch : app)
                if (ch == '\t' || ch == '\n') ch = ' ';
            out << c << '\t' << e.sender << '\t' << app << '\n';
        }
        writeAtomic(statePath_, out.str());
    }

    std::vector<sd_bus_slot *> slots_;
    std::map<uint32_t, Entry> cookies_;
    uint32_t next_ = 1;
    bool owner_ = false;
    std::string statePath_;
};

}  // namespace

std::unique_ptr<Service> makeScreensaver(Daemon &d) { return std::make_unique<Screensaver>(d); }

}  // namespace settingsd
