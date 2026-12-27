// A person's own process on a core that is the display manager (docs/split-plan.md, section 15).
//
// The core runs in an account of its own and can do nothing as anyone else. myshell-userswitchd (root) starts
// this as the person who signed in, once, with one end of a socket the core has the other end of. It does for
// the core what has to be theirs: it starts the interface (and starts it again after a crash, without root),
// their programs and their Xwayland, makes the sockets in their runtime dir and takes the connections there.
// It loads nothing, draws nothing and decides nothing.
//
//   stillwater-person [SETUP...]    descriptor 3: the socket; SETUP: the session's setup (stillwater-autostart)
//
// It goes when its person signs out, and everything it started with it. When the core goes without a word (it crashed, or was
// started anew) it keeps their programs and the sockets those connect to, and has myshell-userswitchd hand a new socket's end to
// the next core (docs/split-plan.md, section 18). Whoever connects meanwhile waits in the listening sockets.

#include "person.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <poll.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/un.h>
#include <sys/wait.h>

extern char **environ;

namespace {
using namespace split;

constexpr int kSock = kPersonFd;
constexpr const char *kWayland = "wayland-stillwater";
std::string runtimeDir;

bool lost = false;                      // the core is gone
bool began = false;                     // the session's setup has run
uint64_t holdUntil = 0;                 // after a new core: nobody is taken in before its interface is up, or then
constexpr uint64_t kWaiting = ~0ull;    // (there is none yet)
std::string kept;                       // P_KEEP's
std::map<std::string, int> listeners;   // P_LISTEN's, by path: the next core gets the same ones
pid_t setupPid = 0, satellite = 0;
int display = 0;                        // the X11 one

uint64_t nowMs() {
    timespec t{};
    ::clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1000000;
}

struct Child {
    uint64_t id = 0;
    bool told = false;       // its end is
    bool interface = false;  // killed for good on P_KILL
};
std::map<pid_t, Child> children;
// Of late, by id: a core that went may not have heard, and what it left behind still names them.
std::deque<std::pair<uint64_t, int32_t>> ended;
size_t untold = 0;  // the last of those: nobody reads what is said while there is no core

[[noreturn]] void die(const std::string &why, int code) {
    std::fprintf(stderr, "stillwater-person: %s\n", why.c_str());
    std::fflush(stderr);
    // Each is a session of its own (setsid): its whole group.
    for (const auto &[pid, c] : children) ::kill(-pid, SIGTERM), ::kill(pid, SIGTERM);
    for (int i = 0; i < 30 && !children.empty(); ++i) {
        ::usleep(50000);
        for (auto it = children.begin(); it != children.end();) it = ::waitpid(it->first, nullptr, WNOHANG) ? children.erase(it) : std::next(it);
    }
    for (const auto &[pid, c] : children) ::kill(-pid, SIGKILL), ::kill(pid, SIGKILL);
    ::_exit(code);
}

void say(Out &o) {
    const Outgoing p(o);
    if (!lost && sendPacket(kSock, p, true) < 0) lost = true;
}

// ARGV with the given descriptors in its hands, from 0 or 3 on; in a session of its own.
pid_t start(const char *path, char *const argv[], const std::vector<std::pair<int, int>> &fds, int closeFrom) {
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    ::posix_spawn_file_actions_init(&fa);
    ::posix_spawnattr_init(&at);
    for (const auto &[from, to] : fds) ::posix_spawn_file_actions_adddup2(&fa, from, to);
    ::posix_spawn_file_actions_addclosefrom_np(&fa, closeFrom);
    sigset_t none, all;
    sigemptyset(&none);
    sigemptyset(&all);
    for (int s : {SIGCHLD, SIGPIPE, SIGTERM, SIGINT, SIGHUP}) sigaddset(&all, s);
    ::posix_spawnattr_setsigmask(&at, &none);
    ::posix_spawnattr_setsigdefault(&at, &all);
    ::posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSID);
    pid_t pid = 0;
    const int rc = ::posix_spawn(&pid, path, &fa, &at, argv, environ);
    ::posix_spawn_file_actions_destroy(&fa);
    ::posix_spawnattr_destroy(&at);
    if (rc != 0) std::fprintf(stderr, "stillwater-person: %s: %s\n", argv[0], std::strerror(rc));
    return rc == 0 ? pid : 0;
}
pid_t shell(const std::string &command, int in) {
    std::string c = command, sh = "sh", dash = "-c";
    char *argv[] = {sh.data(), dash.data(), c.data(), nullptr};
    std::vector<std::pair<int, int>> fds;
    if (in >= 0) fds.push_back({in, 0});
    return start("/bin/sh", argv, fds, 3);
}

