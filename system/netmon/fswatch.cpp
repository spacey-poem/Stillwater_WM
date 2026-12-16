#include "fswatch.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sys/fanotify.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

// Kernel 5.15's pidfd reporting, for headers older than that (the release builds on EL9's 5.14).
// The values are the kernel's ABI (include/uapi/linux/fanotify.h).
#ifndef FAN_REPORT_PIDFD
#define FAN_REPORT_PIDFD 0x00000080
#define FAN_EVENT_INFO_TYPE_PIDFD 4
#define FAN_NOPIDFD FAN_NOFD
#define FAN_EPIDFD -2
struct fanotify_event_info_pidfd {
    struct fanotify_event_info_header hdr;
    __s32 pidfd;
};
#endif

namespace {

constexpr size_t kMaxClients = 8;
constexpr size_t kMaxMarksPerClient = 1024;
constexpr size_t kMaxCommandLine = 8192;
// A client that stops reading is dropped rather than buffered for forever.
constexpr size_t kMaxOutBuffer = 1 << 20;
constexpr int64_t kRepeatQuietMs = 5000;
constexpr size_t kMaxRecent = 512;

constexpr uint64_t kMask = FAN_CREATE | FAN_CLOSE_WRITE | FAN_MOVED_TO | FAN_EVENT_ON_CHILD;

int64_t nowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string hex(const unsigned char *bytes, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s += digits[bytes[i] >> 4];
        s += digits[bytes[i] & 0xf];
    }
    return s;
}

// JSON string literal; bytes that aren't valid UTF-8 become U+FFFD, since a
// client's JSON parser would reject the whole line over them.
std::string json(const std::string &s)
{
    std::string out = "\"";
    const auto *b = reinterpret_cast<const unsigned char *>(s.data());
    const size_t n = s.size();
    for (size_t i = 0; i < n;) {
        const unsigned char c = b[i];
        if (c < 0x80) {
            switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char esc[8];
                    snprintf(esc, sizeof(esc), "\\u%04x", c);
                    out += esc;
                } else {
                    out += char(c);
                }
            }
            ++i;
            continue;
        }
        size_t len = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        bool ok = len > 0 && i + len <= n;
        for (size_t k = 1; ok && k < len; ++k) ok = (b[i + k] & 0xc0) == 0x80;
        if (ok) {
            out.append(s, i, len);
            i += len;
        } else {
            out += "\\ufffd";
            ++i;
        }
    }
    return out + "\"";
}

std::string readSmall(const std::string &path, size_t max = 65536)
{
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    std::string s;
    char buf[4096];
    ssize_t n;
    while (s.size() < max && (n = read(fd, buf, sizeof(buf))) > 0) s.append(buf, n);
    close(fd);
    return s;
}

std::string trimmed(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

struct Proc {
    long ppid = 0;
    long uid = -1;
    std::string comm, exe, flatpakId;
    std::vector<std::string> args;
};

bool readProc(int pid, uid_t clientUid, Proc &p)
{
    const std::string dir = "/proc/" + std::to_string(pid);
    const std::string status = readSmall(dir + "/status");
    if (status.empty()) return false;
    for (size_t pos = 0; pos < status.size();) {
        const size_t eol = status.find('\n', pos);
        const std::string line = status.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        if (line.rfind("PPid:", 0) == 0) p.ppid = strtol(line.c_str() + 5, nullptr, 10);
        else if (line.rfind("Uid:", 0) == 0) p.uid = strtol(line.c_str() + 4, nullptr, 10);  // real uid
        if (eol == std::string::npos) break;
        pos = eol + 1;
    }
    p.comm = trimmed(readSmall(dir + "/comm"));

    // Where it's installed and how it was launched are the client's to know
    // about its own processes only.
    if (clientUid != 0 && p.uid != long(clientUid)) return true;

    char exe[4096];
    const ssize_t n = readlink((dir + "/exe").c_str(), exe, sizeof(exe));
    if (n > 0) p.exe.assign(exe, n);

    const std::string cmdline = readSmall(dir + "/cmdline");
    for (size_t pos = 0; pos < cmdline.size();) {
        const size_t end = cmdline.find('\0', pos);
        p.args.push_back(cmdline.substr(pos, end == std::string::npos ? std::string::npos : end - pos));
        if (end == std::string::npos) break;
        pos = end + 1;
    }

    const std::string info = readSmall(dir + "/root/.flatpak-info");
    bool inApplication = false;
    for (size_t pos = 0; pos < info.size();) {
        const size_t eol = info.find('\n', pos);
        const std::string line = info.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        if (!line.empty() && line[0] == '[') inApplication = trimmed(line) == "[Application]";
        else if (inApplication && line.rfind("name=", 0) == 0) p.flatpakId = trimmed(line.substr(5));
        if (eol == std::string::npos) break;
        pos = eol + 1;
    }
    return true;
}

} // namespace

