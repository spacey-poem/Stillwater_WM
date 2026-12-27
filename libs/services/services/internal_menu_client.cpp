#include "services/internal_menu_client.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

std::string socketPath() {
    const char *env = std::getenv("MYSHELL_WM_SOCKET");
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    if (env && *env) return env[0] == '/' ? std::string(env) : (runtime && *runtime ? std::string(runtime) + "/" + env : std::string());
    if (runtime && *runtime) return std::string(runtime) + "/myshell-wm.sock";
    return {};
}

}  // namespace

void InternalMenuClient::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    rx_.clear();
    lastPayload_.clear();
}

void InternalMenuClient::ensureConnected(uint64_t nowMs) {
    if (fd_ >= 0 || nowMs < nextRetryMs_) return;
    nextRetryMs_ = nowMs + 2000;
    const std::string path = socketPath();
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path)) return;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) != 0 && errno != EINPROGRESS) {
        ::close(fd);
        return;
    }
    fd_ = fd;
    rx_.clear();
    lastPayload_.clear();
    sendLine("HELLO internal_menu " + std::to_string(::getpid()) + "\n");
}

bool InternalMenuClient::sendLine(const std::string &line) {
    if (fd_ < 0) return false;
    size_t off = 0;
    while (off < line.size()) {
        const ssize_t n = ::send(fd_, line.data() + off, line.size() - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += size_t(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return false;
        close();
        return false;
    }
    return true;
}

void InternalMenuClient::publish(const InternalMenuState &st) {
    if (fd_ < 0) return;
    const std::string payload = dumpInternalMenuState(st);
    if (payload == lastPayload_) return;
    if (sendLine("APP_MENU_STATE " + payload + "\n")) {
        lastPayload_ = payload;
    }
}

void InternalMenuClient::pump() {
    if (fd_ < 0) return;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::recv(fd_, buf, sizeof buf, 0);
        if (n > 0) {
            rx_.append(buf, size_t(n));
            if (rx_.size() > 64 * 1024) rx_.clear();
            continue;
        }
        if (n == 0) {
            close();
            return;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        close();
        return;
    }
    size_t nl = 0;
    while ((nl = rx_.find('\n')) != std::string::npos) {
        std::string line = rx_.substr(0, nl);
        rx_.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        constexpr std::string_view kAct = "EVENT:APP_MENU_ACTION ";
        constexpr std::string_view kFlt = "EVENT:APP_MENU_FILTER ";
        if (line.rfind(kAct, 0) == 0 && onAction_) {
            onAction_(line.substr(kAct.size()));
        } else if (line.rfind(kFlt, 0) == 0 && onFilter_) {
            onFilter_(line.substr(kFlt.size()));
        }
    }
}

}  // namespace stillwater::svc