void sayEnded(Out &o, size_t last) {
    for (size_t i = ended.size() - std::min(last, ended.size()); i < ended.size(); ++i) {
        o.open(P_EXIT, ended[i].first);
        o.num(ended[i].second);
        o.close();
    }
}
void reap() {
    int status = 0;
    for (pid_t p; (p = ::waitpid(-1, &status, WNOHANG)) > 0;) {
        const auto it = children.find(p);
        if (it == children.end()) continue;
        const Child c = it->second;
        children.erase(it);
        if (p == setupPid) setupPid = 0;
        if (p == satellite) satellite = 0, ::kill(-p, SIGKILL);  // (its Xwayland, which holds the display's number)
        if (!c.told) continue;
        ended.emplace_back(c.id, WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status));
        if (ended.size() > 256) ended.pop_front();
        if (holdUntil == kWaiting) {
            ++untold;
            continue;
        }
        Out o;
        sayEnded(o, 1);
        say(o);
    }
}

int listening(const std::string &path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return -1;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    const int s = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    ::unlink(path.c_str());
    if (s >= 0 && ::bind(s, reinterpret_cast<const sockaddr *>(&a), sizeof a) == 0 && ::listen(s, 128) == 0) return s;
    std::fprintf(stderr, "stillwater-person: %s: %s\n", path.c_str(), std::strerror(errno));
    if (s >= 0) ::close(s);
    return -1;
}

// Connections the core hasn't said it took: they are here too until it has. A core that is ending closes the programs'
// connections before this one, and who connects again at once (Qt) would get one that nobody reads and that breaks before
// a word was said, which Qt doesn't live through. The next core gets them.
struct Coming {
    uint32_t kind = 0;
    int fd = -1;
    std::string exe;
};
std::map<uint64_t, Coming> coming;
uint64_t lastComing = 0;
bool comingAgain = false;
constexpr size_t kComing = 256;

void sayComing(uint64_t n, uint32_t kind, int fd, std::string_view exe) {
    Out o;
    o.open(P_CLIENT, n);
    o.num(kind), o.fd(fd), o.str(exe);
    o.close();
    say(o);
}

void take(int listener, uint32_t kind) {
    for (;;) {
        const int c = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0) return;
        // The kernel's word on what is at the other end; a program that closed its /proc stays unknown.
        ucred who{};
        socklen_t n = sizeof who;
        char exe[4096] = "";
        if (::getsockopt(c, SOL_SOCKET, SO_PEERCRED, &who, &n) == 0 && who.uid == ::getuid()) {
            const ssize_t len = ::readlink(("/proc/" + std::to_string(who.pid) + "/exe").c_str(), exe, sizeof exe - 1);
            exe[len > 0 ? len : 0] = 0;
            sayComing(++lastComing, kind, c, exe);
            if (coming.size() < kComing) {
                coming[lastComing] = {kind, c, exe};
                continue;
            }
        }
        ::close(c);
    }
}

void satelliteAt(int n) {
    // Behind the go-between (crates/between), X11 programs don't notice a new core.
    std::error_code ec;
    const auto between = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / "stillwater-between";
    const bool there = !ec && ::access(between.c_str(), X_OK) == 0;
    satellite = shell("command -v xwayland-satellite >/dev/null && exec " + (there ? "'" + between.string() + "' " : std::string()) + "xwayland-satellite :" + std::to_string(n), -1);
    if (satellite) children[satellite] = {};
}
// As the core does for a session of its own (main.rs).
void xwayland() {
    ::unsetenv("DISPLAY");
    for (int n = 1; n < 64; ++n) {
        const std::string k = std::to_string(n);
        if (::access(("/tmp/.X11-unix/X" + k).c_str(), F_OK) == 0 || ::access(("/tmp/.X" + k + "-lock").c_str(), F_OK) == 0) continue;
        satelliteAt(n);
        if (satellite) display = n, ::setenv("DISPLAY", (":" + k).c_str(), 1);
        return;
    }
}

char **setup = nullptr;

// The desktop is up on a new core: what went with the last one's connection. The session's setup looks after its own
// (autocorrect, the idle lock), if it is one that listens for this.
void backAgain() {
    if (display && !satellite) satelliteAt(display);
    if (!setupPid) return;
    std::ifstream in("/proc/" + std::to_string(setupPid) + "/status");
    for (std::string l; std::getline(in, l);)
        if (l.rfind("SigCgt:", 0) == 0 && (std::strtoull(l.c_str() + 7, nullptr, 16) >> (SIGUSR1 - 1) & 1)) ::kill(setupPid, SIGUSR1);
}

void ready(Out &o) {
    o.open(P_READY);
    o.str(std::string_view(kWayland));
    o.close();
    say(o);
}

