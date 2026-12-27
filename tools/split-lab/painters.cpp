#include "painters.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <condition_variable>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>

extern char **environ;

namespace splitlab {

using stillwater::ui::Gpu;
using stillwater::ui::Theme;

const char *modeName(Mode m) {
    static const char *n[] = {"in-place", "thread", "process", "process-safe"};
    return n[int(m)];
}
bool modeFrom(const std::string &s, Mode *out) {
    for (Mode m : kModes)
        if (s == modeName(m)) return *out = m, true;
    return false;
}

namespace {

constexpr int kRing = 3;

int px(float logical, float scale) { return int(std::ceil(logical * scale)); }

// ── In place ──
class InPlace : public Painter {
public:
    InPlace(const Egl &egl, const Theme &theme) : theme_(theme), gpu_(makeGpu()) {}
    ~InPlace() override {
        gpu_.reset();
        for (auto &c : c_)
            if (c) glDeleteFramebuffers(1, &c->fbo), glDeleteTextures(1, &c->tex);
    }
    bool canvas(Canvas which, float w, float h, float scale) override {
        c_[which].emplace(which, w, h, scale);
        One &c = *c_[which];
        c.w = px(w, scale), c.h = px(h, scale);
        c.tex = plainTexture(c.w, c.h);
        c.fbo = fboFor(c.tex);
        return true;
    }
    void request(Canvas which, const State &s) override {
        One &c = *c_[which];
        ++paints;
        if (c.content.record(*gpu_, theme_, s, c.painted ? 1 : 0)) {
            SkSurface *surface = gpu_->begin(uint64_t(which) + 1, c.fbo, c.w, c.h, !c.painted);
            Content::replay(surface, c.content.picture(), c.content.region(), c.content.scale());
            gpu_->end(surface);
            c.painted = true;
        }
        front_[which] = {c.tex, s.frame};
    }

private:
    struct One {
        One(Canvas which, float w, float h, float scale) : content(which, w, h, scale) {}
        Content content;
        int w = 0, h = 0;
        GLuint tex = 0, fbo = 0;
        bool painted = false;
    };
    const Theme &theme_;
    std::unique_ptr<Gpu> gpu_;
    std::optional<One> c_[kCanvases];
};

// ── A raster thread (ui::RasterThread's way, without the Host) ──
class Threaded : public Painter {
public:
    Threaded(const Egl &egl, const Theme &theme) : egl_(egl), theme_(theme), gpu_(makeGpu()), ctx_(egl.shared()) {
        efd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        thread_ = std::thread([this] { run(); });
    }
    ~Threaded() override {
        {
            std::lock_guard lk(mu_);
            stop_ = true;
        }
        cv_.notify_one();
        thread_.join();
        close(efd_);
        eglDestroyContext(egl_.dpy, ctx_);
        gpu_.reset();
        for (auto &c : c_)
            if (c) glDeleteTextures(kRing, c->tex);
    }
    bool canvas(Canvas which, float w, float h, float scale) override {
        c_[which].emplace(which, w, h, scale);
        One &c = *c_[which];
        c.w = px(w, scale), c.h = px(h, scale);
        for (GLuint &t : c.tex) t = plainTexture(c.w, c.h);
        return true;
    }
    void request(Canvas which, const State &s) override {
        One &c = *c_[which];
        const int buf = c.next;
        ++paints;
        const int age = c.at[buf] ? int(c.seq + 1 - c.at[buf]) : 0;
        if (!c.content.record(*gpu_, theme_, s, age)) {
            if (c.seq) front_[which].frame = s.frame;
            return;
        }
        c.at[buf] = ++c.seq;
        c.next = (buf + 1) % kRing;
        Job j{which, buf, s.frame, c.tex[buf], c.w, c.h, glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0), c.content.region(), c.content.picture(), c.content.scale()};
        glFlush();
        busy_[which] = true;
        {
            std::lock_guard lk(mu_);
            jobs_.push_back(std::move(j));
        }
        cv_.notify_one();
    }
    void waitFds(std::vector<int> &fds) override { fds.push_back(efd_); }
    void drain() override {
        uint64_t n;
        while (read(efd_, &n, sizeof n) > 0) {}
        std::vector<Done> done;
        {
            std::lock_guard lk(mu_);
            done.swap(done_);
        }
        for (const Done &d : done) {
            glWaitSync(d.sync, 0, GL_TIMEOUT_IGNORED);
            glDeleteSync(d.sync);
            glDeleteSync(d.waited);
            paintCpuNs += d.cpu;
            busy_[d.canvas] = false;
            front_[d.canvas] = {d.tex, d.frame};
        }
    }

private:
    struct One {
        One(Canvas which, float w, float h, float scale) : content(which, w, h, scale) {}
        Content content;
        int w = 0, h = 0, next = 0;
        GLuint tex[kRing] = {};
        uint64_t at[kRing] = {}, seq = 0;
    };
    struct Job {
        Canvas canvas;
        int buf;
        uint32_t frame;
        GLuint tex;
        int w, h;
        GLsync wait;
        SkRegion region;
        sk_sp<SkPicture> picture;
        float scale;
    };
    struct Done {
        Canvas canvas;
        uint32_t frame;
        GLuint tex;
        GLsync sync, waited;
        int64_t cpu;
    };

