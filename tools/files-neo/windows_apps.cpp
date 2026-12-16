#include "windows_apps.hpp"

#include "spawn.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace fs = std::filesystem;

namespace files::winapps {
namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string extOf(const std::string &path) {
    return lower(fs::path(path).extension().string());
}

std::string home() {
    const char *h = std::getenv("HOME");
    return h ? h : "/tmp";
}

std::string xdg(const char *var, const char *fallback) {
    const char *x = std::getenv(var);
    return (x && *x == '/') ? std::string(x) : home() + fallback;
}

// The first bytes of a regular file (O_NONBLOCK: a FIFO never blocks)
std::string head(const std::string &path, size_t n) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return {};
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return {};
    std::string buf(n, '\0');
    const ssize_t got = ::read(fd, buf.data(), n);
    ::close(fd);
    buf.resize(got > 0 ? size_t(got) : 0);
    return buf;
}

bool exists(const std::string &p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

bool isExecFile(const std::string &p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(p.c_str(), X_OK) == 0;
}

// Version order for build names: "GE-Proton11-17" after "GE-Proton9-27"
bool newer(const std::string &a, const std::string &b) {
    return ::strverscmp(a.c_str(), b.c_str()) > 0;
}

std::string jsonString(const std::string &s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += char(c); }
        else if (c == '\n') o += "\\n";
        else if (c == '\t') o += "\\t";
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += char(c);
    }
    return o + "\"";
}

const char *kMarker = ".stillwater-runner";

}  // namespace

bool isMsi(const std::string &path) {
    if (extOf(path) != ".msi") return false;
    const std::string h = head(path, 8);
    return h.size() == 8 && std::memcmp(h.data(), "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0;
}

bool isWindowsProgram(const std::string &path) {
    const std::string ext = extOf(path);
    if (ext == ".msi") return isMsi(path);
    if (ext != ".exe") return false;
    const std::string h = head(path, 2);
    return h.size() == 2 && h[0] == 'M' && h[1] == 'Z';
}

bool isInstaller(const std::string &path) {
    if (extOf(path) == ".msi") return true;
    const std::string stem = lower(fs::path(path).stem().string());
    return stem.find("setup") != std::string::npos || stem.find("install") != std::string::npos;
}

std::string umuRun() {
    if (std::string p = findExecutable("umu-run"); !p.empty()) return p;
    const std::string lutris = xdg("XDG_DATA_HOME", "/.local/share") + "/lutris/runtime/umu/umu-run";
    return isExecFile(lutris) ? lutris : std::string();
}

std::vector<Runner> protonBuilds() {
    // Read again at most every few seconds: the details page asks every frame
    static std::vector<Runner> cached;
    static std::chrono::steady_clock::time_point at{};
    const auto now = std::chrono::steady_clock::now();
    if (at != std::chrono::steady_clock::time_point{} && now - at < std::chrono::seconds(5)) return cached;
    at = now;
    cached.clear();
    const std::string data = xdg("XDG_DATA_HOME", "/.local/share");
    const std::string dirs[] = {data + "/Steam/compatibilitytools.d", home() + "/.steam/root/compatibilitytools.d",
                                home() + "/.steam/steam/compatibilitytools.d", data + "/lutris/runners/proton",
                                data + "/Steam/steamapps/common"};
    std::vector<std::string> seen;
    for (const auto &d : dirs) {
        std::error_code ec;
        for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (name.find("roton") == std::string::npos) continue;  // Proton, GE-Proton, proton-…
            const std::string dir = it->path().string();
            if (!isExecFile(dir + "/proton")) continue;
            std::error_code ec2;
            const std::string real = fs::canonical(dir, ec2).string();
            if (std::find(seen.begin(), seen.end(), real) != seen.end()) continue;
            seen.push_back(real);
            cached.push_back({RunnerKind::Proton, dir, name});
        }
    }
    std::sort(cached.begin(), cached.end(), [](const Runner &a, const Runner &b) { return newer(a.label, b.label); });
    return cached;
}

