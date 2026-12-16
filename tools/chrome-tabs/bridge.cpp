// stillwater-chrome-tabs-bridge: the native messaging host of the Browser Tab Sync extension
// (tools/chrome-tabs/extension). Chrome starts it and talks over stdin/stdout, each message a
// native-endian u32 length and that much JSON. The interface layer listens on
// $XDG_RUNTIME_DIR/myshell-browser-tabs.sock (plugin/stillwater/interface.cpp) and speaks one
// JSON object per line (services/browser_tabs.cpp). This program only passes messages between
// the two:
//   Chrome -> shell: a frame becomes a line. Lines that arrive while the shell is away are dropped:
//                    the shell sends requestTabs on every connect and gets the full state then.
//   shell -> Chrome: a line becomes a frame.
// It reconnects to the shell every 2 s while the shell is away (a restart, a plugin reload keeps
// the connection) and exits when Chrome closes stdin.

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

namespace {

std::string socketPath() {
    const char *run = std::getenv("XDG_RUNTIME_DIR");
    std::string dir = run && *run ? run : "/run/user/" + std::to_string(getuid());
    return dir + "/myshell-browser-tabs.sock";
}

int64_t nowMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

bool writeAll(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t w = fd == STDOUT_FILENO ? write(fd, p, n) : send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += w;
        n -= size_t(w);
    }
    return true;
}

int connectShell(const std::string &path) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) {
        close(fd);
        return -1;
    }
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    if (connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

// Chrome rejects host messages over 1 MB; a frame from Chrome may be up to 64 MB.
constexpr uint32_t kMaxToChrome = 1024 * 1024;
constexpr uint32_t kMaxFromChrome = 64u * 1024 * 1024;

}  // namespace

int main() {
    signal(SIGPIPE, SIG_IGN);
    const std::string path = socketPath();

    std::string fromChrome, fromShell;
    int shell = connectShell(path);
    int64_t retryAt = nowMs() + 2000;

    for (;;) {
        pollfd fds[2] = {{STDIN_FILENO, POLLIN, 0}, {shell, POLLIN, 0}};
        int timeout = -1;
        if (shell < 0) timeout = int(std::max<int64_t>(0, retryAt - nowMs()));
        int n = poll(fds, shell >= 0 ? 2 : 1, timeout);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 1;
        }

        if (shell < 0 && nowMs() >= retryAt) {
            shell = connectShell(path);
            fromShell.clear();
            retryAt = nowMs() + 2000;
        }

        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            char buf[65536];
            ssize_t r = read(STDIN_FILENO, buf, sizeof buf);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return 0;  // Chrome closed the port
            fromChrome.append(buf, size_t(r));
            while (fromChrome.size() >= 4) {
                uint32_t len;
                std::memcpy(&len, fromChrome.data(), 4);
                if (len > kMaxFromChrome) return 1;
                if (fromChrome.size() < 4 + size_t(len)) break;
                std::string line = fromChrome.substr(4, len);
                fromChrome.erase(0, 4 + size_t(len));
                // JSON from postMessage is one line already; a stray newline would split it.
                for (char &c : line)
                    if (c == '\n' || c == '\r') c = ' ';
                line += '\n';
                if (shell >= 0 && !writeAll(shell, line.data(), line.size())) {
                    close(shell);
                    shell = -1;
                    retryAt = nowMs() + 1000;
                }
            }
        }

        if (shell >= 0 && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            char buf[65536];
            ssize_t r = recv(shell, buf, sizeof buf, 0);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) {
                close(shell);
                shell = -1;
                retryAt = nowMs() + 1000;
                continue;
            }
            fromShell.append(buf, size_t(r));
            size_t nl;
            while ((nl = fromShell.find('\n')) != std::string::npos) {
                std::string line = fromShell.substr(0, nl);
                fromShell.erase(0, nl + 1);
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (line.empty() || line.size() > kMaxToChrome) continue;
                uint32_t len = uint32_t(line.size());
                char head[4];
                std::memcpy(head, &len, 4);
                if (!writeAll(STDOUT_FILENO, head, 4) || !writeAll(STDOUT_FILENO, line.data(), line.size()))
                    return 1;
            }
            if (fromShell.size() > kMaxToChrome) fromShell.clear();
        }
    }
}
