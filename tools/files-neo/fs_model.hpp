#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace files {

class ArchiveWasmHost;
class PluginRegistry;
class StackStore;

struct FileItem {
    std::string name;
    std::string displayName;  // what the label says when not the name: a trusted launcher's Name=
    std::string path;
    std::string icon;
    bool isDir = false;
    bool isLink = false;
    bool isHidden = false;
    std::string kind;
    std::string mime;
    std::string size;
    int64_t sizeBytes = 0;
    std::string modified;
    int64_t mtimeSec = 0;
    std::string permissions;
    std::string source;
    std::string sourceIcon;
    bool missing = false;     // a stack's item whose file isn't there (stacks.hpp)
    std::string stackKey;     // an app's stack: its name for an item that another app may edit
    bool editing = false;     // and it is out for that

    const std::string &label() const { return displayName.empty() ? name : displayName; }
};

struct PlaceItem {
    std::string id;
    std::string section;   // "Places", "Devices", "Cloud", "Shortcuts"
    std::string name;
    std::string icon;
    std::string path;
    std::string subtitle;  // a device's capacity ("7 GB free of 60 GB"); on any other place, a
                           // problem to show under its name as a warning ("Offline", "Sign in again")
    bool ejectable = false;
    bool removable = false;
    bool busy = false;     // activity (sync, sign-in): the Drive glyph runs its activity loop

    bool operator==(const PlaceItem &) const = default;
};

struct Crumb {
    std::string name;
    std::string path;
};

class FsModel {
public:
    enum class SortKey { Name, Modified, Size, Kind };

    FsModel();
    ~FsModel();

    // Directory navigation
    bool load(const std::string &path, bool showHidden = false);
    bool refresh();

    const std::string &currentPath() const { return currentPath_; }
    const std::vector<FileItem> &items() const { return items_; }
    const std::vector<Crumb> &crumbs() const { return crumbs_; }
    const std::vector<PlaceItem> &places() const { return places_; }
    bool isRecent() const { return currentPath_ == "recent:///" || currentPath_ == "recent:"; }
    // A file stack (stacks.hpp), at its address stack://<slug>: its files, wherever they are
    bool isStack() const { return currentPath_.rfind("stack://", 0) == 0; }
    void setStacks(StackStore *stacks) { stacks_ = stacks; }
    // Lost as the stack shown: its address changed (renamed) or it's gone. Moves to its new
    // address when its id is still there; false when the stack is gone.
    bool followStack(const std::string &id);

    std::string parentPath() const;

    // Sorting
    void setSort(SortKey key, bool descending);
    void toggleSortOrder();
    SortKey sortKey() const { return sortKey_; }
    bool isDescending() const { return descending_; }

    // Bookmarks and Places
    bool isBookmarked(const std::string &path) const;
    void addBookmark(const std::string &path);
    void removeBookmark(const std::string &path);
    void refreshPlaces();
    const PlaceItem *networkMountFor(const std::string &path) const;
    std::vector<PlaceItem> mountRoots() const;  // the navigation tree's own roots: removable, network, cloud
    std::string treeRootFor(const std::string &path) const;  // the innermost of those holding path, else ""

    void setPluginRegistry(PluginRegistry *reg);
    PluginRegistry *pluginRegistry() const { return registry_; }
    void setArchiveWasm(ArchiveWasmHost *arch) { archiveWasm_ = arch; }

    // File operations
    static bool openWithDefault(const std::string &path);
    // Into the trash of the drive the item is on (freedesktop trash spec: the home trash, else
    // $topdir/.Trash/$uid or $topdir/.Trash-$uid). false with *error set when it can't be done.
    // *trashedAt: where it went (<trash>/files/<name>), for an undo.
    static bool moveToTrash(const std::string &path, std::string *error = nullptr, std::string *trashedAt = nullptr);
    static bool createFolder(const std::string &parentDir, const std::string &baseName = "New Folder");
    static bool renameItem(const std::string &oldPath, const std::string &newName);

    // Comments (user.xdg.comment extended attribute)
    static std::string readComment(const std::string &path);
    static bool writeComment(const std::string &path, const std::string &text);
    static bool canComment(const std::string &path);

    // Formatting helpers
    static std::string formatSize(int64_t bytes, bool isDir, int childCount = -1);
    static std::string formatModified(int64_t mtimeSec);
    static std::string formatCreated(const std::string &path);
    static std::string formatPermissions(std::filesystem::perms perms);
    static std::string detectMime(const std::string &name, bool isDir = false);
    static std::pair<std::string, std::string> detectKindAndIcon(const std::string &name, bool isDir, bool isLink, bool isExec);
    static std::string expandHome(const std::string &path);
    static std::string collapseHome(const std::string &path);
    static std::string getHomeDir();
    static std::string originUrl(const std::string &path);
    static int childCount(const std::string &path);
    // An XDG user folder (user-dirs.dirs: "DESKTOP", "DOCUMENTS", "DOWNLOAD", "PICTURES",
    // "MUSIC", "VIDEOS"); ~/<English name> when the file doesn't say.
    static std::string xdgDir(const std::string &key);

    // Folder item counts ("12 items") are read on a thread after load(); wake is called (from
    // that thread) when some are ready, and adoptCounts() (UI thread) puts them in the items.
    void setWakeCallback(std::function<void()> wake) { wake_ = std::move(wake); }
    bool adoptCounts();

    // Why the last load() failed, ready to show ("“NAS” isn’t responding…")
    const std::string &lastError() const { return lastError_; }
    // A file's type made exact: by content when its name says nothing (sniff: a local file),
    // and the database's description and icon where the extension table had only a catch-all
    static void refineType(FileItem &item, bool sniff);

private:
    struct CountJob {
        std::atomic<uint64_t> gen{0};
        std::mutex mu;
        std::vector<std::pair<std::string, int>> results;
    };
    std::shared_ptr<CountJob> counts_ = std::make_shared<CountJob>();
    std::unordered_map<std::string, int> knownCounts_;  // this folder's counts, kept across reloads
    std::function<void()> wake_;
    void startCounts();
    std::string lastError_;
    struct Listing {
        bool ok = false;
        std::string path, error;
        std::vector<FileItem> items;
    };
    // Lists a folder: pure (no member is touched), so it can run on fsguard's thread
    static Listing listDir(const std::string &realPath, bool showHidden,
                           const std::unordered_map<std::string, int> &knownCounts, bool sniff);
    std::string currentPath_;
    std::vector<FileItem> items_;
    std::vector<Crumb> crumbs_;
    std::vector<PlaceItem> places_;
    std::vector<PlaceItem> driveMounts_;

    SortKey sortKey_ = SortKey::Name;
    bool descending_ = false;
    bool showHidden_ = false;
    PluginRegistry *registry_ = nullptr;
    StackStore *stacks_ = nullptr;
    ArchiveWasmHost *archiveWasm_ = nullptr;

    void rebuildCrumbs();
    void initPlaces();
    std::vector<PlaceItem> loadDevices() const;
    std::vector<PlaceItem> loadShortcuts() const;
    void applySort();
    void loadRecent();
    bool loadStack();
};

}  // namespace files
