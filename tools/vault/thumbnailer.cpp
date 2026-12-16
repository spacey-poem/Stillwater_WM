#include "thumbnailer.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace vault {

namespace {

constexpr uint32_t kMaxFrame = 64u << 20;

bool writeAll(int fd, const char *data, size_t length) {
    while (length > 0) {
        const ssize_t n = ::write(fd, data, length);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        data += n;
        length -= size_t(n);
    }
    return true;
}

bool send(int fd, const cbor::Value &m) {
    const std::string body = cbor::encode(m);
    const uint32_t n = uint32_t(body.size());
    const char len[4] = {char(n >> 24), char(n >> 16), char(n >> 8), char(n)};
    return writeAll(fd, len, 4) && writeAll(fd, body.data(), body.size());
}

bool readAll(int fd, char *data, size_t length, int timeoutMs, bool *timedOut) {
    *timedOut = false;
    while (length > 0) {
        if (timeoutMs >= 0) {
            pollfd p{fd, POLLIN, 0};
            const int r = ::poll(&p, 1, timeoutMs);
            if (r < 0 && errno == EINTR) continue;
            if (r == 0) {
                *timedOut = true;
                return false;
            }
            if (r < 0) return false;
        }
        const ssize_t n = ::read(fd, data, length);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        data += n;
        length -= size_t(n);
    }
    return true;
}

bool receive(int fd, cbor::Value *m, int timeoutMs, bool *timedOut) {
    char len[4];
    if (!readAll(fd, len, 4, timeoutMs, timedOut)) return false;
    const uint32_t n = (uint32_t(uint8_t(len[0])) << 24) | (uint32_t(uint8_t(len[1])) << 16) |
                       (uint32_t(uint8_t(len[2])) << 8) | uint32_t(uint8_t(len[3]));
    if (n > kMaxFrame) return false;
    std::string body(n, '\0');
    if (!readAll(fd, body.data(), n, timeoutMs, timedOut)) return false;
    *m = cbor::decode(body);
    return m->isMap();
}

bool executable(const std::string &p) { return !p.empty() && ::access(p.c_str(), X_OK) == 0; }

}  // namespace

std::string ThumbnailerClient::helperPath() {
    char self[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        std::string dir(self, size_t(n));
        dir.resize(dir.rfind('/') + 1);
        if (executable(dir + "myshell-thumbnailer")) return dir + "myshell-thumbnailer";
    }
    if (const char *path = std::getenv("PATH")) {
        std::string all = path;
        for (size_t at = 0; at <= all.size();) {
            const size_t colon = std::min(all.find(':', at), all.size());
            const std::string d = all.substr(at, colon - at);
            if (!d.empty() && executable(d + "/myshell-thumbnailer")) return d + "/myshell-thumbnailer";
            at = colon + 1;
        }
    }
    return {};
}

bool ThumbnailerClient::start() {
    if (pid_ > 0) return true;
    const std::string path = helperPath();
    if (path.empty()) return false;
    int fds[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0) return false;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    // The child's end as fd 3 (dup2 drops close-on-exec), stdin from nowhere.
    posix_spawn_file_actions_adddup2(&actions, fds[1], 3);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    char arg0[] = "myshell-thumbnailer", arg1[] = "--fd", arg2[] = "3";
    char *argv[] = {arg0, arg1, arg2, nullptr};
    pid_t pid = -1;
    const int err = posix_spawn(&pid, path.c_str(), &actions, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(fds[1]);
    if (err != 0) {
        ::close(fds[0]);
        return false;
    }
    pid_ = pid;
    fd_ = fds[0];
    return true;
}

void ThumbnailerClient::stop() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    if (pid_ > 0) {
        ::kill(pid_, SIGKILL);
        ::waitpid(pid_, nullptr, 0);
    }
    pid_ = -1;
}

bool ThumbnailerClient::make(const std::string &name, int64_t size, const Reader &read, thumb::Record *out,
                             std::string *why, Failure *failure, int quietMs) {
    // Until the helper has asked for the file's bytes, a failure is its own, not the file's.
    bool looked = false;
    auto fail = [&](const std::string &reason, bool restart, bool fileFault) {
        if (why) *why = reason;
        if (failure) *failure = fileFault ? Failure::File : Failure::Helper;
        if (restart) stop();
        return false;
    };
    if (failure) *failure = Failure::None;
    if (!start()) return fail("myshell-thumbnailer isn't installed", false, false);
    if (!send(fd_, cbor::Value::map({{"op", "job"}, {"name", name}, {"size", size}})))
        return fail("the thumbnailer went away", true, false);
    std::string buf;
    for (;;) {
        cbor::Value m;
        bool timedOut = false;
        if (!receive(fd_, &m, quietMs, &timedOut))
            return fail(timedOut ? "the thumbnailer hung" : "the thumbnailer crashed", true, looked);
        const std::string op = m.value("op").toString();
        if (op == "read") {
            looked = true;
            const int64_t off = m.value("off").toInteger();
            const int64_t len = std::clamp<int64_t>(m.value("len").toInteger(), 0, 8 << 20);
            buf.resize(size_t(len));
            const int64_t n = off < 0 || off >= size ? 0 : read(off, buf.data(), std::min(len, size - off));
            cbor::Value reply = cbor::Value::map({{"op", "data"}});
            if (n < 0) reply.insert("err", 1);
            else reply.insert("b", cbor::Value::bytes(buf.substr(0, size_t(n))));
            if (!send(fd_, reply)) return fail("the thumbnailer went away", true, looked);
        } else if (op == "done") {
            *out = thumb::Record::fromCbor(m.value("rec"));
            return out->valid() || fail("an empty thumbnail", false, true);
        } else if (op == "fail") {
            return fail(m.value("why").toString(), false, true);
        } else {
            return fail("the thumbnailer said something odd", true, false);
        }
    }
}

}  // namespace vault
