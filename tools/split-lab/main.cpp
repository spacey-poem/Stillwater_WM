// stillwater-split-lab: can the interface be painted in a process of its own and still keep up?
//
// The question behind it: a compositor that loads nobody's code, with each person's interface a process running as them (no
// crash of it takes the screen down). Bars, glass and popouts are then painted by one process and shown by another.
//
// A stand-in compositor (core.hpp) shows a bar and a popout over glass, windows moving under them. Their content is drawn by
// the shell's own kit (content.hpp), the same code each time, by one of four painters (painters.hpp): in the core's thread;
// recorded there and drawn by a raster thread, as the core's canvases are today; or in another process, into dmabufs the core
// allocated, with fences to say when.
//
// Each case is paced like a screen: a frame starts at each refresh and has to be finished by the GPU before the next (the
// kernel's own fence timestamps). A frame asks for its paints first and waits for them until `--reserve` ms before the
// refresh; then it is drawn with what there is. Reported, per case:
//   late     refreshes that got no new frame (the core started too late, or the GPU finished too late)
//   stale    frames shown with an interface older than themselves (the paint didn't make it)
//   core     CPU time of the core's thread per frame (what a plugin's work takes from the compositor)
//   paint    from asking for the paints to having them in the core's hands
//   done     from the refresh to the GPU having finished the frame
// It has no real screen: no page flips, no vblank jitter, and the glass stands in for the core's (same shape of work, not the
// same shaders). Compare the painters with each other, not these numbers with the session's.
//
//   stillwater-split-lab [--hz 60,165] [--seconds 1.6] [--scale S] [--size WxH] [--node /dev/dri/renderDN] [--reserve MS]
//                        [--mode NAME] [--case NAME]
// About a minute as it is; the cases run one after another, as they would spoil each other's numbers. Longer (--seconds 10)
// for the rare late frame.
//
//   stillwater-split-lab --check     every painter's pictures against the others', pixel by pixel
//   stillwater-split-lab --window [--mode NAME]    M: the next painter, S: hang the interface, K: kill it, Q: quit
#include "core.hpp"

#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

extern char **environ;

namespace splitlab {

namespace {

const char *kVert = R"(#version 310 es
uniform vec4 uRect; uniform vec2 uSize; out vec2 vPx; out vec2 vUv;
void main() {
    vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    vUv = c; vPx = uRect.xy + c * uRect.zw;
    gl_Position = vec4(vPx / uSize * 2.0 - 1.0, 0, 1);
})";
const char *kBack = R"(#version 310 es
precision highp float; in vec2 vPx; out vec4 o; uniform float uT; uniform vec2 uSize;
float box(vec2 p, vec2 b, float r) { vec2 q = abs(p) - b + r; return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r; }
void main() {
    vec2 u = vPx / uSize;
    vec3 c = mix(vec3(0.10, 0.16, 0.34), vec3(0.86, 0.45, 0.30), u.y + 0.15 * sin(u.x * 5.0 + uT * 0.3));
    for (int i = 0; i < 5; ++i) {
        float f = float(i);
        vec2 at = uSize * vec2(0.5 + 0.42 * sin(uT * (0.35 + 0.07 * f) + f * 1.7), 0.5 + 0.40 * cos(uT * (0.28 + 0.05 * f) + f));
        float d = box(vPx - at, vec2(260.0, 170.0), 18.0);
        c *= 1.0 - 0.35 * exp(-max(d, 0.0) * 0.05);
        vec3 w = mix(vec3(0.95), 0.5 + 0.5 * cos(vec3(0, 2, 4) + f), 0.35) * (0.86 + 0.14 * step(0.5, fract((vPx.y - at.y) / 22.0)));
        c = mix(c, w, clamp(0.5 - d, 0.0, 1.0));
    }
    o = vec4(c, 1);
})";
const char *kCopy = R"(#version 310 es
precision highp float; in vec2 vUv; out vec4 o; uniform sampler2D uTex; uniform vec4 uFrom;
void main() { o = texture(uTex, uFrom.xy + vUv * uFrom.zw); })";
const char *kBlur = R"(#version 310 es
precision highp float; in vec2 vPx; out vec4 o; uniform sampler2D uTex; uniform vec2 uStep; uniform vec2 uSize;
void main() {
    vec4 s = vec4(0); float n = 0.0;
    for (int i = -12; i <= 12; ++i) { float g = exp(-float(i * i) / 72.0); s += g * texture(uTex, (vPx + uStep * float(i) * 1.5) / uSize); n += g; }
    o = s / n;
})";
const char *kGlass = R"(#version 310 es
precision highp float; in vec2 vPx; in vec2 vUv; out vec4 o; uniform sampler2D uTex, uContent; uniform vec4 uRect; uniform vec2 uSize; uniform float uR, uHas;
void main() {
    vec2 q = abs(vPx - uRect.xy - uRect.zw * 0.5) - uRect.zw * 0.5 + uR;
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - uR;
    float a = clamp(0.5 - d, 0.0, 1.0);
    vec3 g = mix(texture(uTex, vPx / uSize).rgb, vec3(0.08, 0.09, 0.12), 0.62);
    g += 0.18 * smoothstep(-1.6, -0.4, d);
    vec4 c = uHas * texture(uContent, vUv);
    o = vec4(g * (1.0 - c.a) + c.rgb, 1.0) * a;
})";

