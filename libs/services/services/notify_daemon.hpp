// org.freedesktop.Notifications, served by the plugin itself (sd-bus), in
// place of the shell's NotificationManager (MyShell repo system/notifications.cpp,
// Qt). Only the bus side lives here: a thread with its own session-bus
// connection claims the name, answers Notify / CloseNotification /
// GetCapabilities / GetServerInformation and emits NotificationClosed and
// ActionInvoked. What it receives is queued for the compositor thread, which
// owns the list (services/notify_store.hpp): the thread writes an eventfd,
// the plugin watches it (Host::fdWatch) and calls take().
//
// Notify must answer at once, so the thread allocates the id (a known id in
// replaces_id is kept, an unknown one gets a new id, as the Qt daemon did).
// The store tells the thread which ids are alive (remember / forget).
//
// stop() (or the destructor) wakes and joins the thread, so unload() never
// leaves one running; the bus name is released with the connection.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct NoteAction {
    std::string key, text;
};

// The spec's image-data struct (iiibiiay).
struct RawImage {
    int width = 0, height = 0, stride = 0, bits = 8, channels = 0;
    bool alpha = false;
    std::vector<uint8_t> data;
    bool valid() const { return width > 0 && height > 0 && bits == 8 && (channels == 3 || channels == 4) && !data.empty(); }
};

struct Note {
    uint32_t id = 0;
    std::string appName, summary, body, appIcon;
    std::string imagePath;  // image-path / image_path hint
    std::string category, soundFile, soundName, desktopEntry;
    bool suppressSound = false, transient = false, resident = false;
    int urgency = 1;  // 0 low, 1 normal, 2 critical
    int expire = -1;  // ms, as sent
    std::vector<NoteAction> actions;
    RawImage image;   // image-data / image_data / icon_data
    bool replaces = false;  // the app named an id it had (an update)
};

struct DaemonEvent {
    enum Kind { Notify, Close } kind = Notify;
    Note note;         // Notify
    uint32_t id = 0;   // Close (the app's CloseNotification)
};

class NotifyDaemon {
public:
    NotifyDaemon() = default;
    ~NotifyDaemon() { stop(); }
    NotifyDaemon(const NotifyDaemon &) = delete;
    NotifyDaemon &operator=(const NotifyDaemon &) = delete;

    // Starts the thread; ids continue after `lastId`.
    bool start(uint32_t lastId);
    void stop();
    int fd() const { return notify_; }
    // True once this process owns the bus name (another daemon may hold it).
    bool registered() const { return registered_; }

    // On the compositor thread when fd() is readable.
    std::vector<DaemonEvent> take();

    // The store's list changed: which ids are alive.
    void remember(uint32_t id);
    void forget(uint32_t id);

    // NotificationClosed(id, reason): 1 expired, 2 dismissed, 3 by the app, 4 other.
    void closed(uint32_t id, uint32_t reason);
    // ActionInvoked(id, key).
    void actionInvoked(uint32_t id, const std::string &key);
    // An id for a notification made in this process (a plugin's): never one the bus hands out.
    uint32_t reserveId();

private:
    struct Out {
        bool isAction = false;
        uint32_t id = 0, reason = 0;
        std::string key;
    };
    void run();
    void wake();
    void poke();
    friend struct DaemonBus;

    std::thread thread_;
    std::mutex mu_;
    std::vector<DaemonEvent> in_;  // bus thread -> compositor
    std::vector<Out> out_;         // compositor -> bus thread
    std::set<uint32_t> alive_;
    uint32_t next_ = 1000;
    std::atomic<bool> quit_{false}, registered_{false};
    int notify_ = -1, wake_ = -1;
};

}  // namespace stillwater::svc