Runner wine() {
    // Found: kept. Not found: looked for again after 5 s (Install Wine on a program's page)
    static Runner w;
    static std::chrono::steady_clock::time_point at{};
    const auto now = std::chrono::steady_clock::now();
    if (at != std::chrono::steady_clock::time_point{} && (!w.path.empty() || now - at < std::chrono::seconds(5))) return w;
    at = now;
    w = {};
    w.kind = RunnerKind::Wine;
    w.path = findExecutable("wine");
    if (w.path.empty()) return w;
    std::string out;
    if (runWait({w.path, "--version"}, &out) == 0) {
        out = out.substr(0, out.find_first_of(" \n"));  // "wine-10.0 (Ubuntu …)" → "wine-10.0"
        if (out.rfind("wine-", 0) == 0) out = "Wine " + out.substr(5);
        w.label = out;
    }
    if (w.label.empty()) w.label = "Wine";
    return w;
}

bool wineAvailable() { return !wine().path.empty(); }
bool protonAvailable() { return !umuRun().empty() && !protonBuilds().empty(); }

std::string enclosingPrefix(const std::string &path) {
    for (fs::path p = fs::path(path).parent_path(); !p.empty() && p != p.root_path(); p = p.parent_path()) {
        if (p.filename() == "drive_c") {
            const std::string pre = p.parent_path().string();
            return exists(pre + "/system.reg") ? pre : std::string();
        }
    }
    return {};
}

RunnerKind prefixKind(const std::string &prefix) {
    std::ifstream m(prefix + "/" + kMarker);
    std::string word;
    if (m >> word) return word == "proton" ? RunnerKind::Proton : RunnerKind::Wine;
    // Proton (through umu or Steam) leaves these beside drive_c
    if (exists(prefix + "/tracked_files") || exists(prefix + "/version") || exists(prefix + "/pfx"))
        return RunnerKind::Proton;
    return RunnerKind::Wine;
}

std::string prefixRoot() {
    return xdg("XDG_DATA_HOME", "/.local/share") + "/stillwater/windows";
}

std::string sharedPrefix(RunnerKind kind) {
    return prefixRoot() + (kind == RunnerKind::Proton ? "/shared-proton" : "/shared-wine");
}

std::string slug(const std::string &name) {
    std::string s;
    for (unsigned char c : name) {
        if (std::isalnum(c)) s += char(std::tolower(c));
        else if (!s.empty() && s.back() != '-') s += '-';
    }
    while (!s.empty() && s.back() == '-') s.pop_back();
    return s.empty() ? "program" : s;
}

std::string installerPrefix(const std::string &path) {
    std::string s = slug(fs::path(path).stem().string());
    if (s == "shared-wine" || s == "shared-proton" || s == "lutris") s += "-app";
    return prefixRoot() + "/" + s;
}

bool plan(const std::string &path, const std::string &preferred, bool forced, bool shared, Plan *out) {
    Plan p;
    p.prefix = enclosingPrefix(path);
    p.insidePrefix = !p.prefix.empty();

    RunnerKind want;
    if (p.insidePrefix && !forced) want = prefixKind(p.prefix);
    else if (preferred == "wine") want = RunnerKind::Wine;
    else if (preferred == "proton") want = RunnerKind::Proton;
    else want = protonAvailable() ? RunnerKind::Proton : RunnerKind::Wine;

    // The one asked for, else whichever is there
    const bool haveWine = wineAvailable(), haveProton = protonAvailable();
    if (want == RunnerKind::Proton && !haveProton) {
        if (forced || !haveWine) return false;
        want = RunnerKind::Wine;
    } else if (want == RunnerKind::Wine && !haveWine) {
        if (forced || !haveProton) return false;
        want = RunnerKind::Proton;
    }
    p.runner = want == RunnerKind::Proton ? protonBuilds().front() : wine();

    if (!p.insidePrefix) {
        p.ownPrefix = !shared && isInstaller(path);
        p.prefix = p.ownPrefix ? installerPrefix(path) : sharedPrefix(want);
        p.newPrefix = !exists(p.prefix + "/drive_c");
    }
    *out = p;
    return true;
}