GLuint program(const char *frag) {
    auto one = [](GLenum kind, const char *src) {
        const GLuint s = glCreateShader(kind);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[1024];
            glGetShaderInfoLog(s, sizeof log, nullptr, log);
            std::fprintf(stderr, "split-lab: shader: %s\n", log);
        }
        return s;
    };
    const GLuint p = glCreateProgram(), v = one(GL_VERTEX_SHADER, kVert), f = one(GL_FRAGMENT_SHADER, frag);
    glAttachShader(p, v), glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v), glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

GLint loc(GLuint p, const char *n) { return glGetUniformLocation(p, n); }

}  // namespace

bool Core::up(int w, int h, float scale) {
    W = w, H = h, S = scale;
    back_ = program(kBack), copy_ = program(kCopy), blur_ = program(kBlur), glass_ = program(kGlass);
    glGenVertexArrays(1, &vao_);
    sceneFbo_ = fboFor(scene_ = plainTexture(W, H));
    for (int i = 0; i < 2; ++i) halfFbo_[i] = fboFor(half_[i] = plainTexture(W / 2, H / 2));
    return back_ && copy_ && blur_ && glass_;
}

Rect Core::at(Canvas c) const {
    if (c == kBar) return {0, H - kBarH * S, float(W), kBarH * S};
    const float w = kPopW * S, h = kPopH * S;
    return {std::round((W - w) / 2), H - kBarH * S - 12 * S - h, w, h};
}

void Core::quad(GLuint p, GLuint fbo, int w, int h, const Rect &r) {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, w, h);
    glUseProgram(p);
    glUniform4f(loc(p, "uRect"), r.x, r.y, r.w, r.h);
    glUniform2f(loc(p, "uSize"), float(w), float(h));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Core::glass(const Rect &r, float radius, GLuint content) {
    // What is under it at half size, with the blur's reach around it, blurred across and down.
    const float m = 40;
    const Rect half{std::floor(r.x / 2 - m), std::floor(r.y / 2 - m), std::ceil(r.w / 2 + 2 * m), std::ceil(r.h / 2 + 2 * m)};
    glDisable(GL_BLEND);
    glUseProgram(copy_);
    glUniform4f(loc(copy_, "uFrom"), half.x / (W / 2.f), half.y / (H / 2.f), half.w / (W / 2.f), half.h / (H / 2.f));
    glBindTexture(GL_TEXTURE_2D, scene_);
    quad(copy_, halfFbo_[0], W / 2, H / 2, half);
    for (int i = 0; i < 2; ++i) {
        glUseProgram(blur_);
        glUniform2f(loc(blur_, "uStep"), i == 0, i == 1);
        glBindTexture(GL_TEXTURE_2D, half_[i]);
        quad(blur_, halfFbo_[1 - i], W / 2, H / 2, half);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(glass_);
    glUniform1f(loc(glass_, "uR"), radius);
    glUniform1f(loc(glass_, "uHas"), content ? 1 : 0);
    glUniform1i(loc(glass_, "uContent"), 1);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, content);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, half_[0]);
    quad(glass_, sceneFbo_, W, H, r);
}