FsWatch::~FsWatch()
{
    for (Client &c : m_clients) {
        close(c.sock);
        close(c.fan);
    }
    if (m_listen >= 0) {
        close(m_listen);
        unlink(m_path.c_str());
    }
}

bool FsWatch::listen(const char *socketPath)
{
    m_path = socketPath;
    unlink(socketPath);
    m_listen = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (m_listen < 0) return false;

    sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, socketPath, sizeof(addr.sun_path) - 1);
    if (bind(m_listen, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 || ::listen(m_listen, 5) < 0) {
        std::cerr << "fswatch: can't listen on " << socketPath << ": " << strerror(errno) << "\n";
        close(m_listen);
        m_listen = -1;
        return false;
    }
    // Anyone may connect; what they can watch is limited to their own folders.
    chmod(socketPath, 0666);
    std::cout << "fswatch: listening on " << socketPath << "\n";
    return true;
}

void FsWatch::appendPollFds(std::vector<pollfd> &fds)
{
    m_pollBase = fds.size();
    fds.push_back({ m_listen, POLLIN, 0 });
    for (const Client &c : m_clients) {
        fds.push_back({ c.sock, short(POLLIN | (c.out.empty() ? 0 : POLLOUT)), 0 });
        fds.push_back({ c.fan, POLLIN, 0 });
    }
}

void FsWatch::handlePollFds(const std::vector<pollfd> &fds)
{
    if (m_listen < 0) return;
    for (size_t i = 0; i < m_clients.size(); ++i) {
        Client &c = m_clients[i];
        const short sockEvents = fds[m_pollBase + 1 + i * 2].revents;
        const short fanEvents = fds[m_pollBase + 2 + i * 2].revents;
        if (sockEvents & (POLLHUP | POLLERR)) c.dead = true;
        if (!c.dead && (sockEvents & POLLIN)) readCommands(c);
        if (!c.dead && (fanEvents & POLLIN)) drainEvents(c);
        if (!c.dead && (sockEvents & POLLOUT)) flush(c);
    }
    for (auto it = m_clients.begin(); it != m_clients.end();) {
        if (!it->dead) {
            ++it;
            continue;
        }
        close(it->sock);
        close(it->fan);  // takes all of its marks with it
        it = m_clients.erase(it);
    }
    // Last, so the indices above still matched what appendPollFds() added.
    if (fds[m_pollBase].revents & POLLIN) acceptClients();
}

