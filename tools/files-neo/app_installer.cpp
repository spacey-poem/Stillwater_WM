#include "app_installer.hpp"

#include "spawn.hpp"
#include "util/appimage.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace files {

namespace fs = std::filesystem;
namespace ai = stillwater::appimage;

// What an entry this wrote says
struct AppInstaller::Entry {
    std::string desktopPath, appImage, identity, version, icon, name;
};

namespace {

constexpr const char *kKeyPath = "X-Stillwater-AppImage";
constexpr const char *kKeyId = "X-Stillwater-Identity";
constexpr const char *kKeyVersion = "X-Stillwater-Version";
constexpr const char *kKeyIcon = "X-Stillwater-Icon";

std::string home() {
    const char *h = std::getenv("HOME");
    return h && *h ? h : "/tmp";
}

std::string dataHome() {
    const char *x = std::getenv("XDG_DATA_HOME");
    return x && *x == '/' ? x : home() + "/.local/share";
}

std::string appsDir() { return dataHome() + "/applications"; }
std::string iconsDir() { return dataHome() + "/icons/hicolor"; }

std::string readFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Written beside path, then renamed over it: a reader sees the old file or the new one
bool writeAtomic(const std::string &path, const std::string &data, mode_t mode) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::string tmp = path + ".XXXXXX";
    const int fd = ::mkstemp(tmp.data());
    if (fd < 0) return false;
    bool ok = ::write(fd, data.data(), data.size()) == ssize_t(data.size());
    ok = ok && ::fchmod(fd, mode) == 0 && ::fsync(fd) == 0;
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
    return true;
}

std::string slug(const std::string &s) {
    std::string out;
    for (char c : s) out += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-') ? c : '-';
    while (!out.empty() && (out[0] == '.' || out[0] == '-')) out.erase(0, 1);
    return out.empty() ? "app" : out;
}

// A file name from the app's name: no slashes or control characters, no leading dot
std::string fileNameFor(const std::string &name) {
    std::string out;
    for (unsigned char c : name) out += (c == '/' || c < 0x20) ? '-' : char(c);
    while (!out.empty() && (out[0] == '.' || out[0] == ' ')) out.erase(0, 1);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return (out.empty() ? "App" : out) + ".AppImage";
}

uint32_t fnv1a(const std::string &s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) h = (h ^ c) * 16777619u;
    return h;
}

// The program of an Exec= value, as the desktop entry spec quotes it (then as a string value,
// whose backslashes are escaped once more)
std::string quoteExec(const std::string &path) {
    std::string a;
    for (char c : path) a += c == '%' ? std::string("%%") : std::string(1, c);
    if (a.find_first_of(" \t\n\"'\\><~|&;$*?#()`") != std::string::npos) {
        std::string q = "\"";
        for (char c : a) {
            if (c == '"' || c == '`' || c == '$' || c == '\\') q += '\\';
            q += c;
        }
        a = q + "\"";
    }
    std::string out;
    for (char c : a) out += c == '\\' ? std::string("\\\\") : std::string(1, c);
    return out;
}

// The Exec= value after its program ("" or " %U --flag")
std::string execArgs(const std::string &value) {
    size_t i = value.find_first_not_of(' ');
    if (i == std::string::npos) return "";
    if (value[i] == '"') {
        for (++i; i < value.size(); ++i) {
            if (value[i] == '\\') { ++i; continue; }
            if (value[i] == '"') { ++i; break; }
        }
    } else {
        while (i < value.size() && value[i] != ' ') ++i;
    }
    return value.substr(i);
}

bool startsWith(const std::string &s, const std::string &p) { return s.compare(0, p.size(), p) == 0; }