void Core::draw(const State &s, const Painter &p, bool popout) {
    // After Skia had the context (in place): back to what this draws with.
    glBindVertexArray(vao_);
    for (GLuint u : {1u, 0u}) glBindSampler(u, 0);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_SCISSOR_TEST), glDisable(GL_STENCIL_TEST), glDisable(GL_DEPTH_TEST), glDisable(GL_CULL_FACE), glDisable(GL_BLEND);
    glColorMask(1, 1, 1, 1);
    glBlendEquation(GL_FUNC_ADD);
    glUseProgram(back_);
    glUniform1f(loc(back_, "uT"), float(s.ms) / 1000.f);
    quad(back_, sceneFbo_, W, H, {0, 0, float(W), float(H)});
    glass(at(kBar), 0, p.front(kBar).tex);
    if (popout) glass(at(kPopout), 18 * S, p.front(kPopout).tex);
}

void Core::toWindow(int w, int h) {
    glDisable(GL_BLEND);
    glUseProgram(copy_);
    glUniform4f(loc(copy_, "uFrom"), 0, 1, 1, -1);  // the scene's first row is the top
    glBindTexture(GL_TEXTURE_2D, scene_);
    quad(copy_, 0, w, h, {0, 0, float(w), float(h)});
}

std::vector<uint8_t> Core::read() {
    std::vector<uint8_t> out(size_t(W) * size_t(H) * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, sceneFbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
    return out;
}

State stateAt(uint32_t frame, double hz) {
    State s;
    s.frame = frame;
    const double t = frame / hz;
    s.ms = 1000 + uint64_t(t * 1000);
    s.level = float(0.5 + 0.45 * std::sin(t * 1.9));
    s.scroll = float(800 + 760 * std::sin(t * 0.8));
    s.px = float(kPopW / 2 + 120 * std::sin(t * 2.3));
    s.py = float(420 + 150 * std::cos(t * 1.7));
    return s;
}

namespace {

struct Options {
    std::vector<double> hz{165};
    double seconds = 1.6, reserve = 2.5;
    float scale = 1.25f;
    int w = 1920, h = 1080;
    std::string node, mode, which;
};

struct Case {
    const char *name, *what;
    bool popout, cpu, gpu;
};
const Case kCases[] = {
    {"bar", "the bar alone, its meter moving", false, false, false},
    {"popout", "the bar, and a popout whose list and sliders move on every frame", true, false, false},
    {"cpu-busy", "popout, with a busy thread per CPU beside it (a compile)", true, true, false},
    {"gpu-busy", "popout, with another program keeping the GPU busy (a game)", true, false, true},
};
// Not paced for numbers: what happens when the interface fails.
const Case kStall{"stall", "popout; the interface hangs for 500 ms", true, false, false};
const Case kCrash{"crash", "popout; the interface crashes", true, false, false};

struct Result {
    int frames = 0, late = 0, stale = 0, restarts = 0;
    double core50 = 0, core99 = 0, paint50 = 0, paint99 = 0, done50 = 0, done99 = 0, longest = 0, back = 0, setup = 0;
    double painterCpu = 0;
    long memKb = 0;
};

double at(std::vector<double> v, double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(q * double(v.size())))];
}

// The canvases' paints asked for and in hand, or `until` (nowNs) has come.
void waitPaints(Painter &p, int64_t until) {
    while (p.anyBusy()) {
        std::vector<int> fds;
        p.waitFds(fds);
        std::vector<pollfd> pf;
        for (int f : fds) pf.push_back({f, POLLIN, 0});
        const int64_t left = until - nowNs();
        if (left <= 0) break;
        const timespec t{time_t(left / 1000000000), long(left % 1000000000)};
        if (ppoll(pf.data(), pf.size(), &t, nullptr) <= 0) break;
        p.drain();
    }
    p.drain();
}

