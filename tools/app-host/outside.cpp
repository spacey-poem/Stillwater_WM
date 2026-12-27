#include "outside.hpp"

#include "net.hpp"
#include "plugins/storage_client.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <iostream>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <netinet/in.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace swapp {

namespace plugins = stillwater::plugins;
namespace net = stillwater::net;

namespace {

// ---- the starter ----

constexpr size_t kMaxAsk = 100000;

bool startable(const std::vector<std::string> &a, const std::vector<std::string> &helpers) {
    if (a.empty()) return false;
    if (a[0] == "xdg-open" || a[0] == "gtk-launch") return a.size() == 2;
    return a[0] == "python3" && a.size() > 1 && !a[1].empty() && std::find(helpers.begin(), helpers.end(), a[1]) != helpers.end();
}

pid_t launch(const std::vector<std::string> &argv, int out) {
    std::vector<char *> a;
    for (const auto &s : argv) a.push_back(const_cast<char *>(s.c_str()));
    a.push_back(nullptr);
    int failed[2];
    if (::pipe2(failed, O_CLOEXEC) != 0) return -errno;
    const pid_t pid = ::fork();
    if (pid < 0) {
        const int e = errno;
        ::close(failed[0]), ::close(failed[1]);
        return -e;
    }
    if (pid == 0) {
        if (out >= 0) ::dup2(out, STDOUT_FILENO);
        std::signal(SIGCHLD, SIG_DFL);
        std::signal(SIGPIPE, SIG_DFL);
        ::execvp(a[0], a.data());
        const int e = errno;
        [[maybe_unused]] const ssize_t n = ::write(failed[1], &e, sizeof e);
        ::_exit(127);
    }
    ::close(failed[1]);
    int e = 0;
    ssize_t n;
    do n = ::read(failed[0], &e, sizeof e);
    while (n < 0 && errno == EINTR);
    ::close(failed[0]);
    return n == ssize_t(sizeof e) ? -e : pid;
}

[[noreturn]] void starterMain(int sock, const std::vector<std::string> &helpers) {
    ::prctl(PR_SET_NAME, "sw-app-starter");
    std::signal(SIGCHLD, SIG_IGN);
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGUSR1, SIG_IGN);  // the app's own (its end)
    // Whoever reads the app's output waits for its end, not for this one's.
    if (const int null = ::open("/dev/null", O_RDWR | O_CLOEXEC); null >= 0) ::dup2(null, STDIN_FILENO), ::dup2(null, STDOUT_FILENO), ::close(null);
    std::string buf(kMaxAsk, '\0');
    for (;;) {
        iovec io{buf.data(), buf.size()};
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))];
        msghdr m{};
        m.msg_iov = &io, m.msg_iovlen = 1, m.msg_control = ctl, m.msg_controllen = sizeof ctl;
        const ssize_t n = ::recvmsg(sock, &m, MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ::_exit(0);  // the app is gone
        int out = -1;
        if (const cmsghdr *c = CMSG_FIRSTHDR(&m); c && c->cmsg_type == SCM_RIGHTS) std::memcpy(&out, CMSG_DATA(c), sizeof out);
        std::vector<std::string> argv;
        for (size_t at = 0; at < size_t(n);) {  // each ends with a 0
            const size_t end = std::min(buf.find('\0', at), size_t(n));
            argv.push_back(buf.substr(at, end - at));
            at = end + 1;
        }
        const int32_t pid = (m.msg_flags & MSG_TRUNC) || !startable(argv, helpers) ? -EPERM : launch(argv, out);
        if (out >= 0) ::close(out);
        if (::send(sock, &pid, sizeof pid, MSG_NOSIGNAL) != ssize_t(sizeof pid)) ::_exit(0);
    }
}

// ---- the kernel's part ----

// (linux/landlock.h of the build may be older than its network rules.)
struct LandlockAttr { uint64_t fs, net; };
struct LandlockPort { uint64_t allowed, port; };
constexpr uint64_t kBindTcp = 1, kConnectTcp = 2;
constexpr int kRulePort = 2;
constexpr uint32_t kLandlockVersion = 1;

// TCP to `port` of any address and no listening. (An address can't be named: the port is a random one of this start.)
std::string connectOnlyTo(uint16_t port) {
    const long abi = ::syscall(SYS_landlock_create_ruleset, nullptr, 0, kLandlockVersion);
    if (abi < 4) return "this kernel's Landlock has no rules for connections";
    const LandlockAttr attr{0, kBindTcp | kConnectTcp};
    const int rules = int(::syscall(SYS_landlock_create_ruleset, &attr, sizeof attr, 0));
    if (rules < 0) return std::string("landlock: ") + std::strerror(errno);
    const LandlockPort p{kConnectTcp, port};
    const bool ok = ::syscall(SYS_landlock_add_rule, rules, kRulePort, &p, 0) == 0 && ::syscall(SYS_landlock_restrict_self, rules, 0) == 0;
    const std::string why = ok ? "" : std::string("landlock: ") + std::strerror(errno);
    ::close(rules);
    return why;
}

