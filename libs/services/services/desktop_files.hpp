// What the desktop shows, read off the plugin's thread (shell_ui/desktop/desktop.hpp draws it):
//
//   icons  the XDG desktop folder (~/Desktop), live, as the shell's DesktopFolderModel: "home"
//          and "trash" first, then folders, then everything else in natural name order;
//          dotfiles skipped. A .desktop file counts as a launcher (Type=Application) or a link
//          (Type=Link) only when it is executable and the user's own (the trusted-launcher
//          rule); otherwise it is a plain file. A desktop folder that is $HOME itself shows
//          nothing.
//   shelf  desktop_shelf.json in the shell's data folder ($XDG_DATA_HOME/MyShell/
//          TelemetryService), the very file the shell's app-widgets popout writes: paths
//          pinned to the desktop shelf, newest first, each with whether it still exists, its
//          comment (the user.xdg.comment xattr) and its icon.
//
// One thread watches all of it with inotify (the folder, the trash, the shelf file's folder,
// each shelf entry's folder when it is local) and rescans 150 ms after things settle; the
// plugin's thread is told through fd() (an eventfd for Host::fdWatch) and takes the result.
// The shelf is edited on the plugin's thread (shelfAdd/shelfRemove: a read, a change, an
// atomic rewrite); the watch then brings the new list back.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct DesktopEntry {
    std::string path;   // the file; $HOME for "home", "trash:///" for "trash"
    std::string name;   // what the icon says (a launcher's Name=)
    std::string icon;   // an icon file (SVG/PNG) to rasterize, "" if none was found
    std::string kind;   // home | trash | dir | file | launcher | link
    std::string target; // a link's URL=
    // Thumbnail metadata (empty/zero for home, trash, dirs, launchers)
    std::string mime;       // MIME type (e.g. "image/jpeg"), "" if unknown or not thumbable
    int64_t mtime = 0;      // seconds since epoch (st_mtime)
    int64_t size = 0;       // bytes (st_size)
    bool thumbable = false; // true when a freedesktop/image thumbnail should be shown
    // A kit icon name drawn instead of `icon` (ui::kit::icon, as Files draws it): "folder-home",
    // a folder's glyph (icons::folderIconFor), the trash's by fill (icons::trashIconFor)
    std::string glyph;
    bool operator==(const DesktopEntry &) const = default;
};

struct ShelfEntry {
    std::string path, appId;
    int64_t added = 0;
    std::string name, comment, icon;
    bool exists = false, isDir = false;
    // Thumbnail metadata (zero/empty when file does not exist or is a directory)
    std::string mime;       // MIME type, "" if unknown or not thumbable
    int64_t mtime = 0;      // seconds since epoch (st_mtime)
    int64_t size = 0;       // bytes (st_size)
    bool thumbable = false; // true when a thumbnail should be shown
    bool operator==(const ShelfEntry &) const = default;
};

struct DesktopSnapshot {
    std::string folder;  // the desktop folder ("" when it is $HOME: nothing shown)
    std::vector<DesktopEntry> icons;
    std::vector<ShelfEntry> shelf;
    bool operator==(const DesktopSnapshot &) const = default;
};

class DesktopFiles {
public:
    DesktopFiles();
    ~DesktopFiles();  // joins the thread
    DesktopFiles(const DesktopFiles &) = delete;
    DesktopFiles &operator=(const DesktopFiles &) = delete;

    // Readable when a new snapshot is ready (Host::fdWatch it); -1 if the thread couldn't start.
    int fd() const { return outFd_; }
    // The newest snapshot, if one came since the last take (clears fd()).
    bool take(DesktopSnapshot &out);
    // Rescan now (a pref changed, a drop landed).
    void refresh();

    // The shelf (plugin thread): paths pinned (moved to the top when already there; the order
    // of `paths` kept at the top), and unpinned. Returns how many were added or moved.
    int shelfAdd(const std::string &appId, const std::vector<std::string> &paths);
    void shelfRemove(const std::string &path);

    static std::string shelfFile();
    static std::string desktopFolder();  // "" when it resolves to $HOME
    static std::string trashFiles();

private:
    void run();
    void wake();

    std::thread thread_;
    std::atomic<bool> stop_{false};
    int wakeFd_ = -1, outFd_ = -1;
    std::mutex mu_;
    DesktopSnapshot ready_;
    bool fresh_ = false;
};

// A file's MIME type by its name (shared-mime-info's globs) and its theme icon file ("" if none);
// each thread has its own tables. Used by the palette's Downloads too (ipc/palette_library.cpp).
std::string fileMimeType(const std::string &path);
std::string fileIconPath(const std::string &path);
// A shell command showing `path` in the file manager (FileManager1.ShowItems), else its folder.
std::string fileRevealCommand(const std::string &path);

}  // namespace stillwater::svc
