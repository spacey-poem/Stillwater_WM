// stillwater-wasm-compiler: compiles plugins' WebAssembly ahead of time, so that starting an app
// doesn't (docs/plugins.md, "Compiled plugins"). systemd starts one per connection on
// /run/stillwater-wasm.sock, as the account stillwater-wasm, with the connection as stdin/stdout:
//
//   COMPILE <bytes>\n<the wasm>   ->   OK <file name>\n   or   ERR <why>\n
//
// The result goes to /var/cache/stillwater-wasm/<SHA-256 of the engine and the wasm>.cwasm, which
// everybody reads and only this account writes. A compiled plugin is native code that
// stillwater-app runs, so what makes the file worth trusting is all here:
//
//   - Compiled code is never taken from a client, only wasm. Who asks doesn't matter: anyone can
//     have their own wasm compiled, under the name that wasm has, and nothing else.
//   - The compiler reads hostile input, so it runs in a worker: a forked process that can read its
//     input (already in memory), write to one pipe and compute; a seccomp filter refuses the rest
//     (files, sockets, programs, other processes), and time and CPU are limited.
//   - This process, not the worker, works out the name and writes the file. A worker taken over by
//     a wasm can only spoil the entry of that same wasm.
//
//   stillwater-wasm-compiler [--lib libstillwater_wasm.so] [--cache DIR]   (the tests' options)
#include "stillwater/swr.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <sched.h>
#include <string>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr size_t kMaxWasm = 32u << 20;
constexpr size_t kMaxOutput = 256u << 20;
constexpr uint64_t kMaxCache = 2048ull << 20;
constexpr int kReadMs = 10000;      // the whole request
constexpr int kCompileMs = 60000;   // the worker, by the clock
constexpr rlim_t kCompileCpu = 120; // and in CPU seconds, over its threads

int64_t nowMs() {
    timespec t{};
    ::clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

int answer(const std::string &line) {
    std::string out = line.substr(0, 400);
    for (char &c : out)
        if (c == '\n') c = ' ';
    out += '\n';
    (void)!::write(STDOUT_FILENO, out.data(), out.size());
    return line.rfind("OK", 0) == 0 ? 0 : 1;
}
int refuse(const std::string &why) {
    std::fprintf(stderr, "%s\n", why.c_str());
    return answer("ERR " + why);
}

// Up to `n` bytes before `until`; what came (short: the end, an error or too slow).
size_t readSome(int fd, char *to, size_t n, int64_t until) {
    size_t got = 0;
    while (got < n) {
        pollfd p{fd, POLLIN, 0};
        const int64_t left = until - nowMs();
        if (left <= 0) break;
        const int r = ::poll(&p, 1, int(left));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        const ssize_t k = ::read(fd, to + got, n - got);
        if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (k <= 0) break;
        got += size_t(k);
    }
    return got;
}

bool readRequest(std::string &wasm, std::string &why) {
    const int64_t until = nowMs() + kReadMs;
    std::string head;
    char c;
    while (head.size() < 32 && readSome(STDIN_FILENO, &c, 1, until) == 1 && c != '\n') head += c;
    size_t n = 0;
    if (head.rfind("COMPILE ", 0) != 0 || head.size() < 9 || head.size() > 18 ||
        head.find_first_not_of("0123456789", 8) != std::string::npos || (n = std::stoul(head.substr(8))) == 0) {
        why = "bad request";
        return false;
    }
    if (n > kMaxWasm) {
        why = "too large";
        return false;
    }
    wasm.resize(n);
    if (readSome(STDIN_FILENO, wasm.data(), n, until) != n) {
        why = "the request ended early";
        return false;
    }
    return true;
}

// ---- the worker ----

// What a compile needs: memory, threads of its own, its pipe. Everything else fails with EPERM (a
// library that only looks something up goes on without it).
bool confine() {
#if defined(__x86_64__)
    constexpr uint32_t kArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    constexpr uint32_t kArch = AUDIT_ARCH_AARCH64;
#else
#error "add this architecture's AUDIT_ARCH"
#endif
    static const int allowed[] = {
        SYS_read, SYS_write, SYS_writev, SYS_close, SYS_mmap, SYS_munmap, SYS_mprotect, SYS_mremap, SYS_madvise,
        SYS_brk, SYS_futex, SYS_sched_yield, SYS_sched_getaffinity, SYS_getrandom, SYS_clock_gettime,
        SYS_clock_nanosleep, SYS_nanosleep, SYS_rt_sigaction, SYS_rt_sigprocmask, SYS_rt_sigreturn, SYS_sigaltstack,
        SYS_exit, SYS_exit_group, SYS_gettid, SYS_getpid, SYS_set_robust_list, SYS_set_tid_address, SYS_rseq,
        SYS_membarrier, SYS_restart_syscall,
#ifdef SYS_poll
        SYS_poll,
#endif
        SYS_ppoll,
    };
    std::vector<sock_filter> f;
    auto op = [&](uint16_t code, uint32_t k, uint8_t jt = 0, uint8_t jf = 0) { f.push_back({code, jt, jf, k}); };
    auto ret = [&](uint32_t what) { op(BPF_RET | BPF_K, what); };
    auto load = [&](size_t off) { op(BPF_LD | BPF_W | BPF_ABS, uint32_t(off)); };
    auto arg = [](int i) { return offsetof(seccomp_data, args) + size_t(i) * 8; };  // its low half (little endian)
    load(offsetof(seccomp_data, arch));
    op(BPF_JMP | BPF_JEQ | BPF_K, kArch, 1, 0);
    ret(SECCOMP_RET_KILL_PROCESS);
    load(offsetof(seccomp_data, nr));
    for (int nr : allowed) {
        op(BPF_JMP | BPF_JEQ | BPF_K, uint32_t(nr), 0, 1);
        ret(SECCOMP_RET_ALLOW);
    }
    // clone3's flags are out of a filter's reach: without it, glibc uses clone, for threads only.
    op(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone3, 0, 1);
    ret(SECCOMP_RET_ERRNO | ENOSYS);
    op(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone, 0, 4);
    load(arg(0));
    op(BPF_JMP | BPF_JSET | BPF_K, CLONE_THREAD, 0, 1);
    ret(SECCOMP_RET_ALLOW);
    ret(SECCOMP_RET_ERRNO | EPERM);
    op(BPF_JMP | BPF_JEQ | BPF_K, SYS_tgkill, 0, 4);  // abort(), itself only
    load(arg(0));
    op(BPF_JMP | BPF_JEQ | BPF_K, uint32_t(::getpid()), 0, 1);
    ret(SECCOMP_RET_ALLOW);
    ret(SECCOMP_RET_ERRNO | EPERM);
    op(BPF_JMP | BPF_JEQ | BPF_K, SYS_prctl, 0, 4);  // a thread's name
    load(arg(0));
    op(BPF_JMP | BPF_JEQ | BPF_K, PR_SET_NAME, 0, 1);
    ret(SECCOMP_RET_ALLOW);
    ret(SECCOMP_RET_ERRNO | EPERM);
    ret(SECCOMP_RET_ERRNO | EPERM);
    const sock_fprog prog{static_cast<unsigned short>(f.size()), f.data()};
    return ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) == 0;
}

