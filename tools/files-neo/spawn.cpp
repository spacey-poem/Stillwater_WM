#include "spawn.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace files {
namespace {

std::vector<char *> cargv(const std::vector<std::string> &argv) {
    std::vector<char *> v;
    v.reserve(argv.size() + 1);
    for (const auto &a : argv) v.push_back(const_cast<char *>(a.c_str()));
    v.push_back(nullptr);
    return v;
}

void writeAll(int fd, const std::string &s) {
    size_t off = 0;
    while (off < s.size()) {
        const ssize_t n = ::write(fd, s.data() + off, s.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        off += size_t(n);
    }
}

// In a forked child: back to default signal handling (the parent ignores
// SIGPIPE), stdio onto /dev/null except what the caller set up.
void childStdio(bool keepStdin) {
    ::signal(SIGPIPE, SIG_DFL);
    const int dn = ::open("/dev/null", O_RDWR);
    if (dn >= 0) {
        if (!keepStdin) ::dup2(dn, STDIN_FILENO);
        ::dup2(dn, STDOUT_FILENO);
        ::dup2(dn, STDERR_FILENO);
        if (dn > STDERR_FILENO) ::close(dn);
    }
}

}  // namespace

bool spawnDetached(const std::vector<std::string> &argv, const std::string &cwd, const std::string *stdinData) {
    if (argv.empty()) return false;
    auto av = cargv(argv);  // built before fork: the child only makes async-signal-safe calls
    const char *dir = cwd.empty() ? nullptr : cwd.c_str();
    int pfd[2] = {-1, -1};
    if (stdinData && ::pipe2(pfd, O_CLOEXEC) != 0) return false;

    const pid_t mid = ::fork();
    if (mid < 0) {
        if (stdinData) { ::close(pfd[0]); ::close(pfd[1]); }
        return false;
    }
    if (mid == 0) {
        ::setsid();
        const pid_t pid = ::fork();
        if (pid == 0) {
            if (stdinData) { ::dup2(pfd[0], STDIN_FILENO); }
            childStdio(stdinData != nullptr);
            if (dir && ::chdir(dir) != 0) ::_exit(127);
            ::execvp(av[0], av.data());
            ::_exit(127);
        }
        if (stdinData) {
            ::close(pfd[0]);
            if (pid > 0) writeAll(pfd[1], *stdinData);
            ::close(pfd[1]);
        }
        ::_exit(pid > 0 ? 0 : 1);
    }
    if (stdinData) { ::close(pfd[0]); ::close(pfd[1]); }
    int status = 0;
    while (::waitpid(mid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool spawnDetachedReading(const std::vector<std::string> &argv, std::string &out, int timeoutMs) {
    if (argv.empty()) return false;
    auto av = cargv(argv);
    int pfd[2] = {-1, -1};
    if (::pipe2(pfd, O_CLOEXEC) != 0) return false;
    const pid_t mid = ::fork();
    if (mid < 0) {
        ::close(pfd[0]);
        ::close(pfd[1]);
        return false;
    }
    if (mid == 0) {
        ::setsid();
        const pid_t pid = ::fork();
        if (pid == 0) {
            childStdio(false);
            ::dup2(pfd[1], STDOUT_FILENO);
            ::execvp(av[0], av.data());
            ::_exit(127);
        }
        ::_exit(pid > 0 ? 0 : 1);
    }
    ::close(pfd[1]);
    int status = 0;
    while (::waitpid(mid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        ::close(pfd[0]);
        return false;
    }
    char buf[4096];
    for (int left = timeoutMs; left > 0;) {
        pollfd pf{pfd[0], POLLIN, 0};
        const int step = std::min(left, 250);
        const int r = ::poll(&pf, 1, step);
        left -= step;
        if (r < 0 && errno != EINTR) break;
        if (r <= 0) continue;
        const ssize_t n = ::read(pfd[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        out.append(buf, size_t(n));
    }
    ::close(pfd[0]);
    return true;
}

bool spawnDetachedThen(const std::vector<std::string> &argv, const std::vector<std::string> &then) {
    if (argv.empty() || then.empty()) return false;
    std::vector<std::string> a = {"/proc/self/exe", "--then", std::to_string(then.size())};
    a.insert(a.end(), then.begin(), then.end());
    a.insert(a.end(), argv.begin(), argv.end());
    return spawnDetached(a);
}

bool runThen(int argc, char **argv) {
    if (argc < 5 || std::strcmp(argv[1], "--then") != 0) return false;
    const int n = std::atoi(argv[2]);
    if (n < 1 || n > argc - 4) return false;
    ::prctl(PR_SET_CHILD_SUBREAPER, 1);  // what the program leaves running is this process's to wait for
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::execvp(argv[3 + n], argv + 3 + n);
        ::_exit(127);
    }
    while (::waitpid(-1, nullptr, 0) > 0 || errno == EINTR) {}
    std::vector<char *> then(argv + 3, argv + 3 + n);
    then.push_back(nullptr);
    ::execvp(then[0], then.data());
    ::_exit(127);
}

extern "C" char **environ;

bool spawnDetached(const std::vector<std::string> &argv, const std::string &cwd,
                   const std::vector<std::string> &env, const std::string &logPath) {
    if (argv.empty()) return false;
    // Everything the child needs is built before fork: after it only async-signal-safe calls
    auto av = cargv(argv);
    std::vector<std::string> envs;
    for (char **e = environ; e && *e; ++e) {
        const char *eq = std::strchr(*e, '=');
        const size_t klen = eq ? size_t(eq - *e) : std::strlen(*e);
        bool replaced = false;
        for (const auto &x : env)
            if (x.size() > klen && x[klen] == '=' && x.compare(0, klen, *e, klen) == 0) { replaced = true; break; }
        if (!replaced) envs.emplace_back(*e);
    }
    envs.insert(envs.end(), env.begin(), env.end());
    auto ev = cargv(envs);
    const char *dir = cwd.empty() ? nullptr : cwd.c_str();
    const char *log = logPath.empty() ? nullptr : logPath.c_str();

    const pid_t mid = ::fork();
    if (mid < 0) return false;
    if (mid == 0) {
        ::setsid();
        const pid_t pid = ::fork();
        if (pid == 0) {
            childStdio(false);
            if (log) {
                const int fd = ::open(log, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                if (fd >= 0) { ::dup2(fd, STDOUT_FILENO); ::dup2(fd, STDERR_FILENO); ::close(fd); }
            }
            if (dir && ::chdir(dir) != 0) ::_exit(127);
            ::execvpe(av[0], av.data(), ev.data());
            ::_exit(127);
        }
        ::_exit(pid > 0 ? 0 : 1);
    }
    int status = 0;
    while (::waitpid(mid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int runWait(const std::vector<std::string> &argv, std::string *out, const std::string *in, std::string *errOut) {
    if (argv.empty()) return -1;
    auto av = cargv(argv);
    int inP[2] = {-1, -1}, outP[2] = {-1, -1}, errP[2] = {-1, -1};
    auto closeAll = [&] {
        for (int *p : {inP, outP, errP}) for (int i = 0; i < 2; ++i) if (p[i] >= 0) { ::close(p[i]); p[i] = -1; }
    };
    if ((in && ::pipe2(inP, O_CLOEXEC) != 0) || (out && ::pipe2(outP, O_CLOEXEC) != 0) ||
        (errOut && ::pipe2(errP, O_CLOEXEC) != 0)) { closeAll(); return -1; }

    const pid_t pid = ::fork();
    if (pid < 0) { closeAll(); return -1; }
    if (pid == 0) {
        ::signal(SIGPIPE, SIG_DFL);
        const int dn = ::open("/dev/null", O_RDWR);
        ::dup2(in ? inP[0] : dn, STDIN_FILENO);
        ::dup2(out ? outP[1] : dn, STDOUT_FILENO);
        ::dup2(errOut ? errP[1] : dn, STDERR_FILENO);
        ::execvp(av[0], av.data());
        ::_exit(127);
    }
    if (in) { ::close(inP[0]); inP[0] = -1; writeAll(inP[1], *in); ::close(inP[1]); inP[1] = -1; }
    if (out) { ::close(outP[1]); outP[1] = -1; }
    if (errOut) { ::close(errP[1]); errP[1] = -1; }
    // Read stdout and stderr together, so neither pipe fills up and stalls the program
    char buf[4096];
    while ((out && outP[0] >= 0) || (errOut && errP[0] >= 0)) {
        pollfd fds[2] = {{out ? outP[0] : -1, POLLIN, 0}, {errOut ? errP[0] : -1, POLLIN, 0}};
        if (::poll(fds, 2, -1) < 0) { if (errno == EINTR) continue; break; }
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t n = ::read(fds[i].fd, buf, sizeof(buf));
            if (n > 0) (i == 0 ? *out : *errOut).append(buf, size_t(n));
            else if (n == 0 || errno != EINTR) { ::close(fds[i].fd); (i == 0 ? outP[0] : errP[0]) = -1; }
        }
    }
    closeAll();
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) { if (errno != EINTR) return -1; }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void copyText(const std::string &text) {
    spawnDetached({"wl-copy"}, {}, &text);
}

std::string findExecutable(const std::string &name) {
    if (name.empty()) return {};
    if (name.find('/') != std::string::npos) return ::access(name.c_str(), X_OK) == 0 ? name : std::string();
    const char *path = std::getenv("PATH");
    std::string p = path ? path : "/usr/local/bin:/usr/bin:/bin";
    size_t start = 0;
    while (start <= p.size()) {
        const size_t end = p.find(':', start);
        std::string dir = p.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (dir.empty()) dir = ".";
        const std::string full = dir + "/" + name;
        struct stat st{};
        if (::stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(full.c_str(), X_OK) == 0) return full;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return {};
}

bool openTerminal(const std::string &dir) {
    // The directory goes on the command line too, not only as the cwd: ptyxis, kgx and
    // gnome-terminal are single-instance D-Bus apps that open a window in their own cwd.
    if (const char *t = std::getenv("TERMINAL"); t && *t && !findExecutable(t).empty())
        return spawnDetached({t}, dir);
    struct Term { const char *name; std::vector<std::string> args; };
    const Term terms[] = {
        {"ptyxis",         {"--new-window", "--working-directory=" + dir}},
        {"kgx",            {"--working-directory=" + dir}},
        {"gnome-terminal", {"--window", "--working-directory=" + dir}},
        {"konsole",        {"--workdir", dir}},
        {"kitty",          {"--directory", dir}},
        {"alacritty",      {"--working-directory", dir}},
        {"foot",           {"--working-directory=" + dir}},
        {"wezterm",        {"start", "--cwd", dir}},
        {"xterm",          {}},
    };
    for (const auto &term : terms) {
        const std::string prog = findExecutable(term.name);
        if (prog.empty()) continue;
        std::vector<std::string> argv{prog};
        argv.insert(argv.end(), term.args.begin(), term.args.end());
        return spawnDetached(argv, dir);
    }
    return false;
}

bool openTerminalRunning(const std::string &dir, const std::vector<std::string> &cmd) {
    if (cmd.empty()) return false;
    auto with = [&](std::vector<std::string> argv) {
        argv.insert(argv.end(), cmd.begin(), cmd.end());
        return spawnDetached(argv, dir);
    };
    if (const char *t = std::getenv("TERMINAL"); t && *t && !findExecutable(t).empty())
        return with({t, "-e"});
    struct Term { const char *name; std::vector<std::string> args; };
    const Term terms[] = {
        {"ptyxis",         {"--new-window", "--working-directory=" + dir, "--"}},
        {"kgx",            {"--working-directory=" + dir, "--"}},
        {"gnome-terminal", {"--window", "--working-directory=" + dir, "--"}},
        {"konsole",        {"--workdir", dir, "-e"}},
        {"kitty",          {"--directory", dir}},
        {"alacritty",      {"--working-directory", dir, "-e"}},
        {"foot",           {"--working-directory=" + dir}},
        {"wezterm",        {"start", "--cwd", dir, "--"}},
        {"xterm",          {"-e"}},
    };
    for (const auto &term : terms) {
        const std::string prog = findExecutable(term.name);
        if (prog.empty()) continue;
        std::vector<std::string> argv{prog};
        argv.insert(argv.end(), term.args.begin(), term.args.end());
        return with(argv);
    }
    return false;
}

}  // namespace files
