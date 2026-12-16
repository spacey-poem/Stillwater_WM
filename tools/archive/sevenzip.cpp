#include "sevenzip.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <pthread.h>
#include <unistd.h>

extern char **environ;

namespace sevenzip {

namespace {

std::vector<std::string> splitLines(const std::string &s) {
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= s.size()) {
        size_t nl = s.find('\n', at);
        if (nl == std::string::npos) nl = s.size();
        std::string line = s.substr(at, nl - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(std::move(line));
        at = nl + 1;
    }
    return out;
}

std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool startsWith(const std::string &s, const char *p) { return s.rfind(p, 0) == 0; }

int64_t toInt(const std::string &s, int64_t fallback) {
    if (s.empty()) return fallback;
    char *end = nullptr;
    errno = 0;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    return errno || end == s.c_str() ? fallback : int64_t(v);
}

// "2019-06-14 10:22:33" (7-Zip's local time) -> ms
int64_t parseTime(const std::string &v) {
    if (v.size() < 19) return 0;
    std::tm tm{};
    if (std::sscanf(v.c_str(), "%d-%d-%d %d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6)
        return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_isdst = -1;
    const time_t t = std::mktime(&tm);
    return t == time_t(-1) ? 0 : int64_t(t) * 1000;
}

}  // namespace

std::string find() {
    const char *path = std::getenv("PATH");
    const std::string dirs = path && *path ? path : "/usr/local/bin:/usr/bin:/bin";
    for (const char *name : {"7z", "7zz", "7za"}) {
        size_t at = 0;
        while (at <= dirs.size()) {
            size_t c = dirs.find(':', at);
            if (c == std::string::npos) c = dirs.size();
            const std::string dir = dirs.substr(at, c - at);
            at = c + 1;
            if (dir.empty()) continue;
            const std::string p = dir + "/" + name;
            struct stat st;
            if (::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(p.c_str(), X_OK) == 0) return p;
        }
    }
    return {};
}

int run(const std::string &sevenZip, const std::vector<std::string> &args, const std::string &password,
        int outFd, std::string *err, const std::string &cwd) {
    std::vector<std::string> a8{sevenZip};
    a8.insert(a8.end(), args.begin(), args.end());
    std::vector<char *> argv;
    for (auto &a : a8) argv.push_back(a.data());
    argv.push_back(nullptr);
    std::vector<std::string> env;
    for (char **e = environ; *e; ++e)
        if (std::strncmp(*e, "LC_ALL=", 7) != 0) env.emplace_back(*e);
    env.emplace_back("LC_ALL=C.UTF-8");
    std::vector<char *> envp;
    for (auto &e : env) envp.push_back(e.data());
    envp.push_back(nullptr);

    int in[2];
    if (::pipe2(in, O_CLOEXEC) != 0) return -1;
    const int errFd = ::memfd_create("7z-stderr", MFD_CLOEXEC);
    const int nullFd = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&fa, outFd >= 0 ? outFd : nullFd, STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, errFd >= 0 ? errFd : nullFd, STDERR_FILENO);
    if (!cwd.empty()) posix_spawn_file_actions_addchdir_np(&fa, cwd.c_str());
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, argv[0], &fa, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    ::close(in[0]);
    if (nullFd >= 0) ::close(nullFd);
    if (rc != 0) {
        ::close(in[1]);
        if (errFd >= 0) ::close(errFd);
        return -1;
    }
    // Once for each time it might ask: opening an encrypted archive, then a new password and
    // its confirmation when adding. A 7z that asks nothing quits with the pipe unread.
    std::string line = password + "\n";
    // SIGPIPE held back on this thread only (Files has other threads), then taken if it came
    sigset_t pipeSet, oldSet;
    sigemptyset(&pipeSet);
    sigaddset(&pipeSet, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipeSet, &oldSet);
    bool broke = false;
    for (int i = 0; i < 4; ++i)
        if (::write(in[1], line.data(), line.size()) < 0) { broke = errno == EPIPE; break; }
    if (broke) {
        const timespec zero{0, 0};
        while (sigtimedwait(&pipeSet, nullptr, &zero) < 0 && errno == EINTR) {}
    }
    pthread_sigmask(SIG_SETMASK, &oldSet, nullptr);
    std::fill(line.begin(), line.end(), '\0');
    ::close(in[1]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (errFd >= 0) {
        if (err) {
            err->clear();
            ::lseek(errFd, 0, SEEK_SET);
            char buf[4096];
            for (ssize_t n; (n = ::read(errFd, buf, sizeof buf)) > 0 && err->size() < 64 * 1024;) err->append(buf, size_t(n));
        }
        ::close(errFd);
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool isPasswordError(const std::string &err) {
    return err.find("Wrong password") != std::string::npos || err.find("Can not open encrypted archive") != std::string::npos
        || err.find("Data Error in encrypted file") != std::string::npos;
}

std::string reason(const std::string &err) {
    for (const auto &raw : splitLines(err)) {
        const std::string line = trim(raw);
        if (startsWith(line, "ERROR:") || startsWith(line, "E_")) return trim(line.substr(line.find(':') + 1));
    }
    const std::string t = trim(err);
    const size_t nl = t.rfind('\n');
    return nl == std::string::npos ? t : t.substr(nl + 1);
}

Listing parse(const std::string &text) {
    Listing out;
    bool inProps = false, inEntries = false, have = false;
    Entry cur;
    auto flush = [&] {
        if (have && !cur.path.empty()) out.entries.push_back(cur);
        cur = Entry();
        have = false;
    };
    for (const auto &line : splitLines(text)) {
        if (!inEntries) {
            if (line == "--") { inProps = true; continue; }
            if (line == "----------") { inEntries = true; inProps = false; continue; }
            if (inProps) {
                const size_t eq = line.find(" = ");
                if (eq != std::string::npos && eq > 0) out.props[line.substr(0, eq)] = line.substr(eq + 3);
            }
            continue;
        }
        if (line.empty()) { flush(); continue; }
        const size_t eq = line.find(" = ");
        std::string key, value;
        if (eq != std::string::npos) { key = line.substr(0, eq); value = line.substr(eq + 3); }
        else key = trim(line.substr(0, line.find('=')));
        if (key == "Path") { flush(); cur.path = value; have = true; }
        else if (key == "Folder") cur.isDir = cur.isDir || value == "+";
        else if (key == "Attributes") cur.isDir = cur.isDir || value.substr(0, value.find(' ')).find('D') != std::string::npos;
        else if (key == "Size") cur.size = toInt(value, -1);
        else if (key == "Packed Size") cur.packed = toInt(value, -1);
        else if (key == "Encrypted") cur.encrypted = value == "+";
        else if (key == "Block") cur.block = int(toInt(value, -1));
        else if (key == "Method") cur.method = value;
        else if (key == "Modified") cur.mtime = parseTime(value);
        else if (key == "CRC" && !value.empty()) {
            char *end = nullptr;
            const unsigned long v = std::strtoul(value.c_str(), &end, 16);
            if (end && *end == 0) { cur.crc = uint32_t(v); cur.hasCrc = true; }
        }
    }
    flush();
    return out;
}

Listing list(const std::string &sevenZip, const std::string &archive, const std::string &password) {
    Listing out;
    const int fd = ::memfd_create("7z-list", MFD_CLOEXEC);
    if (fd < 0) return out;
    std::string err;
    const int code = run(sevenZip, {"l", "-slt", "-spd", "-bsp0", "--", archive}, password, fd, &err);
    struct stat st;
    std::string text;
    if (::fstat(fd, &st) == 0 && st.st_size > 0) {
        text.resize(size_t(st.st_size));
        if (::pread(fd, text.data(), text.size(), 0) != st.st_size) text.clear();
    }
    ::close(fd);
    out = parse(text);
    out.code = code;
    out.err = std::move(err);
    return out;
}

std::string pathFor(const std::string &name) {
    std::string out;
    size_t at = 0;
    while (at <= name.size()) {
        size_t s = name.find('/', at);
        if (s == std::string::npos) s = name.size();
        const std::string part = name.substr(at, s - at);
        at = s + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..") return {};
        out += "/" + part;
    }
    return out;
}

bool unsafeName(const std::string &name) {
    int depth = 0;
    size_t at = 0;
    while (at <= name.size()) {
        size_t s = name.find_first_of("/\\", at);
        if (s == std::string::npos) s = name.size();
        const std::string part = name.substr(at, s - at);
        at = s + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..") { if (--depth < 0) return true; }
        else ++depth;
    }
    return false;
}

bool isCompressedTar(const Listing &l) {
    static const char *const streams[] = {"gzip", "bzip2", "xz", "zstd", "lzma", "lz4", "lzip", "Z", "brotli"};
    auto it = l.props.find("Type");
    if (it == l.props.end() || l.entries.size() != 1) return false;
    bool stream = false;
    for (const char *s : streams) stream = stream || it->second == s;
    const std::string &p = l.entries.front().path;
    if (!stream || p.size() < 4) return false;
    std::string ext = p.substr(p.size() - 4);
    for (auto &c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".tar";
}

}  // namespace sevenzip