// A program of someone else's.
pid_t load(bool gpu, const std::string &node) {
    char self[] = "/proc/self/exe", flag[] = "--load-gpu", cpu[] = "--load-cpu";
    std::string n = node;
    char *argv[] = {self, gpu ? flag : cpu, n.data(), nullptr};
    pid_t pid = 0;
    return posix_spawn(&pid, self, nullptr, nullptr, argv, environ) == 0 ? pid : 0;
}

int loadMain(bool gpu, const std::string &node) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (!gpu) {
        for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency()); ++i)
            std::thread([] { for (volatile double x = 1;;) x = x * 1.0000001; }).detach();
        for (;;) pause();
    }
    Egl egl;
    if (!egl.upGbm(node)) return 1;
    // Draws of a few ms each, one after another, as a game's passes.
    const GLuint p = program(R"(#version 310 es
precision highp float; in vec2 vPx; out vec4 o; uniform float uN;
void main() { vec2 z = vPx * 0.001; for (float i = 0.0; i < uN; ++i) z = vec2(sin(z.y * 1.3 + i), cos(z.x * 1.7 - i)); o = vec4(z, 0, 1); })");
    GLuint vao;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    fboFor(plainTexture(1920, 1080));
    glViewport(0, 0, 1920, 1080);
    glUseProgram(p);
    glUniform4f(loc(p, "uRect"), 0, 0, 1920, 1080);
    glUniform2f(loc(p, "uSize"), 1920, 1080);
    // Tuned while it has the GPU to itself, then left alone: the same work beside every painter.
    const int64_t tuned = nowNs() + 500000000;
    for (float n = 20;;) {
        const int64_t t0 = nowNs();
        glUniform1f(loc(p, "uN"), n);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();
        const double ms = double(nowNs() - t0) / 1e6;
        if (t0 > tuned) continue;
        if (ms < 3) n = std::min(n * 1.2f, 20000.f);
        else if (ms > 5) n = std::max(n * 0.9f, 1.f);
    }
}

