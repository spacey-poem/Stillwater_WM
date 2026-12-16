// stillwater-cast-picker: xdg-desktop-portal-wlr's chooser (data/xdpw.conf: chooser_type=dmenu,
// chooser_cmd=stillwater-cast-picker). The portal writes what may be shared on stdin, one label
// a line ("Monitor: <name> <description>", "Window: <title> (<identifier>)"); this asks the
// compositor to show its share picker (CAST_PICK on myshell-wm.sock, glue/cast_pick_glue.cpp
// in the plugin) and prints the label the person picked, which the portal then shares.
//
// Only a picker the portal itself runs can grant anything: the plugin looks for the portal
// among this process's ancestors. Exit status: 0 a pick (the label on stdout), 1 cancelled or
// refused (nothing on stdout: the portal fails the request), 2 no compositor.
#include "util/json.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace json = stillwater::json;

namespace {

std::string socketPath() {
    if (const char *p = std::getenv("MYSHELL_WM_SOCKET"); p && *p) return p;
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return "";
    return std::string(rt) + "/myshell-wm.sock";
}

int connectTo(const std::string &path) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return close(fd), -1;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    if (connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) return close(fd), -1;
    return fd;
}

bool sendLine(int fd, const std::string &line) {
    const std::string l = line + "\n";
    size_t off = 0;
    while (off < l.size()) {
        const ssize_t n = send(fd, l.data() + off, l.size() - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

}  // namespace

int main() {
    std::vector<std::string> labels;
    for (std::string line; std::getline(std::cin, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (!line.empty()) labels.push_back(line);
    }
    if (labels.empty()) {
        std::fputs("stillwater-cast-picker: nothing offered on stdin (chooser_type must be dmenu)\n", stderr);
        return 1;
    }
    const std::string path = socketPath();
    const int fd = path.empty() ? -1 : connectTo(path);
    if (fd < 0) {
        std::fprintf(stderr, "stillwater-cast-picker: no compositor socket at %s\n", path.empty() ? "(XDG_RUNTIME_DIR unset)" : path.c_str());
        return 2;
    }
    std::string req = "[";
    for (size_t i = 0; i < labels.size(); ++i) req += (i ? "," : "") + json::quote(labels[i]);
    req += "]";
    if (!sendLine(fd, "HELLO cast-picker " + std::to_string(getpid())) || !sendLine(fd, "CAST_PICK " + req)) {
        std::fputs("stillwater-cast-picker: the compositor closed the connection\n", stderr);
        return 2;
    }
    // The card times out by itself after 120 s; a little longer here in case it never showed.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(130);
    std::string buf;
    while (std::chrono::steady_clock::now() < until) {
        pollfd p{fd, POLLIN, 0};
        const int r = poll(&p, 1, 500);
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) continue;
        char chunk[4096];
        const ssize_t n = recv(fd, chunk, sizeof chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        buf.append(chunk, size_t(n));
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            const std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            static const std::string picked = "EVENT:CAST_PICKED ", refused = "EVENT:CAST_REFUSED ";
            if (line.rfind(picked, 0) == 0) {
                std::cout << line.substr(picked.size()) << '\n';
                std::cout.flush();
                close(fd);
                return 0;
            }
            if (line == "EVENT:CAST_CANCELLED") return close(fd), 1;
            if (line.rfind(refused, 0) == 0) {
                std::fprintf(stderr, "stillwater-cast-picker: refused (%s)\n", line.substr(refused.size()).c_str());
                return close(fd), 1;
            }
        }
    }
    close(fd);
    return 1;
}