std::string logPath(const std::string &path) {
    return xdg("XDG_STATE_HOME", "/.local/state") + "/stillwater/windows/" + slug(fs::path(path).stem().string()) + ".log";
}

bool isolationAvailable() { return !findExecutable("bwrap").empty() && wineAvailable(); }

namespace {
bool under(const std::string &path, const std::string &dir) {
    return !dir.empty() && path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 && path[dir.size()] == '/';
}
}  // namespace

std::vector<std::string> isolatedCommand(const Isolation &iso, const std::string &program, const Plan &p,
                                         const std::vector<std::string> &inner) {
    std::vector<std::string> a{iso.bwrap, "--new-session", "--unshare-pid", "--unshare-ipc", "--unshare-uts", "--unshare-cgroup-try"};
    auto add = [&](std::initializer_list<std::string> xs) { a.insert(a.end(), xs); };
    // The system, read-only (merged /usr: the top-level links stay links)
    add({"--ro-bind", "/usr", "/usr", "--ro-bind-try", "/etc", "/etc", "--ro-bind-try", "/opt", "/opt"});
    for (const char *d : {"/bin", "/sbin", "/lib", "/lib64", "/lib32"}) {
        std::error_code ec;
        if (fs::is_symlink(d, ec)) add({"--symlink", fs::read_symlink(d, ec).string(), d});
        else if (fs::is_directory(d, ec)) add({"--ro-bind", d, d});
    }
    add({"--proc", "/proc", "--dev", "/dev", "--dev-bind-try", "/dev/dri", "/dev/dri", "--ro-bind-try", "/sys", "/sys"});
    // DNS (resolv.conf often points into /run) and the fonts' cache
    add({"--ro-bind-try", "/run/systemd/resolve", "/run/systemd/resolve", "--ro-bind-try", "/var/cache/fontconfig", "/var/cache/fontconfig"});
    add({"--tmpfs", "/tmp", "--tmpfs", "/var/tmp"});
    // Home: empty (a scratch tmpfs: Wine's own caches land there and go)
    if (!iso.home.empty()) add({"--tmpfs", iso.home});
    // The runtime dir: only the display's and the sound server's sockets
    if (!iso.runtime.empty()) {
        add({"--perms", "0700", "--dir", iso.runtime});
        if (!iso.wayland.empty()) {
            const std::string w = iso.wayland[0] == '/' ? iso.wayland : iso.runtime + "/" + iso.wayland;
            add({"--ro-bind-try", w, w});
        }
        for (const char *s : {"/pulse/native", "/pipewire-0"}) add({"--ro-bind-try", iso.runtime + s, iso.runtime + s});
    }
    if (!iso.x11Dir.empty()) add({"--ro-bind-try", iso.x11Dir, iso.x11Dir});
    if (!iso.xauthority.empty()) add({"--ro-bind-try", iso.xauthority, iso.xauthority});
    // A Wine build kept in the home folder (Lutris's runners): its whole build, read-only
    if (under(p.runner.path, iso.home)) {
        const std::string root = fs::path(p.runner.path).parent_path().parent_path().string();
        add({"--ro-bind", root, root});
    }
    // The prefix, writable; the program's folder, read-only (unless it is in the prefix)
    add({"--bind", p.prefix, p.prefix});
    std::string dir = fs::path(program).parent_path().string();
    if (!dir.empty() && dir != "/" && !under(dir, p.prefix) && dir != p.prefix) add({"--ro-bind", dir, dir});
    if (dir.empty()) dir = "/";
    add({"--chdir", dir, "--"});
    a.insert(a.end(), inner.begin(), inner.end());
    return a;
}

