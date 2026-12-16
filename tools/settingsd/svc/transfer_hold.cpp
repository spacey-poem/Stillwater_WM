// "transferhold": keeps idle suspend from cutting off a download or upload
// (the shell's TransferHold).
//
// While some app has moved data steadily (net's rates, at least 100 KiB/s
// for 20 s), this writes $XDG_RUNTIME_DIR/myshell/suspend-hold (our pid,
// then the apps' names). swayidle's suspend tier in myshell-autostart.sh
// checks it: held, it only leaves a suspend-deferred marker, which its
// resume hook removes on the next input. The screen still dims, locks and
// blanks on time; lid close and the power menu still suspend at once.
//
// Once every transfer has been quiet for 60 s the hold goes, and if a
// suspend was deferred meanwhile (nobody has touched the machine since) it
// suspends now. Never on battery at or below 15 %. Off with
// telemetry:transferHold/enabled = false (Settings > Power > Wait for downloads).
//
// State: { enabled, holding, holders: "Steam, Firefox" }
#include "daemon.hpp"
#include "jsonw.hpp"
#include "svc/net_usage.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>

#include <unistd.h>

namespace settingsd {

namespace {

constexpr double kHoldRate = 100 * 1024;
constexpr int64_t kBusyMs = 20000;
constexpr int64_t kQuietMs = 60000;
constexpr int kMinBatteryPercent = 15;

class TransferHold : public Service {
public:
    explicit TransferHold(Daemon &d) : Service(d) {}
    const char *name() const override { return "transferhold"; }

    void start() override {
        const std::string dir = myshellRuntimeDir();
        holdPath_ = dir + "/suspend-hold";
        deferredPath_ = dir + "/suspend-deferred";
        // A previous run's (swayidle also ignores a hold whose pid is gone).
        if (heldByUs()) ::unlink(holdPath_.c_str());
        enabled_ = d_.store.getBool("telemetry", "transferHold/enabled", true);
        d_.store.listen([this](const std::string &dom, const std::string &key, const std::string *v) {
            if (dom != "telemetry" || key != "transferHold/enabled") return;
            enabled_ = v ? parseBool(*v, true) : true;
            evaluate();
            changed();
        });
        net_ = d_.get<NetUsage>("net");
        if (net_) net_->onSwept([this] { evaluate(); });
        d_.battery->onChange([this] { evaluate(); });
        recheck_ = d_.loop.timer(10000, [this] { evaluate(); }, 10000);
    }

    void stop() override {
        if (holding_) ::unlink(holdPath_.c_str());
    }

    std::string state() const override {
        std::string names;
        for (const auto &n : holders_) names += (names.empty() ? "" : ", ") + n;
        JsonW j;
        j.beginObj().boolean("enabled", enabled_).boolean("holding", holding_).str("holders", names).endObj();
        return j.done();
    }

    bool command(const std::string &verb, const std::string &args, std::string &, std::string &err) override {
        if (verb == "enable") {
            return d_.store.set("telemetry", "transferHold/enabled", parseBool(args, true) ? "true" : "false", &err);
        }
        err = "unknown verb (enable on|off)";
        return false;
    }

private:
    bool heldByUs() const {
        std::string text;
        if (!readFile(holdPath_, text)) return false;
        return std::atoi(text.c_str()) == ::getpid() || !pidAlive(std::atoi(text.c_str()));
    }

    bool allowed() const {
        if (!enabled_) return false;
        const BatteryState &b = d_.battery->state();
        return !(b.hasBattery && !b.acOnline && b.percent <= kMinBatteryPercent);
    }

    void evaluate() {
        if (!allowed() || !net_) {
            busySince_ = -1;
            if (holding_) release();
            return;
        }
        std::vector<std::string> names;
        for (const auto &[k, a] : net_->active())
            if (a.rxRate + a.txRate >= kHoldRate) names.push_back(a.owner.name);
        std::sort(names.begin(), names.end(), [](const std::string &a, const std::string &b) { return lower(a) < lower(b); });
        names.erase(std::unique(names.begin(), names.end()), names.end());

        const int64_t now = monoMs();
        if (!names.empty()) {
            quietSince_ = -1;
            if (busySince_ < 0) busySince_ = now;
            if (holding_) {
                auto merged = holders_;  // keep naming whoever held it, plus anyone new
                for (const auto &n : names)
                    if (std::find(merged.begin(), merged.end(), n) == merged.end()) merged.push_back(n);
                if (merged != holders_) hold(merged);
            } else if (now - busySince_ >= kBusyMs) {
                hold(names);
            }
            return;
        }
        busySince_ = -1;
        if (!holding_) return;
        if (quietSince_ < 0) quietSince_ = now;
        if (now - quietSince_ >= kQuietMs) release();
    }

    void hold(const std::vector<std::string> &names) {
        std::string list;
        for (const auto &n : names) list += (list.empty() ? "" : ", ") + n;
        if (!writeAtomic(holdPath_, std::to_string(::getpid()) + "\n" + list + "\n")) return;
        if (!holding_) std::fprintf(stderr, "settingsd: holding idle suspend for %s\n", list.c_str());
        holding_ = true;
        holders_ = names;
        changed();
    }

    void release() {
        ::unlink(holdPath_.c_str());
        holding_ = false;
        holders_.clear();
        quietSince_ = -1;
        changed();
        // Another hold (suspend-hold-*: Intelligence's job, Files playing
        // audio, a vault uploading) still wants the machine up: the marker
        // stays for whichever lets go last.
        const std::string dir = dirName(holdPath_);
        if (DIR *d = ::opendir(dir.c_str())) {
            bool other = false;
            while (dirent *de = ::readdir(d))
                if (!std::strncmp(de->d_name, "suspend-hold-", 13) &&
                    pidAlive(std::atoi(readLine(dir + "/" + de->d_name).c_str())))
                    other = true;
            ::closedir(d);
            if (other) {
                std::fprintf(stderr, "settingsd: transfer hold released (another hold keeps suspend off)\n");
                return;
            }
        }
        // swayidle's suspend tier fired during the hold and nobody has
        // touched the machine since (its resume hook removes the marker).
        if (::unlink(deferredPath_.c_str()) == 0) {
            std::fprintf(stderr, "settingsd: transfers done; running the deferred idle suspend\n");
            suspend(d_);
        } else {
            std::fprintf(stderr, "settingsd: transfer hold released\n");
        }
    }

    NetUsage *net_ = nullptr;
    std::string holdPath_, deferredPath_;
    bool enabled_ = true, holding_ = false;
    std::vector<std::string> holders_;
    int64_t busySince_ = -1, quietSince_ = -1;
    uint64_t recheck_ = 0;
};

}  // namespace

std::unique_ptr<Service> makeTransferHold(Daemon &d) { return std::make_unique<TransferHold>(d); }

}  // namespace settingsd
