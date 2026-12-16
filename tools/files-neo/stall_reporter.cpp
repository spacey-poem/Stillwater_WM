// Ported from the MyShell repo's core/stallreporter.cpp (Qt taken out): records where the
// window's thread is stuck. See stall_reporter.hpp.
#include "stall_reporter.hpp"
#include "spawn.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <cxxabi.h>
#include <dlfcn.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace {

std::atomic<int64_t> g_lastTick{0};

int64_t nowMs() {
    using namespace std::chrono;
    // Monotonic: a suspend is not a stall.
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

struct Watch {
    std::string name;
    std::string dir;
    std::string eustack;
    pid_t pid;
    pid_t guiTid;
    int firstMs;
    int secondMs;
};

std::string wallTime(const char *format) {
    char buf[64];
    const time_t t = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, sizeof buf, format, &tm);
    return buf;
}

void append(const std::string &path, const std::string &text) {
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return;
    ssize_t ignored = write(fd, text.data(), text.size());
    (void)ignored;
    close(fd);
}

// eu-stack on target (a thread with only, else the whole process),
// appended to path. Bounded: a stack that can't be had in 4 s isn't
// worth the kill it would delay.
void captureStack(const Watch &w, const std::string &path, pid_t target, bool only) {
    const std::string tid = std::to_string(target);
    std::vector<const char *> argv = {w.eustack.c_str(), "-m", "-n", "96"};
    if (only) argv.push_back("-1");
    argv.push_back("-p");
    argv.push_back(tid.c_str());
    argv.push_back(nullptr);

    // Without debuginfod: fetching symbols over the network would take
    // longer than the watchdog allows.
    std::vector<char *> env;
    for (char **e = environ; e && *e; ++e)
        if (strncmp(*e, "DEBUGINFOD_URLS=", 16) != 0) env.push_back(*e);
    env.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 1, path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&actions, 1, 2);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);

    pid_t child = -1;
    const int rc = posix_spawn(&child, w.eustack.c_str(), &actions, nullptr,
                               const_cast<char *const *>(argv.data()), env.data());
    posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) {
        append(path, std::string("(eu-stack failed to start: ") + strerror(rc) + ")\n");
        return;
    }
    bool done = false;
    for (int i = 0; i < 80 && !done; ++i) {
        done = waitpid(child, nullptr, WNOHANG) == child;
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!done) {
        kill(child, SIGKILL);
        waitpid(child, nullptr, 0);
        append(path, "(eu-stack timed out)\n");
    }
    // eu-stack's attach queues a SIGSTOP on each thread; one it didn't get
    // to take back (it was killed, or the thread was inside a syscall it
    // couldn't leave) would stop the whole process once the thread came
    // out, and nothing would ever resume it. A SIGCONT discards a pending
    // stop, and resumes one already taken.
    kill(getpid(), SIGCONT);
}

std::string readSmall(const std::string &path) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    char buf[512];
    const ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return {};
    std::string s(buf, size_t(n));
    while (!s.empty() && (s.back() == '\n' || s.back() == '\0')) s.pop_back();
    return s;
}

// A C string at addr in this process, read without trusting the pointer.
std::string readString(unsigned long addr) {
    char buf[1024];
    struct iovec local{buf, sizeof buf - 1}, remote{reinterpret_cast<void *>(addr), sizeof buf - 1};
    const ssize_t n = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    if (n <= 0) return "?";
    buf[n] = 0;
    return buf;
}

