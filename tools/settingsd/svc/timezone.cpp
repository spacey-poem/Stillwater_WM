// timezone: a machine with no time zone chosen gets one on the first session.
//
// Most have one from their installer: then nothing happens here, ever (no lookup either). When
// systemd-timedated says none, or the UTC that images leave behind:
//   1. the zone is looked up from the internet address, with the services Fedora's and Ubuntu's
//      installers ask (tried again for a few minutes: Wi-Fi may still be joining);
//   2. it is set straight away where the system allows that without a password, and a card says
//      so, with Change;
//   3. else a card asks: Set (polkit's password prompt follows) or Choose another, which opens
//      Settings > Date & Time. Without an answer from step 1 the card only offers to choose.
// An answered or dismissed card is remembered ($XDG_STATE_HOME/stillwater/timezone-asked): it
// asks once, so somebody who wants UTC keeps it.
//
// State: {"zone": "Asia/Kolkata", "set": bool, "guess": "", "asking": bool}.
#include "daemon.hpp"
#include "jsonw.hpp"
#include "services/sdbus.hpp"
#include "svc/timezone_guess.hpp"
#include "util.hpp"

#include <curl/curl.h>
#include "net/client.hpp"

#include "util/curl_compat.hpp"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

namespace settingsd {
namespace {

namespace sdbus = stillwater::svc::sdbus;

constexpr const char *kName = "org.freedesktop.timedate1";
constexpr const char *kPath = "/org/freedesktop/timedate1";
constexpr const char *kUrls = "https://geoip.fedoraproject.org/city https://geoip.ubuntu.com/lookup";
constexpr int kTries = 8;
constexpr uint64_t kPromptUs = 300000000;  // somebody is typing a password

size_t onData(char *p, size_t size, size_t n, void *ud) {
    auto *s = static_cast<std::string *>(ud);
    if (s->size() + size * n > 65536) return 0;
    s->append(p, size * n);
    return size * n;
}

int onProgress(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) { return static_cast<std::atomic<bool> *>(ud)->load() ? 1 : 0; }

class Timezone : public Service {
public:
    explicit Timezone(Daemon &d) : Service(d) {}
    ~Timezone() override { stop(); }
    const char *name() const override { return "timezone"; }

    void start() override {
        if (!d_.system || !*d_.system || !d_.session || !*d_.session) return;
        if (exists(markerPath())) return;
        // After the login's rush: the card needs the notification server up.
        timer_ = d_.loop.timer(std::atoi(envOr("STILLWATER_TZ_DELAY_MS", "4000").c_str()), [this] { check(); });
    }

    void stop() override {
        quit_ = true;
        if (worker_.joinable()) worker_.join();
        if (timer_) d_.loop.cancel(timer_), timer_ = 0;
        if (watch_ >= 0) d_.loop.unwatch(watch_), watch_ = -1;
        if (fd_ >= 0) ::close(fd_), fd_ = -1;
        life_.reset();
    }

    std::string state() const override {
        JsonW j;
        j.beginObj().str("zone", zone_).boolean("set", !tz::unset(zone_)).str("guess", guess_).boolean("asking", card_ != 0).endObj();
        return j.done();
    }

private:
    std::string markerPath() const { return envOr("XDG_STATE_HOME", homeDir() + "/.local/state") + "/stillwater/timezone-asked"; }

    void remember() {
        mkdirs(dirName(markerPath()));
        writeAtomic(markerPath(), isoNow() + "\n");
    }

    // The machine's zone now; false when timedated can't say (then nothing is asked).
    bool readZone() {
        char *s = nullptr;
        if (sd_bus_get_property_string(d_.system->get(), kName, kPath, kName, "Timezone", nullptr, &s) < 0) return false;
        zone_ = s ? s : "";
        std::free(s);
        return true;
    }

    void check() {
        timer_ = 0;
        if (!readZone()) return;
        changed();
        if (!tz::unset(zone_)) return;
        std::fprintf(stderr, "settingsd: no time zone is set (%s): looking it up\n", zone_.empty() ? "none" : zone_.c_str());
        listen();
        fd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (fd_ < 0) return;
        watch_ = d_.loop.watch(fd_, POLLIN, [this](short) { onLookup(); });
        lookup();
    }

    void lookup() {
        timer_ = 0;
        ++tries_;
        if (worker_.joinable()) worker_.join();  // it has answered: this returns at once
        worker_ = std::thread([this, urls = splitOn(envOr("STILLWATER_TZ_URLS", kUrls), ' ')] {
            std::string found;
            const std::string own = stillwater::net::urlFor("timezone.lookup", "");
            for (const std::string &url : own.empty() ? urls : std::vector<std::string>{own}) {
                if (quit_ || !found.empty()) break;
                CURL *c = curl_easy_init();
                if (!c) break;
                std::string body;
                curl_easy_setopt(c, CURLOPT_URL, url.c_str());
                stillwater::curl::httpOnly(c);
                curl_easy_setopt(c, CURLOPT_USERAGENT, "stillwater");
                curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
                curl_easy_setopt(c, CURLOPT_TIMEOUT, 8L);
                curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onData);
                curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
                curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
                curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, onProgress);
                curl_easy_setopt(c, CURLOPT_XFERINFODATA, &quit_);
                const stillwater::net::Via via(c, "timezone.lookup");
                const CURLcode rc = curl_easy_perform(c);
                via.done(rc);
                if (rc == CURLE_OK) found = tz::fromReply(body);
                curl_easy_cleanup(c);
                // A zone this machine doesn't know can't be set.
                if (!found.empty() && !exists("/usr/share/zoneinfo/" + found)) found.clear();
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                found_ = std::move(found);
            }
            const uint64_t one = 1;
            (void)!::write(fd_, &one, sizeof one);
        });
    }

