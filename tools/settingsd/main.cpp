// myshell-settingsd: the session's settings daemon (docs/settingsd.md).
//
//   myshell-settingsd [--socket PATH] [--store-only] [--no-wm] [--no-login-sound]
//   myshell-settingsd ctl [--socket PATH] <command line...>   one request, its reply
//   myshell-settingsd ctl [--socket PATH] --follow <command>  ...and the events after
#include "daemon.hpp"
#include "util.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

void usage() {
    std::fprintf(stderr,
                 "usage: myshell-settingsd [--socket PATH] [--store-only] [--no-wm] [--no-login-sound]\n"
                 "       myshell-settingsd ctl [--socket PATH] [--follow] <command...>\n"
                 "commands: PING | DOMAINS | GET d k | DUMP d [prefix] | SET d k v | UNSET d k | WATCH d|* [prefix]\n"
                 "          SERVICES | STATE s | SUBSCRIBE s|* | DO s verb [args]\n");
}

// A reply is complete at its first line that isn't an event, except for the
// listings, which end at END (or an ERR).
bool multiLine(const std::string &cmd) { return cmd == "DOMAINS" || cmd == "DUMP" || cmd == "SERVICES"; }

int ctl(std::string path, std::vector<std::string> args) {
    bool follow = false;
    while (!args.empty() && args[0].rfind("--", 0) == 0) {
        if (args[0] == "--socket" && args.size() > 1) {
            path = args[1];
            args.erase(args.begin(), args.begin() + 2);
        } else if (args[0] == "--follow") {
            follow = true;
            args.erase(args.begin());
        } else {
            usage();
            return 2;
        }
    }
    if (args.empty()) {
        usage();
        return 2;
    }
    std::string line;
    for (size_t i = 0; i < args.size(); ++i) line += (i ? " " : "") + args[i];

    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path.c_str());
    if (fd < 0 || ::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
        std::fprintf(stderr, "settingsd ctl: cannot connect to %s: %s\n", path.c_str(), std::strerror(errno));
        return 1;
    }
    line += "\n";
    if (::send(fd, line.data(), line.size(), MSG_NOSIGNAL) < 0) return 1;

    const bool multi = multiLine(args[0]);
    std::string buf;
    bool done = false;
    int rc = 0;
    while (!done || follow) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, follow ? -1 : 5000) <= 0) {
            if (!follow) std::fprintf(stderr, "settingsd ctl: no reply\n");
            return follow ? 0 : 1;
        }
        char tmp[8192];
        const ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) break;
        buf.append(tmp, size_t(n));
        size_t pos;
        while ((pos = buf.find('\n')) != std::string::npos) {
            const std::string l = buf.substr(0, pos);
            buf.erase(0, pos + 1);
            std::printf("%s\n", l.c_str());
            if (done) continue;
            if (l.rfind("ERR", 0) == 0) rc = 1, done = true;
            else if (multi ? l == "END" : l.rfind("EVENT:", 0) != 0) done = true;
        }
        std::fflush(stdout);
    }
    ::close(fd);
    return rc;
}

}  // namespace

int main(int argc, char **argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    settingsd::Daemon::Options opt;
    const std::string defaultSock = settingsd::runtimeDir() + "/myshell-settings.sock";
    if (!args.empty() && args[0] == "ctl") {
        args.erase(args.begin());
        return ctl(settingsd::envOr("MYSHELL_SETTINGS_SOCKET", defaultSock), args);
    }
    opt.socketPath = settingsd::envOr("MYSHELL_SETTINGS_SOCKET");
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--socket" && i + 1 < args.size()) opt.socketPath = args[++i];
        else if (args[i] == "--store-only") opt.services = false;
        else if (args[i] == "--no-wm") opt.connectWm = false;
        else if (args[i] == "--no-login-sound") opt.loginSound = false;
        else if (args[i] == "-h" || args[i] == "--help") return usage(), 0;
        else return usage(), 2;
    }
    settingsd::Daemon d(opt);
    return d.run();
}
