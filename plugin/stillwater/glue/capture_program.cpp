#include "glue/capture_program.hpp"

#include "interface.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "include/core/SkData.h"
#include "include/core/SkImageInfo.h"
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace stillwater::iface {

std::string besideCore(const std::string &name);  // cast_pick_glue.cpp

namespace capture {

namespace {
constexpr size_t kPacket = 16 << 10;
constexpr int kMaxSide = 1 << 18;  // a picture's: more is nonsense

std::shared_ptr<Pixels> map(int fd, size_t size) {
    void *m = ::mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) return nullptr;
    auto p = std::make_shared<Pixels>();
    p->px = static_cast<const uint8_t *>(m), p->size = size;
    return p;
}
}  // namespace

void Fd::reset() {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

Pixels::~Pixels() {
    if (px) ::munmap(const_cast<uint8_t *>(px), size);
}

bool sealed(int fd, off_t &size) {
    struct stat st {};
    const int seals = ::fcntl(fd, F_GET_SEALS);
    if (seals < 0 || !(seals & F_SEAL_SHRINK) || ::fstat(fd, &st) != 0) return false;
    size = st.st_size;
    return true;
}

Picture mapped(std::shared_ptr<Fd> file, long long w, long long h, long long stride, const Picture *was) {
    Picture p;
    off_t size = 0;
    if (!file || w <= 0 || h <= 0 || w > kMaxSide || h > kMaxSide || stride < w * 4 || stride % 4 || stride > kMaxSide * 4ll || !sealed(file->fd, size)) return p;
    p.w = int(w), p.h = int(h), p.stride = size_t(stride);
    if (size < 0 || p.bytes() > size_t(size)) return {};
    p.map = was && was->file == file && was->map && was->map->size >= p.bytes() ? was->map : map(file->fd, size_t(size));
    p.file = std::move(file);
    return p.map ? p : Picture{};
}

Picture mapped(const ms_capture &cap) {
    Picture p;
    p.file = std::make_shared<Fd>(cap.fd);
    if (cap.fd < 0 || cap.width == 0 || cap.height == 0 || cap.width > uint32_t(kMaxSide) || cap.height > uint32_t(kMaxSide) || cap.stride < cap.width * 4) return {};
    p.w = int(cap.width), p.h = int(cap.height), p.stride = cap.stride;
    p.map = map(cap.fd, p.bytes());
    return p.map ? p : Picture{};
}

Fd fileOf(const void *data, size_t size) {
    Fd f(::memfd_create("window-picture", MFD_CLOEXEC));
    for (size_t at = 0; f.fd >= 0 && at < size;) {
        const ssize_t n = ::write(f.fd, static_cast<const uint8_t *>(data) + at, size - at);
        if (n > 0) at += size_t(n);
        else if (n < 0 && errno == EINTR) continue;
        else f.reset();
    }
    return f;
}

std::string bytesOf(const Fd &file, size_t most) {
    struct stat st {};
    if (!file || ::fstat(file.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || size_t(st.st_size) > most) return {};
    std::string out(size_t(st.st_size), '\0');
    for (size_t at = 0; at < out.size();) {
        const ssize_t n = ::pread(file.fd, out.data() + at, out.size() - at, off_t(at));
        if (n > 0) at += size_t(n);
        else if (n == 0 || errno != EINTR) return {};
    }
    return out;
}

std::string plain(std::string_view s) {
    std::string out(s.substr(0, 400));
    for (char &ch : out)
        if ((unsigned char)ch < 0x20 || ch == 0x7f) ch = ' ';
    return out;
}

std::string savedIn(const std::string &dir, const Heard &h) {
    if (h.what != Heard::Line || h.line.rfind("saved ", 0) != 0) return {};
    const std::string name = h.line.substr(6);
    if (name.empty() || name.size() > 400 || name != plain(name) || std::count(name.begin(), name.end(), '/') > 1) return {};
    if (name[0] == '.' || name[0] == '/' || name.find("/.") != std::string::npos || !name.ends_with(".png")) return {};
    return dir + "/" + name;
}

std::string start(Fd &sock, pid_t &pid, bool tools, const char *program) {
    const std::string exe = besideCore(program);
    if (exe.empty()) return std::string("its program (") + program + ") isn't installed";
    int pair[2];
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) return "out of files";
    Fd ours(pair[0]);
    const Fd theirs(pair[1]);
    std::vector<std::string> kept;
    if (tools)
        for (const char *name : {"PATH", "HOME", "LANG", "LC_ALL", "TESSDATA_PREFIX", "OMP_THREAD_LIMIT"})
            if (const char *v = std::getenv(name)) kept.push_back(std::string(name) + "=" + v);
    std::vector<char *> env;
    for (std::string &k : kept) env.push_back(k.data());
    env.push_back(nullptr);

    // Its standard input is the socket; nothing else of ours is open in it.
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    if (::posix_spawn_file_actions_init(&files) != 0) return "out of memory";
    if (::posix_spawnattr_init(&attr) != 0) return ::posix_spawn_file_actions_destroy(&files), "out of memory";
    ::posix_spawn_file_actions_adddup2(&files, theirs.fd, 0);
    ::posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    ::posix_spawn_file_actions_addclosefrom_np(&files, 3);
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    ::posix_spawnattr_setsigmask(&attr, &none);
    ::posix_spawnattr_setsigdefault(&attr, &all);
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    char *const argv[] = {const_cast<char *>(program), nullptr};
    const int rc = ::posix_spawn(&pid, exe.c_str(), &files, &attr, argv, env.data());
    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&files);
    if (rc != 0) return pid = -1, "its program doesn't start";
    sock = std::move(ours);
    return {};
}

bool say(const Fd &sock, const std::string &line, std::initializer_list<int> files) {
    iovec io{const_cast<char *>(line.data()), line.size()};
    alignas(cmsghdr) char control[CMSG_SPACE(kFiles * sizeof(int))] = {};
    msghdr m{};
    m.msg_iov = &io, m.msg_iovlen = 1;
    if (files.size() > kFiles || line.size() > kPacket) return false;
    if (files.size()) {
        m.msg_control = control, m.msg_controllen = CMSG_SPACE(files.size() * sizeof(int));
        cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS, h->cmsg_len = CMSG_LEN(files.size() * sizeof(int));
        std::memcpy(CMSG_DATA(h), files.begin(), files.size() * sizeof(int));
    }
    ssize_t n;
    while ((n = ::sendmsg(sock.fd, &m, MSG_NOSIGNAL | MSG_DONTWAIT)) < 0 && errno == EINTR) {}
    return n == ssize_t(line.size());
}

Heard hear(const Fd &sock) {
    Heard out;
    out.line.resize(kPacket);
    iovec io{out.line.data(), out.line.size()};
    alignas(cmsghdr) char control[CMSG_SPACE(kFiles * sizeof(int))] = {};
    msghdr m{};
    m.msg_iov = &io, m.msg_iovlen = 1, m.msg_control = control, m.msg_controllen = sizeof control;
    ssize_t n;
    while ((n = ::recvmsg(sock.fd, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC)) < 0 && errno == EINTR) {}
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return out;
    size_t got = 0;
    for (cmsghdr *h = n >= 0 ? CMSG_FIRSTHDR(&m) : nullptr; h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
        for (size_t i = 0; CMSG_LEN((i + 1) * sizeof(int)) <= h->cmsg_len; ++i) {
            Fd f;
            std::memcpy(&f.fd, CMSG_DATA(h) + i * sizeof(int), sizeof(int));
            if (got < kFiles) out.files[got++] = std::move(f);
        }
    }
    out.line.resize(n > 0 ? size_t(n) : 0);
    out.what = n <= 0 ? Heard::Gone : m.msg_flags & (MSG_TRUNC | MSG_CTRUNC) ? Heard::TooLong : Heard::Line;
    return out;
}

#ifdef MYSHELL_HAVE_SKIA
sk_sp<SkImage> imageOf(const Picture &p) {
    if (!p) return nullptr;
    auto *keep = new std::shared_ptr<Pixels>(p.map);
    sk_sp<SkData> data = SkData::MakeWithProc(p.map->px, p.bytes(), [](const void *, void *ctx) { delete static_cast<std::shared_ptr<Pixels> *>(ctx); }, keep);
    return SkImages::RasterFromData(SkImageInfo::Make(p.w, p.h, kRGBA_8888_SkColorType, kPremul_SkAlphaType), std::move(data), p.stride);
}
#endif

}  // namespace capture