// Sockets: Unix ones, netlink (what the machine's interfaces are), and TCP where `tcp`. Nothing that goes around that: other
// protocols that carry TCP (MPTCP), data sent along with the first packet (no connect() for Landlock to see), io_uring, other
// processes' sockets.
std::string onlySockets(bool tcp) {
#if defined(__x86_64__)
    constexpr uint32_t kArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    constexpr uint32_t kArch = AUDIT_ARCH_AARCH64;
#else
    return "no list of system calls for this machine";
#endif
    std::vector<sock_filter> f;
    const auto st = [&](uint16_t code, uint32_t k) { f.push_back(BPF_STMT(code, k)); };
    const auto load = [&](size_t at) { st(BPF_LD | BPF_W | BPF_ABS, uint32_t(at)); };
    const auto arg = [&](int i) { load(offsetof(seccomp_data, args) + size_t(i) * 8); };  // its low half (little endian)
    const auto jump = [&](uint16_t op, uint32_t k, uint8_t yes, uint8_t no) { f.push_back(BPF_JUMP(uint16_t(BPF_JMP | op | BPF_K), k, yes, no)); };
    const auto ret = [&](uint32_t what) { st(BPF_RET | BPF_K, what); };
    const auto refuse = [&](int e) { ret(SECCOMP_RET_ERRNO | uint32_t(e)); };
    load(offsetof(seccomp_data, arch));
    jump(BPF_JEQ, kArch, 1, 0);
    refuse(ENOSYS);
    load(offsetof(seccomp_data, nr));
#if defined(__x86_64__)
    jump(BPF_JGE, 0x40000000u, 0, 1);  // x32's numbers
    refuse(ENOSYS);
#endif
    for (const long n : {long(SYS_io_uring_setup), long(SYS_ptrace), long(SYS_process_vm_readv), long(SYS_process_vm_writev), long(SYS_pidfd_getfd)}) {
        jump(BPF_JEQ, uint32_t(n), 0, 1);
        refuse(n == SYS_io_uring_setup ? ENOSYS : EPERM);
    }
    for (const auto &[n, flags] : {std::pair{long(SYS_sendto), 3}, std::pair{long(SYS_sendmsg), 2}, std::pair{long(SYS_sendmmsg), 3}}) {
        jump(BPF_JEQ, uint32_t(n), 0, 4);
        arg(flags);
        jump(BPF_JSET, MSG_FASTOPEN, 0, 1);
        refuse(EOPNOTSUPP);
        ret(SECCOMP_RET_ALLOW);
    }
    jump(BPF_JEQ, SYS_socket, 1, 0);
    ret(SECCOMP_RET_ALLOW);
    arg(0);
    jump(BPF_JEQ, AF_UNIX, 0, 1);
    ret(SECCOMP_RET_ALLOW);
    jump(BPF_JEQ, AF_NETLINK, 0, 1);
    ret(SECCOMP_RET_ALLOW);
    if (tcp) {
        jump(BPF_JEQ, AF_INET, 2, 0);
        jump(BPF_JEQ, AF_INET6, 1, 0);
        refuse(EAFNOSUPPORT);
        arg(1);
        st(BPF_ALU | BPF_AND | BPF_K, 0xf);  // without SOCK_CLOEXEC, SOCK_NONBLOCK
        jump(BPF_JEQ, SOCK_STREAM, 1, 0);
        refuse(EACCES);
        arg(2);
        jump(BPF_JEQ, 0, 1, 0);
        jump(BPF_JEQ, IPPROTO_TCP, 0, 1);
        ret(SECCOMP_RET_ALLOW);
        refuse(EACCES);
    } else {
        refuse(EAFNOSUPPORT);
    }
    const sock_fprog p{static_cast<unsigned short>(f.size()), f.data()};
    return ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &p) == 0 ? "" : std::string("seccomp: ") + std::strerror(errno);
}

int threads() {
    int n = 0;
    if (DIR *d = ::opendir("/proc/self/task")) {
        while (const dirent *e = ::readdir(d)) n += e->d_name[0] != '.';
        ::closedir(d);
    }
    return n;
}

}  // namespace

