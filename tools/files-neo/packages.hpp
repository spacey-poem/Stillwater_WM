#pragma once
// Software packages: .rpm, .deb and Flatpak's .flatpakref, .flatpakrepo and .flatpak bundles (AppImages
// are app_installer.hpp's). Their item page (package_page.cpp) says what one is and what it brings; it
// installs in the page's terminal.
//
//   Inspect    read from the file without running anything in it. Cheap (the menu, a downloads folder's
//              clean-up): name, version, architecture, summary, description, homepage, licence, and how it
//              stands against what's installed (rpm's vercmp, dpkg --compare-versions, flatpak list).
//              Detailed (the page): its signature checked against the system's keys (rpm -Kv), the scripts
//              it runs as root, the software sources it adds, its files sorted into apps, commands and
//              services, the apps' names and icons (unpacked into ~/.cache/stillwater/pkg-icons), a
//              bundle's permissions. A .deb is read by Files itself (ar + tar), so it reads on Fedora too.
//   Install    a command for the page's terminal (installCommand): sudo dnf install ./FILE, sudo apt install
//              ./FILE, zypper, rpm-ostree on Fedora Atomic, flatpak install --from / --bundle, flatpak
//              remote-add. Nothing passes -y: the package manager's own question is answered there, after
//              its transaction (what it pulls in) is on the screen. No sudo rights: pkexec.
//   Remove     the same tools' remove, by name (removeCommand).
//
// A package of the other family (a .deb on Fedora) is read but never installed: the page says which kind
// this system takes. Work runs on one thread, in order; outcomes come from poll() after a wake.
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace files {

class Packages {
public:
    enum class Format { None, Rpm, Deb, FlatpakRef, FlatpakRepo, FlatpakBundle };

    explicit Packages(std::function<void()> wake);  // wake: any thread
    ~Packages();
    Packages(const Packages &) = delete;

    static Format formatOf(const std::string &path);  // by its name
    static bool isFlatpak(Format f) { return f == Format::FlatpakRef || f == Format::FlatpakRepo || f == Format::FlatpakBundle; }
    static Format systemFormat();                     // what this system's package manager installs (cached)
    static const char *formatName(Format f);          // "RPM", "Debian", "Flatpak"
    static std::string systemName();                  // os-release's NAME ("Fedora Linux")
    static bool atomic();                             // Fedora Atomic and the like (/run/ostree-booted)
    static bool flatpakAvailable();
    static std::string machineArch();                 // uname's ("x86_64")

    struct Script {
        std::string when;   // "After installing"
        int lines = 0;
        std::string text;   // the script itself (its header line first)
    };
    struct AppEntry {
        std::string desktop;  // its desktop file, as installed ("/usr/share/applications/code.desktop")
        std::string name;     // its Name= (else the file's stem)
        std::string icon;     // a picture of it unpacked from the package, else ""
    };
    struct FileEntry {
        std::string path;     // as installed ("/usr/bin/code")
        int64_t size = 0;
        bool dir = false, link = false;
    };
    struct Permission {
        std::string text;     // "Your home folder"
        bool notable = false; // reaches past the sandbox's usual
    };
    enum class Sig { Unknown, None, Good, NoKey, Bad };

    struct Info {
        std::string source;
        Format format = Format::None;
        bool read = false;                // its fields were read
        std::string name, version, arch, summary, description, homepage, size, license, vendor, built;
        bool installed = false;
        std::string installedVersion, installation;  // installation: flatpak's "system" / "user"
        int compare = 0;                  // this one against the installed: <0 older, 0 same, >0 newer
        std::vector<std::string> apps;    // its desktop entries (full paths), as before
        std::string note;                 // why it can't be read or installed here
        bool archOk = true;               // its architecture runs here
        bool sourcePackage = false;       // a .src.rpm: it builds the program, it doesn't install one
        // Flatpak
        std::string id, branch, remoteName, remoteUrl, runtime;
        bool isRuntime = false, remoteKnown = false, keyIncluded = false;
        std::vector<Permission> permissions;  // a bundle's
        // Detailed (the page)
        bool detailed = false;
        Sig sig = Sig::Unknown;
        std::string sigKey, signer;
        std::vector<Script> scripts;
        std::vector<std::string> sources;     // the software sources it adds (repo files, a flatpak remote)
        std::vector<std::string> commands;    // on $PATH: names
        std::vector<std::string> services;    // systemd units: names
        std::vector<AppEntry> appEntries;
        std::string icon;                     // the first app's picture (or a bundle's), else ""
        std::vector<FileEntry> files;         // at most kMaxFiles
        int64_t fileCount = 0;
        std::string mainDir;                  // where most of its files go ("/usr/share/code")
        int64_t mainDirCount = 0;
        bool installable() const;             // this system's kind, a tool to do it, runs here
    };
    static constexpr size_t kMaxFiles = 20000;

    struct Result {
        std::string source;
        Info info;
    };

    void inspect(const std::string &path, bool detailed = false);
    std::vector<Result> poll();       // UI thread: also updates the cache below

    // What's known of a file (UI thread): nullptr until inspected. ask() inspects once (cheap),
    // askDetailed() once in detail.
    const Info *info(const std::string &path) const;
    const Info *ask(const std::string &path);
    const Info *askDetailed(const std::string &path);
    void forget(const std::string &path);  // read again next time it's asked

    // Reads a package file now, on the caller's thread: for walks that ask about many at once off the
    // window's thread (folder_survey's installers)
    static Info inspectFile(const std::string &path, bool detailed = false);
    // Starts an app the package brought (gio launch, else gtk-launch); a Flatpak's through flatpak run
    static bool launchApp(const std::string &desktopFile);
    static bool launchFlatpak(const std::string &id);

    // The line typed into the terminal (its folder the file's), "" when this system can't
    static std::string installCommand(const Info &info);
    static std::string removeCommand(const Info &info);

    // ── For tests: the system the commands are for, and the parsers ──
    struct System {
        Format native = Format::None;
        bool atomic = false, flatpak = false;
        std::string root;  // "sudo", "pkexec" or "" (already root)
        bool dnf = false, zypper = false, yum = false, apt = false, pkcon = false;
    };
    static const System &system();
    static std::string installCommand(const Info &info, const System &sys);
    static std::string removeCommand(const Info &info, const System &sys);
    static bool parseRpmQuery(const std::string &out, Info &info, std::string *evr);
    static void parseRpmSignature(const std::string &kv, Info &info);
    static std::vector<Script> parseRpmScripts(const std::string &out);
    static std::vector<FileEntry> parseRpmFiles(const std::string &out);
    static std::string signerFromKeys(const std::string &keysOut, const std::string &keyId);
    static void parseDebControl(const std::string &control, Info &info);
    struct ArMember { std::string name; uint64_t offset = 0, size = 0; };
    static std::vector<ArMember> arMembers(const std::string &path);
    static void parseFlatpakKeyfile(const std::string &text, Info &info);
    static std::vector<Permission> flatpakPermissions(const std::string &metadata);
    static void parseAppstream(const std::string &xml, Info &info);
    static bool readFlatpakBundle(const std::string &path, Info &info, std::string *iconPng);
    static void parseFlatpakList(const std::string &out, Info &info);
    static void classify(Info &info);  // files → commands, services, apps, sources, mainDir
    static std::vector<std::string> sourcesIn(const std::string &script);

private:
    struct Shared {
        std::function<void()> wake;
        std::mutex mu;
        std::condition_variable cv;
        std::deque<std::function<Result()>> jobs;
        std::vector<Result> done;
        bool stop = false;
    };
    std::shared_ptr<Shared> sh_ = std::make_shared<Shared>();
    static void loop(std::shared_ptr<Shared> sh);
    // UI thread only
    std::map<std::string, Info> cache_;
    std::set<std::string> asked_, askedDetailed_;
};

}  // namespace files