namespace {
constexpr uint64_t kJobMs = 150000;  // text recognition takes the longest (it gives up by itself after 120 s)
constexpr uint64_t kLingerMs = 5000;

uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
}  // namespace

// One thing asked of a program of its own: `line` and `files` to it, `done` called with its answer (Heard::Line), or why there is none (Gone).
void Interface::captureJob(const std::string &line, std::initializer_list<int> files, std::function<void(capture::Heard &)> done) {
    CaptureJob j;
    const auto refuse = [&](const std::string &why) {
        capture::Heard h;
        h.what = capture::Heard::Gone, h.line = why;
        done(h);
    };
    capture::Fd sock;
    pid_t pid = -1;
    const std::string err = capture::start(sock, pid, line.rfind("ocr ", 0) == 0 || line.rfind("look ", 0) == 0);
    if (!err.empty()) return refuse(err);
    if (!capture::say(sock, line, files)) return captureGone_.push_back({pid, nowMs()}), refuse("its program doesn't listen");
    j.watch = host.fdWatch(sock.fd);
    j.sock = std::make_shared<capture::Fd>(std::move(sock));
    j.pid = pid, j.since = nowMs(), j.done = std::move(done);
    captureJobs_.push_back(std::move(j));
}

bool Interface::captureFdReady(ms_handle watch) {
    const auto it = std::find_if(captureJobs_.begin(), captureJobs_.end(), [&](const CaptureJob &j) { return watch && j.watch == watch; });
    if (it == captureJobs_.end()) return false;
    capture::Heard h = capture::hear(*it->sock);
    if (h.what == capture::Heard::None) return true;
    captureJobEnd(size_t(it - captureJobs_.begin()), h);
    return true;
}