    void onLookup() {
        uint64_t n = 0;
        (void)!::read(fd_, &n, sizeof n);
        {
            std::lock_guard<std::mutex> lk(mu_);
            guess_ = found_;
        }
        // Set meanwhile (Settings, the installer's first-boot tool)?
        if (!readZone() || !tz::unset(zone_)) {
            changed();
            return;
        }
        if (guess_.empty()) {
            if (tries_ < kTries) timer_ = d_.loop.timer(std::atoi(envOr("STILLWATER_TZ_RETRY_MS", "20000").c_str()), [this] { lookup(); });
            else ask();
            return;
        }
        set(false);
    }

    void set(bool interactive) {
        const std::string zone = guess_;
        const bool sent = sdbus::callAsync(
            d_.system->get(), kName, kPath, kName, "SetTimezone",
            [&](sd_bus_message *m) { return sd_bus_message_append(m, "sb", zone.c_str(), int(interactive)); },
            [this, zone, interactive, life = std::weak_ptr<int>(life_)](sd_bus_message *, const sd_bus_error *e) {
                if (life.expired()) return;
                if (!e) {
                    zone_ = zone;
                    remember();
                    std::fprintf(stderr, "settingsd: time zone set to %s\n", zone.c_str());
                    // The person just said Set: nothing more to tell them.
                    if (!interactive) card("Time zone set to " + tz::pretty(zone), "Found from your internet connection.", {"choose", "Change"});
                    changed();
                } else if (!interactive) {
                    ask();
                } else {
                    // Cancelled or refused: the page shows where it stands.
                    std::fprintf(stderr, "settingsd: SetTimezone: %s\n", sdbus::errorText(e).c_str());
                    openSettings();
                }
            },
            interactive ? kPromptUs : 25000000);
        if (!sent && !interactive) ask();
    }

    void ask() {
        if (guess_.empty())
            card("Choose your time zone", "None is set on this computer, so the clock shows UTC.", {"choose", "Choose"});
        else
            card("Is your time zone " + tz::pretty(guess_) + "?", "None is set on this computer, so the clock shows UTC.",
                 {"set", "Set", "choose", "Choose another"});
    }

    void card(const std::string &summary, const std::string &body, std::vector<std::string> actions) {
        Notice n;
        n.app = "Date & Time";
        n.icon = "stillwater-settings";
        n.summary = summary;
        n.body = body;
        n.actions = std::move(actions);
        n.category = "system.timezone";
        n.timeoutMs = 0;
        notifyAsync(d_, n, [this, n, life = std::weak_ptr<int>(life_)](uint32_t id) {
            if (life.expired()) return;
            card_ = id;
            // The notification server isn't up yet: again in a while.
            if (!id && ++cardTries_ < 10) timer_ = d_.loop.timer(5000, [this, n] { timer_ = 0, card(n.summary, n.body, n.actions); });
            changed();
        });
    }

    void listen() {
        constexpr const char *kPathN = "/org/freedesktop/Notifications", *kIface = "org.freedesktop.Notifications";
        d_.session->onSignal(nullptr, kPathN, kIface, "ActionInvoked", [this, life = std::weak_ptr<int>(life_)](sd_bus_message *m) {
            uint32_t id = 0;
            const char *key = nullptr;
            if (life.expired() || sd_bus_message_read(m, "us", &id, &key) < 0 || !key || !card_ || id != card_) return;
            const std::string k = key;
            if (k != "set" && k != "choose") return;
            closeNotification(d_, card_);
            card_ = 0;
            remember();
            if (k == "set") set(true);
            else openSettings();
            changed();
        });
        d_.session->onSignal(nullptr, kPathN, kIface, "NotificationClosed", [this, life = std::weak_ptr<int>(life_)](sd_bus_message *m) {
            uint32_t id = 0, reason = 0;
            if (life.expired() || sd_bus_message_read(m, "uu", &id, &reason) < 0 || !card_ || id != card_) return;
            card_ = 0;
            if (reason == 2) remember();  // dismissed by the person
            changed();
        });
    }

    void openSettings() { spawn({"stillwater-settings", "--page", "time", "--section", "timezone"}); }

    std::string zone_, guess_;
    int tries_ = 0, cardTries_ = 0;
    uint32_t card_ = 0;
    uint64_t timer_ = 0;
    int fd_ = -1, watch_ = -1;
    std::thread worker_;
    std::atomic<bool> quit_{false};
    std::mutex mu_;
    std::string found_;  // the worker's answer, under mu_
    std::shared_ptr<int> life_ = std::make_shared<int>(1);
};

}  // namespace

std::unique_ptr<Service> makeTimezone(Daemon &d) { return std::make_unique<Timezone>(d); }

}  // namespace settingsd