bool writeAll(int fd, const void *data, size_t n) {
    const char *p = static_cast<const char *>(data);
    while (n > 0) {
        const ssize_t k = ::write(fd, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        p += k;
        n -= size_t(k);
    }
    return true;
}

// Waits for the go-ahead on stdin, compiles, writes one status byte and the result to stdout.
[[noreturn]] void worker(const std::string &wasm, decltype(&swr_compile) compile, pid_t parent) {
    ::prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (::getppid() != parent) ::_exit(3);
    if (::syscall(SYS_close_range, 3u, UINT_MAX, 0u) != 0) ::_exit(3);
    const rlimit cpu{kCompileCpu, kCompileCpu}, none{0, 0};
    ::setrlimit(RLIMIT_CPU, &cpu);
    ::setrlimit(RLIMIT_CORE, &none);
    if (!confine()) ::_exit(3);
    char go = 0;
    if (::read(STDIN_FILENO, &go, 1) != 1) ::_exit(0);
    swr_buf out{};
    const bool ok = compile({reinterpret_cast<const uint8_t *>(wasm.data()), wasm.size()}, &out) == SWR_OK;
    const char status = ok ? 1 : 0;
    ::_exit(writeAll(STDOUT_FILENO, &status, 1) && writeAll(STDOUT_FILENO, out.ptr, out.len) ? 0 : 3);
}

struct Worker {
    pid_t pid = -1;
    int go = -1, from = -1;
    ~Worker() { end(); }
    void end() {
        if (go >= 0) ::close(go);
        if (from >= 0) ::close(from);
        go = from = -1;
        if (pid > 0) {
            ::kill(pid, SIGKILL);
            while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
        }
        pid = -1;
    }
};

// Forked before the runtime is used here: its engine starts a thread, and only one is copied.
bool startWorker(Worker &w, const std::string &wasm, decltype(&swr_compile) compile) {
    int in[2], out[2];
    if (::pipe2(in, O_CLOEXEC) != 0) return false;
    if (::pipe2(out, O_CLOEXEC) != 0) {
        ::close(in[0]), ::close(in[1]);
        return false;
    }
    const pid_t parent = ::getpid();
    w.pid = ::fork();
    if (w.pid == 0) {
        // Its stdin and stdout replace the client's connection. stderr goes nowhere: a worker that
        // was taken over has nothing to say in the journal.
        const int null = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (null < 0 || ::dup2(in[0], STDIN_FILENO) < 0 || ::dup2(out[1], STDOUT_FILENO) < 0 || ::dup2(null, STDERR_FILENO) < 0) ::_exit(3);
        worker(wasm, compile, parent);
    }
    ::close(in[0]), ::close(out[1]);
    w.go = in[1], w.from = out[0];
    return w.pid > 0;
}

// ---- the cache ----

bool isEntryName(const std::string &n) {
    return n.size() == 70 && n.compare(64, 6, ".cwasm") == 0 && n.find_first_not_of("0123456789abcdef") == 64;
}

// Least recently used first (access times are coarse under relatime: a day, which is enough), until
// `need` more bytes fit. A program that has one mapped keeps it.
void makeRoom(const std::string &dir, uint64_t need) {
    struct Entry {
        std::string path;
        uint64_t size;
        time_t used;
    };
    std::vector<Entry> all;
    uint64_t total = need;
    DIR *d = ::opendir(dir.c_str());
    if (!d) return;
    const time_t now = ::time(nullptr);
    while (const dirent *e = ::readdir(d)) {
        const std::string name = e->d_name, path = dir + "/" + name;
        struct stat st {};
        if (name == "." || name == ".." || ::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (!isEntryName(name)) {  // left by one that was stopped while writing
            if (now - st.st_mtime > 3600) ::unlink(path.c_str());
            continue;
        }
        all.push_back({path, uint64_t(st.st_size), std::max(st.st_atime, st.st_mtime)});
        total += uint64_t(st.st_size);
    }
    ::closedir(d);
    std::sort(all.begin(), all.end(), [](const Entry &a, const Entry &b) { return a.used < b.used; });
    for (const Entry &e : all) {
        if (total <= kMaxCache) break;
        if (::unlink(e.path.c_str()) == 0) total -= e.size;
    }
}

// Whole or not at all: readers map it, and a short file would fault in them.
bool store(const std::string &dir, const std::string &name, const std::string &data) {
    std::string tmp = dir + "/.new-XXXXXX";
    const int fd = ::mkostemp(tmp.data(), O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = writeAll(fd, data.data(), data.size()) && ::fchmod(fd, 0644) == 0 && ::fsync(fd) == 0;
    ok = ::close(fd) == 0 && ok;
    ok = ok && ::rename(tmp.c_str(), (dir + "/" + name).c_str()) == 0;
    if (!ok) ::unlink(tmp.c_str());
    return ok;
}

}  // namespace

int main(int argc, char **argv) {
    std::string lib = STILLWATER_WASM_LIBRARY, cache = "/var/cache/stillwater-wasm";
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--lib")) lib = argv[i + 1];
        else if (!std::strcmp(argv[i], "--cache")) cache = argv[i + 1];
    }
    std::signal(SIGPIPE, SIG_IGN);
    ::umask(022);
    ::prctl(PR_SET_DUMPABLE, 0);  // the worker has this account too

    std::string wasm, why;
    if (!readRequest(wasm, why)) return refuse(why);

    void *dl = ::dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!dl) return refuse(std::string("no runtime: ") + ::dlerror());
    const auto compile = reinterpret_cast<decltype(&swr_compile)>(::dlsym(dl, "swr_compile"));
    const auto nameOf = reinterpret_cast<decltype(&swr_compile_name)>(::dlsym(dl, "swr_compile_name"));
    if (!compile || !nameOf) return refuse("the runtime is another version");

    Worker w;
    if (!startWorker(w, wasm, compile)) return refuse("can't start a worker");

    swr_buf nb{};
    const bool named = nameOf({reinterpret_cast<const uint8_t *>(wasm.data()), wasm.size()}, &nb) == SWR_OK;
    const std::string name(nb.ptr ? nb.ptr : "", nb.len);
    if (!named || !isEntryName(name)) return refuse("no name: " + name);
    struct stat st {};
    if (::stat((cache + "/" + name).c_str(), &st) == 0) return answer("OK " + name);

    if (!writeAll(w.go, "g", 1)) return refuse("the worker didn't start");
    const int64_t until = nowMs() + kCompileMs;
    std::string out;
    std::vector<char> chunk(1 << 20);
    char status = 2;
    if (readSome(w.from, &status, 1, until) != 1) return refuse("the compiler stopped (too slow, or it crashed)");
    for (;;) {
        const size_t n = readSome(w.from, chunk.data(), chunk.size(), until);
        out.append(chunk.data(), n);
        if (out.size() > kMaxOutput) return refuse("the compiled plugin is too large");
        if (n < chunk.size()) break;
    }
    int ended = -1;  // a result cut short (the clock, the CPU limit) isn't one
    const int64_t grace = nowMs() + 2000;
    while (::waitpid(w.pid, &ended, WNOHANG) == 0) {
        if (nowMs() > grace) return refuse("the compiler was stopped (too slow)");
        ::usleep(2000);
    }
    w.pid = -1;
    if (!WIFEXITED(ended) || WEXITSTATUS(ended) != 0) return refuse("the compiler failed");
    if (status != 1) {
        for (char &c : out)
            if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) c = ' ';
        return refuse("not compiled: " + out.substr(0, 300));
    }
    makeRoom(cache, out.size());
    if (!store(cache, name, out)) return refuse(std::string("can't write the cache: ") + std::strerror(errno));
    return answer("OK " + name);
}
