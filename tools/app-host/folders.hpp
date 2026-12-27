// The folders an app may use (docs/plugins.md, "Access"; WIT sdk/wit/files.wit):
//
//   Folders       the grants (plugins.json, re-read when it changes) and every file operation, each
//                 opened beneath the granted folder with openat2(RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS):
//                 no absolute path, no "..", no symlink leads out of it. The grant is checked on
//                 every call, so one taken back in Settings stops working at once.
//   opened files  files handed over (stillwater-app ... --files PATH..., Files' menu): each is the
//                 files id "opened:<n>", needing no grant and no files permission. Path "" is the file
//                 itself, read-only (read, stat). A plain name beside it may be created (exclusively:
//                 never over a file that is there), and only files the app created there this run may
//                 be written again, read, renamed (never over another) or removed. Nothing else in
//                 that folder can be listed, read or seen.
//   FolderPicker  the host's own window for choosing a folder (the plugin never draws it): the
//                 app's name and what it asks for, the folder it is in, its subfolders; Choose
//                 grants the folder shown, Cancel or Escape grants nothing.
#pragma once

#include "plugins/package.hpp"
#include "stillwater/swr.h"
#include "host_window.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <vector>

namespace swapp {

// The reserved folder id "app": the app's own storage (docs/storage.md), granted without asking and
// without the files permission. Its encrypted image, opened by stillwater-storaged when the person
// signed in, comes as a descriptor; nobody else's app reaches it (no path does).
inline constexpr const char *kAppFolder = "app";

class Folders {
public:
    explicit Folders(const stillwater::plugins::Manifest &m) : m_(m) {}
    ~Folders();

    // One files call (swr_files_op). `request` gets the folder id when the call asks for the picker.
    int32_t call(const swr_files_call &c, swr_out *out, swr_out *err, std::string &request);
    // Records the person's pick for `folder` in plugins.json. "" on success, else why not.
    std::string grant(const std::string &folder, const std::string &path);
    // plugins.json changed (checked once a second): the folders granted or taken back since.
    std::vector<std::pair<std::string, bool>> refresh();
    // For playback and tags (media.cpp): a regular file `path` beneath granted folder `folder`,
    // opened O_RDONLY (the caller closes it); -1 and why not.
    int openFile(const std::string &folder, const std::string &path, std::string &why);
    // A file handed over: its files id ("opened:<n>"), or "" and why not (not a regular file...).
    std::string addOpened(const std::string &path, std::string &why);
    // Where a file handed over is ("opened:<n>"), for Files only: the app is never told. "" for none.
    std::string openedPath(const std::string &id);
    // For montage.cpp: any file the app may read, "opened:<n>" (path "" itself) and "package" (its assets/) too; O_RDONLY.
    int openAny(const std::string &folder, const std::string &path, const std::string &packageDir, std::string &why);
    // A new file (never one that is there) where the app may make one, O_RDWR; and gone again.
    int createFile(const std::string &folder, const std::string &path, std::string &why);
    void removeCreated(const std::string &folder, const std::string &path);
    // The granted folder itself, O_RDONLY | O_DIRECTORY (a scan walks it with openBeneath); -1 and why not.
    int openFolder(const std::string &folder, std::string &why);

private:
    const stillwater::plugins::FolderGrant *grantOf(const std::string &folder);
    int openRoot(const std::string &folder, bool write, std::string &why);
    // The app's storage folder (asked once; again 10 s after a failure, as the person may unlock).
    int appRoot(std::string &why);

    struct Opened {
        int dir = -1;                    // its folder, O_PATH
        std::string name;                // its name there
        std::set<std::string> created;   // names the app created beside it
        std::string path;                // where it is (files.keep)
        bool readOnly = false;           // recalled: nothing may be made beside it
    };
    Opened *openedOf(const std::string &id);
    // files.keep, recall, forget: name -> path in plugin-data/<id>/kept-files.json. The names are the host's (random), so an
    // app can't make one up; the paths are never told.
    int32_t keepCall(const swr_files_call &c, swr_out *out, swr_out *err);
    bool saveKept() const;
    std::map<std::string, std::string> kept_;
    bool keptRead_ = false;
    int32_t openedCall(Opened &o, const swr_files_call &c, swr_out *out, swr_out *err);
    std::vector<Opened> opened_;

    int appFd_ = -1;
    uint64_t appRetryAt_ = 0;
    std::string appWhy_;

    const stillwater::plugins::Manifest &m_;
    stillwater::plugins::EnabledList list_;
    int64_t stamp_ = -2;  // plugins.json's mtime when last read (-2: never)
    std::map<std::string, std::string> seen_;  // folder id -> path, as last reported
};

class FolderPicker : public HostWindow {
public:
    // `appName`, `purpose` (the manifest's folder title), `write`: shown; `start`: where it opens.
    FolderPicker(Display &d, const stillwater::ui::Theme &theme, const std::string &folderId, const std::string &appName,
                 const std::string &purpose, bool write, const std::string &start);
    // The file picker (files.pick): files whose type matches `types` ("image/*", "image/png", ".png";
    // none: any) beside the folders; one or `multiple`. The answer is the paths, '\n' between.
    struct FileMode {
        std::string title;
        std::vector<std::string> types;
        bool multiple = false;
    };
    FolderPicker(Display &d, const stillwater::ui::Theme &theme, const std::string &appName, FileMode mode, const std::string &start);
    bool picksFiles() const { return files_; }

    const std::string &folderId() const { return id_; }
    void paint() override;
    void scroll(double dy) override;
    void key(uint32_t sym, uint32_t mods, const std::string &utf8) override;

private:
    void enter(const std::string &dir);
    void act(const stillwater::ui::kit::Event &e) override;

    std::string id_, appName_, purpose_;
    bool write_ = false;
    std::string dir_;                  // the folder shown (absolute)
    std::vector<std::string> subdirs_; // its subfolders, sorted, hidden ones left out
    bool files_ = false;               // the file picker
    FileMode mode_;
    std::vector<std::string> fileNames_;  // its files that match, sorted
    std::set<size_t> picked_;          // indexes into fileNames_
    void finishFiles();
    std::string error_;                // it couldn't be read
    float scroll_ = 0, maxScroll_ = 0;
};

// `rel` opened beneath `root` (openat2 RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS); -1 with errno.
int openBeneath(int root, const std::string &rel, int flags);
// errno as the plugin is told it ("no such file or folder", "outside the folder"...).
std::string folderError(int e);

// The XDG user directory `name` ("MUSIC") from user-dirs.dirs, else $HOME.
std::string xdgUserDir(const std::string &name);
// A file name matches one of `types` ("image/*", "image/png", ".png"; empty: everything).
bool typeMatches(const std::string &name, const std::vector<std::string> &types);

}  // namespace swapp
