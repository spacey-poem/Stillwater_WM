#pragma once
// The session-bus services telemetry-service used to host, served by the plugin (sd-bus):
//   org.myshell.Shell              /org/myshell/Shell                 org.myshell.Shell1
//   org.myshell.CommandPalette     /org/myshell/CommandPalette        org.myshell.CommandPalette
//   com.canonical.AppMenu.Registrar /com/canonical/AppMenu/Registrar  com.canonical.AppMenu.Registrar
//   org.myshell.PrivacyMonitor     /org/myshell/PrivacyMonitor        org.myshell.PrivacyMonitor1
// (the MyShell repo's core/shellservice.cpp, core/commandpalette.cpp, core/appmenu.cpp and
// capture/privacymonitor.cpp; dbus/org.myshell.PrivacyMonitor1.xml is the spec).
//
// One thread with its own connection, as services/notify_daemon.cpp: every name is asked for
// with SD_BUS_NAME_QUEUE, so a shell that holds one keeps it and the plugin takes over when it
// lets go. What needs the compositor (windows, the palette, the session) is queued for the
// compositor thread (an eventfd it watches: take()); its answers come back through reply()
// and the signal calls, and are sent from the bus thread (sd-bus is single-threaded).
//
// The privacy monitor's sources that need no compositor run here too (services/privacy_scan.hpp:
// `pw-dump --monitor` and the /dev/video* holders); their raw uses go to the compositor, which
// resolves them to apps, merges in the screen captures it sees itself and hands the entries back
// (setPrivacy).
#include "services/privacy_scan.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct PaletteDbusItem {
    std::string id, text, description, icon, actionData;
    bool compact = false;
};

// A privacy user entry (the spec's a{sv}); optional keys only for their kinds.
struct PrivacyEntry {
    std::string kind, appName, appId, icon, executable, sandbox, source, device;
    uint32_t pid = 0, streams = 1, targetWindow = 0;
    int64_t since = 0;  // µs since the epoch
    std::vector<uint32_t> windowIds;
    bool hasMuted = false, muted = false, canGray = true;
    bool operator==(const PrivacyEntry &) const = default;
};

struct ShellBusEvent {
    enum Kind {
        OpenSettings,      // a = page (or page#section), b = optional section
        RequestSession,    // a = logout | restart | shutdown
        FocusWindowForPid, // call, pid, a = hint: reply(call, reason)
        AppForPid,         // call, pid, a = hint: replyApp(call, ...)
        GpuReport,         // call: reply(call, text)
        PaletteRegister,   // a = provider id, b = name
        PaletteItems,      // a = provider id, items
        PaletteClear,      // a = provider id
        PaletteContext,    // a = provider id, b = item id, items
        PaletteChildren,   // a = provider id, b = parent id, items
        PaletteDrop,       // a = provider id (its owner left the bus)
        PrivacyRaw,        // raw: the PipeWire and v4l2 uses now
        Names,             // which names this process owns now (names)
    } kind = OpenSettings;
    uint64_t call = 0;
    int32_t pid = 0;
    std::string a, b;
    std::vector<PaletteDbusItem> items;
    std::vector<PrivacyUse> raw;
    std::set<std::string> names;
};

class ShellBus {
public:
    ShellBus() = default;
    ~ShellBus() { stop(); }
    ShellBus(const ShellBus &) = delete;
    ShellBus &operator=(const ShellBus &) = delete;

    bool start();
    void stop();
    int fd() const { return notify_; }
    // On the compositor thread when fd() is readable.
    std::vector<ShellBusEvent> take();

    // Answers to queued calls.
    void reply(uint64_t call, const std::string &text);
    void replyApp(uint64_t call, const std::string &appId, const std::string &name, const std::string &icon);

    // org.myshell.CommandPalette signals.
    void paletteOpened();
    void itemActivated(const std::string &provider, const std::string &item, const std::string &action);

    // The privacy monitor's merged entries now, with what changed (started, stopped: their
    // UsageStarted / UsageStopped; kinds whose list changed: UsersChanged).
    void setPrivacy(std::vector<PrivacyEntry> users, std::vector<PrivacyEntry> started, std::vector<PrivacyEntry> stopped,
                    std::set<std::string> changedKinds);
    void screenshot(const PrivacyEntry &capture);
    // The history log (GetHistory reads it on the bus thread).
    void setHistoryPath(const std::string &path);

private:
    struct Out {
        enum Kind { Reply, ReplyApp, Opened, Activated, Privacy, Screenshot } kind = Reply;
        uint64_t call = 0;
        std::string a, b, c;
        std::vector<PrivacyEntry> started, stopped;
        std::set<std::string> kinds;
        PrivacyEntry entry;
    };
    void run();
    void push(ShellBusEvent e);
    void post(Out o);
    friend struct ShellBusState;

    std::thread thread_;
    std::mutex mu_;
    std::vector<ShellBusEvent> in_;
    std::vector<Out> out_;
    std::vector<PrivacyEntry> users_;  // under mu_: GetUsers and the properties read it
    std::string historyPath_;          // under mu_
    std::atomic<bool> quit_{false};
    int notify_ = -1, wake_ = -1;
};

}  // namespace stillwater::svc
