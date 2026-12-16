#pragma once
// AppImages as apps: installed into ~/Applications, with a desktop entry and an icon, so the
// launcher and the dock show them like any other app.
//
//   Install    the AppImage moves into ~/Applications as "<Name>.AppImage" (made executable); its
//              embedded desktop entry, Exec pointed at it, goes to $XDG_DATA_HOME/applications
//              under the entry's own name (the app id, which the dock matches windows by), and
//              its icon to $XDG_DATA_HOME/icons/hicolor. Nothing in the download runs: both are
//              read from its image (stillwater::appimage, unsquashfs).
//   Update     an AppImage whose app (the embedded entry's name, else its name) is installed
//              already replaces the installed file in place: same path, same entry, new icon.
//   Uninstall  the caller trashes the file (so Undo brings it back); sync() then removes the
//              entry and icon of every AppImage whose file is gone.
//   Sync       also registers AppImages put into ~/Applications some other way.
//
// The entries this writes carry X-Stillwater-AppImage (the file), -Identity, -Version, -Icon;
// only entries with those are ever changed or removed.
//
// Work runs on one thread, in order; outcomes come from poll() after a wake.
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace files {

class AppInstaller {
public:
    explicit AppInstaller(std::function<void()> wake);  // wake: any thread
    ~AppInstaller();
    AppInstaller(const AppInstaller &) = delete;

    static bool isAppImage(const std::string &path);           // a regular file, by name or magic
    static std::string applicationsDir();                      // ~/Applications
    static bool isInApplications(const std::string &path);     // directly in it

    struct Result {
        enum Kind { Inspected, Installed, Updated, Failed, Synced } kind = Failed;
        std::string source;          // the file asked about
        std::string name, version;   // the app's (version "" when unknown)
        bool installed = false;      // Inspected: this app is installed already
        std::string oldVersion;      // Inspected / Updated: the installed one's
        std::string appImage;        // where the installed one is
        std::string desktopId;       // Installed / Updated: its entry ("org.example.App.desktop")
        std::string message;         // Failed: ready to show
        int changed = 0;             // Synced: entries added or removed
    };

    void inspect(const std::string &path);  // what it is and whether it's installed
    void install(const std::string &path);  // install, or update the installed one
    void sync();
    std::vector<Result> poll();

    struct Entry;  // app_installer.cpp

private:
    void post(std::function<Result()> job);
    void loop();

    std::function<void()> wake_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::function<Result()>> jobs_;
    std::vector<Result> done_;
    bool stop_ = false;
    bool syncQueued_ = false;
    std::thread worker_;
};

}  // namespace files
