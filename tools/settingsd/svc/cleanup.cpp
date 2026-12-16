#include "daemon.hpp"
#include "services/disk_cleanup.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <unistd.h>

namespace settingsd {

using stillwater::svc::CleanupSnapshot;
using stillwater::svc::DiskCleanup;

namespace {

class CleanupService : public Service {
public:
    explicit CleanupService(Daemon &d) : Service(d) {}
    const char *name() const override { return "cleanup"; }

    void start() override {
        snap_ = engine_.snapshot();
        watchId_ = d_.loop.watch(engine_.fd(), POLLIN, [this](short) { onEngineEvent(); });

        if (d_.session && *d_.session) {
            d_.session->onSignal(nullptr, "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
                                 "ActionInvoked", [this, life = std::weak_ptr<int>(life_)](sd_bus_message *m) {
                                     if (life.expired()) return;
                                     uint32_t id = 0;
                                     const char *key = nullptr;
                                     if (sd_bus_message_read(m, "us", &id, &key) >= 0 && key && id == notifId_) {
                                         if (std::string(key) == "open" || std::string(key) == "default") {
                                             spawn({"stillwater-settings", "--page", "disk_cleanup"});
                                             hideNotification();
                                         }
                                     }
                                 });
            d_.session->onSignal(nullptr, "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
                                 "NotificationClosed", [this, life = std::weak_ptr<int>(life_)](sd_bus_message *m) {
                                     if (life.expired()) return;
                                     uint32_t id = 0;
                                     uint32_t reason = 0;
                                     if (sd_bus_message_read(m, "uu", &id, &reason) >= 0 && id == notifId_) {
                                         notifId_ = 0;
                                     }
                                 });
        }
    }

    void stop() override {
        if (watchId_ >= 0) d_.loop.unwatch(watchId_);
        watchId_ = -1;
        engine_.cancelScan();
        hideNotification();
        life_.reset();
    }

    std::string state() const override { return DiskCleanup::toJson(snap_); }

    bool command(const std::string &verb, const std::string &args, std::string &reply, std::string &err) override {
        (void)reply;
        std::istringstream ss(args);
        if (verb == "scan") {
            engine_.startScan();
            return true;
        }
        if (verb == "cancel") {
            engine_.cancelScan();
            return true;
        }
        if (verb == "report") {
            engine_.writeReport();
            return true;
        }
        if (verb == "clear") {
            engine_.clearItems();
            return true;
        }
        if (verb == "refresh") {
            engine_.refreshSpace();
            return true;
        }
        if (verb == "viewing") {
            int on = 0;
            ss >> on;
            viewing_ = (on != 0);
            if (viewing_) hideNotification();
            return true;
        }
        if (verb == "agent") {
            std::string agentId;
            ss >> agentId;
            if (agentId.empty()) {
                err = "missing agent id";
                return false;
            }
            std::string rest;
            std::getline(ss, rest);
            if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
            engine_.setAgent(agentId, rest);
            return true;
        }
        if (verb == "mark") {
            std::string id, st;
            int64_t delta = 0;
            ss >> id >> st;
            if (ss >> delta) {}
            if (id.empty() || st.empty()) {
                err = "missing id or state";
                return false;
            }
            engine_.markItemState(id, st, std::max<int64_t>(0, delta));
            return true;
        }
        err = "unknown cleanup command";
        return false;
    }

private:
    void onEngineEvent() {
        uint64_t val = 0;
        if (::read(engine_.fd(), &val, sizeof val) < 0) {}
        CleanupSnapshot next;
        if (!engine_.take(next)) return;
        const std::string prevState = snap_.scanState;
        snap_ = std::move(next);
        changed();
        updateNotification(prevState);
    }

    void hideNotification() {
        wantNotif_ = false;
        if (notifId_ != 0) {
            closeNotification(d_, notifId_);
            notifId_ = 0;
        }
    }

    void updateNotification(const std::string &prevState) {
        if (viewing_) {
            hideNotification();
            return;
        }

        const bool isRunning = snap_.scanState == "running";
        const bool justFinished = prevState == "running" && (snap_.scanState == "done" || snap_.scanState == "failed");
        if (!isRunning && !justFinished) return;

        const int64_t now = monoMs();
        if (isRunning && notifInFlight_) return;
        if (isRunning && prevState == "running" && now - lastNotifMs_ < 1000) return;

        Notice n;
        n.app = "Disk cleanup";
        n.icon = "stillwater-settings";
        n.replaces = notifId_;
        n.actions = {"open", "Open Settings", "default", "Open Settings"};
        n.category = "system.cleanup";

        if (isRunning) {
            n.summary = "Disk cleanup scanning…";
            n.body = snap_.scanActivity.empty() ? "Auditing disk usage in the background" : snap_.scanActivity;
            n.urgency = 0;
            n.timeoutMs = 0;
            n.suppressSound = true;
        } else if (snap_.scanState == "done") {
            int64_t totalBytes = 0;
            for (const auto &it : snap_.items) totalBytes += it.bytes;
            n.summary = "Disk cleanup scan finished";
            n.body = snap_.items.empty()
                ? "No reclaimable items found."
                : std::to_string(snap_.items.size()) + " items can be cleaned (" + DiskCleanup::formatSize(totalBytes) + ").";
            n.urgency = 1;
            n.timeoutMs = -1;
            n.suppressSound = false;
        } else {
            n.summary = "Disk cleanup scan failed";
            n.body = snap_.scanError.empty() ? "The scan stopped before finding anything." : snap_.scanError;
            n.urgency = 1;
            n.timeoutMs = -1;
            n.suppressSound = false;
        }

        wantNotif_ = true;
        notifInFlight_ = true;
        lastNotifMs_ = now;
        notifyAsync(d_, n, [this, life = std::weak_ptr<int>(life_)](uint32_t nid) {
            if (life.expired()) return;
            notifInFlight_ = false;
            if (!wantNotif_ || viewing_) {
                if (nid != 0) closeNotification(d_, nid);
                notifId_ = 0;
                return;
            }
            if (nid != 0) notifId_ = nid;
        });
    }

    DiskCleanup engine_;
    CleanupSnapshot snap_;
    int watchId_ = -1;
    bool viewing_ = false;
    bool wantNotif_ = false;
    bool notifInFlight_ = false;
    uint32_t notifId_ = 0;
    int64_t lastNotifMs_ = 0;
    std::shared_ptr<int> life_ = std::make_shared<int>(1);
};

}  // namespace

std::unique_ptr<Service> makeCleanup(Daemon &d) { return std::make_unique<CleanupService>(d); }

}  // namespace settingsd
