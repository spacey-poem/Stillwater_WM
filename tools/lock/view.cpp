#include "view.hpp"

#include "util/account.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace lock {

namespace {
constexpr float kPingEvery = 1.0f, kAnswerWithin = 2.5f;
constexpr float kLoadWithin = 20.0f;  // compiled here the first time, on a slow machine
constexpr size_t kMostWaiting = 512;

std::string program() {
#ifdef MYSHELL_DEV_OVERRIDES
    if (const char *v = getenv("STILLWATER_LOCK_VIEW"); v && *v) return v;
#endif
    char self[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", self, sizeof self);
    if (n <= 0 || n >= static_cast<ssize_t>(sizeof self)) return {};
    const std::string s(self, static_cast<size_t>(n));
    return s.substr(0, s.rfind('/')) + "/stillwater-lock-view";
}
}  // namespace

bool View::chosen() {
    std::ifstream in(stillwater::account::configHome() + "/stillwater/lock_screen.conf");
    for (std::string line; std::getline(in, line);)
        if (line.rfind("screen=", 0) == 0 && line.size() > 7) return true;
    return false;
}

bool View::start(wl_shm *shm, const std::string &home) {
    const std::string bin = program();
    int pair[2];
    if (bin.empty() || access(bin.c_str(), X_OK) != 0 || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) return false;
    const int room = 512 * 1024;
    for (int s : pair) setsockopt(s, SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
    std::vector<std::string> env;
    for (char **e = environ; *e; ++e) {
        const std::string s = *e;
        const auto is = [&](const char *k) { return s.rfind(k, 0) == 0; };
        if (home.empty() || !(is("HOME=") || is("XDG_CONFIG_HOME=") || is("XDG_DATA_HOME=") || is("XDG_STATE_HOME=") || is("XDG_CACHE_HOME=") ||
                              is("XDG_RUNTIME_DIR=") || is("DBUS_") || is("WAYLAND_") || is("MYSHELL_WM_SOCKET=") || is("MESA_SHADER_CACHE_DIR=") ||
                              is("__GL_SHADER_DISK_CACHE_PATH=")))
            env.push_back(s);
    }
    if (!home.empty()) env.push_back("HOME=" + home);
    std::vector<char *> envp;
    for (std::string &s : env) envp.push_back(s.data());
    envp.push_back(nullptr);
    char fdArg[] = "--fd", three[] = "3", confineArg[] = "--confine";
    std::string name = bin;
    char *args[] = {name.data(), fdArg, three, home.empty() ? nullptr : confineArg, nullptr};
    const pid_t pid = fork();
    if (pid < 0) return close(pair[0]), close(pair[1]), false;
    if (pid == 0) {  // nothing of the lock's goes along: no display, no socket
        const int null = open("/dev/null", O_RDWR);
        dup2(null, 0), dup2(null, 1);
        if (pair[1] == 3) fcntl(3, F_SETFD, 0);
        else dup2(pair[1], 3);
        close_range(4, ~0u, 0);
        execve(bin.c_str(), args, envp.data());
        _exit(127);
    }
    close(pair[1]);
    shm_ = shm, fd_ = pair[0], pid_ = pid;
    ready_ = broken_ = false;
    startedAt_ = -1;
    return true;
}

void View::drop(std::unique_ptr<Buffer> &b) {
    if (!b) return;
    if (b->wl) wl_buffer_destroy(b->wl);
    if (b->data) munmap(const_cast<uint8_t *>(b->data), b->size);
    b.reset();
}

void View::stop() {
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
    for (auto &[id, o] : outputs_)
        for (auto &b : o.buffers) drop(b);
    outputs_.clear();
    waiting_.clear();
    ready_ = false;
    if (pid_ > 0) {
        kill(pid_, SIGKILL);
        // Not waited for long: stuck in a driver it may take its time, and the lock has the screen to draw.
        for (int i = 0; i < 20 && waitpid(pid_, nullptr, WNOHANG) == 0; ++i) usleep(1000);
    }
    pid_ = -1;
}

bool View::flush() {
    while (!waiting_.empty()) {
        const std::string &m = waiting_.front();
        const ssize_t n = ::send(fd_, m.data(), m.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return waiting_.size() < kMostWaiting;
        if (n < 0 && errno != EMSGSIZE) return false;
        explicit_bzero(waiting_.front().data(), waiting_.front().size());
        waiting_.pop_front();
    }
    return true;
}

void View::send(const std::string &m) {
    if (fd_ < 0 || broken_) return;
    waiting_.push_back(m);
    if (!flush()) broken_ = true;  // read() and alive() say so
}

void View::output(int id, int w, int h, double scale) {
    Output &o = outputs_[id];
    const int pw = std::max(1, static_cast<int>(std::ceil(w * scale))), ph = std::max(1, static_cast<int>(std::ceil(h * scale)));
    if (pw != o.pw || ph != o.ph)
        for (auto &b : o.buffers) drop(b);
    o.pw = pw, o.ph = ph;
    char m[96];
    snprintf(m, sizeof m, "OUT %d %d %d %.6f", id, w, h, scale);
    send(m);
}

void View::gone(int id) {
    if (!outputs_.count(id)) return;
    for (auto &b : outputs_[id].buffers) drop(b);
    outputs_.erase(id);
    send("GONE " + std::to_string(id));
}

View::Buffer *View::latest(int id) {
    const auto it = outputs_.find(id);
    if (it == outputs_.end()) return nullptr;
    for (auto &b : it->second.buffers)
        if (b && b->latest) return b.get();
    return nullptr;
}

void View::shown(Buffer &b) { b.attached = true; }

void View::free(Buffer &b) {
    if (!b.attached && !b.latest) send("FREE " + std::to_string(b.output) + ' ' + std::to_string(b.n));
}

void View::released(void *data, wl_buffer *) {
    auto *b = static_cast<Buffer *>(data);
    b->attached = false;
    b->view->free(*b);
}

bool View::read() {
    static std::string buf(64 * 1024, '\0');
    while (fd_ >= 0 && !broken_) {
        iovec v{buf.data(), buf.size()};
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 4)];
        msghdr h{};
        h.msg_iov = &v, h.msg_iovlen = 1, h.msg_control = control, h.msg_controllen = sizeof control;
        const ssize_t n = recvmsg(fd_, &h, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return flush();
        if (n <= 0) return false;
        int got = -1;
        for (cmsghdr *c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
            const size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < count; ++i) {
                int f = -1;
                std::memcpy(&f, CMSG_DATA(c) + i * sizeof(int), sizeof f);
                if (got < 0) got = f;
                else close(f);
            }
        }
        message(std::string(buf.data(), static_cast<size_t>(n)), got);
        if (got >= 0) close(got);
    }
    return fd_ >= 0 && !broken_;
}

void View::message(const std::string &m, int fd) {
    static const wl_buffer_listener listener = {released};
    std::istringstream in(m);
    std::string what;
    in >> what;
    if (what == "READY") {
        ready_ = true;
    } else if (what == "PONG") {
        in >> pong_;
    } else if (what == "BUF") {
        int id = -1, n = -1, pw = 0, ph = 0;
        in >> id >> n >> pw >> ph;
        const auto it = outputs_.find(id);
        if (!in || it == outputs_.end() || n < 0 || n >= kBuffers || pw != it->second.pw || ph != it->second.ph) return;  // of a size since changed
        const size_t size = static_cast<size_t>(pw) * static_cast<size_t>(ph) * 4;
        struct stat st{};
        const int seals = fd >= 0 ? fcntl(fd, F_GET_SEALS) : -1;
        // It can't be made smaller under the compositor's reads or ours.
        if (fd < 0 || seals < 0 || !(seals & F_SEAL_SHRINK) || fstat(fd, &st) != 0 || static_cast<size_t>(st.st_size) < size || size > INT32_MAX) {
            broken_ = true;
            return;
        }
        auto &b = it->second.buffers[n];
        drop(b);
        void *data = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) return;
        b = std::make_unique<Buffer>();
        b->view = this, b->output = id, b->n = n, b->w = pw, b->h = ph, b->size = size;
        b->data = static_cast<const uint8_t *>(data);
        wl_shm_pool *pool = wl_shm_create_pool(shm_, fd, static_cast<int32_t>(size));
        b->wl = wl_shm_pool_create_buffer(pool, 0, pw, ph, pw * 4, WL_SHM_FORMAT_XRGB8888);
        wl_shm_pool_destroy(pool);
        wl_buffer_add_listener(b->wl, &listener, b.get());
    } else if (what == "SHOW") {
        int id = -1, n = -1;
        int64_t minute = 0;
        in >> id >> n >> minute;
        const auto it = outputs_.find(id);
        if (!in || it == outputs_.end() || n < 0 || n >= kBuffers || !it->second.buffers[n]) return;
        for (auto &b : it->second.buffers)
            if (b && b->latest) {
                b->latest = false;
                if (b->n != n) free(*b);
            }
        Buffer &b = *it->second.buffers[n];
        b.latest = true, b.minute = minute, b.serial = ++serial_;
        if (onFrame) onFrame(id);
    } else if (what == "ACT") {
        const std::string rest = m.substr(4);
        const size_t a = rest.find('\t'), b = a == std::string::npos ? a : rest.find('\t', a + 1);
        if (b == std::string::npos) return;
        const double value = std::strtod(rest.c_str() + b + 1, nullptr);
        if (onAct && std::isfinite(value)) onAct(rest.substr(0, a), rest.substr(a + 1, b - a - 1), value);
    }
}

bool View::alive(float now) {
    if (broken_) return false;
    if (startedAt_ < 0) startedAt_ = now;
    if (!ready_) return now - startedAt_ < kLoadWithin;
    if (ping_ != pong_) return now - pingAt_ < kAnswerWithin;
    if (now - pingAt_ >= kPingEvery) {
        pingAt_ = now;
        send("PING " + std::to_string(++ping_));
    }
    return !broken_;
}

}  // namespace lock
