// Persistent record of StatusNotifierItem tray icons seen by the compositor,
// storing each item's last-known metadata and whether the user chose to hide
// it from the bar (configured in Settings > Display & desktop > System tray).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::svc {

struct TrayRecord {
    std::string id;
    std::string title;
    std::string iconName;
    bool hidden = false;
    int64_t lastSeen = 0;
    bool operator==(const TrayRecord &) const = default;
};

class TrayStore {
public:
    explicit TrayStore(std::string path = {});

    static std::string defaultPath();
    static std::string stableId(const std::string &id, const std::string &title, const std::string &service);

    const std::string &path() const { return path_; }
    bool load();
    bool reloadIfChanged();

    // Records an encountered item (updating title/iconName/lastSeen) and saves if new or metadata changed.
    bool recordSeen(const std::string &id, const std::string &title, const std::string &iconName);
    bool setHidden(const std::string &id, bool hidden);
    bool forget(const std::string &id);

    bool isHidden(const std::string &id) const;
    const std::vector<TrayRecord> &records() const { return records_; }

private:
    bool save();
    int64_t fileMtime() const;
    void sortRecords();

    std::string path_;
    std::vector<TrayRecord> records_;
    int64_t mtime_ = 0;
};

}  // namespace stillwater::svc