bool runCase(const Options &o, Mode mode, const Case &cs, double hz, Result &out) {
    Egl egl;
    if (!egl.upGbm(o.node)) return false;
    stillwater::ui::setDarkOverride(1);
    stillwater::ui::Theme theme;
    stillwater::ui::loadTheme(theme);
    Core core;
    if (!core.up(o.w, o.h, o.scale)) return false;
    const int64_t made = nowNs();
    std::unique_ptr<Painter> p = Painter::make(mode, egl, theme);
    if (!p->canvas(kBar, float(o.w) / o.scale, kBarH, o.scale)) return false;
    if (cs.popout && !p->canvas(kPopout, kPopW, kPopH, o.scale)) return false;
    const int canvases = cs.popout ? 2 : 1;

    // The first pictures, unpaced (fonts, shaders), then half a second to warm up.
    p->request(kBar, stateAt(0, hz));
    if (cs.popout) p->request(kPopout, stateAt(0, hz));
    waitPaints(*p, nowNs() + 10000000000);
    out.setup = double(nowNs() - made) / 1e6;
    if (!p->front(kBar).tex) return false;

    std::vector<pid_t> others;
    if (cs.cpu) others.push_back(load(false, o.node));
    if (cs.gpu) others.push_back(load(true, o.node));
    if (!others.empty()) usleep(900000);

    const int64_t period = int64_t(1e9 / hz), reserve = int64_t(o.reserve * 1e6);
    const uint32_t warm = uint32_t(hz / 2), last = warm + uint32_t(o.seconds * hz);
    const uint32_t trip = warm + uint32_t(hz);  // stall, crash
    const bool stall = &cs == &kStall, crash = &cs == &kCrash;
    std::vector<double> cpu, paint, done;
    struct Out {
        int fd;
        int64_t start;
    };
    std::vector<Out> fences;
    int64_t lastShown = 0, cpu0 = 0;
    long paints0 = 0;
    auto collect = [&](bool all) {
        while (!fences.empty()) {
            if (all) {
                pollfd f{fences[0].fd, POLLIN, 0};
                poll(&f, 1, 2000);
            }
            const int64_t t = signalledAt(fences[0].fd);
            if (t == 0) break;
            // On screen at the first refresh after it was done.
            const int64_t start = fences[0].start, end = t > 0 ? t : nowNs();
            done.push_back(double(end - start) / 1e6);
            if (end > start + period) ++out.late;
            const int64_t shown = start + ((end - start) / period + 1) * period;
            if (lastShown) out.longest = std::max(out.longest, double(shown - lastShown) / 1e6);
            lastShown = shown;
            close(fences[0].fd);
            fences.erase(fences.begin());
        }
    };
    const int64_t t0 = nowNs() + 2 * period;
    int64_t died = 0;
    for (uint32_t i = 1; i <= last;) {
        const int64_t start = t0 + int64_t(i) * period;
        const timespec ts{time_t(start / 1000000000), long(start % 1000000000)};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
        const bool counted = i > warm;
        if (i == warm + 1) cpu0 = p->paintCpuNs, paints0 = p->paints;
        if (counted) collect(false);

        State s = stateAt(i, hz);
        if (i == trip && stall) s.stallMs = 500;
        if (i == trip && crash) s.crash = 1, died = nowNs();
        const int64_t c0 = threadCpuNs(), w0 = nowNs();
        p->drain();
        // Still at an earlier frame's paint: not waited for again (it may hang), its picture comes when it comes.
        const bool behind = p->anyBusy();
        for (int c = 0; c < canvases; ++c) {
            if (p->busy(Canvas(c))) continue;
            State mine = s;
            if (c != canvases - 1) mine.stallMs = mine.crash = 0;
            if (c == kBar) mine.px = mine.py = -1;
            p->request(Canvas(c), mine);
        }
        waitPaints(*p, behind ? 0 : start + period - reserve);
        const int64_t w1 = nowNs();
        const bool fresh = p->front(kBar).frame == i && (!cs.popout || p->front(kPopout).frame == i);
        if (died && !out.back && fresh && i > trip) out.back = double(w1 - died) / 1e6;
        core.draw(s, *p, cs.popout);
        const int fence = fenceFd(egl);
        if (counted) {
            ++out.frames;
            if (!fresh) ++out.stale;
            else paint.push_back(double(w1 - w0) / 1e6);
            cpu.push_back(double(threadCpuNs() - c0) / 1e6);
            fences.push_back({fence, start});
        } else if (fence >= 0) {
            close(fence);
        }
        // Refreshes gone by while this frame was being made got none.
        const uint32_t next = std::max(i + 1, uint32_t((nowNs() - t0) / period) + (nowNs() > t0 + int64_t(i + 1) * period ? 1u : 0u));
        if (counted) out.late += int(std::min(next, last + 1) - i - 1);
        i = next;
    }
    collect(true);
    for (pid_t pid : others) {
        ::kill(pid, SIGKILL);
        waitpid(pid, nullptr, 0);
    }
    out.core50 = at(cpu, 0.5), out.core99 = at(cpu, 0.99);
    out.paint50 = at(paint, 0.5), out.paint99 = at(paint, 0.99);
    out.done50 = at(done, 0.5), out.done99 = at(done, 0.99);
    out.painterCpu = out.frames ? double(p->paintCpuNs - cpu0) / 1e6 / out.frames : 0;
    out.restarts = p->restarts;
    out.memKb = p->memoryKb();
    (void)paints0;
    p.reset();
    egl.down();
    return true;
}

// A case in a process of its own (a clean driver, and an in-core crash is only its own). "" and `died` if it crashed.
bool apart(const Options &o, Mode m, const Case &c, double hz, Result &r, int *signal) {
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    const pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        Result mine;
        const bool ok = runCase(o, m, c, hz, mine);
        if (ok) [[maybe_unused]] ssize_t w = write(pfd[1], &mine, sizeof mine);
        _exit(ok ? 0 : 1);
    }
    close(pfd[1]);
    const bool ok = read(pfd[0], &r, sizeof r) == ssize_t(sizeof r);
    close(pfd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    *signal = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
    return ok;
}