void Interface::captureJobEnd(size_t i, capture::Heard &h) {
    CaptureJob j = std::move(captureJobs_[i]);
    captureJobs_.erase(captureJobs_.begin() + ptrdiff_t(i));  // before `done`, which may ask for another
    host.fdUnwatch(j.watch);
    j.sock.reset();
    captureGone_.push_back({j.pid, nowMs()});
    if (h.what != capture::Heard::Line) h.what = capture::Heard::Gone, h.line = h.line.empty() ? "its program failed" : h.line;
    j.done(h);
    captureReap();
}

// Once a second while there is something: jobs that hang, programs that are done.
void Interface::captureTick() {
    for (size_t i = captureJobs_.size(); i-- > 0;)
        if (i < captureJobs_.size() && nowMs() - captureJobs_[i].since > kJobMs) {
            capture::Heard h;
            h.what = capture::Heard::Gone, h.line = "its program doesn't answer";
            captureJobEnd(i, h);
        }
    captureReap();
}

// The jobs' answers, waited for (a reload; `msg plugin shot save`).
void Interface::captureWait(int ms) {
    for (const uint64_t until = nowMs() + uint64_t(ms); !captureJobs_.empty();) {
        const uint64_t now = nowMs();
        if (now >= until) return;
        std::vector<pollfd> fds;
        for (const CaptureJob &j : captureJobs_) fds.push_back({j.sock->fd, POLLIN, 0});
        if (::poll(fds.data(), fds.size(), int(until - now)) <= 0) continue;
        for (size_t i = 0; i < fds.size(); ++i)
            if (fds[i].revents) {
                captureFdReady(captureJobs_[i].watch);
                break;  // the list may have changed
            }
    }
}

// Programs that have been let go: cleared up as they end, killed if one doesn't.
void Interface::captureReap(bool now) {
    std::erase_if(captureGone_, [&](const std::pair<pid_t, uint64_t> &g) {
        const pid_t r = ::waitpid(g.first, nullptr, WNOHANG);
        if (r == g.first || (r < 0 && errno == ECHILD)) return true;
        if (r != 0 || (!now && nowMs() - g.second < kLingerMs)) return false;
        ::kill(g.first, SIGKILL);  // still our child, so still its number
        return ::waitpid(g.first, nullptr, 0) == g.first;
    });
}

// A reload: what is nearly done is waited for. A save goes on without us; the rest ends with its socket.
void Interface::captureStop() {
    captureWait(1000);
    for (const CaptureJob &j : captureJobs_) host.fdUnwatch(j.watch);
    captureJobs_.clear();
    captureReap(true);
}

}  // namespace stillwater::iface
