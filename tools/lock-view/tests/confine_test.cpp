// confine.cpp: what a login screen's plugin process can still do, and what not, once it is shut off.
#include "confine.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails = 0;
static void check(const char *what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    std::fflush(stdout);
    fails += !ok;
}
static bool opens(const std::string &p, int flags) {
    const int fd = ::open(p.c_str(), flags | O_CLOEXEC | O_NONBLOCK, 0600);
    if (fd >= 0) ::close(fd);
    return fd >= 0;
}

int main() {
    char dir[] = "/tmp/confine-XXXXXX";
    if (!::mkdtemp(dir)) return 2;
    const std::string d = dir, home = d + "/home", other = d + "/other";
    ::mkdir(home.c_str(), 0700), ::mkdir((home + "/.cache").c_str(), 0700), ::mkdir(other.c_str(), 0700);
    for (const std::string &p : {home + "/theirs", other + "/secret"}) ::close(::open(p.c_str(), O_CREAT | O_WRONLY, 0600));
    const pid_t parent = ::getpid();
    const pid_t c = ::fork();
    if (c == 0) {
        const std::string why = lockview::confine(home);
        check(("shut off" + (why.empty() ? "" : ": " + why)).c_str(), why.empty());
        check("reads the look", opens(home + "/theirs", O_RDONLY));
        check("but can't change it", !opens(home + "/theirs", O_WRONLY) && !opens(home + "/new", O_CREAT | O_WRONLY) && ::mkfifo((home + "/fifo").c_str(), 0600) != 0);
        check("keeps a cache", opens(home + "/.cache/x", O_CREAT | O_WRONLY));
        check("reads the system's files", opens("/usr/bin/env", O_RDONLY) && opens("/etc/passwd", O_RDONLY));
        check("no other folder", !opens(other + "/secret", O_RDONLY) && !opens(other, O_RDONLY | O_DIRECTORY) && !opens("/tmp", O_RDONLY | O_DIRECTORY));
        check("nothing new elsewhere", !opens("/tmp/confine-new", O_CREAT | O_WRONLY) && !opens("/dev/shm/confine-new", O_CREAT | O_WRONLY));
        check("no other process's /proc", !opens("/proc/" + std::to_string(parent) + "/environ", O_RDONLY) && !opens("/proc/" + std::to_string(parent) + "/cmdline", O_RDONLY));
        check("its own", opens("/proc/self/maps", O_RDONLY));
        check("no socket", ::socket(AF_UNIX, SOCK_STREAM, 0) < 0 && ::socket(AF_INET, SOCK_STREAM, 0) < 0 && ::socket(AF_NETLINK, SOCK_RAW, 0) < 0);
        check("no other program", ::fork() < 0 && ::vfork() < 0 && (::execl("/usr/bin/true", "true", nullptr), true));
        check("no process by clone3", ::syscall(SYS_clone3, nullptr, 0) < 0);
        check("no signal to others", ::kill(parent, 0) != 0 && ::syscall(SYS_tgkill, parent, parent, 0) != 0);
        check("no tracing", ::ptrace(PTRACE_ATTACH, parent, nullptr, nullptr) != 0);
        pthread_t t;
        check("threads", ::pthread_create(&t, nullptr, [](void *) -> void * { return nullptr; }, nullptr) == 0 && ::pthread_join(t, nullptr) == 0);
        const int m = ::memfd_create("x", 0);
        void *code = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        check("memory, and code in it", m >= 0 && ::ftruncate(m, 4096) == 0 && opens("/proc/self/fd/" + std::to_string(m), O_RDONLY) && ::mprotect(code, 4096, PROT_READ | PROT_EXEC) == 0);
        ::_exit(fails != 0);
    }
    int st = 0;
    ::waitpid(c, &st, 0);
    check("it ran to its end", WIFEXITED(st) && WEXITSTATUS(st) == 0);
    if (std::system(("rm -rf '" + d + "'").c_str()) != 0) return 2;
    return fails != 0;
}
