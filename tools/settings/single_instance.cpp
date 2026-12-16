#include "single_instance.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace settings::instance {
namespace {

std::string runtimePath(const char *name) {
    const char *dir = std::getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) return {};
    return std::string(dir) + "/" + name;
}

bool fillAddr(sockaddr_un &addr, const std::string &path) {
    if (path.empty() || path.size() >= sizeof(addr.sun_path)) return false;
    addr = {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    return true;
}

bool sendAll(int fd, const std::string &s) {
    size_t off = 0;
    while (off < s.size()) {
        const ssize_t n = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

// The running instance's socket: it may still be coming up (it holds the lock before it
// listens), so a few tries over ~2 s.
bool handOver(const std::string &sockPath, const Request &req) {
    sockaddr_un addr{};
    if (!fillAddr(addr, sockPath)) return false;
    std::string msg;
    if (!req.page.empty()) msg += "page " + req.page + "\n";
    if (!req.token.empty()) msg += "token " + req.token + "\n";
    if (msg.empty()) msg = "raise\n";
    for (int attempt = 0; attempt < 20; ++attempt) {
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) == 0) {
            const bool ok = sendAll(fd, msg);
            ::close(fd);
            return ok;
        }
        ::close(fd);
        const timespec ts{0, 100 * 1000 * 1000};
        nanosleep(&ts, nullptr);
    }
    return false;
}

}  // namespace

int claim(const Request &req) {
    const std::string lockPath = runtimePath("stillwater-settings.lock");
    const std::string sockPath = runtimePath("stillwater-settings.sock");
    sockaddr_un addr{};
    if (lockPath.empty() || !fillAddr(addr, sockPath)) return -2;
    // Held for the process's life (never closed): the kernel lets go when it exits, crash or not.
    const int lock = ::open(lockPath.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0) return -2;
    if (::flock(lock, LOCK_EX | LOCK_NB) != 0) {
        ::close(lock);
        // Another Settings runs: it gets the request. If it can't be reached it is
        // wedged; a second window would not help, so this one still stays out.
        handOver(sockPath, req);
        return -1;
    }
    ::unlink(sockPath.c_str());  // a crashed instance's
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -2;
    if (::bind(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) != 0 || ::listen(fd, 4) != 0) {
        ::close(fd);
        return -2;
    }
    return fd;
}

bool accept(int listenFd, Request &out) {
    const int c = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
    if (c < 0) return false;
    // The sender writes a few lines and closes: read to EOF, half a second at most.
    std::string buf;
    char chunk[512];
    for (int waited = 0; waited < 500 && buf.size() < 8192;) {
        pollfd p{c, POLLIN, 0};
        if (::poll(&p, 1, 50) == 0) { waited += 50; continue; }
        const ssize_t n = ::read(c, chunk, sizeof chunk);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        buf.append(chunk, size_t(n));
    }
    ::close(c);
    out = {};
    size_t start = 0;
    while (start < buf.size()) {
        size_t end = buf.find('\n', start);
        if (end == std::string::npos) end = buf.size();
        const std::string line = buf.substr(start, end - start);
        if (line.rfind("page ", 0) == 0) out.page = line.substr(5);
        else if (line.rfind("token ", 0) == 0) out.token = line.substr(6);
        start = end + 1;
    }
    return true;
}

}  // namespace settings::instance