// The thread's own stack, scanned: every word on it that points into
// code, named (dladdr) or as module+offset for addr2line. Crude — stale
// return addresses show up too — but it works on a thread no debugger
// can stop, and the real frames are among the first lines.
std::string scannedStack(unsigned long sp) {
    struct Range { unsigned long lo, hi, offset; std::string file; };
    std::vector<Range> code;
    if (FILE *maps = fopen("/proc/self/maps", "re")) {
        char line[1024];
        while (fgets(line, sizeof line, maps)) {
            unsigned long lo, hi, off;
            char perms[8], file[768] = "";
            if (sscanf(line, "%lx-%lx %7s %lx %*s %*s %767[^\n]", &lo, &hi, perms, &off, file) >= 4 && perms[2] == 'x')
                code.push_back({lo, hi, off, file});
        }
        fclose(maps);
    }
    unsigned long words[4096];
    struct iovec local{words, sizeof words}, remote{reinterpret_cast<void *>(sp), sizeof words};
    const ssize_t n = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    if (n <= 0) return "   (stack unreadable)\n";
    std::string out;
    int shown = 0;
    for (size_t i = 0; i < size_t(n) / sizeof(unsigned long) && shown < 60; ++i) {
        const unsigned long a = words[i];
        for (const Range &r : code) {
            if (a < r.lo || a >= r.hi) continue;
            char buf[1200];
            Dl_info info{};
            std::string name;
            if (dladdr(reinterpret_cast<void *>(a), &info) && info.dli_sname) {
                int status = 0;
                char *dm = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &status);
                name = dm && status == 0 ? dm : info.dli_sname;
                free(dm);
                if (name.size() > 140) name.resize(140);
            }
            const char *slash = strrchr(r.file.c_str(), '/');
            snprintf(buf, sizeof buf, "   %s+0x%lx %s\n", slash ? slash + 1 : r.file.c_str(), a - r.lo + r.offset, name.c_str());
            out += buf;
            ++shown;
            break;
        }
    }
    return out;
}

// What a thread is blocked on in the kernel, from /proc: the syscall, and
// the path or file it was given. eu-stack can't help there — a thread
// waiting on a FUSE daemon or a dead disk can't be stopped to be traced,
// and that's the stall most worth naming.
std::string kernelSide(pid_t tid, bool withStack = false) {
    const std::string base = "/proc/self/task/" + std::to_string(tid);
    std::string out = "   kernel: " + readSmall(base + "/wchan") + "; ";
    const std::string sc = readSmall(base + "/syscall");
    out += sc.empty() ? std::string("(no syscall)") : sc;
    unsigned long nr = 0, a[6] = {}, sp = 0;
    const int got = sscanf(sc.c_str(), "%lu %lx %lx %lx %lx %lx %lx %lx", &nr, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &sp);
    if (got >= 2) {
        int pathArg = -1, fdArg = -1;
        switch (nr) {
        case 2: case 4: case 6: case 21: case 83: case 87: case 89: case 137: case 191: case 192: case 194: case 195:
            pathArg = 0; break; // open stat lstat access mkdir unlink readlink statfs (l)getxattr (l)listxattr
        case 254: fdArg = -1; pathArg = 1; break; // inotify_add_watch
        case 257: case 258: case 262: case 263: case 267: case 269: case 332: case 439:
            pathArg = 1; fdArg = 0; break; // *at, statx: path relative to fd
        case 0: case 1: case 17: case 18: case 74: case 75: case 138: case 217: case 326:
            fdArg = 0; break; // read write pread pwrite fsync fdatasync fstatfs getdents64 copy_file_range
        default: break;
        }
        if (pathArg >= 0) out += "\n   path: " + readString(a[pathArg]);
        if (fdArg >= 0 && int(a[fdArg]) >= 0) {
            char link[1024];
            const std::string fdPath = "/proc/self/fd/" + std::to_string(int(a[fdArg]));
            const ssize_t n = readlink(fdPath.c_str(), link, sizeof link - 1);
            if (n > 0) out += "\n   fd " + std::to_string(int(a[fdArg])) + ": " + std::string(link, size_t(n));
        }
    }
    out += "\n";
    if (withStack && got == 8 && sp) out += "   stack (scanned):\n" + scannedStack(sp);
    return out;
}

// Every thread's kernel side, for the second capture.
std::string allKernelSides() {
    std::string out;
    DIR *d = opendir("/proc/self/task");
    if (!d) return out;
    while (struct dirent *e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        const pid_t tid = pid_t(atoi(e->d_name));
        const std::string name = readSmall("/proc/self/task/" + std::string(e->d_name) + "/comm");
        out += "-- thread " + std::to_string(tid) + " (" + name + ")\n" + kernelSide(tid);
    }
    closedir(d);
    return out;
}