// A new socket from myshell-userswitchd, which gives its other end to the next core that shows it was given the person's
// password. Or -1: it doesn't keep us (the same happened a moment ago, no core came, or it is another one's to end).
int again() {
    const char *e = std::getenv("STILLWATER_AGAIN_SOCKET");
    const std::string path = e && *e ? e : "/run/myshell/user-switch.sock";
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return -1;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    const int s = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const timeval most{15, 0};  // (it may be busy with somebody's password)
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &most, sizeof most);
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &most, sizeof most);
    int got = -1;
    char said[256] = "";
    if (s >= 0 && ::connect(s, reinterpret_cast<const sockaddr *>(&a), sizeof a) == 0 && ::send(s, "AGAIN\n", 6, MSG_NOSIGNAL) == 6) {
        iovec v{said, sizeof said - 1};
        alignas(cmsghdr) char c[CMSG_SPACE(sizeof(int))];
        msghdr m{};
        m.msg_iov = &v, m.msg_iovlen = 1, m.msg_control = c, m.msg_controllen = sizeof c;
        const ssize_t n = ::recvmsg(s, &m, MSG_CMSG_CLOEXEC);
        const cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&m) : nullptr;
        if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) std::memcpy(&got, CMSG_DATA(h), sizeof got);
        said[n > 0 ? n : 0] = 0;
    }
    if (s >= 0) ::close(s);
    if (got < 0) std::fprintf(stderr, "stillwater-person: not kept: %s\n", *said ? said : std::strerror(errno));
    return got;
}

void comeBack() {
    std::fprintf(stderr, "stillwater-person: the core is gone: waiting for the next\n");
    for (const auto &[p, c] : children)
        if (c.interface) ::kill(p, SIGKILL);
    const int s = again();
    if (s < 0) die("the core is gone", 0);
    ::dup3(s, kSock, O_CLOEXEC);
    ::close(s);
    lost = false;
    holdUntil = kWaiting;
    untold = 0;
    comingAgain = true;
    Out o;  // (one packet: it lies there until somebody is let in)
    if (!kept.empty()) {
        o.open(P_KEPT);
        o.str(std::string_view(kept));
        o.close();
        sayEnded(o, ended.size());
    }
    ready(o);
}

void record(const Head &h, In &in) {
    if (holdUntil == kWaiting) {  // the new core's first
        holdUntil = nowMs() + 10000;
        if (Out o; untold) sayEnded(o, std::exchange(untold, 0)), say(o);
    }
    auto pid = [&](pid_t p) {
        Out o;
        o.open(P_STARTED, h.picked);
        o.num(uint32_t(p));
        o.close();
        say(o);
    };
    switch (h.fn) {
    case P_RUN: {
        const int to = in.fd(true), so = in.fd(true), exe = in.fd(true);
        pid_t p = 0;
        if (to >= 0 && so >= 0 && exe >= 0) {
            // Out of the way of the numbers they are given.
            const int a = ::fcntl(to, F_DUPFD_CLOEXEC, 10), b = ::fcntl(so, F_DUPFD_CLOEXEC, 10), c = ::fcntl(exe, F_DUPFD_CLOEXEC, 10);
            std::string name = "stillwater-interface";
            char *argv[] = {name.data(), nullptr};
            p = start(("/proc/self/fd/" + std::to_string(kExeFd)).c_str(), argv, {{a, kSocketFd}, {b, kPluginFd}, {c, kExeFd}}, kExeFd + 1);
            for (int f : {a, b, c}) ::close(f);
        }
        for (int f : {to, so, exe})
            if (f >= 0) ::close(f);
        if (p) children[p] = {h.picked, false, true};
        return pid(p);
    }
    case P_KILL:
        for (const auto &[p, c] : children)
            if (c.interface && c.id == h.picked) ::kill(p, SIGKILL);
        return;
    case P_SPAWN: {
        const bool told = in.num<uint32_t>();
        const int stdin_ = in.fd(true);
        const ms_str cmd = in.str();
        const pid_t p = in.bad ? 0 : shell(std::string(cmd.ptr, cmd.len), stdin_);
        if (stdin_ >= 0) ::close(stdin_);
        if (p) children[p] = {h.picked, told, false};
        if (told) pid(p);
        return;
    }
    case P_SIGNAL: {
        const auto sig = in.num<int32_t>();
        for (const auto &[p, c] : children)
            if (!c.interface && c.id && c.id == h.picked && !in.bad) ::kill(p, sig);
        return;
    }
    case P_LISTEN: {
        const ms_str s = in.str();
        std::string path(s.ptr ? s.ptr : "", s.len);
        if (path.rfind("$XDG_RUNTIME_DIR/", 0) == 0) path = path.substr(17);
        if (path.empty() || path[0] != '/') path = runtimeDir + "/" + path;
        struct stat st{};
        int &l = listeners.try_emplace(path, -1).first->second;
        if (l >= 0 && (::lstat(path.c_str(), &st) != 0 || !S_ISSOCK(st.st_mode))) ::close(std::exchange(l, -1));
        if (l < 0) l = listening(path);
        Out o;
        o.open(P_LISTENING, h.picked);
        o.fd(l);
        o.close();
        say(o);
        if (l < 0) listeners.erase(path);
        return;
    }
    case P_BEGIN:
        holdUntil = 0;
        if (std::exchange(began, true)) return backAgain();
        if (setup && *setup)
            if ((setupPid = start(*setup, setup, {}, 3))) children[setupPid] = {};
        return;
    case P_KEEP: {
        const ms_str s = in.str();
        if (!in.bad) kept.assign(s.ptr ? s.ptr : "", s.len);
        return;
    }
    case P_TAKEN:
        if (const auto c = coming.find(h.picked); c != coming.end()) ::close(c->second.fd), coming.erase(c);
        return;
    case P_BYE: die("signed out", 0);
    default: in.bad = true;
    }
}

}  // namespace

