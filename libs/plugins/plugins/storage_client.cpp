#include "storage_client.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace stillwater::storage {

namespace {

const char *devDir() {
    const char *d = std::getenv("STILLWATER_STORAGE_DIR");
    return d && *d == '/' ? d : nullptr;
}

bool validAppId(const std::string &id) {
    if (id.empty() || id.size() > 100 || id[0] == '.' || id[0] == '-' || id.find("..") != std::string::npos) return false;
    for (char c : id)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'))
            return false;
    return true;
}

void cleanse(std::string &s) {
    volatile char *p = s.data();
    for (size_t i = 0; i < s.size(); ++i) p[i] = 0;
    s.clear();
}

std::string pass, publisher;

// The lines after the verb's: who asks, for whom.
std::string credentials(const std::string *signer = nullptr) { return pass + "\n" + (signer ? *signer : publisher) + "\n"; }

constexpr const char *kPassFd = "STILLWATER_STORAGE_PASS_FD";
bool readPass() {  // false: this isn't the second run
    const char *v = std::getenv(kPassFd);
    if (!v) return false;
    const int fd = std::atoi(v);
    ::unsetenv(kPassFd);  // not for what this program starts
    if (fd <= 2) return true;
    char buf[256];
    const ssize_t n = ::read(fd, buf, sizeof buf);
    ::close(fd);
    if (n > 0) pass.assign(buf, size_t(n));
    volatile char *vp = buf;
    for (size_t i = 0; i < sizeof buf; ++i) vp[i] = 0;
    return true;
}

}  // namespace

void takePass() { readPass(); }

const std::string &passText() { return pass; }

void setPublisher(std::string key) { publisher = std::move(key); }

void becomeTrusted(const char *role, int argc, char **argv) {
    if (readPass()) {
        if (!pass.empty()) ::prctl(PR_SET_DUMPABLE, 0);  // as it is already, from a file nobody may read
        return;
    }
    // <prefix>/bin/<this> -> <prefix>/libexec/stillwater/stillwater-storage-pass
    char exe[4096];
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return;
    std::string prefix(exe, size_t(n));
    for (int i = 0; i < 2; ++i) {
        const size_t slash = prefix.rfind('/');
        if (slash == std::string::npos) return;
        if (i == 1 && prefix.substr(slash) != "/bin") return;
        prefix.resize(slash);
    }
    const std::string helper = prefix + "/libexec/stillwater/stillwater-storage-pass";
    if (::access(helper.c_str(), X_OK) != 0) return;
    std::vector<char *> args{const_cast<char *>(helper.c_str()), const_cast<char *>(role)};
    for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
    args.push_back(nullptr);
    ::execv(helper.c_str(), args.data());  // failed: on without storage
}

std::string socketPath() {
    const char *s = std::getenv("STILLWATER_STORAGED_SOCKET");
    return s && *s == '/' ? s : "/run/stillwater-storaged.sock";
}

std::string request(const std::string &req, int *fdOut, int timeoutMs) {
    if (fdOut) *fdOut = -1;
    const std::string path = socketPath();
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return {};
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return {};
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
        ::close(fd);
        return {};
    }
    size_t off = 0;
    while (off < req.size()) {
        const ssize_t n = ::send(fd, req.data() + off, req.size() - off, MSG_NOSIGNAL);
        if (n <= 0) break;
        off += size_t(n);
    }
    ::shutdown(fd, SHUT_WR);
    std::string reply;
    pollfd pf{fd, POLLIN, 0};
    while (reply.find('\n') == std::string::npos && ::poll(&pf, 1, timeoutMs) > 0) {
        char buf[512];
        iovec iov{buf, sizeof buf};
        alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int))];
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = ctrl;
        mh.msg_controllen = sizeof ctrl;
        const ssize_t n = ::recvmsg(fd, &mh, MSG_CMSG_CLOEXEC);
        if (n <= 0) break;
        for (cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
            int got = -1;
            std::memcpy(&got, CMSG_DATA(c), sizeof got);
            if (fdOut && *fdOut < 0) *fdOut = got;
            else ::close(got);
        }
        reply.append(buf, size_t(n));
    }
    ::close(fd);
    if (const size_t e = reply.find('\n'); e != std::string::npos) reply.resize(e);
    if (reply.rfind("OK", 0) != 0 && fdOut && *fdOut >= 0) ::close(*fdOut), *fdOut = -1;
    return reply;
}

int openApp(const std::string &appId, std::string &why) {
    if (!validAppId(appId)) {
        why = "bad app id";
        return -1;
    }
    if (const char *dir = devDir()) {
        const std::string p = std::string(dir) + "/" + appId;
        ::mkdir(dir, 0700);
        ::mkdir(p.c_str(), 0700);
        const int fd = ::open(p.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) why = std::strerror(errno);
        return fd;
    }
    int fd = -1;
    const std::string reply = request("OPEN " + appId + "\n" + credentials(), &fd);
    if (reply.empty()) why = "encrypted storage isn't set up (system/storage/install.sh)";
    else if (fd < 0) why = reply.rfind("ERR ", 0) == 0 ? reply.substr(4) : "no folder came back";
    return fd;
}

