// myshell-settingsd's shared pieces: the services' base class and the
// context every service is handed (the loop, the store, the buses, the
// battery, the compositor link, the other services).
#pragma once

#include "bus.hpp"
#include "loop.hpp"
#include "store.hpp"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace settingsd {

class Daemon;
class Server;
class WmClient;

// The battery and the charger from /sys/class/power_supply (no UPower: the
// guard has to work while nothing else runs), read every few seconds and on
// demand. Peripheral batteries (scope Device: a mouse) are skipped.
struct BatteryState {
    bool hasBattery = false;
    bool acOnline = false;
    int percent = 0;
    std::string status = "Unknown";  // Charging | Discharging | Not charging | Full | Unknown
    std::string name;                // BAT0
    bool operator==(const BatteryState &) const = default;
    bool discharging() const;        // on battery, draining, no charger
};

class Battery {
public:
    explicit Battery(Daemon &d);
    const BatteryState &state() const { return s_; }
    void refresh();  // re-reads now; tells the listeners when it changed
    void onChange(std::function<void()> fn) { listeners_.push_back(std::move(fn)); }

private:
    Daemon &d_;
    BatteryState s_;
    std::vector<std::function<void()>> listeners_;
};

class Service {
public:
    explicit Service(Daemon &d) : d_(d) {}
    virtual ~Service() = default;
    virtual const char *name() const = 0;
    virtual void start() {}
    virtual void stop() {}
    // The live state as one JSON object.
    virtual std::string state() const = 0;
    // DO <service> <verb> <args>: true when handled; reply (optional JSON)
    // on success, err otherwise.
    virtual bool command(const std::string &verb, const std::string &args, std::string &reply, std::string &err) {
        (void)verb, (void)args, (void)reply;
        err = "unknown verb";
        return false;
    }

protected:
    // The state changed: subscribers hear it (coalesced to once a loop turn).
    void changed();
    Daemon &d_;
};

class Daemon {
public:
    struct Options {
        std::string socketPath;   // "" = $XDG_RUNTIME_DIR/myshell-settings.sock
        bool connectWm = true;    // HELLO component on myshell-wm.sock
        bool services = true;     // false: the store only
        bool loginSound = true;
    };

    explicit Daemon(Options o);
    ~Daemon();
    int run();

    Loop loop;
    Store store{loop};
    std::unique_ptr<Bus> system, session;
    std::unique_ptr<Battery> battery;
    std::unique_ptr<WmClient> wm;
    std::unique_ptr<Server> server;

    Service *service(const std::string &name) const;
    const std::vector<std::unique_ptr<Service>> &services() const { return services_; }
    template <class T> T *get(const char *name) const { return static_cast<T *>(service(name)); }
    void stateChanged(Service *s);

    const Options &options() const { return opt_; }

private:
    Options opt_;
    std::vector<std::unique_ptr<Service>> services_;
    std::map<Service *, bool> dirty_;
    uint64_t flush_ = 0;
};

// Each service's factory (services/*.cpp).
std::unique_ptr<Service> makeNetUsage(Daemon &d);
std::unique_ptr<Service> makeTransferHold(Daemon &d);
std::unique_ptr<Service> makeLowBattery(Daemon &d);
std::unique_ptr<Service> makeScreensaver(Daemon &d);
std::unique_ptr<Service> makeSound(Daemon &d);
std::unique_ptr<Service> makeStartupApps(Daemon &d);
std::unique_ptr<Service> makeEnergy(Daemon &d);
std::unique_ptr<Service> makeFan(Daemon &d);
std::unique_ptr<Service> makeBatteryService(Daemon &d);
std::unique_ptr<Service> makeTimers(Daemon &d);
std::unique_ptr<Service> makeAppearance(Daemon &d);
std::unique_ptr<Service> makeIconTheme(Daemon &d);
std::unique_ptr<Service> makeFiles(Daemon &d);
std::unique_ptr<Service> makeCleanup(Daemon &d);
std::unique_ptr<Service> makeTimezone(Daemon &d);
std::unique_ptr<Service> makeWindowButtons(Daemon &d);

// org.freedesktop.Notifications on the session bus (the plugin's notify
// daemon): the id to replace next time, 0 on failure.
uint32_t notify(Daemon &d, uint32_t replaces, const std::string &icon, const std::string &summary,
                const std::string &body, int urgency);
void closeNotification(Daemon &d, uint32_t id);
// The full Notify, async: done(id) with the server's id (0 on failure). actions are key/label
// pairs; category, urgency (0-2) and suppress-sound go in the hints; timeoutMs -1 = server's.
struct Notice {
    std::string app, icon, summary, body, category;
    std::vector<std::string> actions;
    uint32_t replaces = 0;
    int urgency = 1, timeoutMs = -1;
    bool suppressSound = false;
};
void notifyAsync(Daemon &d, const Notice &n, std::function<void(uint32_t)> done = {});
// logind Suspend(false), async; done(ok, error text).
void suspend(Daemon &d, std::function<void(bool, const std::string &)> done = {});

}  // namespace settingsd