// The entry to install: the embedded one with every Exec= on the installed file, its icon, and
// this installer's keys; a plain one when the image carried none.
std::string rewriteDesktop(const std::string &orig, const std::string &name, const std::string &exe,
                           const std::string &icon, const std::string &identity, const std::string &version) {
    const std::string exec = quoteExec(exe);
    std::string ours;
    ours += "TryExec=" + exe + "\n";  // a plain path, not Exec= syntax
    ours += std::string(kKeyPath) + "=" + exe + "\n";
    ours += std::string(kKeyId) + "=" + identity + "\n";
    if (!version.empty()) ours += std::string(kKeyVersion) + "=" + version + "\n";
    if (!icon.empty()) ours += std::string(kKeyIcon) + "=" + icon + "\n";

    if (ai::desktopValue(orig, "Exec").empty() && ai::desktopValue(orig, "Name").empty()) {
        return "[Desktop Entry]\nType=Application\nName=" + name + "\nExec=" + exec + " %U\n" +
               "Icon=" + (icon.empty() ? std::string("application-x-executable") : icon) + "\nTerminal=false\n" +
               "Categories=Utility;\n" + ours;
    }

    std::string out, group;
    bool inEntry = false, sawExec = false, sawIcon = false, wroteOurs = false;
    auto closeEntry = [&] {
        if (!inEntry || wroteOurs) return;
        if (!sawExec) out += "Exec=" + exec + " %U\n";
        if (!sawIcon && !icon.empty()) out += "Icon=" + icon + "\n";
        out += ours;
        wroteOurs = true;
    };
    std::stringstream ss(orig);
    std::string line;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] == '[') {
            closeEntry();
            group = line;
            inEntry = group == "[Desktop Entry]";
            out += line + "\n";
            continue;
        }
        const bool app = inEntry || startsWith(group, "[Desktop Action ");
        if (app && !line.empty() && line[0] != '#') {
            const size_t eq = line.find('=');
            std::string key = eq == std::string::npos ? line : line.substr(0, eq);
            while (!key.empty() && key.back() == ' ') key.pop_back();
            const std::string value = eq == std::string::npos ? "" : line.substr(eq + 1);
            if (key == "Exec") { out += "Exec=" + exec + execArgs(value) + "\n"; if (inEntry) sawExec = true; continue; }
            if (key == "TryExec" || key == "DBusActivatable" || startsWith(key, "X-Stillwater-")) continue;
            if (!icon.empty() && (key == "Icon" || startsWith(key, "Icon["))) {
                if (key == "Icon") { out += "Icon=" + icon + "\n"; if (inEntry) sawIcon = true; }
                continue;
            }
        }
        out += line + "\n";
    }
    closeEntry();
    return out;
}

std::vector<AppInstaller::Entry> scanEntries() {
    std::vector<AppInstaller::Entry> out;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(appsDir(), ec)) {
        if (e.path().extension() != ".desktop") continue;
        const std::string text = readFile(e.path().string());
        if (text.find(kKeyPath) == std::string::npos) continue;
        AppInstaller::Entry en;
        en.desktopPath = e.path().string();
        en.appImage = ai::desktopValue(text, kKeyPath);
        en.identity = ai::desktopValue(text, kKeyId);
        en.version = ai::desktopValue(text, kKeyVersion);
        en.icon = ai::desktopValue(text, kKeyIcon);
        en.name = ai::desktopValue(text, "Name");
        if (!en.appImage.empty()) out.push_back(std::move(en));
    }
    return out;
}

// An icon this wrote (never anything else)
void removeOurIcon(const std::string &icon) {
    if (icon.empty() || !startsWith(icon, iconsDir() + "/") || !startsWith(fs::path(icon).filename().string(), "appimage-")) return;
    ::unlink(icon.c_str());
}

void refreshDatabase() {
    const std::string tool = findExecutable("update-desktop-database");
    if (!tool.empty()) runWait({tool, "-q", appsDir()});
}

// A scratch folder for reading an image ($XDG_RUNTIME_DIR, else /tmp)
struct WorkDir {
    std::string path;
    WorkDir() {
        const char *r = std::getenv("XDG_RUNTIME_DIR");
        std::string t = std::string(r && *r ? r : "/tmp") + "/files-neo-appimage-XXXXXX";
        if (::mkdtemp(t.data())) path = t;
    }
    ~WorkDir() { std::error_code ec; if (!path.empty()) fs::remove_all(path, ec); }
};

// What an AppImage is: its identity (the app it installs as), name, version and image metadata
struct Facts {
    ai::Meta meta;
    std::string identity, name, version;
};

Facts factsOf(const std::string &path, const std::string &work) {
    Facts f;
    ai::readMeta(path, work, &f.meta);  // without its image: by its file name
    const std::string fileName = fs::path(path).filename().string();
    const std::string fromName = ai::nameFromFileName(fileName);
    f.name = !f.meta.name.empty() ? f.meta.name : fromName;
    f.identity = !f.meta.desktopFile.empty() ? f.meta.desktopFile.substr(0, f.meta.desktopFile.size() - 8) : slug(fromName);
    f.version = ai::versionFromName(fileName);
    if (f.version.empty() && ai::isVersionLike(f.meta.embeddedVersion)) f.version = f.meta.embeddedVersion;
    return f;
}

