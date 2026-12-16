// "lowbattery": suspends before the battery runs flat (the firmware would
// just cut power), and puts the machine back to sleep on every wake until a
// charger is attached (the shell's LowBatteryGuard).
//
//   - Draining (status Discharging, no charger online) below 5 %: a critical
//     notification, then after 30 s a logind Suspend, unless a charger shows
//     up in between.
//   - On resume (logind PrepareForSleep(false)): after 3 s for the AC and
//     capacity readings to settle, still critical: suspend again at once.
//   - A failed or blocked Suspend is retried every 60 s.
//   - Suspend holds (transfers, Intelligence, Files audio) are ignored: a
//     dead battery ends those anyway.
//
// State: { critical, pendingSuspend, percent, discharging }
// DO lowbattery check   re-reads the battery and evaluates now
#include "daemon.hpp"
#include "jsonw.hpp"
#include "util.hpp"

#include <cstdio>

namespace settingsd {

namespace {

constexpr int kCriticalPercent = 5;
constexpr int64_t kGraceMs = 30000;
constexpr int64_t kResumeSettleMs = 3000;
constexpr int64_t kRetryMs = 60000;

class LowBattery : public Service {
public:
    explicit LowBattery(Daemon &d) : Service(d) {}
    const char *name() const override { return "lowbattery"; }

    void start() override {
        d_.battery->onChange([this] { evaluate(); });
        if (d_.system && *d_.system) {
            const bool ok = d_.system->onSignal("org.freedesktop.login1", "/org/freedesktop/login1",
                                                "org.freedesktop.login1.Manager", "PrepareForSleep", [this](sd_bus_message *m) {
                                                    int start = 0;
                                                    if (sd_bus_message_read(m, "b", &start) >= 0) onPrepareForSleep(start != 0);
                                                });
            if (!ok)
                std::fprintf(stderr, "settingsd: can't watch logind's PrepareForSleep; a wake on a critical battery sleeps "
                                     "again only after the grace period\n");
        }
        evaluate();  // started on a nearly empty battery
    }

    std::string state() const override {
        const BatteryState &b = d_.battery->state();
        JsonW j;
        j.beginObj().boolean("critical", critical()).boolean("pendingSuspend", grace_ || retry_)
            .num("percent", b.percent).boolean("discharging", b.discharging()).endObj();
        return j.done();
    }

    bool command(const std::string &verb, const std::string &, std::string &, std::string &err) override {
        if (verb == "check") {
            d_.battery->refresh();
            evaluate();
            return true;
        }
        err = "unknown verb (check)";
        return false;
    }

private:
    // Only a battery known to be draining: "Not charging" (the charge limit
    // holding on AC), "Unknown" or no reading never suspends.
    bool critical() const {
        const BatteryState &b = d_.battery->state();
        return b.discharging() && b.percent < kCriticalPercent;
    }

    void stopTimers() {
        if (grace_) d_.loop.cancel(grace_);
        if (retry_) d_.loop.cancel(retry_);
        grace_ = retry_ = 0;
    }

    void evaluate() {
        changed();
        if (sleeping_) return;
        if (!critical()) {
            if (grace_ || retry_) {
                std::fprintf(stderr, "settingsd: charger attached; not suspending\n");
                stopTimers();
                closeNotification(d_, notification_);
                notification_ = 0;
            }
            return;
        }
        if (grace_ || retry_) return;
        const int pct = d_.battery->state().percent;
        std::fprintf(stderr, "settingsd: battery at %d%% — suspending in %llds unless a charger is attached\n", pct,
                     (long long)(kGraceMs / 1000));
        notification_ = notify(d_, notification_, "battery-empty", "Battery critically low (" + std::to_string(pct) + "%)",
                               "Going to sleep in " + std::to_string(kGraceMs / 1000) +
                                   " seconds. Plug in the charger to keep working.", 2);
        grace_ = d_.loop.timer(kGraceMs, [this] {
            grace_ = 0;
            d_.battery->refresh();
            if (critical()) suspendNow("grace period over");
            else {
                closeNotification(d_, notification_);
                notification_ = 0;
            }
        });
    }

    void onPrepareForSleep(bool start) {
        sleeping_ = start;
        if (start) {
            stopTimers();
            return;
        }
        // Woken: the lock screen shows. Give the adapter and the fuel gauge a
        // moment, then sleep again unless charging.
        d_.loop.timer(kResumeSettleMs, [this] {
            if (sleeping_) return;
            d_.battery->refresh();
            if (critical()) {
                const int pct = d_.battery->state().percent;
                notification_ = notify(d_, notification_, "battery-empty",
                                       "Battery critically low (" + std::to_string(pct) + "%)",
                                       "Plug in the charger to wake the computer.", 2);
                suspendNow("woken on a critical battery");
            } else {
                closeNotification(d_, notification_);
                notification_ = 0;
            }
        });
    }

    void suspendNow(const char *why) {
        std::fprintf(stderr, "settingsd: battery at %d%% on battery; suspending (%s)\n", d_.battery->state().percent, why);
        suspend(d_, [this](bool ok, const std::string &err) {
            if (ok) return;
            std::fprintf(stderr, "settingsd: Suspend failed: %s — retrying in %llds\n", err.c_str(), (long long)(kRetryMs / 1000));
            if (retry_) d_.loop.cancel(retry_);
            retry_ = d_.loop.timer(kRetryMs, [this] {
                retry_ = 0;
                d_.battery->refresh();
                if (critical()) suspendNow("retry");
            });
            changed();
        });
    }

    uint64_t grace_ = 0, retry_ = 0;
    uint32_t notification_ = 0;
    bool sleeping_ = false;
};

}  // namespace

std::unique_ptr<Service> makeLowBattery(Daemon &d) { return std::make_unique<LowBattery>(d); }

// "battery": the battery and charger as the daemon reads them.
// State: { hasBattery, acOnline, percent, status, name }
namespace {
class BatteryService : public Service {
public:
    explicit BatteryService(Daemon &d) : Service(d) {}
    const char *name() const override { return "battery"; }
    void start() override { d_.battery->onChange([this] { changed(); }); }
    std::string state() const override {
        const BatteryState &b = d_.battery->state();
        JsonW j;
        j.beginObj().boolean("hasBattery", b.hasBattery).boolean("acOnline", b.acOnline).num("percent", b.percent)
            .str("status", b.status).str("name", b.name).endObj();
        return j.done();
    }
};
}  // namespace

std::unique_ptr<Service> makeBatteryService(Daemon &d) { return std::make_unique<BatteryService>(d); }

}  // namespace settingsd
