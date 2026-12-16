#include "util.hpp"
#include "util/machine_config.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <unistd.h>

extern char **environ;

namespace settingsd {

std::string envOr(const char *name, std::string fallback) {
    const char *v = std::getenv(name);
    return v && *v ? std::string(v) : fallback;
}

std::string homeDir() { return envOr("HOME"); }

std::string configHome() {
    const std::string x = envOr("XDG_CONFIG_HOME");
    if (!x.empty()) return x;
    const std::string h = homeDir();
    return h.empty() ? std::string() : h + "/.config";
}

std::string dataHome() {
    const std::string x = envOr("XDG_DATA_HOME");
    if (!x.empty()) return x;
    const std::string h = homeDir();
    return h.empty() ? std::string() : h + "/.local/share";
}

std::string runtimeDir() { return envOr("XDG_RUNTIME_DIR", "/tmp"); }

std::string telemetryConfPath() {
    const std::string c = configHome();
    return c.empty() ? std::string() : c + "/MyShell/TelemetryService.conf";
}

std::string telemetryDataDir() {
    const std::string d = dataHome();
    return d.empty() ? std::string() : d + "/MyShell/TelemetryService";
}

std::string myshellRuntimeDir() {
    const std::string d = runtimeDir() + "/myshell";
    mkdirs(d);
    return d;
}

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::string lower(std::string_view s) {
    std::string o(s);
    for (char &c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool parseBool(std::string_view s, bool fallback) {
    const std::string v = lower(trim(s));
    if (v == "true" || v == "1" || v == "yes" || v == "on") return true;
    if (v == "false" || v == "0" || v == "no" || v == "off") return false;
    return fallback;
}

std::vector<std::string> splitOn(std::string_view s, char sep, bool skipEmpty) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(sep, i);
        if (j == std::string_view::npos) j = s.size();
        std::string part(s.substr(i, j - i));
        if (!skipEmpty || !part.empty()) out.push_back(std::move(part));
        i = j + 1;
    }
    return out;
}

bool readFile(const std::string &path, std::string &out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

std::string readLine(const std::string &path) {
    std::ifstream f(path);
    if (!f) return {};
    std::string line;
    std::getline(f, line);
    return trim(line);
}

bool mkdirs(const std::string &dir) {
    if (dir.empty()) return false;
    std::string cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur += dir[i];
        if ((dir[i] == '/' && i > 0) || i + 1 == dir.size()) {
            if (::mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) return false;
        }
    }
    return true;
}

bool exists(const std::string &path) {
    struct stat st{};
    return !path.empty() && ::stat(path.c_str(), &st) == 0;
}

int64_t mtimeNs(const std::string &path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return -1;
    return int64_t(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
}

std::string dirName(const std::string &path) {
    const size_t s = path.rfind('/');
    if (s == std::string::npos) return ".";
    return s == 0 ? "/" : path.substr(0, s);
}

std::string baseName(const std::string &path) {
    const size_t s = path.rfind('/');
    return s == std::string::npos ? path : path.substr(s + 1);
}

bool writeAtomic(const std::string &pathIn, const std::string &content) {
    if (pathIn.empty()) return false;
    const std::string path = stillwater::writeTarget(pathIn);  // through a machine setting's link (phase 6)
    mkdirs(dirName(path));
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < content.size()) {
        const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            ::unlink(tmp.c_str());
            return false;
        }
        off += size_t(n);
    }
    // Keep the old file's mode (QSettings writes 0644).
    struct stat st{};
    if (::stat(path.c_str(), &st) == 0) ::fchmod(fd, st.st_mode & 07777);
    ::close(fd);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

int64_t monoMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

int64_t wallMs() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return int64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

std::string dayKey(int deltaDays) {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    tm.tm_mday += deltaDays;
    tm.tm_hour = 12;  // DST-safe
    std::mktime(&tm);
    char buf[16];
    std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);
    return buf;
}

std::string isoNow() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &tm);
    return buf;
}

int64_t parseIsoLocal(const std::string &iso) {
    std::tm tm{};
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) < 5) return -1;
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = s;
    tm.tm_isdst = -1;
    const std::time_t t = std::mktime(&tm);
    return t == std::time_t(-1) ? -1 : int64_t(t) * 1000;
}

std::string findExecutable(const std::string &name) {
    if (name.empty()) return {};
    if (name.find('/') != std::string::npos) return ::access(name.c_str(), X_OK) == 0 ? name : std::string();
    for (const std::string &dir : splitOn(envOr("PATH", "/usr/local/bin:/usr/bin:/bin"), ':')) {
        const std::string p = dir + "/" + name;
        if (::access(p.c_str(), X_OK) == 0) return p;
    }
    return {};
}

pid_t spawn(const std::vector<std::string> &argv) {
    if (argv.empty()) return -1;
    std::vector<char *> args;
    for (const std::string &a : argv) args.push_back(const_cast<char *>(a.c_str()));
    args.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // The daemon blocks these for its signalfd; the child must not inherit that.
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attr, &none);
    sigset_t def;
    sigemptyset(&def);
    sigaddset(&def, SIGPIPE);
    sigaddset(&def, SIGCHLD);
    posix_spawnattr_setsigdefault(&attr, &def);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSID);
    pid_t pid = -1;
    const int r = posix_spawnp(&pid, args[0], &fa, &attr, args.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    return r == 0 ? pid : -1;
}

std::string procExe(int pid) {
    char buf[4096];
    const std::string link = "/proc/" + std::to_string(pid) + "/exe";
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
    if (n <= 0) return {};
    std::string path(buf, size_t(n));
    if (const size_t pos = path.rfind(" (deleted)"); pos != std::string::npos) path.resize(pos);
    return path;
}

int procPpid(int pid) {
    std::string stat;
    if (!readFile("/proc/" + std::to_string(pid) + "/stat", stat)) return 0;
    const size_t rp = stat.rfind(')');
    if (rp == std::string::npos || rp + 4 >= stat.size()) return 0;
    char state = 0;
    int ppid = 0;
    if (std::sscanf(stat.c_str() + rp + 2, "%c %d", &state, &ppid) == 2) return ppid;
    return 0;
}

std::string procScriptName(int pid) {
    std::string all;
    if (!readFile("/proc/" + std::to_string(pid) + "/cmdline", all)) return {};
    const std::vector<std::string> args = splitOn(all, '\0', false);
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i].empty() || args[i][0] == '-') continue;
        return baseName(args[i]);
    }
    return {};
}

bool pidAlive(int pid) { return pid > 0 && (::kill(pid, 0) == 0 || errno == EPERM); }

}  // namespace settingsd