int main(int, char **argv) {
    if (::fcntl(kSock, F_GETFD) < 0) return std::fprintf(stderr, "stillwater-person: started by myshell-userswitchd only\n"), 2;
    ::fcntl(kSock, F_SETFD, FD_CLOEXEC);
    ::prctl(PR_SET_NAME, "sw-person");
    // Nothing else of this account's may take the socket out of its hands.
    ::prctl(PR_SET_DUMPABLE, 0);
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    if (!rt || *rt != '/') return std::fprintf(stderr, "stillwater-person: no XDG_RUNTIME_DIR\n"), 2;
    runtimeDir = rt;
    setup = argv + 1;

    sigset_t mine;
    sigemptyset(&mine);
    for (int s : {SIGCHLD, SIGTERM, SIGINT, SIGHUP}) sigaddset(&mine, s);
    ::sigprocmask(SIG_BLOCK, &mine, nullptr);
    ::signal(SIGPIPE, SIG_IGN);
    const int signals = ::signalfd(-1, &mine, SFD_CLOEXEC | SFD_NONBLOCK);

    const mode_t mask = ::umask(0077);
    const int wayland = listening(runtimeDir + "/" + kWayland);
    const std::string ipcPath = runtimeDir + "/myshell-core-" + kWayland + ".sock";
    const int ipc = listening(ipcPath);
    ::umask(mask);
    if (wayland < 0 || ipc < 0 || signals < 0) return 2;
    ::setenv("WAYLAND_DISPLAY", kWayland, 1);
    ::setenv("MYSHELL_CORE_SOCKET", ipcPath.c_str(), 1);
    ::setenv("MYSHELL_COMPOSITOR_PID", std::to_string(::getpid()).c_str(), 1);  // (whose end is the session's)
    ::setenv("STILLWATER_INTERFACE_HURRY", "1", 1);
    ::setenv("STILLWATER_PERSON", "1", 1);  // one of several who may be signed in (data/screen-backlight, data/stillwater-autostart)
    xwayland();

    Out hello;
    ready(hello);

    for (;;) {
        if (lost) comeBack();
        const uint64_t t = holdUntil ? nowMs() : 0;
        if (holdUntil && t >= holdUntil) holdUntil = 0;
        const bool hold = holdUntil;
        if (!hold && std::exchange(comingAgain, false))
            for (const auto &[n, c] : coming) sayComing(n, c.kind, c.fd, c.exe);
        pollfd p[] = {{kSock, POLLIN, 0}, {signals, POLLIN, 0}, {hold ? -1 : wayland, POLLIN, 0}, {hold ? -1 : ipc, POLLIN, 0}};
        if (::poll(p, 4, !hold || holdUntil == kWaiting ? -1 : int(holdUntil - t)) < 0) {
            if (errno != EINTR) die("poll", 1);
            continue;
        }
        if (p[1].revents) {
            signalfd_siginfo s;
            while (::read(signals, &s, sizeof s) == ssize_t(sizeof s))
                if (s.ssi_signo != SIGCHLD) die("asked to go", 0);
            reap();
        }
        if (p[2].revents) take(wayland, MS_CLIENT_WAYLAND);
        if (p[3].revents) take(ipc, MS_CLIENT_IPC);
        if (!p[0].revents && !lost) continue;
        // (An error comes before what it had still said: a goodbye.)
        for (int gone = 0; gone < 3;) {
            Packet k;
            const int r = recvPacket(kSock, k, false);
            if (r < 0) {
                lost = true, ++gone;
                continue;
            }
            if (r == 0) break;
            if (!eachRecord(k, record)) die("the core sent what doesn't read", 1);
        }
    }
}
