#include "confine.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/landlock.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sstream>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

namespace lockview {

namespace {

constexpr uint64_t kRead = LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR;
constexpr uint64_t kFile = LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE;

std::string files(const std::string &home) {
    const long abi = ::syscall(SYS_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi < 1) return "no Landlock in this kernel";
    uint64_t all = LANDLOCK_ACCESS_FS_EXECUTE | kFile | LANDLOCK_ACCESS_FS_READ_DIR | LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE |
                   LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_SOCK |
                   LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK | LANDLOCK_ACCESS_FS_MAKE_SYM;
    if (abi >= 2) all |= LANDLOCK_ACCESS_FS_REFER;
    if (abi >= 3) all |= LANDLOCK_ACCESS_FS_TRUNCATE;
    // (The kernel's newer things, sockets and signals out of here, are the system calls' below.)
    struct { uint64_t fs; } attr{all};
    const int rules = int(::syscall(SYS_landlock_create_ruleset, &attr, sizeof attr, 0));
    if (rules < 0) return std::string("landlock: ") + std::strerror(errno);
    const auto allow = [&](const std::string &path, uint64_t what) {
        const int fd = ::open(path.c_str(), O_PATH | O_CLOEXEC);
        if (fd < 0) return;
        struct stat st{};
        if (::fstat(fd, &st) == 0) {
            landlock_path_beneath_attr a{};
            a.allowed_access = what & all & (S_ISDIR(st.st_mode) ? ~uint64_t(0) : kFile | LANDLOCK_ACCESS_FS_TRUNCATE);
            a.parent_fd = fd;
            ::syscall(SYS_landlock_add_rule, rules, LANDLOCK_RULE_PATH_BENEATH, &a, 0);
        }
        ::close(fd);
    };
    for (const char *p : {"/usr", "/lib", "/lib64", "/etc", "/sys", "/proc/self", "/proc/cpuinfo", "/proc/meminfo", "/proc/stat", "/proc/driver",
                          "/var/cache/fontconfig", "/var/cache/stillwater-wasm", "/var/lib/flatpak/runtime"})
        allow(p, kRead);
    // Where this program and its libraries are, wherever it was installed.
    char self[4096];
    if (const ssize_t n = ::readlink("/proc/self/exe", self, sizeof self - 1); n > 0) {
        self[n] = 0;
        if (char *s = std::strrchr(self, '/')) *s = 0, allow(self, kRead);
    }
#ifdef MYSHELL_DEV_OVERRIDES
    if (const char *more = std::getenv("STILLWATER_LOCK_VIEW_READ")) {
        std::istringstream in(more);
        for (std::string p; std::getline(in, p, ':');)
            if (!p.empty()) allow(p, kRead);
    }
#endif
    allow(home, kRead);
    allow(home + "/.cache", all & ~uint64_t(LANDLOCK_ACCESS_FS_EXECUTE));
    for (const char *p : {"/dev/null", "/dev/zero", "/dev/urandom"}) allow(p, kFile);
    allow("/dev/dri", kFile | LANDLOCK_ACCESS_FS_READ_DIR);
    if (DIR *d = ::opendir("/dev")) {
        while (const dirent *e = ::readdir(d))
            if (std::strncmp(e->d_name, "nvidia", 6) == 0) allow(std::string("/dev/") + e->d_name, kFile | LANDLOCK_ACCESS_FS_READ_DIR);
        ::closedir(d);
    }
    const bool ok = ::syscall(SYS_landlock_restrict_self, rules, 0) == 0;
    const std::string why = ok ? "" : std::string("landlock: ") + std::strerror(errno);
    ::close(rules);
    return why;
}

std::string calls() {
#if defined(__x86_64__)
    constexpr uint32_t kArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    constexpr uint32_t kArch = AUDIT_ARCH_AARCH64;
#else
    return "no list of system calls for this machine";
#endif
    std::vector<sock_filter> f;
    const auto st = [&](uint16_t code, uint32_t k) { f.push_back(BPF_STMT(code, k)); };
    const auto jeq = [&](uint32_t k, uint8_t yes, uint8_t no) { f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, k, yes, no)); };
    constexpr uint32_t kNo = SECCOMP_RET_ERRNO | EPERM;
    st(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch));
    jeq(kArch, 1, 0);
    st(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
    st(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr));
#if defined(__x86_64__)
    // (x32's numbers.)
    f.push_back(BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1));
    st(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
#endif
    // Threads, no processes. clone3 keeps its flags in memory, where they can't be looked at: the C library then takes clone.
    jeq(SYS_clone3, 0, 1);
    st(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS);
    jeq(SYS_clone, 0, 4);
    st(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0]));
    f.push_back(BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, CLONE_THREAD, 0, 1));
    st(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    st(BPF_RET | BPF_K, kNo);
    for (const long n : {
#if defined(__x86_64__)
             long(SYS_fork), long(SYS_vfork), long(SYS_ioperm), long(SYS_iopl),
#endif
             long(SYS_execve), long(SYS_execveat), long(SYS_socket), long(SYS_socketpair), long(SYS_connect), long(SYS_bind), long(SYS_listen),
             long(SYS_accept), long(SYS_accept4), long(SYS_ptrace), long(SYS_process_vm_readv), long(SYS_process_vm_writev), long(SYS_kill),
             long(SYS_tkill), long(SYS_rt_sigqueueinfo), long(SYS_rt_tgsigqueueinfo), long(SYS_pidfd_open), long(SYS_pidfd_getfd),
             long(SYS_pidfd_send_signal), long(SYS_kcmp), long(SYS_io_uring_setup), long(SYS_io_uring_enter), long(SYS_io_uring_register),
             long(SYS_bpf), long(SYS_perf_event_open), long(SYS_userfaultfd), long(SYS_keyctl), long(SYS_add_key), long(SYS_request_key),
             long(SYS_mount), long(SYS_umount2), long(SYS_pivot_root), long(SYS_chroot), long(SYS_unshare), long(SYS_setns), long(SYS_move_mount),
             long(SYS_open_tree), long(SYS_fsopen), long(SYS_fsmount), long(SYS_name_to_handle_at), long(SYS_open_by_handle_at), long(SYS_shmget),
             long(SYS_shmat), long(SYS_msgget), long(SYS_semget), long(SYS_mq_open), long(SYS_personality), long(SYS_acct), long(SYS_syslog),
             long(SYS_init_module), long(SYS_finit_module), long(SYS_delete_module), long(SYS_kexec_load), long(SYS_reboot), long(SYS_swapon),
             long(SYS_inotify_init1), long(SYS_fanotify_init)}) {
        jeq(uint32_t(n), 0, 1);
        st(BPF_RET | BPF_K, kNo);
    }
    // A signal to a thread of its own only (abort): to nobody else's process.
    jeq(SYS_tgkill, 0, 4);
    st(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0]));
    jeq(uint32_t(::getpid()), 0, 1);
    st(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    st(BPF_RET | BPF_K, kNo);
    st(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    const sock_fprog p{static_cast<unsigned short>(f.size()), f.data()};
    return ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &p) == 0 ? "" : std::string("seccomp: ") + std::strerror(errno);
}

}  // namespace

std::string confine(const std::string &home) {
    if (home.empty() || home[0] != '/') return "no folder";
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return "no_new_privs";
    if (const std::string why = files(home); !why.empty()) return why;
    return calls();
}

}  // namespace lockview
