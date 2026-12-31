// An interface layer in a process of its own (wire.hpp; the core's side is relay.cpp, which starts
// this): the plugin, unchanged, with an ms_host that sends. Timers and fd watches are this process's;
// what the plugin reads (ms_now) is here before the call it is for. It draws with a GL context of its
// own, into buffers it hands to the core (canvas.hpp).

#include "canvas.hpp"
#include "wire.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <map>
#include <mutex>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>

namespace {
using namespace split;

constexpr int sock = kSocketFd;
ms_module module{};
ms_host host{};
int64_t clockOff = 0;
std::string stashed;  // from HELLO until init

// The plugin has threads: sending is one at a time.
std::recursive_mutex sending;
Out out;               // gathered since the last packet
uint64_t handled = 0;  // packets from the core
bool said = false;     // something the core hasn't been given a COMMIT for
ms_handle picked = 0;
std::deque<Packet> later;  // came while a call waited for its answer

ms_now state{};
std::vector<ms_rect> region;
bool fresh = false;  // `state` is as of this callback

struct Timer {
    uint64_t due, every;
};
std::map<ms_handle, Timer> timers;
struct Watch {
    int fd;
    uint32_t events;
};
std::map<ms_handle, Watch> watches;
ms_handle nextLocal = 1;
std::map<ms_handle, uint32_t> pids;  // of the children the core keeps for us

uint64_t nowUs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000 + uint64_t(t.tv_nsec) / 1000;
}
[[noreturn]] void gone(const char *why) {
    std::fprintf(stderr, "stillwater-interface: %s\n", why);
    std::fflush(stderr);
    _exit(0);
}

// ---------- to the core ----------

void flush() {
    if (out.b.empty()) return;
    const Outgoing p(out);
    if (sendPacket(sock, p, true) < 0) gone("the core is gone, or done with us");
    said = true;
}
void roomFor() {
    if (out.b.size() > kPacket / 2 || out.fds.size() > kFds / 2) flush();
}
Canvases canvases;
bool draws = false;

void commit(uint64_t acked) {
    std::lock_guard l(sending);
    if (draws && canvases.paint()) {
        flush();  // (a fence is a packet of its own)
        if (const int f = canvases.finish(); f >= 0) {
            out.open(FENCE);
            out.fd(f);
            out.close();
            flush();
            ::close(f);
        }
    }
    static uint64_t last = 0;
    if (out.b.empty() && !said && acked == last) return;
    last = acked;
    out.open(COMMIT);
    out.num(acked);
    out.close();
    flush();
    said = false;
}

template <auto Member, uint32_t F> struct Send;
template <class R, class... A, R (*ms_host::*Member)(void *, A...), uint32_t F> struct Send<Member, F> {
    static R call(void *, A... a) {
        std::lock_guard l(sending);
        roomFor();
        const ms_handle own = std::exchange(picked, 0);
        out.open(F, own);
        putArgs(out, F, std::tuple<A...>(a...));
        out.close();
        if constexpr (std::is_same_v<R, ms_handle>) return own;
        else if constexpr (!std::is_void_v<R>) return R(1);
    }
};