const AppInstaller::Entry *findEntry(const std::vector<AppInstaller::Entry> &entries, const std::string &identity,
                                     const std::string &path) {
    for (const auto &e : entries) if (e.appImage == path) return &e;
    for (const auto &e : entries) if (!identity.empty() && e.identity == identity) return &e;
    return nullptr;
}

// Moves src to dst (dst's folder exists), across file systems too, executable, replacing dst at
// once (a running copy of the old one keeps its file). "" or why not.
std::string placeFile(const std::string &src, const std::string &dst) {
    std::string tmp = fs::path(dst).parent_path().string() + "/.installing-XXXXXX";
    const int tfd = ::mkstemp(tmp.data());
    if (tfd < 0) return std::string("Couldn’t write to Applications: ") + std::strerror(errno);
    ::close(tfd);
    bool copied = false;
    if (::rename(src.c_str(), tmp.c_str()) != 0) {
        if (errno != EXDEV) { ::unlink(tmp.c_str()); return std::string("Couldn’t move it: ") + std::strerror(errno); }
        std::error_code ec;
        fs::copy_file(src, tmp, fs::copy_options::overwrite_existing, ec);
        if (ec) { ::unlink(tmp.c_str()); return "Couldn’t copy it: " + ec.message(); }
        copied = true;
    }
    ::chmod(tmp.c_str(), 0755);
    if (::rename(tmp.c_str(), dst.c_str()) != 0) {
        const std::string why = std::strerror(errno);
        if (!copied) ::rename(tmp.c_str(), src.c_str());  // put it back
        else ::unlink(tmp.c_str());
        return "Couldn’t install it: " + why;
    }
    if (copied) ::unlink(src.c_str());  // a read-only source stays: harmless
    return "";
}

// Installs, updates or registers (src already in Applications). replace: an installed copy of
// the same app, elsewhere, may be replaced by src (sync leaves a second copy alone instead).
AppInstaller::Result doInstall(const std::string &src, bool replace = true) {
    AppInstaller::Result r;
    r.source = src;
    WorkDir work;
    if (work.path.empty()) { r.message = "Couldn’t make a scratch folder."; return r; }
    const Facts f = factsOf(src, work.path);
    r.name = f.name;
    r.version = f.version;

    const auto entries = scanEntries();
    const AppInstaller::Entry *old = findEntry(entries, f.identity, src);
    if (!replace && old && old->appImage != src && fs::exists(old->appImage)) {
        r.message = "“" + f.name + "” is installed already.";
        return r;
    }
    const std::string dir = AppInstaller::applicationsDir();
    std::error_code ec;
    fs::create_directories(dir, ec);

    // Where it goes: over the installed one, else "<Name>.AppImage" (numbered when taken)
    std::string target;
    if (old && AppInstaller::isInApplications(old->appImage)) target = old->appImage;
    else if (AppInstaller::isInApplications(src)) target = src;
    else {
        const std::string base = fileNameFor(f.name);
        target = dir + "/" + base;
        for (int n = 2; fs::exists(target, ec) && target != src; ++n)
            target = dir + "/" + base.substr(0, base.size() - 9) + " (" + std::to_string(n) + ").AppImage";
    }
    if (target != src) {
        if (std::string err = placeFile(src, target); !err.empty()) { r.message = err; return r; }
    } else {
        ::chmod(target.c_str(), 0755);
    }
    r.appImage = target;

    // The icon: a new name per picture, so nothing shows a cached old one after an update
    std::string iconPath;
    if (!f.meta.iconFile.empty()) {
        const std::string bytes = readFile(f.meta.iconFile);
        char hash[16];
        std::snprintf(hash, sizeof hash, "%08x", fnv1a(bytes));
        std::string sub = "scalable";
        if (!f.meta.iconSvg) {
            unsigned char h[24] = {};
            if (bytes.size() >= 24) std::memcpy(h, bytes.data(), 24);
            const int w = int((h[16] << 24) | (h[17] << 16) | (h[18] << 8) | h[19]);
            sub = std::to_string(w > 0 && w <= 1024 ? w : 256) + "x" + std::to_string(w > 0 && w <= 1024 ? w : 256);
        }
        iconPath = iconsDir() + "/" + sub + "/apps/appimage-" + slug(f.identity) + "-" + hash + (f.meta.iconSvg ? ".svg" : ".png");
        if (!writeAtomic(iconPath, bytes, 0644)) iconPath.clear();
    }
    if (old && old->icon != iconPath) removeOurIcon(old->icon);

    // The entry: the app id's own name (the dock matches windows by it), unless something else
    // has that name
    std::string desktopPath;
    if (old) desktopPath = old->desktopPath;
    else {
        const std::string own = appsDir() + "/" + (f.meta.desktopFile.empty() ? "appimage-" + slug(f.identity) + ".desktop" : f.meta.desktopFile);
        const bool taken = fs::exists(own, ec) && readFile(own).find(kKeyPath) == std::string::npos;
        desktopPath = taken ? appsDir() + "/appimage-" + slug(f.identity) + ".desktop" : own;
    }
    const std::string text = rewriteDesktop(f.meta.desktop, f.name, target, iconPath, f.identity, f.version);
    if (!writeAtomic(desktopPath, text, 0644)) {
        r.message = "Installed “" + fs::path(target).filename().string() + "”, but couldn’t add it to your apps.";
        return r;
    }
    // An older entry under another name for the same file goes
    for (const auto &e : entries)
        if (e.desktopPath != desktopPath && (e.appImage == target || (!f.identity.empty() && e.identity == f.identity))) {
            ::unlink(e.desktopPath.c_str());
            if (e.icon != iconPath) removeOurIcon(e.icon);
        }
    refreshDatabase();
    r.desktopId = fs::path(desktopPath).filename().string();
    r.kind = old && old->appImage != src ? AppInstaller::Result::Updated : AppInstaller::Result::Installed;
    if (old) r.oldVersion = old->version;
    return r;
}

}  // namespace