    void run() {
        eglBindAPI(EGL_OPENGL_ES_API);
        if (!eglMakeCurrent(egl_.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx_)) std::fprintf(stderr, "split-lab: no context for the raster thread\n");
        {
            std::unique_ptr<Gpu> gpu = makeGpu();
            GLuint fbo[kCanvases][kRing] = {};
            for (;;) {
                std::unique_lock lk(mu_);
                cv_.wait(lk, [&] { return stop_ || !jobs_.empty(); });
                if (stop_) break;
                Job j = std::move(jobs_.front());
                jobs_.erase(jobs_.begin());
                lk.unlock();
                const int64_t t0 = threadCpuNs();
                glWaitSync(j.wait, 0, GL_TIMEOUT_IGNORED);
                GLuint &f = fbo[j.canvas][j.buf];
                const bool fresh = !f;
                if (fresh) f = fboFor(j.tex);
                SkSurface *surface = gpu->begin(uint64_t(j.canvas) * kRing + uint64_t(j.buf) + 1, f, j.w, j.h, fresh);
                Content::replay(surface, j.picture, j.region, j.scale);
                gpu->end(surface);
                const GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
                glFlush();
                j.picture.reset();
                lk.lock();
                done_.push_back({j.canvas, j.frame, j.tex, sync, j.wait, threadCpuNs() - t0});
                lk.unlock();
                const uint64_t one = 1;
                [[maybe_unused]] ssize_t w = write(efd_, &one, sizeof one);
            }
        }
        eglMakeCurrent(egl_.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }

    const Egl &egl_;
    const Theme &theme_;
    std::unique_ptr<Gpu> gpu_;
    EGLContext ctx_;
    std::optional<One> c_[kCanvases];
    int efd_ = -1;
    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<Job> jobs_;
    std::vector<Done> done_;
    bool stop_ = false;
};

// ── The wire (SOCK_SEQPACKET: a message is a message) ──
struct ToPainter {
    enum Kind : int32_t { Canvas_, Buffer, Paint } kind = Paint;
    int32_t canvas = 0, buf = 0;
    float w = 0, h = 0, scale = 1;  // Canvas_
    DmaBuf dma;                     // Buffer: its planes' fds come along
    State state;                    // Paint: a fence comes along (the core's last use of the buffer)
};
struct FromPainter {
    int32_t canvas = 0, buf = -1;  // -1: nothing changed, the last one still stands
    uint32_t frame = 0;
    int64_t cpu = 0;               // a fence comes along with a buffer
};

template <class T>
bool sendMsg(int s, const T &m, const int *fds, int n) {
    iovec iov{const_cast<T *>(&m), sizeof m};
    msghdr mh{};
    mh.msg_iov = &iov, mh.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(4 * sizeof(int))] = {};
    if (n > 0) {
        mh.msg_control = ctl, mh.msg_controllen = CMSG_SPACE(size_t(n) * sizeof(int));
        cmsghdr *c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(size_t(n) * sizeof(int));
        std::memcpy(CMSG_DATA(c), fds, size_t(n) * sizeof(int));
    }
    ssize_t r;
    while ((r = sendmsg(s, &mh, MSG_NOSIGNAL)) < 0 && errno == EINTR) {}
    return r == ssize_t(sizeof m);
}
// 1: a message, 0: none now, -1: the other side is gone (or talks nonsense).
template <class T>
int recvMsg(int s, T &m, int fds[4], int flags) {
    for (int i = 0; i < 4; ++i) fds[i] = -1;
    iovec iov{&m, sizeof m};
    msghdr mh{};
    alignas(cmsghdr) char ctl[CMSG_SPACE(4 * sizeof(int))] = {};
    mh.msg_iov = &iov, mh.msg_iovlen = 1, mh.msg_control = ctl, mh.msg_controllen = sizeof ctl;
    ssize_t r;
    while ((r = recvmsg(s, &mh, flags | MSG_CMSG_CLOEXEC)) < 0 && errno == EINTR) {}
    if (r < 0 && errno == EAGAIN) return 0;
    for (cmsghdr *c = CMSG_FIRSTHDR(&mh); r >= 0 && c; c = CMSG_NXTHDR(&mh, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) std::memcpy(fds, CMSG_DATA(c), std::min(size_t(c->cmsg_len - CMSG_LEN(0)), 4 * sizeof(int)));
    return r == ssize_t(sizeof m) ? 1 : -1;
}

// ── The core's side of a painter process ──
class Remote : public Painter {
public:
    Remote(const Egl &egl, bool safe) : egl_(egl), safe_(safe) { spawn(); }
    ~Remote() override {
        close(sock_);
        waitpid(pid_, nullptr, 0);
        for (auto &c : c_)
            for (Buf &b : c.buf) {
                glDeleteTextures(1, &b.tex);
                dropImage(egl_, b.image);
                b.dma.closeFds();
                freeBo(b.bo);
            }
        for (Held &h : held_) close(h.fence);
    }
    bool canvas(Canvas which, float w, float h, float scale) override {
        One &c = c_[which];
        c.w = w, c.h = h, c.scale = scale, c.on = true;
        for (Buf &b : c.buf) {
            b.bo = allocate(egl_, px(w, scale), px(h, scale), b.dma);
            if (!b.bo || !(b.tex = import(egl_, b.dma, &b.image))) {
                std::fprintf(stderr, "split-lab: no dmabuf of %dx%d the core can sample\n", px(w, scale), px(h, scale));
                return false;
            }
        }
        introduce(which);
        return true;
    }
    void request(Canvas which, const State &s) override {
        One &c = c_[which];
        ToPainter m;
        m.canvas = which, m.buf = c.next, m.state = s;
        // Everything the core has drawn so far, its last look at this buffer included.
        const int fence = fenceFd(egl_);
        sendMsg(sock_, m, &fence, fence >= 0 ? 1 : 0);
        if (fence >= 0) close(fence);
        ++paints;
        busy_[which] = true;
    }
    void waitFds(std::vector<int> &fds) override {
        fds.push_back(sock_);
        for (const Held &h : held_) fds.push_back(h.fence);
    }
    void drain() override {
        FromPainter m;
        int fds[4];
        int r;
        while ((r = recvMsg(sock_, m, fds, MSG_DONTWAIT)) == 1) {
            const bool sane = m.canvas >= 0 && m.canvas < kCanvases && m.buf >= -1 && m.buf < kRing;
            if (!sane) {
                if (fds[0] >= 0) close(fds[0]);
                continue;
            }
            paintCpuNs += m.cpu;
            if (m.buf < 0) {
                busy_[m.canvas] = false;
                front_[m.canvas].frame = m.frame;
            } else if (safe_ && fds[0] >= 0) {
                held_.push_back({m, fds[0]});
            } else {
                gpuWait(egl_, fds[0]);
                take(m);
            }
        }
        if (r < 0) return revive();
        for (size_t i = 0; i < held_.size();) {
            pollfd p{held_[i].fence, POLLIN, 0};
            if (poll(&p, 1, 0) <= 0) {
                ++i;
                continue;
            }
            close(held_[i].fence);
            take(held_[i].m);
            held_.erase(held_.begin() + long(i));
        }
    }
    long memoryKb() const override {
        std::ifstream f("/proc/" + std::to_string(pid_) + "/smaps_rollup");
        for (std::string k, line; f >> k; std::getline(f, line))
            if (k == "Pss:") return std::atol(line.c_str());
        return 0;
    }
    void kill() override { ::kill(pid_, SIGKILL); }

private:
    struct Buf {
        gbm_bo *bo = nullptr;
        DmaBuf dma;
        GLuint tex = 0;
        EGLImageKHR image = EGL_NO_IMAGE_KHR;
    };
    struct One {
        float w = 0, h = 0, scale = 1;
        bool on = false;
        int next = 0;
        Buf buf[kRing];
    };
    struct Held {
        FromPainter m;
        int fence;
    };

    void take(const FromPainter &m) {
        busy_[m.canvas] = false;
        front_[m.canvas] = {c_[m.canvas].buf[m.buf].tex, m.frame};
        c_[m.canvas].next = (m.buf + 1) % kRing;
    }
    void introduce(int which) {
        One &c = c_[which];
        ToPainter m;
        m.kind = ToPainter::Canvas_, m.canvas = which, m.w = c.w, m.h = c.h, m.scale = c.scale;
        sendMsg(sock_, m, nullptr, 0);
        m.kind = ToPainter::Buffer;
        for (int i = 0; i < kRing; ++i) {
            m.buf = i, m.dma = c.buf[i].dma;
            sendMsg(sock_, m, c.buf[i].dma.fd, int(c.buf[i].dma.planes));
        }
    }
    void spawn() {
        int sp[2];
        if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sp) != 0) std::exit(1);
        sock_ = sp[0];
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, sp[1], 3);
        std::string node = egl_.node;
        char self[] = "/proc/self/exe", flag[] = "--painter";
        char *argv[] = {self, flag, node.data(), nullptr};
        if (posix_spawn(&pid_, "/proc/self/exe", &fa, nullptr, argv, environ) != 0) std::exit(1);
        posix_spawn_file_actions_destroy(&fa);
        close(sp[1]);
    }
    // It died: what it painted last stays on screen (the core's own memory), a new one is told what there is.
    void revive() {
        close(sock_);
        ::kill(pid_, SIGKILL);
        waitpid(pid_, nullptr, 0);
        for (Held &h : held_) close(h.fence);
        held_.clear();
        ++restarts;
        spawn();
        for (int i = 0; i < kCanvases; ++i) {
            busy_[i] = false;
            if (c_[i].on) introduce(i);
        }
    }

    const Egl &egl_;
    bool safe_;
    pid_t pid_ = 0;
    int sock_ = -1;
    One c_[kCanvases];
    std::vector<Held> held_;
};

}  // namespace