bool kvKey(const std::string &appId, bool confined, unsigned char out[32], std::string &why, const std::string *signer, int timeoutMs) {
    if (!validAppId(appId)) {
        why = "bad app id";
        return false;
    }
    const char *cls = confined ? "confined" : "connected";
    if (const char *dir = devDir()) {
        // Development/probe mode only (NOT secure at rest; mirrors plain folder devDir()).
        ::mkdir(dir, 0700);
        const std::string path = std::string(dir) + "/.kv-" + cls + "-" + appId + ".key";
        const int rfd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (rfd >= 0) {
            const ssize_t n = ::read(rfd, out, 32);
            ::close(rfd);
            if (n == 32) return true;
        }
        size_t got = 0;
        while (got < 32) {
            const ssize_t n = ::getrandom(out + got, 32 - got, 0);
            if (n <= 0) {
                why = "no random bytes";
                return false;
            }
            got += size_t(n);
        }
        const int wfd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (wfd < 0 || ::fchmod(wfd, 0600) != 0 || ::write(wfd, out, 32) != 32) {
            if (wfd >= 0) ::close(wfd);
            ::unlink(path.c_str());
            why = "can't save dev KV key";
            return false;
        }
        ::close(wfd);
        return true;
    }
    std::string reply = request("KV-KEY " + appId + "\n" + credentials(signer) + cls + "\n", nullptr, timeoutMs);
    auto clearReply = [&] { cleanse(reply); };
    if (reply.empty()) {
        why = "encrypted storage isn't set up (system/storage/install.sh)";
        return false;
    }
    if (reply.rfind("OK ", 0) != 0 || reply.size() != 3 + 64) {
        why = reply.rfind("ERR ", 0) == 0 ? reply.substr(4) : "bad KV key reply";
        clearReply();
        return false;
    }
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        return -1;
    };
    for (size_t i = 0; i < 32; ++i) {
        const int hi = nib(reply[3 + 2 * i]), lo = nib(reply[3 + 2 * i + 1]);
        if (hi < 0 || lo < 0) {
            volatile unsigned char *p = out;
            for (size_t j = 0; j < 32; ++j) p[j] = 0;
            why = "bad KV key hex";
            clearReply();
            return false;
        }
        out[i] = static_cast<unsigned char>((hi << 4) | lo);
    }
    clearReply();
    return true;
}

std::vector<std::string> listApps(std::string &why) {
    std::vector<std::string> out;
    if (const char *dir = devDir()) {
        // Development folders: whatever is in it.
        if (DIR *d = ::opendir(dir)) {
            while (dirent *e = ::readdir(d))
                if (e->d_name[0] != '.' && validAppId(e->d_name)) out.push_back(e->d_name);
            ::closedir(d);
        }
        return out;
    }
    const std::string reply = request("LIST\n" + credentials());
    if (reply.empty()) {
        why = "encrypted storage isn't set up";
        return out;
    }
    if (reply.rfind("OK", 0) != 0) {
        why = reply.rfind("ERR ", 0) == 0 ? reply.substr(4) : reply;
        return out;
    }
    for (size_t at = 2; at < reply.size();) {
        const size_t sp = reply.find(' ', at + 1);
        const std::string id = reply.substr(at + 1, sp == std::string::npos ? std::string::npos : sp - at - 1);
        if (validAppId(id)) out.push_back(id);
        if (sp == std::string::npos) break;
        at = sp;
    }
    return out;
}

State state(int *imagesOpen) {
    if (imagesOpen) *imagesOpen = 0;
    if (devDir()) return State::Unlocked;
    const std::string r = request("STATUS\n", nullptr, 3000);
    if (r.rfind("OK ", 0) != 0) return State::Missing;
    if (imagesOpen) {
        const size_t sp = r.rfind(' ');
        *imagesOpen = std::atoi(r.c_str() + sp + 1);
    }
    if (r.compare(3, 8, "unlocked") == 0) return State::Unlocked;
    if (r.compare(3, 6, "locked") == 0) return State::Locked;
    return State::Unset;
}

std::string unlock(const std::string &password) {
    std::string req = "UNLOCK\n" + password;
    const std::string r = request(req);
    cleanse(req);
    if (r.empty()) return "encrypted storage isn't set up";
    return r.rfind("OK", 0) == 0 ? "" : r.rfind("ERR ", 0) == 0 ? r.substr(4) : r;
}

}  // namespace stillwater::storage