int check(const Options &o) {
    // In lockstep, no pacing: every painter shows frame i's own interface.
    // A process has to match the raster thread exactly: the same ring, the same repaints. In place repaints less of its one
    // buffer, and a repaint's edge can round a pixel's antialiasing the other way (none do with MYSHELL_KIT_PARTIAL=0).
    std::map<int, std::vector<uint8_t>> ref;
    int bad = 0;
    for (Mode m : kModes) {
        Egl egl;
        if (!egl.upGbm(o.node)) return 1;
        stillwater::ui::setDarkOverride(1);
        stillwater::ui::Theme theme;
        stillwater::ui::loadTheme(theme);
        Core core;
        std::unique_ptr<Painter> p = Painter::make(m, egl, theme);
        if (!core.up(o.w, o.h, o.scale) || !p->canvas(kBar, float(o.w) / o.scale, kBarH, o.scale) || !p->canvas(kPopout, kPopW, kPopH, o.scale)) return 1;
        std::map<int, std::vector<uint8_t>> mine;
        long differ = 0;
        int most = 0, compared = 0;
        for (int i = 1; i <= 120; ++i) {
            State s = stateAt(uint32_t(i), 60), b = s;
            b.px = b.py = -1;
            p->request(kBar, b);
            p->request(kPopout, s);
            waitPaints(*p, nowNs() + 10000000000);
            core.draw(s, *p, true);
            if (i % 10) continue;
            const std::vector<uint8_t> now = core.read();
            if (m == Mode::InPlace) {
                ref[i] = now;
                continue;
            }
            ++compared;
            if (m == Mode::Thread) mine[i] = now;
            for (size_t k = 0; k < now.size(); ++k)
                if (const int d = std::abs(int(now[k]) - int(ref[i][k]))) differ += 1, most = std::max(most, d);
        }
        if (m == Mode::InPlace) {
            // It has to show something, or alike means nothing.
            long painted = 0;
            const std::vector<uint8_t> &a = ref[60], &z = ref[120];
            for (size_t k = 0; k < a.size(); ++k) painted += a[k] != z[k];
            std::printf("in-place      reference (%.0f %% of it moved between frames 60 and 120)\n", 100.0 * double(painted) / double(a.size()));
        } else {
            const size_t now0 = ref[10].size();
            std::printf("%-13s %d frames against %s: %ld of %zu channel values differ, by %d at most\n", modeName(m), compared, m == Mode::Thread ? "in-place" : "thread", differ, size_t(compared) * now0, most);
            bad += m == Mode::Thread ? differ > long(compared) * 100 : differ > 0;
        }
        if (m == Mode::Thread) ref = std::move(mine);
        p.reset();
        egl.down();
    }
    std::printf(bad ? "FAIL\n" : "ok: the same pictures, whoever paints them\n");
    return bad != 0;
}

int measure(const Options &o) {
    std::printf("%s, %dx%d at scale %.2f, %.0f s a case, interface wanted %.1f ms before the refresh\n", o.node.c_str(), o.w, o.h, double(o.scale), o.seconds, o.reserve);
    {
        double l[3] = {};
        if (getloadavg(l, 3) > 0 && l[0] > 2) std::printf("note: this machine is busy (load %.1f): the numbers will be worse than at rest\n", l[0]);
    }
    int failed = 0;
    for (double hz : o.hz)
        for (const Case &c : kCases) {
            if (!o.which.empty() && o.which != c.name) continue;
            std::printf("\n%s at %.0f Hz (%.1f ms): %s\n", c.name, hz, 1000 / hz, c.what);
            std::printf("  %-13s %6s %6s %6s | %-13s | %-13s | %-13s | %s\n", "painter", "frames", "late", "stale", "core ms", "paint ms", "done ms", "longest");
            std::printf("  %-13s %6s %6s %6s | %-13s | %-13s | %-13s |\n", "", "", "", "", "median    p99", "median    p99", "median    p99");
            for (Mode m : kModes) {
                if (!o.mode.empty() && o.mode != modeName(m)) continue;
                Result r;
                int sig = 0;
                if (!apart(o, m, c, hz, r, &sig)) {
                    std::printf("  %-13s FAILED (signal %d)\n", modeName(m), sig);
                    ++failed;
                    continue;
                }
                std::printf("  %-13s %6d %6d %6d | %6.2f %6.2f | %6.2f %6.2f | %6.2f %6.2f | %4.0f ms", modeName(m), r.frames, r.late, r.stale, r.core50, r.core99, r.paint50, r.paint99, r.done50, r.done99, r.longest);
                if (r.painterCpu > 0) std::printf("  (painter %.2f ms CPU a frame%s)", r.painterCpu, r.memKb ? (", " + std::to_string(r.memKb / 1024) + " MB").c_str() : "");
                std::printf("\n");
                std::fflush(stdout);
            }
        }
    for (const Case *c : {&kStall, &kCrash}) {
        if (!o.which.empty() && o.which != c->name) continue;
        std::printf("\n%s at %.0f Hz: %s\n", c->name, o.hz[0], c->what);
        for (Mode m : kModes) {
            if (!o.mode.empty() && o.mode != modeName(m)) continue;
            Options once = o;
            once.seconds = 2;
            Result r;
            int sig = 0;
            if (!apart(once, m, *c, o.hz[0], r, &sig)) {
                std::printf("  %-13s the compositor died (signal %d%s)\n", modeName(m), sig, sig ? (std::string(", ") + strsignal(sig)).c_str() : "");
                failed += !(c == &kCrash && sig == SIGABRT);
                continue;
            }
            std::printf("  %-13s longest without a new frame %4.0f ms; late %d, stale %d of %d", modeName(m), r.longest, r.late, r.stale, r.frames);
            if (r.restarts) std::printf("; interface back after %.0f ms", r.back);
            std::printf("\n");
            std::fflush(stdout);
        }
    }
    return failed != 0;
}

}  // namespace
}  // namespace splitlab