std::unique_ptr<Painter> Painter::make(Mode m, const Egl &egl, const Theme &theme) {
    switch (m) {
    case Mode::InPlace: return std::make_unique<InPlace>(egl, theme);
    case Mode::Thread: return std::make_unique<Threaded>(egl, theme);
    case Mode::Process: return std::make_unique<Remote>(egl, false);
    case Mode::ProcessSafe: return std::make_unique<Remote>(egl, true);
    }
    return nullptr;
}

int painterMain(int fd, const std::string &node) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    Egl egl;
    if (!egl.upGbm(node)) return 1;
    stillwater::ui::setDarkOverride(1);
    Theme theme;
    stillwater::ui::loadTheme(theme);
    std::unique_ptr<Gpu> gpu = makeGpu();
    struct One {
        std::optional<Content> content;
        int w = 0, h = 0;
        GLuint fbo[kRing] = {};
        uint64_t at[kRing] = {}, seq = 0;
    } canvases[kCanvases];
    ToPainter m;
    int fds[4];
    while (recvMsg(fd, m, fds, 0) == 1) {
        One &c = canvases[m.canvas];
        if (m.kind == ToPainter::Canvas_) {
            c.content.emplace(Canvas(m.canvas), m.w, m.h, m.scale);
            c.w = px(m.w, m.scale), c.h = px(m.h, m.scale);
        } else if (m.kind == ToPainter::Buffer) {
            for (int i = 0; i < 4; ++i) m.dma.fd[i] = fds[i];
            EGLImageKHR image;
            const GLuint tex = import(egl, m.dma, &image);
            m.dma.closeFds();
            if (!tex) {
                std::fprintf(stderr, "split-lab: the painter can't draw into the core's dmabuf\n");
                return 1;
            }
            c.fbo[m.buf] = fboFor(tex);
        } else {
            const int64_t t0 = threadCpuNs();
            FromPainter r;
            r.canvas = m.canvas, r.frame = m.state.frame;
            const int age = c.at[m.buf] ? int(c.seq + 1 - c.at[m.buf]) : 0;
            int fence = -1;
            if (c.content->record(*gpu, theme, m.state, age)) {
                gpuWait(egl, fds[0]);
                SkSurface *surface = gpu->begin(uint64_t(m.canvas) * kRing + uint64_t(m.buf) + 1, c.fbo[m.buf], c.w, c.h, !c.at[m.buf]);
                Content::replay(surface, c.content->picture(), c.content->region(), c.content->scale());
                gpu->end(surface);
                c.at[m.buf] = ++c.seq;
                fence = fenceFd(egl);
                r.buf = m.buf;
            } else if (fds[0] >= 0) {
                close(fds[0]);
            }
            r.cpu = threadCpuNs() - t0;
            sendMsg(fd, r, &fence, fence >= 0 ? 1 : 0);
            if (fence >= 0) close(fence);
        }
    }
    _exit(0);  // the core is gone: nothing to tidy that the kernel doesn't
}

}  // namespace splitlab
