#pragma once
// Background AT-SPI2 accessibility tree reader for the focused window.
// Follows the same thread + eventfd snapshot pattern as DbusMenu so the
// command palette's "This App" group never performs D-Bus I/O on the
// compositor thread and stays well under the 16 ms latency ceiling.
//
// Reads only constrained UI chrome (skipping web/document DOM subtrees)
// up to bounded depth and node counts, and exposes actionable controls
// via org.a11y.atspi.Action::DoAction.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct AtspiItem {
    std::string bus;
    std::string path;
    std::string name;
    std::string role;
    std::string shortcut;
    int actionIndex = 0;
    bool operator==(const AtspiItem &) const = default;
};

struct AtspiTree {
    bool available = false;
    uint32_t pid = 0;
    std::vector<AtspiItem> items;
    bool operator==(const AtspiTree &) const = default;
};

class AtspiReader {
public:
    AtspiReader() = default;
    ~AtspiReader() { stop(); }
    AtspiReader(const AtspiReader &) = delete;
    AtspiReader &operator=(const AtspiReader &) = delete;

    bool start();
    void stop();
    int fd() const { return notify_; }

    // Target the focused window by PID (0 clears). Optional windowTitle
    // helps disambiguate when a multi-window process exposes multiple frames.
    void target(uint32_t pid, const std::string &windowTitle = "");

    // Trigger an immediate background refresh for the current target.
    void refresh();

    // On the compositor thread when fd() is readable: returns true if changed.
    bool take(AtspiTree &out);

    // Invoke org.a11y.atspi.Action.DoAction(actionIndex) on the background thread.
    void activate(const std::string &bus, const std::string &path, int actionIndex = 0);

private:
    struct Cmd {
        enum Kind { Target, Refresh, Activate } kind = Target;
        uint32_t pid = 0;
        int actionIndex = 0;
        std::string title;
        std::string bus, path;
    };

    void run();
    void poke();

    std::thread thread_;
    std::mutex mu_;
    std::vector<Cmd> cmds_;
    AtspiTree shared_;
    bool changed_ = false;
    std::atomic<bool> quit_{false};
    int notify_ = -1;
    int wake_ = -1;
};

}  // namespace stillwater::svc
