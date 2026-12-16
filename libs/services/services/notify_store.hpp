// The notification list and its settings: the plugin's own, in place of the
// shell's NotificationManager model (MyShell repo system/notifications.cpp).
// The compositor thread owns it; the bus side is services/notify_daemon.hpp.
//
//   list      newest first, saved to notifications.json (the file the Qt
//             daemon wrote: the same fields, so the history carries over)
//   settings  do not disturb, banners, banner seconds, keep urgent, max
//             banners: the [Notifications] keys of TelemetryService.conf
//             (doNotDisturb, banners, bannerTimeout, keepUrgent, maxBanners),
//             clamped as the Qt daemon did, written back one key at a time
//
// Do not disturb: no banner and no sound, except for critical urgency;
// everything still lands in the list.
#pragma once

#include "services/notify_daemon.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::svc {

struct NoteItem {
    Note note;                // the image-data is not kept: imageFile holds it
    std::string imageFile;    // a cached PNG or the app's image-path ("" none)
    int64_t timestamp = 0;    // ms since the epoch
    bool unread = true;
};

struct NotifyAppRecord {
    std::string id;              // canonical key: desktopEntry if set, else appName (or "Unknown")
    std::string name;            // display name
    std::string icon;            // appIcon or desktopEntry
    bool suppressPopup = false;  // true: no popup banner; goes directly to popout widget only
    int64_t lastSeen = 0;        // epoch seconds
    bool operator==(const NotifyAppRecord &) const = default;
};

struct NotifySettings {
    bool dnd = false, banners = true, keepUrgent = true;
    int bannerTimeout = 5, maxBanners = 4;
    // Settings > Sound (the [Sounds] keys: enabled, notifications, notificationSound).
    bool sounds = true;
    std::string soundName = "message-new-instant";
    bool operator==(const NotifySettings &) const = default;
};

// What a Notify did, for the UI.
struct Arrival {
    uint32_t id = 0;
    bool replaced = false;  // an update of one in the list
    bool banner = false;    // a card should pop up (or refresh)
    bool sound = false;     // a new one that may play its sound
};

class NotifyStore {
public:
    // dataDir: where notifications.json lives; iniPath: TelemetryService.conf.
    NotifyStore(std::string dataDir, std::string iniPath);

    static std::string defaultDataDir();
    static std::string defaultIniPath();
    static std::string appIdFor(const Note &n);

    void load();
    uint32_t lastId() const { return lastId_; }

    // `imageFile` is what the UI decoded for the note's image ("" none).
    Arrival add(const Note &n, const std::string &imageFile, int64_t nowMs);
    bool markRead(uint32_t id);
    bool markAllRead();
    bool remove(uint32_t id);
    void clearAll();

    const std::vector<NoteItem> &items() const { return items_; }
    const NoteItem *find(uint32_t id) const;
    int unreadCount() const;

    // Per-app notification history and popup suppression (notification_apps.json).
    const std::vector<NotifyAppRecord> &apps() const { return apps_; }
    bool isPopupSuppressed(const std::string &id) const;
    bool setPopupSuppressed(const std::string &id, bool suppress);
    bool forgetApp(const std::string &id);
    bool reloadAppsIfChanged();
    bool reloadIfChanged();

    const NotifySettings &settings() const { return s_; }
    void setDnd(bool on);
    void setBanners(bool on);
    void setBannerTimeout(int seconds);
    void setKeepUrgent(bool on);
    void setMaxBanners(int n);
    // Re-reads the ini (another writer changed it): true if a value changed.
    bool reloadSettings();

    // The shell command that plays a new notification's sound ("" none), as the
    // shell's SoundManager::playForNotification: the sound-file, else the sound-name,
    // else (not for low urgency) the chosen event sound, dialog-warning when critical.
    std::string soundCommand(const Note &n) const;

    // "18:55" for a timestamp, local time.
    static std::string timeOf(int64_t ms);
    // The body's markup as plain text (tags stripped, entities decoded, <br> a newline).
    static std::string plainBody(const std::string &body);

private:
    void save() const;
    void saveApps();
    void loadApps();
    void sortApps();
    bool recordApp(const Note &n, int64_t nowMs);
    void saveKey(const char *key, const std::string &value) const;

    std::string json_, appsJson_, ini_;
    std::vector<NoteItem> items_;
    std::vector<NotifyAppRecord> apps_;
    NotifySettings s_;
    uint32_t lastId_ = 1000;
    struct FileStamp {
        int64_t mtime = 0;
        uint64_t ino = 0;
        int64_t size = 0;
        bool operator==(const FileStamp &) const = default;
    };
    static FileStamp stampOf(const std::string &path);
    FileStamp appsStamp_;
    FileStamp iniStamp_;
};

}  // namespace stillwater::svc
