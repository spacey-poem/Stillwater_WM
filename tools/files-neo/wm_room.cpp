#include "wm_room.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace files {
namespace {

int connectWm() {
    const char *env = std::getenv("MYSHELL_WM_SOCKET");
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    std::string path;
    if (env && *env) path = env[0] == '/' ? std::string(env) : (runtime && *runtime ? std::string(runtime) + "/" + env : std::string());
    else if (runtime && *runtime) path = std::string(runtime) + "/myshell-wm.sock";
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path)) return -1;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    timeval tv{0, 250000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) != 0) { ::close(fd); return -1; }
    return fd;
}

bool sendAll(int fd, const std::string &line) {
    size_t off = 0;
    while (off < line.size()) {
        const ssize_t n = ::send(fd, line.data() + off, line.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

}  // namespace

WorkspaceRoom queryWorkspaceRoom() {
    WorkspaceRoom r;
    const int fd = connectWm();
    if (fd < 0) return r;
    std::string got;
    if (sendAll(fd, "GET_WORKSPACE_ROOM\nGET_MAX_WINDOWS_PER_WORKSPACE\n")) {
        char buf[1024];
        // Other events may be broadcast in between: read until both answers are in.
        for (int i = 0; i < 16; ++i) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            got.append(buf, size_t(n));
            const size_t a = got.find("EVENT:SPAWN_LIMIT");
            if (got.find("EVENT:WORKSPACE_ROOM") != std::string::npos && a != std::string::npos && got.find('\n', a) != std::string::npos) break;
        }
    }
    ::close(fd);
    int c = 0, m = 0, s = 0;
    const size_t a = got.find("EVENT:WORKSPACE_ROOM");
    const size_t b = got.find("EVENT:SPAWN_LIMIT");
    if (a != std::string::npos && std::sscanf(got.c_str() + a, "EVENT:WORKSPACE_ROOM %d %d", &c, &m) == 2 &&
        b != std::string::npos && std::sscanf(got.c_str() + b, "EVENT:SPAWN_LIMIT %d", &s) == 1) {
        r = {true, c, s, m};
    }
    return r;
}

bool setLaunchPlacement(const std::string &where) {
    const int fd = connectWm();
    if (fd < 0) return false;
    const bool ok = sendAll(fd, "LAUNCH_PLACEMENT " + where + "\n");
    ::close(fd);
    return ok;
}

}  // namespace files