bool AppInstaller::isAppImage(const std::string &path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return false;
    return ai::looksLike(path);
}

std::string AppInstaller::applicationsDir() { return home() + "/Applications"; }

bool AppInstaller::isInApplications(const std::string &path) {
    return fs::path(path).parent_path() == fs::path(applicationsDir());
}

AppInstaller::AppInstaller(std::function<void()> wake) : wake_(std::move(wake)) {
    worker_ = std::thread([this] { loop(); });
}

AppInstaller::~AppInstaller() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
        jobs_.clear();
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void AppInstaller::post(std::function<Result()> job) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        jobs_.push_back(std::move(job));
    }
    cv_.notify_one();
}

void AppInstaller::loop() {
    while (true) {
        std::function<Result()> job;
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        Result r = job();
        std::function<void()> wake;
        {
            std::lock_guard<std::mutex> lock(mu_);
            done_.push_back(std::move(r));
            wake = wake_;
        }
        if (wake) wake();
    }
}

std::vector<AppInstaller::Result> AppInstaller::poll() {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<Result> out;
    out.swap(done_);
    return out;
}

void AppInstaller::inspect(const std::string &path) {
    post([path] {
        Result r;
        r.kind = Result::Inspected;
        r.source = path;
        WorkDir work;
        const Facts f = factsOf(path, work.path.empty() ? "/nonexistent" : work.path);
        r.name = f.name;
        r.version = f.version;
        const auto entries = scanEntries();
        if (const Entry *e = findEntry(entries, f.identity, path); e && fs::exists(e->appImage)) {
            r.installed = true;
            r.oldVersion = e->version;
            r.appImage = e->appImage;
            r.desktopId = fs::path(e->desktopPath).filename().string();
        }
        return r;
    });
}

void AppInstaller::install(const std::string &path) {
    post([path] { return doInstall(path); });
}

void AppInstaller::sync() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (syncQueued_) return;  // one waiting is enough
        syncQueued_ = true;
    }
    post([this] {
        {
            std::lock_guard<std::mutex> lock(mu_);
            syncQueued_ = false;
        }
        Result r;
        r.kind = Result::Synced;
        std::error_code ec;
        // Entries whose AppImage is gone (uninstalled: trashed or deleted)
        auto entries = scanEntries();
        for (const auto &e : entries) {
            // (a file on a drive that isn't there now keeps its entry)
            if (fs::exists(e.appImage, ec) || !fs::is_directory(fs::path(e.appImage).parent_path(), ec)) continue;
            ::unlink(e.desktopPath.c_str());
            removeOurIcon(e.icon);
            ++r.changed;
        }
        // AppImages in Applications without one
        entries = scanEntries();
        for (const auto &d : fs::directory_iterator(applicationsDir(), ec)) {
            const std::string p = d.path().string();
            if (d.path().filename().string()[0] == '.' || !isAppImage(p)) continue;
            bool known = false;
            for (const auto &e : entries) known = known || e.appImage == p;
            if (known) continue;
            const Result one = doInstall(p, false);
            if (one.kind == Result::Installed || one.kind == Result::Updated) ++r.changed;
            entries = scanEntries();
        }
        if (r.changed) refreshDatabase();
        return r;
    });
}

}  // namespace files
