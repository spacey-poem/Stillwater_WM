// Every monitor's brightness, one way for all of them: a percent per output
// (by connector name), whatever drives it.
//
//   built-in   the panel's backlight. Read and written by the plugin
//              (Env: through adaptive brightness while it adapts, else
//              screen-backlight), so the level is the "normal" one the
//              user set, never the boost on top of it.
//   external   DDC/CI (display/ddc.hpp, VCP 0x10), on a worker thread: a
//              probe when the output appears (its bus, its maximum, its
//              level), then writes. Writes coalesce: a slider dragged fast
//              sends only the latest value once the monitor is ready for
//              another (about 20 a second at most). The level shown is the
//              one asked for at once; the monitor catches up.
//
// The plugin thread owns every public call. The worker hands results back
// through an eventfd (fd(), then drain()). The thread stops in the
// destructor (a hot reload's unload).
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::iface {

struct BrightnessEntry {
    enum State { Probing, Ready, Unsupported };
    std::string name;
    bool internal = false;
    State state = Probing;
    int percent = -1;
    std::string note;  // the bus, or why it can't be set
};

class MonitorBrightness {
public:
    struct Env {
        std::function<bool(const std::string &)> isInternal;  // the built-in panel's connector
        std::function<int()> internalPercent;                  // its level; -1: no backlight
        std::function<bool(int)> setInternal;                  // set (and remember) it
    };
    explicit MonitorBrightness(Env env);
    ~MonitorBrightness();
    MonitorBrightness(const MonitorBrightness &) = delete;
    MonitorBrightness &operator=(const MonitorBrightness &) = delete;

    int fd() const { return efd_; }
    // The worker's results taken: true if anything shown changed.
    bool drain();

    // The connected outputs: new ones probed, gone ones forgotten.
    void setOutputs(const std::vector<std::string> &names);
    // 1..100 (never 0: some panels and monitors go black). False when it
    // can't be set (unknown, unsupported, still probing).
    bool set(const std::string &name, int percent);
    // Its level now; -1 when it can't be set.
    int percent(const std::string &name) const;
    // The panel's level read again, every monitor asked again (one that
    // didn't answer probed again: its DDC/CI may be on now).
    void refresh();

    // {"monitors":[{"name","kind":"backlight|ddc","state":"probing|ready|unsupported","percent","note"}]}
    std::string json() const;
    std::string describe() const;

private:
    struct Job {
        bool probe = false, read = false, forget = false;
        int set = -1;
    };
    struct Result {
        std::string name;
        enum Kind { Probed, Failed, Read, SetFailed } kind;
        int percent = -1;
        std::string note;
    };
    BrightnessEntry *find(const std::string &name);
    const BrightnessEntry *find(const std::string &name) const;
    void queue(const std::string &name, const Job &j);
    void run();
    void post(Result r);

    Env env_;
    std::vector<BrightnessEntry> entries_;

    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::map<std::string, Job> jobs_;       // under mu_
    std::vector<Result> results_;           // under mu_
    std::thread thread_;
    int efd_ = -1;
};

}  // namespace stillwater::iface