int main(int argc, char **argv) {
    using namespace splitlab;
    signal(SIGPIPE, SIG_IGN);
    // No core dumps (1, not 0: a dump piped to a program ignores 0). A process's sockets close only once its dump is written, so
    // the core would hear of a crash a second late. The real thing needs the same, or a watchdog.
    const rlimit none{1, 1};
    setrlimit(RLIMIT_CORE, &none);
    if (argc == 3 && !std::strcmp(argv[1], "--painter")) return painterMain(3, argv[2]);
    if (argc == 3 && !std::strncmp(argv[1], "--load-", 7)) return loadMain(!std::strcmp(argv[1], "--load-gpu"), argv[2]);
    Options o;
    bool doCheck = false, window = false, bad = false;
    for (int i = 1; i < argc && !bad; ++i) {
        const std::string a = argv[i];
        if (a == "--check") doCheck = true;
        else if (a == "--window") window = true;
        else if (i + 1 >= argc) bad = true;
        else if (a == "--hz") {
            o.hz.clear();
            for (const char *s = argv[++i]; s && *s; s = std::strchr(s, ',') ? std::strchr(s, ',') + 1 : nullptr) o.hz.push_back(std::clamp(std::atof(s), 10.0, 500.0));
        } else if (a == "--seconds") o.seconds = std::max(1.5, std::atof(argv[++i]));
        else if (a == "--scale") o.scale = std::clamp(float(std::atof(argv[++i])), 0.5f, 3.f);
        else if (a == "--size") bad = std::sscanf(argv[++i], "%dx%d", &o.w, &o.h) != 2;
        else if (a == "--node") o.node = argv[++i];
        else if (a == "--reserve") o.reserve = std::atof(argv[++i]);
        else if (a == "--mode") o.mode = argv[++i];
        else if (a == "--case") o.which = argv[++i];
        else bad = true;
    }
    Mode m = Mode::Process;
    if (!o.mode.empty() && !modeFrom(o.mode, &m)) bad = true;
    if (bad || o.hz.empty()) {
        std::fprintf(stderr, "usage: %s [--hz 60,165] [--seconds N] [--scale S] [--size WxH] [--node /dev/dri/renderDN] [--reserve MS]\n"
                             "          [--mode in-place|thread|process|process-safe] [--case bar|popout|cpu-busy|gpu-busy|stall|crash]\n"
                             "       %s --check | --window [--mode NAME] [--scale S]\n", argv[0], argv[0]);
        return 2;
    }
    if (o.node.empty()) o.node = defaultNode();
    if (window) return windowMain(m, o.scale);
    return doCheck ? check(o) : measure(o);
}