Outside::Outside(const plugins::Manifest &m, uint32_t perms) : id_(m.id), sockets_(perms & plugins::PermSockets) {
    if (perms & plugins::PermNet) {
        plugins::EnabledList list;
        list.load();
        hosts_ = list.hosts(m);
    }
    const std::vector<std::string> helpers = {resolverHelper(), extractHelper()};
    int s[2];
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, s) == 0) {
        const pid_t pid = ::fork();
        if (pid == 0) {
            ::close(s[0]);
            starterMain(s[1], helpers);
        }
        ::close(s[1]);
        if (pid > 0) starter_ = s[0];
        else ::close(s[0]);
    }
    if ((perms & plugins::PermMedia) && net::brokered()) {
        proxy_ = std::make_unique<net::Proxy>(
            [this](bool https, const std::string &host, uint16_t port, net::App &app, std::string &why) { return allowed(https, host, port, app, why); },
            [id = m.id](const std::string &what) { std::cerr << "stillwater-app[" + id + "] warn: stream refused: " + what + "\n"; });
        for (const char *v : {"no_proxy", "NO_PROXY", "http_proxy", "https_proxy", "all_proxy"}) ::unsetenv(v);  // FFmpeg reads them itself
    }
}

Outside::~Outside() {
    proxy_.reset();  // its threads ask allowed()
    if (starter_ >= 0) ::close(starter_);
}

std::string Outside::confine() {
    std::string why;
    if ((!hosts_.empty() || sockets_) && !net::brokered()) {
        why = "connects by itself: the network service isn't installed";
    } else if (threads() != 1) {
        why = "not confined: threads run already";
    } else if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        why = "not confined: no_new_privs";
    } else {
        const uint16_t port = proxy_ ? proxy_->port() : 0;
        const std::string a = port ? connectOnlyTo(port) : std::string(), b = onlySockets(port != 0);
        if (!a.empty() || !b.empty()) why = "not fully confined: " + a + (a.empty() || b.empty() ? "" : "; ") + b;
        else why = hosts_.empty() && !sockets_ ? "none" : "through the network service only";
    }
    if (proxy_) proxy_->start();
    return why;
}

net::App Outside::as(const plugins::NetRule &rule) const { return {id_, rule.text, stillwater::storage::passText()}; }

bool Outside::allowed(bool https, const std::string &host, uint16_t port, net::App &app, std::string &why) const {
    if (const plugins::NetRule *r = plugins::netAllowed(hosts_, https ? "https" : "http", host, port)) return app = as(*r), true;
    if (https) {
        const std::string at = host + ":" + std::to_string(port);
        std::lock_guard l(mu_);
        plugins::NetRule r;
        // (An internet name's rule: never the local network.)
        if (found_.count(at) && plugins::parseNetRule("https://" + at, r, why) && !r.local) return app = as(r), true;
    }
    return why = "not on the plugin's list", false;
}

bool Outside::streamAllowed(const std::string &url, std::string &why) const {
    if (!proxy_) return true;
    std::string scheme, host;
    uint16_t port = 0;
    net::App app;
    if (!splitNetUrl(url, scheme, host, port, why)) return false;
    if (allowed(scheme == "https", host, port, app, why)) return true;
    return why = host + " is " + why, false;
}

void Outside::found(const std::string &url) {
    std::string scheme, host, why;
    uint16_t port = 0;
    if (!splitNetUrl(url, scheme, host, port, why) || scheme != "https") return;
    std::lock_guard l(mu_);
    if (found_.size() < 1000) found_.insert(host + ":" + std::to_string(port));
}

pid_t Outside::start(const std::vector<std::string> &argv, int out, std::string &why) {
    std::string ask;
    for (const auto &s : argv) ask += s, ask += '\0';
    iovec io{ask.data(), ask.size()};
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
    msghdr m{};
    m.msg_iov = &io, m.msg_iovlen = 1;
    if (out >= 0) {
        m.msg_control = ctl, m.msg_controllen = sizeof ctl;
        cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(c), &out, sizeof out);
    }
    int32_t pid = -EPIPE;
    if (ask.size() >= kMaxAsk) pid = -E2BIG;
    else if (starter_ >= 0 && ::sendmsg(starter_, &m, MSG_NOSIGNAL) == ssize_t(ask.size())) {
        ssize_t n;
        do n = ::recv(starter_, &pid, sizeof pid, 0);
        while (n < 0 && errno == EINTR);
        if (n != ssize_t(sizeof pid)) pid = -EPIPE;
    }
    if (pid > 0) return pid;
    why = (argv.empty() ? std::string("?") : argv[0]) + ": " + std::strerror(-pid);
    return -1;
}

}  // namespace swapp
