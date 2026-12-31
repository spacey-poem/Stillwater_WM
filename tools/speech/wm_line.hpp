// A line at a time to and from the interface (myshell-wm.sock), for stillwater-reader and stillwater-dictate. It takes them for what they
// are by the file they run from, never by what they say.
#pragma once

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace stillwater::speech {

class WmLine {
public:
    explicit WmLine(const std::string &role) {
        const char *dir = std::getenv("XDG_RUNTIME_DIR");
        const std::string path = std::string(dir ? dir : "") + "/myshell-wm.sock";
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        if (!dir || path.size() >= sizeof a.sun_path) return;
        std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd_ < 0 || ::connect(fd_, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || !say("HELLO " + role + " " + std::to_string(::getpid()))) shut();
    }
    ~WmLine() { shut(); }
    WmLine(const WmLine &) = delete;
    WmLine &operator=(const WmLine &) = delete;

    int fd() const { return fd_; }
    bool say(const std::string &line) {
        const std::string l = line + "\n";
        for (size_t at = 0; at < l.size();) {
            const ssize_t n = ::send(fd_, l.data() + at, l.size() - at, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            at += size_t(n);
        }
        return true;
    }
    // When there is something to read. False: it is gone.
    bool more() {
        char buf[8192];
        const ssize_t n = ::recv(fd_, buf, sizeof buf, MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return true;
        if (n <= 0 || in_.size() > (1u << 20)) return false;
        in_.append(buf, size_t(n));
        return true;
    }
    bool next(std::string &line) {
        const size_t e = in_.find('\n');
        if (e == std::string::npos) return false;
        line = in_.substr(0, e);
        in_.erase(0, e + 1);
        return true;
    }

private:
    void shut() {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }
    int fd_ = -1;
    std::string in_;
};

}  // namespace stillwater::speech