bool run(const std::string &path, const Plan &p) {
    std::error_code ec;
    fs::create_directories(p.prefix, ec);
    fs::create_directories(fs::path(logPath(path)).parent_path(), ec);
    if (!p.insidePrefix || !exists(p.prefix + "/" + kMarker)) {
        std::ofstream m(p.prefix + "/" + kMarker);
        m << (p.runner.kind == RunnerKind::Proton ? "proton " : "wine ") << p.runner.path << "\n";
    }
    std::vector<std::string> env{"WINEPREFIX=" + p.prefix};
    std::vector<std::string> argv;
    if (p.runner.kind == RunnerKind::Proton) {
        env.push_back("PROTONPATH=" + p.runner.path);
        env.push_back("GAMEID=umu-default");
        env.push_back("STORE=none");
        argv.push_back(umuRun());
    } else {
        argv.push_back(p.runner.path);
    }
    if (isMsi(path)) { argv.push_back("msiexec"); argv.push_back("/i"); }
    argv.push_back(path);
    std::string dir = fs::path(path).parent_path().string();
    if (dir.empty()) dir = "/";
    if (p.isolated && p.runner.kind == RunnerKind::Wine) {
        Isolation iso;
        iso.bwrap = findExecutable("bwrap");
        if (iso.bwrap.empty()) return false;
        auto envOf = [](const char *k) { const char *v = std::getenv(k); return std::string(v ? v : ""); };
        iso.home = envOf("HOME");
        iso.runtime = envOf("XDG_RUNTIME_DIR");
        iso.wayland = envOf("WAYLAND_DISPLAY");
        iso.xauthority = envOf("XAUTHORITY");  // bound by its own path, under the hidden home too
        argv = isolatedCommand(iso, path, p, argv);
        // Nothing to reach the session's bus with in there
        env.push_back("DBUS_SESSION_BUS_ADDRESS=disabled:");
    }
    return spawnDetached(argv, dir, env, logPath(path));
}

bool lutrisAvailable() { return !findExecutable("lutris").empty(); }

bool addToLutris(const std::string &path, std::string *error) {
    const std::string lutris = findExecutable("lutris");
    if (lutris.empty()) { if (error) *error = "Lutris isn’t installed"; return false; }
    const std::string name = fs::path(path).stem().string();
    const std::string s = slug(name);
    std::string prefix = enclosingPrefix(path);
    if (prefix.empty()) prefix = isInstaller(path) ? installerPrefix(path) : sharedPrefix(RunnerKind::Wine);

    // JSON is YAML too: Lutris reads it with yaml.safe_load. With no installer steps Lutris adds the
    // program as it is: the exe where it lies, run in the prefix named here.
    std::string j = "{\n";
    j += "  \"name\": " + jsonString(name) + ",\n";
    j += "  \"game_slug\": " + jsonString(s) + ",\n";
    j += "  \"slug\": " + jsonString(s + "-stillwater") + ",\n";
    j += "  \"version\": \"Added from Files\",\n";
    j += "  \"runner\": \"wine\",\n";
    j += "  \"script\": {\n";
    j += "    \"game\": {\"exe\": " + jsonString(path) + ", \"prefix\": " + jsonString(prefix) + "}";
    if (wineAvailable()) j += ",\n    \"wine\": {\"version\": \"system\"}";
    j += "\n  }\n}\n";

    std::error_code ec;
    const std::string dir = prefixRoot() + "/lutris";
    fs::create_directories(dir, ec);
    const std::string file = dir + "/" + s + ".yml";
    {
        std::ofstream f(file, std::ios::trunc);
        f << j;
        if (!f) { if (error) *error = "Couldn’t write " + file; return false; }
    }
    if (!spawnDetached({lutris, "-i", file})) { if (error) *error = "Couldn’t start Lutris"; return false; }
    return true;
}

}  // namespace files::winapps
