// org.kde.StatusNotifierWatcher served over sd-bus on a worker thread, plus
// an SNI item property/signal tracker for each registered StatusNotifierItem.
//
// Follows the same thread + eventfd pattern as NotifyDaemon and DbusMenu:
// the bus thread owns the session-bus connection, answers
// RegisterStatusNotifierItem / RegisterStatusNotifierHost, tracks
// NameOwnerChanged and item property updates, publishes the latest item list
// under a mutex, and writes an eventfd watched by the compositor thread.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

// One bitmap from IconPixmap / AttentionIconPixmap (a(iiay)): ARGB32 network
// byte order (big-endian A, R, G, B per pixel).
struct SniPixmap {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> argb;
    bool valid() const { return width > 0 && height > 0 && argb.size() >= size_t(width) * size_t(height) * 4; }
    bool operator==(const SniPixmap &) const = default;
};

struct SniItem {
    std::string key;      // unique: service + path (path begins with '/')
    std::string service;  // D-Bus unique or well-known name
    std::string path;     // D-Bus object path (default "/StatusNotifierItem")
    std::string id;
    std::string title;
    std::string category;
    std::string status = "Active";  // "Passive" | "Active" | "NeedsAttention"
    std::string iconName;
    std::string attentionIconName;
    std::string overlayIconName;
    std::string iconThemePath;
    std::vector<SniPixmap> iconPixmap;
    std::vector<SniPixmap> attentionIconPixmap;
    std::string toolTipTitle;
    std::string toolTipBody;
    std::string menuPath;  // com.canonical.dbusmenu object path, or empty
    bool itemIsMenu = false;
    bool ready = false;    // true once initial GetAll has succeeded
    bool operator==(const SniItem &) const = default;
};

class SniWatcher {
public:
    SniWatcher() = default;
    ~SniWatcher() { stop(); }
    SniWatcher(const SniWatcher &) = delete;
    SniWatcher &operator=(const SniWatcher &) = delete;

    bool start();
    void stop();
    int fd() const { return notify_; }
    bool registered() const { return registered_; }

    // On the compositor thread when fd() is readable: true if items changed.
    bool take(std::vector<SniItem> &out);

    // Actions queued to the bus thread.
    void activate(const std::string &key, int x, int y);
    void secondaryActivate(const std::string &key, int x, int y);
    void contextMenu(const std::string &key, int x, int y);
    void scroll(const std::string &key, int delta, const std::string &orientation);

private:
    struct Cmd {
        enum Kind { Activate, SecondaryActivate, ContextMenu, Scroll } kind = Activate;
        std::string key;
        int x = 0;
        int y = 0;
        int delta = 0;
        std::string orientation;
    };

    void post(Cmd cmd);
    void run();
    void wake();
    void poke();
    friend struct SniBus;

    std::thread thread_;
    std::mutex mu_;
    std::vector<SniItem> shared_;
    std::vector<Cmd> cmds_;
    bool changed_ = false;
    std::atomic<bool> quit_{false}, registered_{false};
    int notify_ = -1;  // thread -> compositor
    int wake_ = -1;    // compositor -> thread
};

}  // namespace stillwater::svc