// A person's file for the core, as a sealed copy in memory (-1: can't be read). Not the open file itself: what the core opens
// of it, /proc/self/fd/N, is held to the file's own mode, and one that only its owner may read (0600: Chrome's icons of web apps)
// stays closed to the core's account. Nor can a copy be slow to read, as a file on somebody's mount can.
int copyOf(ms_str path) {
    if (!path.len) return -1;
    const int f = ::open(std::string(path.ptr, path.len).c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (f < 0) return -1;
    struct stat s {};
    int m = ::fstat(f, &s) == 0 && S_ISREG(s.st_mode) && s.st_size <= off_t(kPacketMost) ? ::memfd_create("stillwater-file", MFD_CLOEXEC | MFD_ALLOW_SEALING) : -1;
    std::vector<char> part(m >= 0 ? 256 << 10 : 0);
    for (size_t all = 0; m >= 0;) {
        const ssize_t n = ::read(f, part.data(), part.size());
        if (n == 0) break;
        if (n < 0 && errno == EINTR) continue;
        bool ok = n > 0 && (all += size_t(n)) <= kPacketMost;
        for (ssize_t at = 0; ok && at < n;) {
            const ssize_t w = ::write(m, part.data() + at, size_t(n - at));
            if (w > 0) at += w;
            else ok = w < 0 && errno == EINTR;
        }
        if (!ok) ::close(std::exchange(m, -1));
    }
    ::close(f);
    if (m >= 0) ::fcntl(m, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
    return m;
}

// Asked, and waited for: the core answers as soon as it reads it.
struct Answer {
    Packet p;
    std::unique_ptr<In> in;
};
template <class F> Answer ask(uint32_t fn, F &&args) {
    std::lock_guard l(sending);
    roomFor();
    out.open(fn);
    args(out);
    out.close();
    flush();
    for (;;) {
        Packet p;
        if (recvPacket(sock, p, true) < 0) gone("the core is gone");
        Head h{};
        if (p.size() >= sizeof h) std::memcpy(&h, p.data(), sizeof h);
        if (h.fn != REPLY) {
            later.push_back(std::move(p));
            continue;
        }
        Answer a{std::move(p), nullptr};
        return a;
    }
}
// (made where the packet has come to rest)
In &reading(Answer &a) {
    a.in = std::make_unique<In>(a.p.data() + sizeof(Head), a.p.size() - sizeof(Head), &a.p.fds, &a.p.fdNext);
    return *a.in;
}

void readNow(In &in) {
    ms_now n{};
    in.raw(&n, sizeof n);
    const ms_rect *r = getArray<ms_rect>(in, n.region_count);
    if (in.bad) gone("a state that doesn't read");
    region.assign(r, r + (r ? n.region_count : 0));
    state = n;
    state.region_rects = region.empty() ? nullptr : region.data();
}
const ms_now *now(void *) {
    if (!fresh) {  // a timer's or an fd's callback: nothing came from the core with it
        Answer a = ask(h_now, [](Out &) {});
        readNow(reading(a));
        fresh = true;
    }
    return &state;
}

// ---------- ms_host ----------

// What is only there inside the core, or no longer asked.
template <auto Member> struct Nothing;
template <class R, class... A, R (*ms_host::*Member)(void *, A...)> struct Nothing<Member> {
    static R call(void *, A...) {
        if constexpr (!std::is_void_v<R>) return R{};
    }
};

ms_handle numbered(uint32_t fn, auto &&args) {
    picked = 0;
    Answer a = ask(fn, args);
    return reading(a).num<ms_handle>();
}

void makeHost(uint32_t coreHas) {
    ms_host &h = host;
    h.abi_version = MS_ABI_VERSION;
    h.size = std::min(uint32_t(sizeof h), coreHas);
#define H(n, w) \
    if constexpr (isSent(h_##n, w)) h.n = &Send<&ms_host::n, h_##n>::call; \
    else h.n = &Nothing<&ms_host::n>::call;
#define M(n, w)
#include "abi.def"
#undef H
#undef M
    // A crash must not take the last lines with it.
    h.log = [](void *c, int level, ms_str t) {
        Send<&ms_host::log, h_log>::call(c, level, t);
        std::lock_guard l(sending);
        if (level <= 1) flush();
    };
    h.capture_clients = [](void *, const char *exes) {
        std::lock_guard l(sending);
        out.open(h_capture_clients);
        out.str(std::string_view(exes ? exes : ""));
        out.close();
    };
    h.time_ms = [](void *) { return uint64_t(int64_t(nowUs() / 1000) + clockOff); };
    h.handle_next = [](void *, ms_handle n) { picked = n; };
    h.now = &now;
    h.timer_start = [](void *, uint32_t ms, uint32_t repeat) {
        const uint64_t every = uint64_t(ms) * 1000;
        timers[nextLocal] = {nowUs() + every, repeat ? std::max<uint64_t>(every, 1000) : 0};
        return nextLocal++;
    };
    h.timer_cancel = [](void *, ms_handle t) { timers.erase(t); };
    h.fd_watch = [](void *, int fd, uint32_t events) -> ms_handle {
        if (fd < 0 || !(events & 3)) return 0;
        watches[nextLocal] = {fd, events};
        return nextLocal++;
    };
    h.fd_unwatch = [](void *, ms_handle w) { watches.erase(w); };
    h.process_pid = [](void *, ms_handle p) -> uint32_t { return pids.count(p) ? pids[p] : 0; };
    h.owner_get = [](void *) { return state.owner; };
    h.client_pid = [](void *, ms_handle) { return state.client_pid; };
    h.idle_inhibited = [](void *c) { return now(c)->idle_inhibited; };
    h.session_locked = [](void *c) { return now(c)->locked; };
    h.pointer_focus = [](void *c) { return now(c)->pointer_focus; };
    h.pointer_node = [](void *c) { return now(c)->pointer_node; };
    h.key_char = [](void *c) { return now(c)->key_char; };
    h.remote_input_now = [](void *c) { return now(c)->remote_input; };
    h.test_input = [](void *c) { return int(now(c)->test_input); };
    h.dnd_active = [](void *c) { return int(now(c)->dnd_active); };
    h.key_repeat = [](void *c, int32_t *rate, int32_t *delay) {
        if (rate) *rate = now(c)->repeat_rate;
        if (delay) *delay = now(c)->repeat_delay;
    };

    h.node_destroy = [](void *c, ms_handle n) {
        if (draws) canvases.gone(n), canvases.unpicture(n);
        return Send<&ms_host::node_destroy, h_node_destroy>::call(c, n);
    };
    h.node_snapshot = [](void *c, ms_handle n, ms_handle surface, const ms_rect *crop) {
        if (draws) canvases.unpicture(n);
        return Send<&ms_host::node_snapshot, h_node_snapshot>::call(c, n, surface, crop);
    };
    h.node_pixels = [](void *c, ms_handle n, int32_t w, int32_t ht, const uint8_t *px) {
        if (draws) canvases.unpicture(n);
        return Send<&ms_host::node_pixels, h_node_pixels>::call(c, n, w, ht, px);
    };
    // The core's picture, shared once: then it is here.
    h.node_texture = [](void *, ms_handle n, ms_texture *to) -> int {
        if (!draws || !to) return 0;
        if (canvases.picture(n, *to)) return 1;
        Answer a = ask(h_node_share, [&](Out &o) { o.num(n); });
        In &in = reading(a);
        if (!in.num<int32_t>()) return 0;
        ms_shared_texture t{};
        in.raw(&t, sizeof t);
        for (int &f : t.fd) f = in.fd(false);
        t.fence = in.fd(true);
        return !in.bad && canvases.picture(n, t) && canvases.picture(n, *to);
    };

    h.request_json = [](void *, ms_str json, ms_reply_fn reply, void *user) -> int {
        const std::string_view j(json.ptr, json.len);
        Answer a = ask(h_request_json, [&](Out &o) {
            o.str(json);
            if (j.starts_with(kLookRequest)) o.fd(std::atoi(std::string(j.substr(kLookRequest.size())).c_str()));
        });
        In &in = reading(a);
        const int rc = in.num<int32_t>();
        for (uint32_t n = in.num<uint32_t>(); n && !in.bad; --n) {
            const ms_str s = in.str();
            if (reply && !in.bad) reply(user, s);
        }
        return rc;
    };
    h.socket_listen = [](void *, ms_str path) { return numbered(h_socket_listen, [&](Out &o) { o.str(path); }); };
    h.socket_listen_fd = [](void *, int fd) {
        const ms_handle r = numbered(h_socket_listen_fd, [&](Out &o) { o.fd(fd); });
        if (fd >= 0) ::close(fd);  // taken
        return r;
    };
    h.wayland_listen_fd = [](void *c, int fd) {
        const int r = Send<&ms_host::wayland_listen_fd, h_wayland_listen_fd>::call(c, fd);
        if (fd >= 0) ::close(fd);
        return r;
    };
    h.process_spawn = [](void *, ms_str cmd, ms_str tag) -> ms_handle {
        Answer a = ask(h_process_spawn, [&](Out &o) { o.str(cmd), o.str(tag); });
        In &in = reading(a);
        const auto p = in.num<ms_handle>();
        if (p) pids[p] = in.num<uint32_t>();
        return p;
    };
    h.surface_capture = [](void *, ms_handle s, ms_capture *cap) -> int {
        Answer a = ask(h_surface_capture, [&](Out &o) { o.num(s); });
        In &in = reading(a);
        const int rc = in.num<int32_t>();
        ms_capture got{};
        getStruct(in, got);
        if (in.bad || !rc || got.fd < 0) return 0;
        *cap = got;
        return rc;
    };
    h.icon_rgba = [](void *, ms_str path, int32_t size, uint8_t *px) -> int {
        const int f = copyOf(path);
        Answer a = ask(h_icon_rgba, [&](Out &o) { o.num(size), o.str(path), o.fd(f); });
        if (f >= 0) ::close(f);
        In &in = reading(a);
        return in.num<int32_t>() && in.raw(px, size_t(size) * size_t(size) * 4);
    };
    // Read here, as the icons: in a home folder the core may not look into.
    h.app_icon = [](void *, ms_str app, ms_str path) {
        const int f = copyOf(path);
        std::lock_guard l(sending);
        roomFor();
        out.open(h_app_icon);
        out.str(app), out.str(path), out.fd(f);
        out.close();
        if (f >= 0) ::close(f);
    };
    h.wallpaper_set = [](void *, ms_str path) {
        const int f = copyOf(path);
        std::lock_guard l(sending);
        roomFor();
        out.open(h_wallpaper_set);
        out.str(path), out.fd(f);
        out.close();
        if (f >= 0) ::close(f);
    };
    h.output_capture = [](void *, const ms_rect *r, uint32_t flags) { return numbered(h_output_capture, [&](Out &o) { o.num(flags), putArray(o, r, 1); }); };
    h.record_size = [](void *, const ms_rect *r, int32_t *w, int32_t *ht) -> int {
        Answer a = ask(h_record_size, [&](Out &o) { putArray(o, r, 1); });
        In &in = reading(a);
        const int rc = in.num<int32_t>();
        *w = in.num<int32_t>(), *ht = in.num<int32_t>();
        return rc;
    };
    h.activation_token_new = [](void *, ms_str app, char *to, uint32_t cap) -> uint32_t {
        Answer a = ask(h_activation_token_new, [&](Out &o) { o.str(app); });
        const ms_str s = reading(a).str();
        if (!to || s.len + 1 > cap) return 0;
        std::memcpy(to, s.ptr, s.len);
        to[s.len] = 0;
        return uint32_t(s.len);
    };
    h.window_damage = [](void *, uint64_t w, ms_rect *to, int most) -> int {
        Answer a = ask(h_window_damage, [&](Out &o) { o.num(w), o.num(int32_t(most)); });
        In &in = reading(a);
        const int n = in.num<int32_t>();
        if (n > 0 && to) in.raw(to, size_t(std::min(n, std::max(most, 0))) * sizeof(ms_rect));
        return n;
    };
    h.window_read = [](void *, uint64_t win, double scale, uint8_t *px, size_t cap, int32_t *w, int32_t *ht) -> int {
        Answer a = ask(h_window_read, [&](Out &o) { o.num(win), o.num(scale), o.num(uint64_t(px ? cap : 0)); });
        In &in = reading(a);
        const int rc = in.num<int32_t>();
        const auto iw = in.num<int32_t>(), ih = in.num<int32_t>();
        const auto n = in.num<uint64_t>();
        if (w) *w = iw;
        if (ht) *ht = ih;
        if (n && n <= cap) in.raw(px, size_t(n));
        return in.bad ? 0 : rc;
    };
    h.window_read_open = [](void *, uint64_t win, double scale, uint8_t *px, size_t cap, ms_rect *at) -> int {
        Answer a = ask(h_window_read_open, [&](Out &o) { o.num(win), o.num(scale), o.num(uint64_t(px ? cap : 0)); });
        In &in = reading(a);
        const int rc = in.num<int32_t>();
        ms_rect r{};
        r.x = in.num<int32_t>(), r.y = in.num<int32_t>(), r.w = in.num<int32_t>(), r.h = in.num<int32_t>();
        const auto n = in.num<uint64_t>();
        if (at) *at = in.bad ? ms_rect{} : r;
        if (n && n <= cap) in.raw(px, size_t(n));
        return in.bad ? 0 : rc;
    };
    h.window_scroll = [](void *, uint64_t w, double x, double y, double dx, double dy, uint32_t flags) -> int {
        Answer a = ask(h_window_scroll, [&](Out &o) { putArgs(o, h_window_scroll, std::tuple(w, x, y, dx, dy, flags)); });
        return reading(a).num<int32_t>();
    };
    h.pid_uid = [](void *, uint32_t pid) {
        Answer a = ask(h_pid_uid, [&](Out &o) { o.num(pid); });
        return reading(a).num<uint32_t>();
    };
    h.gpu_time = [](void *) {
        Answer a = ask(h_gpu_time, [](Out &) {});
        return reading(a).num<uint64_t>();
    };
    h.glass_view = [](void *, ms_handle item, uint32_t view, ms_handle of, float reach) {
        // (Not asked: what was sent before a question is applied and may be drawn without the rest.)
        Send<&ms_host::glass_view, h_glass_view>::call(nullptr, item, view, of, reach);
        return state.glass_sigma;
    };

    Answer a = ask(h_canvas_device, [](Out &) {});
    In &in = reading(a);
    const ms_str node = in.str();
    std::vector<uint64_t> layouts(std::min(in.num<uint32_t>(), 256u));
    in.raw(layouts.data(), layouts.size() * sizeof(uint64_t));
    std::string why = "the core has no such GPU";
    draws = !in.bad && !layouts.empty() && canvases.up(host, module, std::string(node.ptr, node.len), std::move(layouts), why);
    if (draws) canvases.fill(h);
    else why = "interface: nothing to draw with: " + why, h.log(nullptr, 0, ms_str{why.data(), why.size()});
}

// ---------- the core's packets ----------

template <auto Member, uint32_t F> struct Tell;
template <class R, class... A, R (*ms_module::*Member)(void *, A...), uint32_t F> struct Tell<Member, F> {
    static void run(In &in) {
        std::tuple<A...> t;
        if (!getArgs(in, F, t)) return;
        if constexpr (F == m_process_open) pids[std::get<0>(t)] = std::get<1>(t);
        if constexpr (F == m_output_captured) {
            // (a capture comes with a descriptor, which is the plugin's)
            if (!(module.*Member)) return;
        }
        if (module.*Member) std::apply([](A... a) { (module.*Member)(module.self, a...); }, t);
        if constexpr (F == m_process_exit) pids.erase(std::get<0>(t));
    }
};
using TellFn = void (*)(In &);
const TellFn kTell[kFns] = {
#define H(n, w) nullptr,
#define M(n, w) isTold(m_##n, w) ? &Tell<&ms_module::n, m_##n>::run : nullptr,
#include "abi.def"
#undef H
#undef M
};

// Before the core has a word for it: a new version gets this far while the one before it still runs.
ms_module_init_fn init = nullptr;
void load() {
    void *lib = dlopen(("/proc/self/fd/" + std::to_string(kPluginFd)).c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) gone(dlerror());
    ::close(kPluginFd);
    init = reinterpret_cast<ms_module_init_fn>(dlsym(lib, MS_MODULE_INIT_SYMBOL));
    if (!init) gone("no interface in it");
    std::lock_guard l(sending);
    out.open(LOADED);
    out.close();
    flush();
    said = false;  // (nothing to commit yet)
}

// Frames before builds, as the core (data/stillwater-session): its nice value, by rtkit, which wants what we
// start back at 0 (reset on fork; our own threads too).
void hurry() {
    // (Started by a person's own process, its parent isn't the core: that one says so.)
    if (!getenv("STILLWATER_INTERFACE_HURRY") && getpriority(PRIO_PROCESS, id_t(getppid())) >= 0) return;
    unsetenv("STILLWATER_INTERFACE_HURRY");
    sched_param none{};
    if (sched_setscheduler(0, SCHED_OTHER | SCHED_RESET_ON_FORK, &none) != 0) return;
    std::string me = std::to_string(getpid());
    const char *argv[] = {"busctl", "--system", "call", "org.freedesktop.RealtimeKit1", "/org/freedesktop/RealtimeKit1", "org.freedesktop.RealtimeKit1",
                          "MakeThreadHighPriorityWithPID", "tti", "--", me.c_str(), me.c_str(), "-15", nullptr};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t p = 0;
    if (posix_spawnp(&p, argv[0], &fa, nullptr, const_cast<char **>(argv), environ) == 0) std::thread([p] { waitpid(p, nullptr, 0); }).detach();
    posix_spawn_file_actions_destroy(&fa);
}

void start(std::string_view stash) {
    ms_module m{};
    const int rc = init(&host, stash.data(), stash.size(), &m);
    if (rc == 0) std::memcpy(&module, &m, std::min(size_t(m.size), sizeof m));
    std::lock_guard l(sending);
    out.open(UP);
    out.num<int32_t>(rc);
    out.close();
    flush();
    if (rc) gone("the plugin's init failed");
}

void leave() {
    if (module.unload) module.unload(module.self);
    draws = false;  // the plugin is freed: nobody to paint what was still due
    commit(handled);
    _exit(0);  // its threads have stopped; what it left mapped goes with us
}

void packet(Packet &p) {
    ++handled;
    fresh = true;
    const bool ok = eachRecord(p, [](const Head &h, In &in) {
        switch (h.fn) {
        case HELLO: {
            const auto hello = in.num<Hello>();
            const ms_str stash = in.str();
            if (in.bad || hello.moduleSize != sizeof(ms_module) || hello.build != kBuild) gone("the core's side is of another build");
            clockOff = hello.clock;
            makeHost(hello.hostSize);
            stashed.assign(stash.ptr, stash.len);
            return;
        }
        case NOW:
            readNow(in);
            if (!module.self) start(std::exchange(stashed, {}));  // the first, right after HELLO
            return;
        case UNLOAD: return leave();
        case m_canvas_shown: {
            std::tuple<ms_handle, uint32_t, uint32_t, int> t;
            if (getArgs(in, h.fn, t) && draws) canvases.shown(std::get<0>(t), std::get<1>(t), std::get<2>(t), std::get<3>(t));
            // The fence stays here; that it was shown the interface may want to know (its parts' health).
            if (!in.bad && module.canvas_shown) module.canvas_shown(module.self, std::get<0>(t), std::get<1>(t), 0, -1);
            return;
        }
        case m_command_ask: {
            const auto serial = in.num<uint64_t>();
            const ms_str text = in.str();
            std::string reply;
            if (module.command)
                module.command(module.self, text, [](void *u, ms_str s) { static_cast<std::string *>(u)->append(s.ptr, s.len); }, &reply);
            std::lock_guard l(sending);
            out.open(h_command_answer);
            out.num(serial), out.str(std::string_view(reply));
            out.close();
            return;
        }
        default:
            if (h.fn < kFns && kTell[h.fn]) kTell[h.fn](in);
            else in.bad = true;
        }
    });
    if (!ok) gone("a packet that doesn't read");
}

}  // namespace

// Plugins' saved values are encrypted, with keys root's stillwater-storaged gives only to who proves to be one of the system's
// programs (docs/storage.md "How the daemon knows who asks"): the installed process becomes itself again through
// stillwater-storage-pass, which leaves it a pass. The code comes from the core's side, which any program can play: with a pass
// this process runs nothing but root's installed interface layer, and otherwise lets the pass go first.
void prove() {
    char exe[4096];
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    std::string prefix(exe, n > 0 ? size_t(n) : 0);
    constexpr std::string_view name = "/bin/stillwater-interface";
    const bool installed = prefix.size() > name.size() && prefix.ends_with(name);
    if (installed) prefix.resize(prefix.size() - name.size());
    const char *v = getenv("STILLWATER_STORAGE_PASS_FD");
    if (!v) {
        // Replaced by an update (its name says so): the new one is of another build than the core's side. Without, until the
        // next sign-in.
        const std::string helper = prefix + "/libexec/stillwater/stillwater-storage-pass";
        if (!installed || access(helper.c_str(), X_OK) != 0) return;
        execl(helper.c_str(), helper.c_str(), "interface", nullptr);
        return;
    }
    const int pass = atoi(v);
    if (pass <= 2) return;
    fcntl(pass, F_SETFD, FD_CLOEXEC);
    const int mine = installed ? open((prefix + "/lib/stillwater/libstillwater-interface.so").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW) : -1;
    struct stat a {}, b {};
    bool same = mine >= 0 && fstat(mine, &a) == 0 && fstat(kPluginFd, &b) == 0 && S_ISREG(a.st_mode) && a.st_uid == 0 && !(a.st_mode & 022) && a.st_size == b.st_size;
    std::vector<char> x(1 << 18), y(1 << 18);
    for (off_t at = 0; same && at < a.st_size;) {
        const ssize_t k = pread(mine, x.data(), x.size(), at);
        same = k > 0 && pread(kPluginFd, y.data(), size_t(k), at) == k && std::memcmp(x.data(), y.data(), size_t(k)) == 0;
        at += k;
    }
    // Root's own file from here on, so that it is what was looked at.
    if (same) same = dup2(mine, kPluginFd) == kPluginFd;
    if (mine >= 0) ::close(mine);
    if (same) return;  // the interface layer takes the pass (storage::takePass)
    ::close(pass);
    unsetenv("STILLWATER_STORAGE_PASS_FD");
    std::fprintf(stderr, "stillwater-interface: not the installed interface layer: plugins can't save anything\n");
}

int main() {
    if (fcntl(kSocketFd, F_GETFD) < 0 || fcntl(kPluginFd, F_GETFD) < 0) return std::fprintf(stderr, "stillwater-interface: started by the core only\n"), 2;
    prove();
    fcntl(kSocketFd, F_SETFD, FD_CLOEXEC);
    fcntl(kPluginFd, F_SETFD, FD_CLOEXEC);
    ::close(kExeFd);
    prctl(PR_SET_NAME, "sw-interface");  // (started by its descriptor, it is called "5")
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (access("/etc/stillwater/allow-core-dumps", F_OK) != 0) prctl(PR_SET_DUMPABLE, 0);

    hurry();
    load();

    std::vector<pollfd> polls;
    std::vector<ms_handle> of;
    for (;;) {
        polls.assign(1, pollfd{sock, POLLIN, 0});
        of.assign(1, 0);
        for (auto &[h, w] : watches) {
            polls.push_back({w.fd, short((w.events & 1 ? POLLIN : 0) | (w.events & 2 ? POLLOUT : 0)), 0});
            of.push_back(h);
        }
        uint64_t due = UINT64_MAX;
        for (auto &[h, t] : timers) due = std::min(due, t.due);
        const uint64_t t0 = nowUs();
        const int wait = !later.empty() || due <= t0 ? 0 : due == UINT64_MAX ? -1 : int(std::min<uint64_t>((due - t0 + 999) / 1000, 3600000));
        if (poll(polls.data(), polls.size(), wait) < 0 && errno != EINTR) gone("poll");

        // What the core said, in its order; as much as there is, a frame's worth at most.
        for (int k = 0; k < 256; ++k) {
            if (!later.empty()) {
                Packet p = std::move(later.front());
                later.pop_front();
                packet(p);
                continue;
            }
            Packet p;
            const int r = recvPacket(sock, p, false);
            if (r < 0) gone("the core is gone, or done with us");
            if (r == 0) break;
            packet(p);
        }
        // The plugin's own.
        for (size_t i = 1; i < polls.size(); ++i) {
            const short e = polls[i].revents;
            if (!e || !watches.count(of[i])) continue;
            fresh = false;
            const uint32_t what = (e & (POLLIN | POLLHUP) ? 1u : 0u) | (e & POLLOUT ? 2u : 0u) | (e & (POLLERR | POLLNVAL) ? 4u : 0u);
            if (e & POLLNVAL) watches.erase(of[i]);  // closed while watched
            if (module.fd_ready) module.fd_ready(module.self, of[i], what);
        }
        const uint64_t t1 = nowUs();
        std::vector<ms_handle> fired;
        for (auto &[h, t] : timers)
            if (t.due <= t1) fired.push_back(h);
        std::sort(fired.begin(), fired.end(), [](ms_handle a, ms_handle b) { return std::pair(timers[a].due, a) < std::pair(timers[b].due, b); });
        for (ms_handle h : fired) {
            const auto it = timers.find(h);
            if (it == timers.end()) continue;  // cancelled by one before it
            if (it->second.every) it->second.due = t1 + it->second.every;
            else timers.erase(it);
            fresh = false;
            if (module.timer) module.timer(module.self, h);
        }
        commit(handled);
    }
}