void FsWatch::acceptClients()
{
    int fd;
    while ((fd = accept4(m_listen, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0) {
        ucred cred {};
        socklen_t len = sizeof(cred);
        if (m_clients.size() >= kMaxClients || getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0) {
            close(fd);
            continue;
        }
        // FAN_REPORT_PIDFD: the pid can't have been reused by the time /proc is read.
        // Before 5.15 there is no pidfd: then every event goes to FileTracker's own fallback.
        int fan = fanotify_init(FAN_CLASS_NOTIF | FAN_REPORT_DFID_NAME | FAN_REPORT_PIDFD
                                    | FAN_NONBLOCK | FAN_CLOEXEC,
                                O_RDONLY | O_LARGEFILE);
        if (fan < 0 && errno == EINVAL)
            fan = fanotify_init(FAN_CLASS_NOTIF | FAN_REPORT_DFID_NAME | FAN_NONBLOCK | FAN_CLOEXEC,
                                O_RDONLY | O_LARGEFILE);
        if (fan < 0) {
            std::cerr << "fswatch: fanotify_init: " << strerror(errno) << "\n";
            close(fd);
            continue;
        }
        Client c;
        c.sock = fd;
        c.fan = fan;
        c.uid = cred.uid;
        m_clients.push_back(std::move(c));
    }
}

void FsWatch::readCommands(Client &c)
{
    char buf[4096];
    ssize_t n;
    while ((n = recv(c.sock, buf, sizeof(buf), 0)) > 0) c.in.append(buf, n);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
        c.dead = true;
        return;
    }
    size_t eol;
    while ((eol = c.in.find('\n')) != std::string::npos) {
        const std::string line = c.in.substr(0, eol);
        c.in.erase(0, eol + 1);
        if (line.rfind("WATCH ", 0) == 0) watch(c, line.substr(6));
    }
    if (c.in.size() > kMaxCommandLine) c.dead = true;
}

void FsWatch::watch(Client &c, const std::string &path)
{
    std::string error;
    // Opened once and checked through the fd, so the folder that's marked is
    // the one whose owner was checked (no swapping in a symlink between).
    const int dir = path.empty() || path[0] != '/' ? -1
                  : open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st {};
    if (dir < 0) error = path.empty() || path[0] != '/' ? "not an absolute path" : strerror(errno);
    else if (fstat(dir, &st) < 0) error = strerror(errno);
    else if (c.uid != 0 && st.st_uid != c.uid) error = "not owned by the caller";
    else if (c.marks >= kMaxMarksPerClient) error = "too many folders";
    else if (fanotify_mark(c.fan, FAN_MARK_ADD, kMask, dir, nullptr) < 0) error = strerror(errno);
    else ++c.marks;
    if (dir >= 0) close(dir);

    send(c, "{\"event\":\"watch\",\"path\":" + json(path)
                + (error.empty() ? ",\"ok\":true}" : ",\"ok\":false,\"error\":" + json(error) + "}"));
}

void FsWatch::drainEvents(Client &c)
{
    alignas(fanotify_event_metadata) char buf[8192];
    ssize_t len;
    const pid_t self = getpid();

    while ((len = read(c.fan, buf, sizeof(buf))) > 0) {
        const auto *meta = reinterpret_cast<const fanotify_event_metadata *>(buf);
        for (; FAN_EVENT_OK(meta, len); meta = FAN_EVENT_NEXT(meta, len)) {
            if (meta->vers != FANOTIFY_METADATA_VERSION) continue;

            int pidfd = FAN_NOPIDFD;
            const file_handle *handle = nullptr;
            const char *name = nullptr;
            const char *p = reinterpret_cast<const char *>(meta) + meta->metadata_len;
            const char *end = reinterpret_cast<const char *>(meta) + meta->event_len;
            while (p + sizeof(fanotify_event_info_header) <= end) {
                const auto *hdr = reinterpret_cast<const fanotify_event_info_header *>(p);
                if (hdr->len == 0 || p + hdr->len > end) break;
                if (hdr->info_type == FAN_EVENT_INFO_TYPE_PIDFD) {
                    pidfd = reinterpret_cast<const fanotify_event_info_pidfd *>(hdr)->pidfd;
                } else if (hdr->info_type == FAN_EVENT_INFO_TYPE_DFID_NAME) {
                    const auto *fid = reinterpret_cast<const fanotify_event_info_fid *>(hdr);
                    const auto *h = reinterpret_cast<const file_handle *>(fid->handle);
                    const char *n = reinterpret_cast<const char *>(h->f_handle) + h->handle_bytes;
                    if (n < p + hdr->len) {
                        handle = h;
                        name = n;
                    }
                }
                p += hdr->len;
            }

            // The writer already gone (FAN_EPIDFD) has nothing left to read;
            // FileTracker's own fallback deals with those. Every pidfd gets
            // closed, even for a client dropped partway through the batch.
            const bool alive = pidfd >= 0;
            if (pidfd >= 0) close(pidfd);
            if (c.dead || !alive || !handle || (meta->mask & FAN_Q_OVERFLOW) || meta->pid == self) continue;

            const char *kind = (meta->mask & FAN_MOVED_TO) ? "moved_to"
                             : (meta->mask & FAN_CREATE)   ? "create"
                                                           : "close_write";
            const std::string dirHex = hex(handle->f_handle, handle->handle_bytes);
            const std::string nameHex = hex(reinterpret_cast<const unsigned char *>(name),
                                            strnlen(name, end - name));

            const int64_t now = nowMs();
            const std::string key = dirHex + "/" + nameHex + ":" + std::to_string(meta->pid) + ":" + kind;
            auto seen = c.recent.find(key);
            if (seen != c.recent.end() && now - seen->second < kRepeatQuietMs) continue;
            if (c.recent.size() >= kMaxRecent) {
                for (auto it = c.recent.begin(); it != c.recent.end();)
                    it = now - it->second >= kRepeatQuietMs ? c.recent.erase(it) : std::next(it);
                if (c.recent.size() >= kMaxRecent) c.recent.clear();
            }
            c.recent[key] = now;

            Proc proc;
            if (!readProc(meta->pid, c.uid, proc)) continue;

            std::string line = std::string("{\"event\":\"write\",\"kind\":\"") + kind
                + "\",\"dir\":\"" + dirHex + "\",\"name\":\"" + nameHex
                + "\",\"pid\":" + std::to_string(meta->pid) + ",\"ppid\":" + std::to_string(proc.ppid)
                + ",\"uid\":" + std::to_string(proc.uid) + ",\"comm\":" + json(proc.comm);
            if (!proc.exe.empty()) line += ",\"exe\":" + json(proc.exe);
            if (!proc.flatpakId.empty()) line += ",\"flatpak_id\":" + json(proc.flatpakId);
            if (!proc.args.empty()) {
                line += ",\"args\":[";
                for (size_t i = 0; i < proc.args.size(); ++i) line += (i ? "," : "") + json(proc.args[i]);
                line += "]";
            }
            send(c, line + "}");
        }
    }
}

void FsWatch::send(Client &c, const std::string &line)
{
    c.out += line;
    c.out += '\n';
    flush(c);
}

void FsWatch::flush(Client &c)
{
    while (!c.out.empty()) {
        const ssize_t n = ::send(c.sock, c.out.data(), c.out.size(), MSG_NOSIGNAL);
        if (n > 0) {
            c.out.erase(0, n);
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;  // POLLOUT picks it up
        } else {
            c.dead = true;
            return;
        }
    }
    if (c.out.size() > kMaxOutBuffer) c.dead = true;
}