// A thread waiting on a filesystem — a FUSE daemon, a network mount, a
// page being read in: eu-stack can't attach to it until the wait ends, so
// it would only time out.
bool fsWait(pid_t tid) {
    const std::string wchan = readSmall("/proc/self/task/" + std::to_string(tid) + "/wchan");
    for (const char *w : {"fuse", "folio_wait", "wait_on_page", "request_wait", "nfs", "rpc_wait", "io_schedule"})
        if (wchan.find(w) != std::string::npos) return true;
    return false;
}

bool anyFsWait() {
    bool found = false;
    DIR *d = opendir("/proc/self/task");
    if (!d) return false;
    while (struct dirent *e = readdir(d))
        if (e->d_name[0] != '.' && fsWait(pid_t(atoi(e->d_name)))) found = true;
    closedir(d);
    return found;
}

const char *const kFsSkip = "(eu-stack skipped: a thread is waiting on a filesystem, see kernel side above)\n";

void watch(Watch w) {
    std::string report;   // this stall's file, empty while none
    bool second = false;
    int64_t stalledSince = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const int64_t now = nowMs();
        const int64_t silent = now - g_lastTick.load(std::memory_order_relaxed);

        if (silent < 1000) {
            if (!report.empty()) {
                const std::string line = "\n== " + wallTime("%H:%M:%S") + " GUI thread back after "
                    + std::to_string(now - stalledSince) + " ms\n";
                append(report, line);
                fprintf(stderr, "[StallReporter] %s: GUI thread back after %lld ms\n",
                        w.name.c_str(), (long long)(now - stalledSince));
                report.clear();
                second = false;
            }
            continue;
        }

        if (report.empty() && silent >= w.firstMs) {
            stalledSince = now - silent;
            report = w.dir + "/" + w.name + "-" + wallTime("%Y%m%d-%H%M%S") + ".txt";
            append(report, "== " + w.name + " (pid " + std::to_string(w.pid) + ") GUI thread "
                   + std::to_string(w.guiTid) + " silent " + std::to_string(silent) + " ms at "
                   + wallTime("%H:%M:%S") + "\n== GUI thread:\n" + kernelSide(w.guiTid, true));
            fprintf(stderr, "[StallReporter] %s: GUI thread silent %lld ms, stack in %s\n",
                    w.name.c_str(), (long long)silent, report.c_str());
            if (fsWait(w.guiTid)) append(report, kFsSkip);
            else captureStack(w, report, w.guiTid, true);
        } else if (!report.empty() && !second && silent >= w.secondMs) {
            second = true;
            append(report, "\n== silent " + std::to_string(silent) + " ms at " + wallTime("%H:%M:%S")
                   + " — all threads, kernel side:\n" + allKernelSides() + "\n== all threads:\n");
            if (anyFsWait()) append(report, kFsSkip);
            else captureStack(w, report, w.pid, false);
        }
    }
}

void pruneReports(const std::string &dir) {
    namespace fs = std::filesystem;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (it->path().extension() != ".txt") continue;
        std::error_code e2;
        files.emplace_back(it->last_write_time(e2), it->path());
    }
    std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    for (size_t i = 30; i < files.size(); ++i) fs::remove(files[i].second, ec);
}

} // namespace

namespace files::stall {

void tick() { g_lastTick.store(nowMs(), std::memory_order_relaxed); }

void start(const std::string &name, int firstMs, int secondMs) {
    const std::string eustack = findExecutable("eu-stack");
    if (eustack.empty()) {
        std::fprintf(stderr, "[StallReporter] eu-stack not found (elfutils): stalls won't be recorded\n");
        return;
    }
    const char *xs = std::getenv("XDG_STATE_HOME");
    const char *home = std::getenv("HOME");
    const std::string dir = ((xs && *xs == '/') ? std::string(xs) : std::string(home ? home : "/tmp") + "/.local/state") + "/myshell/stalls";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    pruneReports(dir);
    tick();
    Watch w{name, dir, eustack, getpid(), gettid(), firstMs, secondMs};
    std::thread(watch, std::move(w)).detach();
}

}  // namespace files::stall
