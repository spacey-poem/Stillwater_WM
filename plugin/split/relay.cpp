// The core's side of an interface layer in a process of its own (wire.hpp: what they say). The core
// loads this instead of the interface; it starts the process (process.cpp), passes on what the core
// tells and does what the process asks, a whole COMMIT at a time.
//
//   STILLWATER_INTERFACE=/path/to/libstillwater-interface.so      the interface
//   STILLWATER_INTERFACE_HOST=/path/to/stillwater-interface       the process (beside the core)
//   myshell-core --plugin build/split/librelay.so
//
// Nothing here waits for the process. Dead, silent for kHangMs or talking nonsense, it is killed and
// started again: the core has kept its connections, protocol objects and children and tells the new
// one everything (ms_host.replay), this keeps the last stash. A new build of the interface goes the
// same way after an unload; one that doesn't come up gives way to the last that did.
//
// With STILLWATER_DISPLAY the core is the display manager, in an account of its own (docs/split-plan.md,
// sections 15 and 16), and this is the part of it that knows about people. The core has it loaded once for
// itself and once for each person signed in, each with its own desk (ms_host.desk_add):
//   the door    the core's own: the login screen (stillwater-lock --greeter), always there, locked; has
//               myshell-userswitchd (root) check the password and start that person's own process
//               (person.cpp); says whose desk is on screen. It runs no interface
//   a person's  has that process's socket, and through it the interface, as them. Away from the screen it
//               goes on; what an interface sets of the screen's devices is kept and said again on return
// They tell each other (ms_host.desk_say): READY, their desktop is drawn; OUT, they signed out or their
// process is gone: the login screen.

#include <cerrno>
#include "person.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <poll.h>
#include <set>
#include <functional>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <sstream>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>

#ifndef MFD_EXEC
#define MFD_EXEC 0x0010U
#endif

extern char **environ;

namespace {
using namespace split;

constexpr uint64_t kStartMs = 30000;   // to come up in
constexpr uint64_t kMarkMs = 20000;    // up for this long: it works
constexpr uint32_t kHoldMs = 100;      // a new window's first configure waits this long at most
constexpr size_t kQueueMost = 64u << 20;
constexpr size_t kBatchMost = 65536;   // packets without a COMMIT

uint64_t nowUs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000 + uint64_t(t.tv_nsec) / 1000;
}
uint64_t nowMs() { return nowUs() / 1000; }

// The process's program, opened once: this library may be started again (a relay for a newer core that this one
// refused) after the file was replaced by one it doesn't fit.
int exe = -1;

struct Relay {
    const ms_host *core;
    std::string plugin, host;
    std::string mark;  // a file to take away once it works

    enum { Down, Starting, Up, Leaving } state = Down;
    pid_t pid = 0;
    int sock = -1;
    ms_handle readable = 0, writable = 0, tick = 0;
    std::deque<Outgoing> queue;
    size_t queued = 0;
    std::vector<Packet> batch;
    // Batches whose drawing the GPU hasn't finished, and those after them.
    struct Held {
        std::vector<Packet> packets;
        std::vector<int> fences;
        Held() = default;
        Held(Held &&o) noexcept : packets(std::move(o.packets)), fences(std::exchange(o.fences, {})) {}
        Held &operator=(Held &&) = delete;
        ~Held() { closeAll(fences); }
    };
    std::deque<Held> held;
    // From a frame's start (canvas_shown) to the canvas's next picture, for those that go on moving: how
    // many, their sum and the longest, and how many took over 6, 8.3 and 16.7 ms (165, 120, 60 Hz).
    std::map<ms_handle, uint64_t> shownAt;
    struct {
        uint64_t n = 0, sum = 0, most = 0, over[3] = {};
        void add(uint64_t us) {
            ++n, sum += us, most = std::max(most, us);
            over[0] += us > 6060, over[1] += us > 8333, over[2] += us > 16667;
        }
    } pace;
    std::vector<int> fences;         // the open batch's
    ms_handle drawing = 0;           // watches held.front()'s
    bool broken = false;             // to be taken down at the next chance (not inside a callback of the core's)
    std::string why;
    uint64_t sent = 0, acked = 0;    // packets
    uint64_t waitSince = 0;          // when it was last heard of while something is out
    uint64_t hangMs = 3000, againMs = 5000, retryAt = 0, startedAt = 0;
    uint32_t starts = 0, deaths = 0;
    std::deque<uint64_t> died;       // when, of late
    std::vector<pid_t> zombies;

    std::string stash;
    std::map<uint64_t, uint64_t> placing;  // a new window: the packet it was told in
    std::set<uint64_t> commands;           // unanswered
    uint64_t compiling = 0;                // of those, one that compiles a plugin before it answers: no hang
    struct Key {
        uint32_t sym, mods;
        uint64_t at;
    };
    std::map<uint64_t, Key> keys;          // presses it was asked about: the next one is, if it goes
    // Typing isn't told by name: a key that goes past the interface, and its release, is "a key" (0, NoSymbol),
    // but for the modifiers, whose taps it knows.
    std::tuple<uint32_t, uint32_t, uint32_t> unnamed(uint32_t sym, uint32_t mods, uint32_t pressed) const {
        const bool modifier = (sym >= 0xffe1 && sym <= 0xffee) || (sym >= 0xfe01 && sym <= 0xfe13);
        return {pressed == 1 || modifier ? sym : 0, mods, pressed};
    }
    std::set<ms_handle> nodes;
    // The last process's, left on screen as they were until the next one has drawn its own (or `ghostsUntil`).
    std::set<ms_handle> ghosts;
    uint64_t ghostsUntil = 0;
    uint32_t secure = 0;  // secure_input()
    std::set<ms_handle> blank;  // this process's canvases that have no picture yet
    bool drew = false;          // it has shown one since it came up
    // All it has begun is there: the last one's can go.
    void ghostsDone() {
        if (!ghosts.empty() && state == Up && drew && blank.empty()) ghostsGo();
    }
    void ghostsGo() {
        for (ms_handle n : ghosts) core->node_destroy(core->ctx, n);
        ghosts.clear();
        ghostsUntil = 0;
    }
    // This process's nodes are nobody's now. (One that never got to draw leaves the picture before it.)
    // But a card that had the keyboard to itself (a password's) goes with it: what is typed then goes elsewhere.
    void ghostsMake() {
        if (std::exchange(secure, 0)) ghostsGo();
        else if (ghosts.empty()) std::swap(ghosts, nodes);
        for (ms_handle n : nodes) core->node_destroy(core->ctx, n);
        nodes.clear();
        blank.clear();
        drew = false;
        ghostsUntil = 0;
    }
    std::vector<ms_key_rule> rules;
    uint32_t swipes = 0, everyAxis = 0;
    ms_now told{};
    std::vector<ms_rect> toldRegion;

    int good = -1, image = -1;  // the last build that came up, and the one running
    timespec sigTime{};
    off_t sigSize = -1, candidate = -1;
    timespec candidateTime{};

    void log(int level, const std::string &m) const { core->log(core->ctx, level, ms_str{m.data(), m.size()}); }

    // ---------- the interface's file ----------

    bool fileSig(timespec &t, off_t &n) const {
        struct stat s {};
        if (::stat(plugin.c_str(), &s) != 0) return false;
        t = s.st_mtim, n = s.st_size;
        return true;
    }
    // In sealed memory: what runs is what was read, whatever happens to the file.
    int copyOf() {
        fileSig(sigTime, sigSize);
        const int f = ::open(plugin.c_str(), O_RDONLY | O_CLOEXEC);
        // MFD_EXEC (Linux 6.3): older headers lack it, older kernels refuse it, so ask without it there.
        int m = f < 0 ? -1 : ::memfd_create("stillwater-interface", MFD_CLOEXEC | MFD_ALLOW_SEALING | MFD_EXEC);
        if (m < 0 && f >= 0 && errno == EINVAL)
            m = ::memfd_create("stillwater-interface", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        bool ok = m >= 0;
        std::vector<char> buf(1 << 20);
        while (ok) {
            const ssize_t n = ::read(f, buf.data(), buf.size());
            if (n == 0) break;
            if (n < 0 && errno == EINTR) continue;
            ok = n > 0;
            for (ssize_t at = 0; ok && at < n;) {
                const ssize_t w = ::write(m, buf.data() + at, size_t(n - at));
                if (w > 0) at += w;
                else ok = w < 0 && errno == EINTR;
            }
        }
        if (f >= 0) ::close(f);
        if (!ok) {
            log(0, "interface: can't read " + plugin + ": " + std::strerror(errno));
            if (m >= 0) ::close(m);
            return -1;
        }
        ::fcntl(m, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
        return m;
    }
    void setImage(int fd) {
        if (image >= 0 && image != good) ::close(image);
        image = fd;
    }

    // ---------- the process ----------

    // One that loads the file `so`, says LOADED and waits for HELLO. False: said why.
    bool spawn(int so_, pid_t &child, int &to) {
        if (display && person < 0) return false;
        int s[2];
        if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, s) != 0) {
            log(0, std::string("interface: socketpair: ") + std::strerror(errno));
            return false;
        }
        const int room = 1 << 20;
        for (int f : s) ::setsockopt(f, SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
        if (display) {
            child = pid_t(++numbers);
            Out o;
            o.open(P_RUN, uint64_t(child));
            o.fd(s[1]), o.fd(so_), o.fd(exe);
            o.close();
            ::close(s[1]);
            tellPerson(o);
            to = s[0];
            return true;
        }
        // Above the numbers they are given there: dup2() onto itself would leave close-on-exec set.
        const int far = ::fcntl(s[1], F_DUPFD_CLOEXEC, 10), so = ::fcntl(so_, F_DUPFD_CLOEXEC, 10);
        ::close(s[1]);
        posix_spawn_file_actions_t fa;
        posix_spawnattr_t at;
        ::posix_spawn_file_actions_init(&fa);
        ::posix_spawnattr_init(&at);
        ::posix_spawn_file_actions_adddup2(&fa, far, kSocketFd);
        ::posix_spawn_file_actions_adddup2(&fa, so, kPluginFd);
        ::posix_spawn_file_actions_adddup2(&fa, exe, kExeFd);
        ::posix_spawn_file_actions_addclosefrom_np(&fa, kExeFd + 1);
        sigset_t none;
        sigemptyset(&none);
        ::posix_spawnattr_setsigmask(&at, &none);
        ::posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID);
        char *argv[] = {host.data(), nullptr};
        // By the descriptor: an update that comes while the session runs replaces the program, and this side
        // of it stays as it is.
        const std::string path = "/proc/self/fd/" + std::to_string(kExeFd);
        const int rc = exe < 0 ? ENOENT : far < 0 || so < 0 ? EMFILE : ::posix_spawn(&child, path.c_str(), &fa, &at, argv, environ);
        ::posix_spawn_file_actions_destroy(&fa);
        ::posix_spawnattr_destroy(&at);
        if (far >= 0) ::close(far);
        if (so >= 0) ::close(so);
        if (rc != 0) {
            log(0, "interface: can't start " + host + ": " + std::strerror(rc));
            ::close(s[0]);
            return false;
        }
        to = s[0];
        return true;
    }
    // (With a display `pid` is a number of ours: another account's process can't be signalled from here.)
    void end(pid_t p) {
        if (p <= 0) return;
        if (display) {
            Out o;
            o.open(P_KILL, uint64_t(p));
            o.close();
            tellPerson(o);
            return;
        }
        ::kill(p, SIGKILL);
        zombies.push_back(p);
    }
    void start(bool first) {
        retryAt = 0;
        broken = false;
        if (door || (display && (person < 0 || leaving))) return;
        if (image < 0 && (image = copyOf()) < 0) return void(retryAt = nowMs() + 3000);
        if (next.pid && next.loaded && next.image == image) {
            pid = next.pid, sock = next.sock;
            next = {};
        } else {
            pid = 0;
            if (!spawn(image, pid, sock)) return void(retryAt = nowMs() + 3000);
        }
        state = Starting;
        ++starts;
        sent = acked = 0;
        startedAt = waitSince = nowMs();
        readable = core->fd_watch(core->ctx, sock, 1);
        log(2, "interface: process " + std::to_string(pid) + " (start " + std::to_string(starts) + ")");

        Out o;
        o.open(HELLO);
        o.num(Hello{core->size, uint32_t(sizeof(ms_module)), starts, kBuild, int64_t(core->time_ms(core->ctx)) - int64_t(nowMs())});
        o.str(std::string_view(stash));
        o.close();
        told = {};
        now(o);
        send(o);
        // Those it will have to be asked for until it says itself. (The first: none.)
        core->key_rules(core->ctx, rules.data(), uint32_t(rules.size()));
        core->input_rules(core->ctx, swipes, everyAxis);
        if (first) {  // the core tells the world after init, as any plugin
            // But not what runs for a person: that isn't the core's (takeOver), and the interface would start it again.
            for (const auto &[h, c] : children) processOpen(h, c);
            return;
        }
        core->replay(core->ctx);
        for (const auto &[h, c] : children) processOpen(h, c);
        core->key_rules(core->ctx, rules.data(), uint32_t(rules.size()));
        core->input_rules(core->ctx, swipes, everyAxis);
        // Shortcuts pressed as the last one went. (The core drops them after a second.)
        const uint64_t t = nowMs();
        std::erase_if(keys, [&](const auto &k) { return t - k.second.at > 1000; });
        for (const auto &[serial, k] : keys) {
            Out q;
            q.open(m_key_ask);
            putArgs(q, m_key_ask, std::tuple(serial, k.sym, k.mods));
            q.close();
            send(q);
        }
    }

    // It is gone, or has to go.
    void down(const std::string &reason, bool expected = false) {
        if (state == Down) return;
        const auto was = state;
        state = Down;
        broken = false;
        if (readable) core->fd_unwatch(core->ctx, readable);
        if (writable) core->fd_unwatch(core->ctx, writable);
        readable = writable = 0;
        if (sock >= 0) ::close(sock);
        sock = -1;
        end(pid);
        queue.clear();
        queued = 0;
        batch.clear();
        if (drawing) core->fd_unwatch(core->ctx, std::exchange(drawing, 0));
        held.clear();
        shownAt.clear();
        closeAll(fences);
        placing.clear();
        said.clear();
        for (uint64_t c : commands) answerCommand(c, "the interface went away");
        commands.clear();
        compiling = 0;
        ghostsMake();
        if (leaving) return void(ghostsGo());
        if (expected) return start(false);

        ++deaths;
        log(0, "interface: process " + std::to_string(pid) + ": " + reason);
        // What it had going and can't end itself. (After an unload it has.)
        if (onScreen()) {
            core->key_hold_end(core->ctx, 0);
            core->pointer_grab_end(core->ctx);
            core->cursor_hide(core->ctx, 0);
        }
        core->touch_edges(core->ctx, 0);
        // A new build that doesn't come up: the last one that did.
        if (was == Starting && good >= 0 && image != good) {
            log(0, "interface: the new build didn't come up; back to the last one");
            setImage(good);
            return start(false);
        }
        const uint64_t t = nowMs();
        died.push_back(t);
        while (died.size() > 3) died.pop_front();
        if (died.size() == 3 && t - died.front() < 15000) {  // it dies again and again
            ghostsGo();
            return void(retryAt = t + againMs);
        }
        start(false);
    }

    // A new build loads beside the running one, which goes only once that has worked.
    struct Next {
        pid_t pid = 0;
        int sock = -1, image = -1;
        ms_handle watch = 0;
        uint64_t since = 0;
        bool loaded = false;
    } next;
    void nextDrop(const char *reason) {
        if (!next.pid) return;
        if (reason) log(0, std::string("interface: the new build ") + reason + ": the running one stays");
        if (next.watch) core->fd_unwatch(core->ctx, next.watch);
        ::close(next.sock);
        if (next.image != image && next.image != good) ::close(next.image);
        end(next.pid);
        next = {};
    }
    void nextRead() {
        if (next.loaded) return;
        Packet p;
        const int r = recvPacket(next.sock, p, false);
        if (r == 0) return;
        Head h{};
        if (r > 0 && p.size() >= sizeof h) std::memcpy(&h, p.data(), sizeof h);
        if (h.fn != LOADED) return nextDrop("doesn't load");
        next.loaded = true;
        core->fd_unwatch(core->ctx, std::exchange(next.watch, 0));
        replaceBy(next.image);
    }
    void replaceBy(int fd) {
        setImage(fd);
        if (state == Down) return start(false);
        if (state != Leaving) leave();
    }
    void leave() {
        Out o;
        o.open(UNLOAD);
        o.close();
        send(o);
        state = Leaving;
        waitSince = nowMs();
    }

    // ---------- to it ----------

    void fail(std::string reason) {
        if (!broken) broken = true, why = std::move(reason);
    }
    void post(Out &o) {
        Outgoing p(o);
        if (queue.empty()) {
            const int r = sendPacket(sock, p, false);
            if (r > 0) return;
            if (r < 0) return fail("its socket closed");
        }
        queued += p.b.size() + 64;
        queue.push_back(std::move(p));
        if (queued > kQueueMost) return fail("it takes nothing any more");
        if (!writable) writable = core->fd_watch(core->ctx, sock, 2);
    }
    void send(Out &o) {
        if (state == Down || state == Leaving || broken) return;
        ++sent;
        if (sent == acked + 1 && state == Up) waitSince = nowMs();
        post(o);
    }
    void flush() {
        while (!queue.empty()) {
            const int r = sendPacket(sock, queue.front(), false);
            if (r == 0) return;
            if (r < 0) return fail("its socket closed");
            queued -= queue.front().b.size() + 64;
            queue.pop_front();
        }
        if (writable) core->fd_unwatch(core->ctx, std::exchange(writable, 0));
    }

    // What the interface reads instead of asking, ahead of the call it is for.
    void putNow(Out &o) {
        o.raw(&told, sizeof told);
        putArray(o, toldRegion.data(), toldRegion.size());
    }
    bool refreshNow() {
        ms_now n{};
        const ms_now *c = core->now(core->ctx);
        std::memcpy(&n, c, std::min(sizeof n, size_t(c->size)));
        const std::vector<ms_rect> region(n.region_rects, n.region_rects + (n.region_rects ? n.region_count : 0));
        n.region_rects = nullptr;
        n.region_count = uint32_t(region.size());
        n.size = sizeof n;
        n.apart = 1;
        if (display) n.owner = n.desk;  // (to an interface its own desktop is always the one there is)
        const bool same = std::memcmp(&n, &told, sizeof n) == 0 &&
                          (region.empty() ? toldRegion.empty()
                                          : region.size() == toldRegion.size() && std::memcmp(region.data(), toldRegion.data(), region.size() * sizeof(ms_rect)) == 0);
        told = n;
        toldRegion = region;
        return !same;
    }
    void now(Out &o) {
        if (!refreshNow()) return;
        o.open(NOW);
        putNow(o);
        o.close();
    }

    // ---------- from it ----------

    void read() {
        for (int k = 0; k < 256 && state != Down && !broken; ++k) {
            Packet p;
            const int r = recvPacket(sock, p, false);
            if (r == 0) break;
            if (r < 0) return fail("it ended");
            take(std::move(p));
        }
        if (batch.size() > kBatchMost) fail("it never commits");
    }

    // A packet is applied when the COMMIT or the call that ends a batch is there.
    void take(Packet &&p) {
        const char *d = p.data();
        bool ends = false, ok = true;
        for (size_t at = 0; at < p.size();) {
            Head h;
            if (p.size() - at < sizeof h) { ok = false; break; }
            std::memcpy(&h, d + at, sizeof h);
            if (h.size < sizeof h || h.size > p.size() - at) { ok = false; break; }
            ends = ends || h.fn == COMMIT || h.fn == UP || isCall(h.fn);
            at += h.size;
        }
        if (!ok) return fail("it sent rubbish");
        Head first{};
        if (p.size() >= sizeof first) std::memcpy(&first, d, sizeof first);
        if (first.fn == FENCE) {
            if (p.fds.size() == 1) fences.push_back(std::exchange(p.fds[0], -1));
            return;
        }
        batch.push_back(std::move(p));
        if (!ends) return;
        Held h;
        h.packets = std::exchange(batch, {});
        h.fences = std::exchange(fences, {});
        held.push_back(std::move(h));
        if (!drawing) apply();
    }
    // The batches that are ready, in their order. The core's frame never waits for a drawing.
    void apply() {
        while (!held.empty() && !broken) {
            auto &f = held.front().fences;
            while (!f.empty()) {
                pollfd p{f.back(), POLLIN, 0};
                if (::poll(&p, 1, 0) == 0) return void(drawing = core->fd_watch(core->ctx, f.back(), 1));
                ::close(f.back());
                f.pop_back();
            }
            Held h = std::move(held.front());
            held.pop_front();
            apply(h.packets);
        }
    }
    void apply(std::vector<Packet> &all) {
        for (Packet &b : all) {
            const char *what = "?";
            const bool read = eachRecord(b, [&](const Head &h, In &in) {
                what = h.fn <= UP ? kNames[h.fn] : "?";
                record(h, in);
            });
            if (!read) return fail(std::string("it sent rubbish (") + what + ")");
        }
    }

    // A file the interface read for the core (copyOf in process.cpp), as a path to open here; "" if it is anything but a sealed
    // copy: a file on somebody's mount could keep the core waiting.
    static std::string handed(int f) {
        const int want = F_SEAL_WRITE | F_SEAL_SHRINK;
        const int seals = f >= 0 ? ::fcntl(f, F_GET_SEALS) : -1;
        return seals >= 0 && (seals & want) == want ? "/proc/self/fd/" + std::to_string(f) : std::string();
    }
    // One record: the core's own function called with its arguments.
    void record(const Head &h, In &in) {
        const ms_host *c = core;
        if (isCall(h.fn)) return call(h, in);
        if (display && ofTheScreen(h, in)) return;
        switch (h.fn) {
        case COMMIT: return commit(in.num<uint64_t>());
        case UP: return up(in.num<int32_t>());
        case LOADED: return;
        case h_stash: {
            std::tuple<const void *, size_t> t;
            if (getArgs(in, h.fn, t)) stash.assign(std::get<0>(t) ? static_cast<const char *>(std::get<0>(t)) : "", std::get<0>(t) ? std::get<1>(t) : 0);
            return;
        }
        case h_request_reload: again = true; return;
        case h_spawn:
            if (!display) break;
            return personSpawn(0, false, -1, in.str());
        case h_process_signal: {
            const char *p = in.p;
            const auto process = in.num<ms_handle>();
            const auto sig = in.num<int32_t>();
            if (children.count(process) && !in.bad) {
                Out o;
                o.open(P_SIGNAL, process);
                o.num(sig);
                o.close();
                return tellPerson(o);
            }
            if (display) return;  // the core's own are none of the interface's
            in.p = p;
            break;
        }
        case h_record_start:
            if (display) return record(h.picked, in);
            break;
        case h_owner_set: case h_wayland_listen_fd:
            if (!display) break;
            in.p = in.end;  // who is on screen is for this side to say
            return;
        case h_app_icon: {
            const ms_str app = in.str();
            ms_str path = in.str();
            const std::string open = handed(in.fd(false));
            if (in.bad) return;
            if (display || !open.empty()) path = ms_str{open.data(), open.size()};  // (a name alone: not in the core's own account)
            c->app_icon(c->ctx, app, path);  // (which reads it before this returns)
            return;
        }
        case h_wallpaper_set: {
            const ms_str path = in.str();
            const int f = in.fd(true);
            // (theirs may be closed to the core's account; it reads it again for another screen)
            const int kept = display && !handed(f).empty() ? ::fcntl(f, F_DUPFD_CLOEXEC, 200 + int(++numbers % 200)) : -1;  // (another number: another picture)
            if (f >= 0) ::close(f);
            if (in.bad) return void(kept >= 0 && ::close(kept));
            const std::string open = "/proc/self/fd/" + std::to_string(kept);
            c->wallpaper_set(c->ctx, kept >= 0 ? ms_str{open.data(), open.size()} : display ? ms_str{"", 0} : path);
            if (wallpaper >= 0) ::close(wallpaper);
            wallpaper = kept;
            return;
        }
        case h_canvas_show: {
            const char *p = in.p;
            const auto node = in.num<ms_handle>();
            blank.erase(node);
            drew = true;
            if (const auto it = shownAt.find(node); it != shownAt.end()) {
                // (one that rested in between wasn't late)
                if (const uint64_t us = nowUs() - it->second; us < 50000) pace.add(us);
                shownAt.erase(it);
            }
            in.p = p;
            break;
        }
        case h_secure_input: {
            const char *p = in.p;
            secure = in.num<uint32_t>();
            in.p = p;
            break;
        }
        case h_canvas_size: {
            const char *p = in.p;
            if (const auto node = in.num<ms_handle>(); !ghosts.empty() && nodes.count(node)) blank.insert(node);
            in.p = p;
            break;
        }
        case h_node_create: if (h.picked) nodes.insert(h.picked); break;
        case h_node_destroy: {
            const char *p = in.p;
            const auto node = in.num<ms_handle>();
            const bool had = nodes.erase(node);
            blank.erase(node);
            shownAt.erase(node);
            if (had && state == Leaving && !secure && !in.bad) return void(ghosts.insert(node));  // the next one's takes its place
            in.p = p;
            break;
        }
        case h_key_rules: {
            std::tuple<const ms_key_rule *, uint32_t> t;
            const char *p = in.p;
            if (!getArgs(in, h.fn, t)) return;
            if (std::get<0>(t)) rules.assign(std::get<0>(t), std::get<0>(t) + std::get<1>(t));
            else rules.clear();
            in.p = p;
            break;
        }
        case h_key_answer: {
            const char *p = in.p;
            keys.erase(in.num<uint64_t>());
            in.p = p;
            break;
        }
        case h_input_rules: {
            const char *p = in.p;
            swipes = in.num<uint32_t>(), everyAxis = in.num<uint32_t>();
            in.p = p;
            break;
        }
        case h_capture_clients: {  // (a plain C string)
            const ms_str s = in.str();
            if (!in.bad) c->capture_clients(c->ctx, std::string(s.ptr, s.len).c_str());
            return;
        }
        case h_command_answer: {
            const uint64_t serial = in.num<uint64_t>();
            const ms_str s = in.str();
            if (serial == compiling) compiling = 0;
            if (!in.bad && commands.erase(serial)) answerCommand(serial, std::string(s.ptr, s.len));
            return;
        }
        default: break;
        }
        if (h.fn < kFns && kApply[h.fn]) kApply[h.fn](*this, h, in);
        else in.bad = true;
    }

    // A recording's encoder writes the person's file: the core's frames go to a `cat`, and from there to theirs.
    void record(ms_handle picked, In &in) {
        std::tuple<const ms_rect *, uint32_t, uint32_t, ms_str, ms_str> t;
        if (!getArgs(in, h_record_start, t)) return;
        int p[2];
        if (::pipe2(p, O_CLOEXEC) != 0) return;
        const auto &[region, flags, fps, command, tag] = t;
        ::fcntl(p[1], F_SETFD, 0);
        const std::string cat = "exec cat >&" + std::to_string(p[1]);
        core->handle_next(core->ctx, picked);
        const ms_handle h = core->record_start(core->ctx, region, flags, fps, ms_str{cat.data(), cat.size()}, tag);
        ::close(p[1]);
        if (h) {
            personSpawn(h, true, p[0], command);
            recordings.insert(h);
        }
        ::close(p[0]);
    }

    template <auto Member, uint32_t F> struct Apply;
    template <class R, class... A, R (*ms_host::*Member)(void *, A...), uint32_t F> struct Apply<Member, F> {
        static void run(Relay &r, const Head &h, In &in) {
            std::tuple<A...> t;
            if (!getArgs(in, F, t)) return;
            if (h.picked) r.core->handle_next(r.core->ctx, h.picked);
            std::apply([&](A... a) { (r.core->*Member)(r.core->ctx, a...); }, t);
        }
    };
    using ApplyFn = void (*)(Relay &, const Head &, In &);
    static const ApplyFn kApply[kFns];

    void answerCommand(uint64_t serial, const std::string &s) const { core->command_answer(core->ctx, serial, ms_str{s.data(), s.size()}); }

    void commit(uint64_t handled) {
        if (handled > sent) return fail("it answered what it wasn't told");
        if (handled != acked) waitSince = nowMs();
        acked = handled;
        ghostsDone();
        if (display && !saidReady && state == Up && drew && blank.empty()) saidReady = true, tellDoor("READY");
        for (auto it = placing.begin(); it != placing.end();) {
            if (it->second > handled) {
                ++it;
                continue;
            }
            core->window_placed(core->ctx, it->first);
            it = placing.erase(it);
        }
    }
    void up(int rc) {
        if (state != Starting) return;
        if (rc != 0) return fail("its init failed");
        state = Up;
        waitSince = nowMs();
        ghostsUntil = waitSince + 1500;  // (it may have nothing to draw)
        if (good >= 0 && good != image) ::close(good);
        good = image;
        log(2, "interface: up in " + std::to_string(nowMs() - startedAt) + " ms");
        if (display && !std::exchange(begun, true)) {
            Out o;
            o.open(P_BEGIN);
            o.close();
            tellPerson(o);
        }
        if (display && !onScreen()) {  // (else it thinks it is)
            Out o;
            now(o);
            o.open(m_desk_shown);
            putArgs(o, m_desk_shown, std::tuple<uint32_t>(0));
            o.close();
            send(o);
        }
    }

    // The ones it waits for.
    void call(const Head &h, In &in) {
        const ms_host *c = core;
        Out o;
        o.open(REPLY);
        auto text = [&] { return in.str(); };
        switch (h.fn) {
        case h_now: refreshNow(), putNow(o); break;
        case h_node_share: {
            const auto node = in.num<ms_handle>();
            if (in.bad) return;
            ms_shared_texture t{};
            const int rc = c->node_share(c->ctx, node, &t);
            o.num<int32_t>(rc);
            if (!rc) break;
            o.raw(&t, sizeof t);
            for (int &f : t.fd) {
                o.fd(f);
                if (f >= 0) ::close(f);
            }
            o.fd(t.fence);
            if (t.fence >= 0) ::close(t.fence);
            break;
        }
        case h_canvas_device: {
            char node[256] = "";
            uint64_t layouts[256];
            const uint32_t n = c->canvas_device(c->ctx, node, sizeof node, layouts, 256);
            o.str(ms_str{node, std::strlen(node)}), o.num(n), o.raw(layouts, n * sizeof *layouts);
            break;
        }
        case h_request_json: {
            const ms_str j = text();
            if (in.bad) return;
            std::vector<std::string> lines;
            if (display && std::string_view(j.ptr, j.len) == R"({"type":"quit"})") {
                signOut = true;  // (at the next chance: not from inside its own packet)
                o.num<int32_t>(1), o.num(uint32_t(0));
                break;
            }
            if (display && std::string_view(j.ptr, j.len) == R"({"type":"switch_user"})") {
                if (onScreen()) tellDoor("SWITCH");
                o.num<int32_t>(1), o.num(uint32_t(0));
                break;
            }
            if (std::string_view(j.ptr, j.len).starts_with(kLookRequest)) {
                const int f = in.fd(false);
                if (in.bad) return;
                const char *why = display && !door ? keepLook(f) : "no login screen";
                o.num<int32_t>(1), o.num(uint32_t(why ? 1 : 0));
                if (why) o.str(std::string_view(why));
                break;
            }
            if (display && !onScreen()) {  // (its look is its desk's; the monitors aren't)
                static constexpr std::string_view may[] = {R"({"type":"get_)", R"({"type":"set_tuning")", R"({"type":"set_motion_style")"};
                if (std::none_of(std::begin(may), std::end(may), [&](std::string_view m) { return std::string_view(j.ptr, j.len).starts_with(m); })) {
                    o.num<int32_t>(1), o.num(uint32_t(1)), o.str(std::string_view(R"({"type":"error","message":"not on screen"})"));
                    break;
                }
            }
            const int rc = c->request_json(c->ctx, j, [](void *u, ms_str s) { static_cast<std::vector<std::string> *>(u)->emplace_back(s.ptr, s.len); }, &lines);
            o.num<int32_t>(rc), o.num(uint32_t(lines.size()));
            for (auto &l : lines) o.str(std::string_view(l));
            break;
        }
        case h_socket_listen: {
            const ms_str path = text();
            if (in.bad) return;
            if (display) return personListen(std::string(path.ptr, path.len));
            o.num(c->socket_listen(c->ctx, path));
            break;
        }
        case h_socket_listen_fd: {
            const int fd = in.fd(true);
            if (in.bad) return;
            o.num(fd < 0 ? ms_handle(0) : c->socket_listen_fd(c->ctx, fd));
            break;
        }
        case h_process_spawn: {
            const ms_str cmd = text(), tag = text();
            if (in.bad) return;
            if (display) {  // answered when it is known (P_STARTED)
                const ms_handle h = kPersonHandle | ++numbers;
                children[h] = {0, std::string(tag.ptr, tag.len)};
                waiting[h] = h_process_spawn;
                return personSpawn(h, true, -1, cmd);
            }
            const ms_handle p = c->process_spawn(c->ctx, cmd, tag);
            o.num(p), o.num(p ? c->process_pid(c->ctx, p) : 0u);
            break;
        }
        case h_surface_capture: {
            ms_capture cap{};
            cap.fd = -1;
            const auto s = in.num<ms_handle>();
            if (in.bad) return;
            const int rc = c->surface_capture(c->ctx, s, &cap);
            o.num<int32_t>(rc);
            putStruct(o, cap);
            if (rc && cap.fd >= 0) ::close(cap.fd);
            break;
        }
        case h_icon_rgba: {
            const auto size = in.num<int32_t>();
            ms_str path = text();
            // (it read the file itself: a person's own is closed to the core's account)
            const std::string open = handed(in.fd(false));
            if (in.bad) return;
            if (display || !open.empty()) path = ms_str{open.data(), open.size()};
            std::vector<uint8_t> px(size >= 8 && size <= 512 ? size_t(size) * size_t(size) * 4 : 0);
            const int rc = px.empty() ? 0 : c->icon_rgba(c->ctx, path, size, px.data());
            o.num<int32_t>(rc);
            if (rc) o.raw(px.data(), px.size());
            break;
        }
        case h_output_capture: {
            const auto flags = in.num<uint32_t>();
            const ms_rect *r = getArray<ms_rect>(in, 1);
            if (in.bad) return;
            o.num(c->output_capture(c->ctx, r, flags));
            break;
        }
        case h_record_size: {
            const ms_rect *r = getArray<ms_rect>(in, 1);
            if (in.bad) return;
            int32_t w = 0, ht = 0;
            const int rc = c->record_size(c->ctx, r, &w, &ht);
            o.num<int32_t>(rc), o.num(w), o.num(ht);
            break;
        }
        case h_activation_token_new: {
            const ms_str app = text();
            if (in.bad) return;
            char buf[256];
            o.str(ms_str{buf, c->activation_token_new(c->ctx, app, buf, sizeof buf)});
            break;
        }
        case h_window_damage: {
            const auto w = in.num<uint64_t>();
            const auto most = in.num<int32_t>();
            if (in.bad) return;
            std::vector<ms_rect> r(size_t(std::clamp(most, 0, 4096)));
            const int n = c->window_damage(c->ctx, w, r.empty() ? nullptr : r.data(), most < 0 ? -1 : int(r.size()));
            o.num<int32_t>(n);
            if (n > 0) o.raw(r.data(), std::min(size_t(n), r.size()) * sizeof(ms_rect));
            break;
        }
        case h_window_read: {
            const auto w = in.num<uint64_t>();
            const auto scale = in.num<double>();
            const auto cap = in.num<uint64_t>();
            if (in.bad) return;
            std::vector<uint8_t> px(size_t(std::min<uint64_t>(cap, 128u << 20)));
            int32_t iw = 0, ih = 0;
            const int rc = c->window_read(c->ctx, w, scale, px.empty() ? nullptr : px.data(), px.size(), &iw, &ih);
            const size_t n = rc && iw > 0 && ih > 0 && size_t(iw) * size_t(ih) * 4 <= px.size() ? size_t(iw) * size_t(ih) * 4 : 0;
            o.num<int32_t>(rc), o.num(iw), o.num(ih), o.num(uint64_t(n));
            o.raw(px.data(), n);
            break;
        }
        case h_window_read_open: {
            const auto w = in.num<uint64_t>();
            const auto scale = in.num<double>();
            const auto cap = in.num<uint64_t>();
            if (in.bad) return;
            std::vector<uint8_t> px(size_t(std::min<uint64_t>(cap, 128u << 20)));
            ms_rect at{};
            const int rc = c->window_read_open(c->ctx, w, scale, px.empty() ? nullptr : px.data(), px.size(), &at);
            const size_t n = rc && at.w > 0 && at.h > 0 && size_t(at.w) * size_t(at.h) * 4 <= px.size() ? size_t(at.w) * size_t(at.h) * 4 : 0;
            o.num<int32_t>(rc), o.num(at.x), o.num(at.y), o.num(at.w), o.num(at.h), o.num(uint64_t(n));
            o.raw(px.data(), n);
            break;
        }
        case h_window_scroll: {
            std::tuple<uint64_t, double, double, double, double, uint32_t> t;
            if (!getArgs(in, h.fn, t)) return;
            o.num<int32_t>(std::apply([&](auto... a) { return c->window_scroll(c->ctx, a...); }, t));
            break;
        }
        case h_pid_uid: {
            const auto p = in.num<uint32_t>();
            if (in.bad) return;
            o.num(c->pid_uid(c->ctx, p));
            break;
        }
        case h_gpu_time: o.num(c->gpu_time(c->ctx)); break;
        default: in.bad = true; return;
        }
        o.close();
        post(o);
    }

    // ---------- the display manager ----------

    static constexpr ms_handle kPersonHandle = ms_handle(1) << 51;  // (below MS_HANDLE_PICKED, far above the core's own)
    static constexpr uint64_t kWelcomeMs = 8000;                    // the login screen waits this long at most for the desktop

    bool display = false;
    bool door = false;  // with it: the core's own; else a person's
    uint64_t numbers = 0;
    int person = -1;  // the socket of that person's own process; -1: nobody is signed in
    uint32_t personUid = MS_NOBODY;
    std::string personName, personToken;
    ms_handle personRead = 0, personWrite = 0;
    std::deque<Outgoing> personQueue;
    bool personReady = false, personGone = false, begun = false, leaving = false, signOut = false;
    struct Process {
        uint32_t pid = 0;
        std::string tag;
    };
    std::map<ms_handle, Process> children;        // what the interface had started
    std::map<uint64_t, uint32_t> pids;            // of the interfaces
    std::set<ms_handle> recordings;               // whose end is the encoder's, not the core's `cat`'s
    std::map<uint64_t, uint32_t> waiting;         // what the interface waits for: which call
    std::map<std::string, ms_handle> listeners;   // by path
    std::map<uint64_t, std::string> listenAsked;
    int wallpaper = -1;
    // What the next core will want, should this one crash, is with the person's process, which doesn't read it: the
    // interface's stash and what runs for it. (docs/split-plan.md, section 18)
    static constexpr const char *kKept = "stillwater-kept 1\n";
    static constexpr size_t kKeptMost = 16u << 20;
    std::string keptText;
    uint64_t keptAt = 0;
    void keep() {
        if (!begun || person < 0 || state != Up || nowMs() - keptAt < 1000) return;
        keptAt = nowMs();
        std::ostringstream o;
        o << kKept << numbers << '\n';
        for (const auto &[h, c] : children)
            if (c.pid) o << "child " << h << ' ' << c.pid << ' ' << c.tag << '\n';
        o << "stash\n" << stash;
        std::string now = o.str();
        if (now == keptText || now.size() > kKeptMost) return;
        keptText = std::move(now);
        Out k;
        k.open(P_KEEP);
        k.str(std::string_view(keptText));
        k.close();
        tellPerson(k);
    }
    // What brought the last core down, as this one found it (crates/compositor/src/crash.rs); told to whoever was there, and which
    // program it was at only to that program's owner.
    std::string lastCrash() const {
        const char *e = std::getenv("STILLWATER_LAST_CRASH");
        if (!e || !*e) return {};
        std::vector<std::string> f;
        std::istringstream in(e);
        for (std::string w; f.size() < 6 && std::getline(in, w, '\t');) f.push_back(w);
        f.resize(6);
        if (const bool nobodys = f[2] == "-1"; !nobodys && f[2] != std::to_string(personUid)) f[1] = "0", f[3] = f[4] = "", f[2] = "else";
        std::string line = "crash";
        for (const std::string &w : f) line += '\t' + w;
        return line + '\n';
    }
    void takeKept(std::string_view all) {
        if (personReady || all.size() > kKeptMost || !all.starts_with(kKept)) return;
        std::istringstream in(std::string(all.substr(std::strlen(kKept))));
        in >> numbers;
        numbers += 100000;  // (what it had started since)
        in.ignore();
        for (std::string l; std::getline(in, l) && l != "stash";) {
            std::istringstream w(l);
            std::string kind;
            ms_handle h = 0;
            Process c;
            if (!(w >> kind >> h >> c.pid) || kind != "child") continue;
            w.ignore();
            std::getline(w, c.tag);
            children[h] = c;
        }
        // Its first line says that the windows and handles in it are another core's.
        stash = "again\t1\n" + lastCrash() + std::string(std::istreambuf_iterator<char>(in), {});
        log(2, "display: " + personName + "'s session is from the core before this one");
    }

    bool onScreen() const {
        const ms_now *n = core->now(core->ctx);
        return !display || n->owner == n->desk;
    }

    // What the interface last said of the screen's devices, by function, as it came: said again when its desk is
    // back on screen (another's was, and set them for itself).
    std::map<uint32_t, std::vector<char>> said;
    static constexpr bool isDevice(uint32_t fn) {
        switch (fn) {
        case h_input_config: case h_set_keymap: case h_key_modes: case h_cursor_config: case h_capture_clients: case h_luminance_watch:
        case h_output_gamma: case h_secure_input: case h_cursor_hide: case h_cursor_named: return true;
        default: return false;
        }
    }
    // What is done with the screen, the pointer or the keys that are there now: not by somebody who is away.
    static constexpr bool isAct(uint32_t fn) {
        switch (fn) {
        case h_pointer_grab_begin: case h_pointer_grab_end: case h_pointer_warp: case h_key_tap: case h_key_hold: case h_key_hold_end:
        case h_dnd_start: case h_dnd_accept: case h_remote_input: case h_window_input: case h_clipboard_set: case h_capture_grant: case h_capture_blank:
        case h_record_start: return true;
        default: return false;
        }
    }
    // True: that was all.
    bool ofTheScreen(const Head &h, In &in) {
        const bool device = isDevice(h.fn);
        if (!device && !isAct(h.fn)) return false;
        const bool here = onScreen();
        if (device) {
            std::vector<char> &b = said[h.fn];
            b.resize(sizeof h + size_t(in.end - in.p));
            std::memcpy(b.data(), &h, sizeof h);
            std::memcpy(b.data() + sizeof h, in.p, b.size() - sizeof h);
        }
        if (here) return false;
        in.p = in.end;
        if (h.fn == h_record_start) processExit(h.picked, -1);  // (it has its number already: one that ended)
        return true;
    }
    void shown(bool on) {
        if (door) return void(on && (users(), true));
        if (!on || state == Down) return;
        const auto all = std::exchange(said, {});
        for (const auto &[fn, b] : all) {
            Head h;
            std::memcpy(&h, b.data(), sizeof h);
            std::vector<int> none;
            size_t next_ = 0;
            In in(b.data() + sizeof h, b.size() - sizeof h, &none, &next_);
            record(h, in);
        }
    }

    // Their look for the login screen (util/login_look.hpp): kept as it came, for their number only, and not read here. It is
    // memory that can't change or shrink any more, so nothing of theirs can hold up the core. Why not, or null.
    uint64_t lookAt = 0;
    const char *keepLook(int from) {
        constexpr off_t kMost = 2 << 20;
        const int seals = from >= 0 ? ::fcntl(from, F_GET_SEALS) : -1;
        struct stat st{};
        if (seals < 0 || !(seals & F_SEAL_SHRINK) || !(seals & F_SEAL_WRITE) || ::fstat(from, &st) != 0 || st.st_size <= 0 || st.st_size > kMost) return "not a look";
        if (lookAt && nowMs() - lookAt < 2000) return "later";
        lookAt = nowMs();
        const char *d = std::getenv("STILLWATER_DISPLAY_DIR");
        const std::string dir = std::string(d && *d ? d : "/var/lib/stillwater-display") + "/people", path = dir + "/" + std::to_string(personUid), fresh = path + ".new";
        ::mkdir(dir.c_str(), 0700);
        const auto fd = [](const std::string &p, int flags) { return ::open(p.c_str(), flags | O_CLOEXEC | O_NOFOLLOW, 0600); };
        std::vector<char> a(256 * 1024), b(a.size());
        struct stat was{};
        if (const int old = fd(path, O_RDONLY); old >= 0) {
            bool same = ::fstat(old, &was) == 0 && was.st_size == st.st_size;
            for (off_t at = 0; same && at < st.st_size;) {
                const ssize_t n = ::pread(from, a.data(), a.size(), at);
                same = n > 0 && ::pread(old, b.data(), size_t(n), at) == n && std::memcmp(a.data(), b.data(), size_t(n)) == 0;
                at += n;
            }
            ::close(old);
            if (same) return nullptr;
        }
        const int to = fd(fresh, O_WRONLY | O_CREAT | O_TRUNC);
        bool ok = to >= 0;
        for (off_t at = 0; ok && at < st.st_size;) {
            const ssize_t n = ::pread(from, a.data(), a.size(), at);
            ok = n > 0 && ::write(to, a.data(), size_t(n)) == n;
            at += n;
        }
        if (to >= 0) ::close(to);
        if (!ok || ::rename(fresh.c_str(), path.c_str()) != 0) {
            ::unlink(fresh.c_str());
            log(1, "display: " + personName + "'s look can't be kept: " + std::strerror(errno));
            return nullptr;  // (asking again wouldn't help)
        }
        tellDoor("LOOK");
        return nullptr;
    }

    // The two sides of it.
    bool saidReady = false;
    void tellDoor(std::string_view what) const { core->desk_say(core->ctx, ::getuid(), ms_str{what.data(), what.size()}); }
    struct Signed {
        std::string name, token;
    };
    std::map<uint32_t, Signed> people;  // the door's: who is signed in
    std::set<uint32_t> gone;            // whose desk is to go
    uint32_t greeted = MS_NOBODY;       // whose desktop the login screen waits for

    // The login screen.
    ms_handle login = 0, loginListener = 0, loginConn = 0;
    uint64_t loginAt = 0;
    bool usersWanted = false, busy = false;
    uint64_t usersAt = 0, greeting = 0;  // greeting: since when it waits for the desktop

    void tellPerson(Out &o) {
        if (person < 0) return;
        Outgoing p(o);
        if (personQueue.empty()) {
            const int r = sendPacket(person, p, false);
            if (r > 0) return;
            if (r < 0) return void(personGone = true);
        }
        personQueue.push_back(std::move(p));
        if (personQueue.size() > 4096) return void(personGone = true);
        if (!personWrite) personWrite = core->fd_watch(core->ctx, person, 2);
    }
    void flushPerson() {
        while (!personQueue.empty()) {
            const int r = sendPacket(person, personQueue.front(), false);
            if (r == 0) return;
            if (r < 0) return void(personGone = true);
            personQueue.pop_front();
        }
        if (personWrite) core->fd_unwatch(core->ctx, std::exchange(personWrite, 0));
    }
    void personSpawn(ms_handle h, bool told, int in, ms_str command) {
        Out o;
        o.open(P_SPAWN, h);
        o.num(uint32_t(told)), o.fd(in), o.str(command);
        o.close();
        tellPerson(o);
    }
    void personListen(const std::string &path) {
        if (const auto it = listeners.find(path); it != listeners.end()) return answer(it->second);
        const uint64_t n = ++numbers;
        listenAsked[n] = path;
        waiting[n] = h_socket_listen;
        Out o;
        o.open(P_LISTEN, n);
        o.str(std::string_view(path));
        o.close();
        tellPerson(o);
    }
    template <class... A> void answer(A... a) {
        Out o;
        o.open(REPLY);
        (o.num(a), ...);
        o.close();
        post(o);
    }
    void processOpen(ms_handle h, const Process &c) {
        if (!c.pid) return;
        Out o;
        o.open(m_process_open);
        o.num(h), o.num(c.pid), o.str(std::string_view(c.tag));
        o.close();
        send(o);
    }
    void processExit(ms_handle h, int32_t status) {
        if (state == Down) return;
        Out o;
        now(o);
        o.open(m_process_exit);
        o.num(h), o.num(status);
        o.close();
        send(o);
    }

    void readPerson() {
        for (int k = 0; k < 256 && person >= 0 && !personGone; ++k) {
            Packet p;
            const int r = recvPacket(person, p, false);
            if (r == 0) return;
            if (r < 0 || !eachRecord(p, [&](const Head &h, In &in) { fromPerson(h, in); })) return void(personGone = true);
        }
    }
    void fromPerson(const Head &h, In &in) {
        // The interface that asked may be gone by now: nobody to answer.
        auto asked = [&] { return waiting.erase(h.picked) && state != Down && !broken; };
        switch (h.fn) {
        case P_KEPT: {
            const ms_str s = in.str();
            if (!in.bad && s.ptr) takeKept({s.ptr, s.len});
            return;
        }
        case P_READY:
            in.str();
            // (Their session wasn't kept, for a second crash say: then of their own program only.)
            if (!std::exchange(personReady, true)) {
                if (const std::string c = lastCrash(); stash.empty() && c.find("\t" + std::to_string(personUid) + "\t") != std::string::npos) stash = c;
                start(false);
            }
            return;
        case P_STARTED: {
            const auto pid = in.num<uint32_t>();
            if (in.bad) return;
            const auto c = children.find(h.picked);
            if (c == children.end()) {
                if (!recordings.count(h.picked)) pids[h.picked] = pid;
                else if (!pid) recordings.erase(h.picked);
                return;
            }
            c->second.pid = pid;
            if (!pid) children.erase(c);
            keptAt = 0;  // (known to the next core at once, or it would start it a second time)
            if (asked()) answer(pid ? h.picked : ms_handle(0), pid);
            return;
        }
        case P_EXIT: {
            const auto status = in.num<int32_t>();
            if (in.bad) return;
            if (children.erase(h.picked)) keptAt = 0, processExit(h.picked, status);
            else if (recordings.erase(h.picked)) processExit(h.picked, status);
            return;
        }
        case P_LISTENING: {
            const int fd = in.fd(true);
            if (in.bad) return;
            const auto it = listenAsked.find(h.picked);
            if (it == listenAsked.end()) return void(fd >= 0 && ::close(fd));
            const ms_handle l = fd >= 0 ? core->socket_listen_fd(core->ctx, fd) : 0;
            if (l) listeners[it->second] = l;
            listenAsked.erase(it);
            if (asked()) answer(l);
            return;
        }
        case P_CLIENT: {
            const auto kind = in.num<uint32_t>();
            const int fd = in.fd(true);
            const ms_str exe = in.str();
            if (!in.bad && fd >= 0) core->client_add(core->ctx, kind, fd, exe);
            else if (fd >= 0) ::close(fd);
            Out o;
            o.open(P_TAKEN, h.picked);
            o.close();
            tellPerson(o);
            return;
        }
        default: in.bad = true;
        }
    }

    // One request to myshell-userswitchd, answered later; nothing here waits for it.
    struct Request {
        int fd = -1;
        ms_handle watch = 0;
        uint64_t until = 0;
        std::string in;
        std::vector<int> fds;
        std::function<void(bool, const std::string &, std::vector<int> &)> done;  // its first line is OK; all it said
    };
    std::map<uint64_t, Request> requests;
    void ask(std::string line, uint64_t ms, decltype(Request::done) done) {
        Request q;
        q.until = nowMs() + ms;
        q.done = std::move(done);
        q.fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        const char *path = std::getenv("MYSHELL_USER_SWITCH_SOCKET");
        std::snprintf(a.sun_path, sizeof a.sun_path, "%s", path && *path ? path : "/run/myshell/user-switch.sock");
        line += '\n';
        const bool ok = q.fd >= 0 && ::connect(q.fd, reinterpret_cast<const sockaddr *>(&a), sizeof a) == 0 &&
                        ::send(q.fd, line.data(), line.size(), MSG_NOSIGNAL) == ssize_t(line.size());
        ::explicit_bzero(line.data(), line.size());
        const uint64_t n = ++numbers;
        if (ok) q.watch = core->fd_watch(core->ctx, q.fd, 1);
        requests[n] = std::move(q);
        if (!ok) requests[n].until = 0;  // (said at the next tick: not from inside this call)
    }
    void readRequest(uint64_t n) {
        Request &q = requests[n];
        for (;;) {
            char b[4096];
            alignas(cmsghdr) char c[CMSG_SPACE(4 * sizeof(int))];
            iovec v{b, sizeof b};
            msghdr m{};
            m.msg_iov = &v, m.msg_iovlen = 1, m.msg_control = c, m.msg_controllen = sizeof c;
            const ssize_t got = ::recvmsg(q.fd, &m, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
            if (got < 0 && errno == EINTR) continue;
            if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
            if (got <= 0) return finish(n);
            for (cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h))
                if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
                    for (size_t k = 0; k < (h->cmsg_len - CMSG_LEN(0)) / sizeof(int); ++k) {
                        int fd;
                        std::memcpy(&fd, CMSG_DATA(h) + k * sizeof fd, sizeof fd);
                        q.fds.push_back(fd);
                    }
            q.in.append(b, size_t(got));
            if (q.in.size() > 1u << 20) return finish(n);
        }
    }
    void finish(uint64_t n) {
        Request q = std::move(requests[n]);
        requests.erase(n);
        if (q.watch) core->fd_unwatch(core->ctx, q.watch);
        if (q.fd >= 0) ::close(q.fd);
        if (q.done) q.done(q.in.rfind("OK", 0) == 0, q.in, q.fds);
        closeAll(q.fds);
    }

    // ---------- the login screen ----------

    void toLogin(const std::string &line) const {
        if (!loginConn) return;
        const std::string l = line + "\n";
        core->socket_send(core->ctx, loginConn, l.data(), l.size());
    }
    static std::string quoted(const std::string &s) {
        std::string o = "\"";
        for (const char c : s) {
            if (c == '"' || c == '\\') o += '\\', o += c;
            else if (uint8_t(c) < 0x20) o += ' ';
            else o += c;
        }
        return o + "\"";
    }
    void users() {
        if (busy) return void(usersWanted = true);
        usersWanted = false, busy = true;
        ask("LIST", 5000, [this](bool ok, const std::string &all, std::vector<int> &) {
            busy = false;
            if (!ok) {  // (it may be starting, or signing somebody out)
                if (!usersAt) log(0, "display: no answer from myshell-userswitchd: nobody can sign in yet");
                usersAt = nowMs() + 1000;
                return;
            }
            usersAt = 0;
            const uint32_t on = core->now(core->ctx)->owner;
            const auto active = people.find(on);
            const std::string from = lastOn();
            std::string j = "{\"from\":" + (from.empty() ? "0" : from) + ",\"active\":" + quoted(active == people.end() ? "-" : active->second.name) + ",\"activeUid\":" + std::to_string(on) +
                            ",\"primary\":\"-\",\"remember\":false,\"users\":[";
            std::istringstream lines(all);
            bool first = true;
            for (std::string l; std::getline(lines, l);) {
                if (l.rfind("USER ", 0) != 0) continue;  // USER <name> <uid> <signed in> <display name...>
                std::istringstream w(l.substr(5));
                std::string name, shown;
                uint32_t uid = 0;
                int in = 0;
                if (!(w >> name >> uid >> in)) continue;
                std::getline(w >> std::ws, shown);
                j += (first ? "" : ",") + ("{\"name\":" + quoted(name)) + ",\"uid\":" + std::to_string(uid) + ",\"display\":" + quoted(shown.empty() ? name : shown) +
                     ",\"unlocked\":" + (people.count(uid) ? "true" : "false") + ",\"here\":" + (people.count(uid) && !gone.count(uid) ? "true" : "false")
                     // (kept: from the core before this one, it waits for their password)
                     + ",\"kept\":" + (in && !people.count(uid) && !gone.count(uid) ? "true" : "false") + ",\"primary\":false,\"active\":" + (uid == on ? "true" : "false") + "}";
                first = false;
            }
            toLogin("EVENT:USERS " + j + "]}");
        });
    }
    void loginSays(std::string_view line) {
        const std::string l(line);
        const auto rest = [&](const char *cmd) { return l.substr(std::strlen(cmd)); };
        if (l == "GET_DARK") toLogin("EVENT:DARK 1");
        else if (l == "LIST_USERS") users();
        else if (l.rfind("PICTURES ", 0) == 0) picturesAt(rest("PICTURES "));
        else if (l == "SCREEN_OFF") coreSpawn("sleep 0.6; exec wlopm --off '*'");  // (not at once: letting go of the key would light them again)
        else if (l == "SCREEN_ON") coreSpawn("exec wlopm --on '*'");
        else if (l.rfind("POWER ", 0) == 0) {
            const std::string what = rest("POWER ");
            if (what != "suspend" && what != "reboot" && what != "off") return toLogin("EVENT:POWER denied");
            ask("POWER " + what, 10000, [this](bool ok, const std::string &, std::vector<int> &) { toLogin(ok ? "EVENT:POWER ok" : "EVENT:POWER failed"); });
        } else if (l.rfind("SWITCH_READY ", 0) == 0) {
            std::istringstream w(rest("SWITCH_READY "));
            uint32_t uid = MS_NOBODY;
            std::string token;
            w >> uid >> token;
            // Who is signed in has a lock of their own, or left their desktop open: nothing to ask here.
            if (token.empty() && people.count(uid) && !gone.count(uid) && !greeting) open(uid);
            else if (!token.empty()) signIn(uid, token);
            else toLogin("SWITCH_FAIL That account can't sign in here");
        }
    }
    // Whose desk was the last on screen, over a restart too: the login screen opens in their look.
    static std::string lastFile() {
        const char *d = std::getenv("STILLWATER_DISPLAY_DIR");
        return std::string(d && *d ? d : "/var/lib/stillwater-display") + "/last";
    }
    static std::string lastOn() {
        std::ifstream in(lastFile());
        uint32_t uid = 0;
        return in >> uid ? std::to_string(uid) : "";
    }
    static void wasOn(uint32_t uid) {
        const std::string now = std::to_string(uid), f = lastFile();
        if (lastOn() == now) return;
        std::ofstream(f + ".new") << now << '\n';
        ::rename((f + ".new").c_str(), f.c_str());
    }
    void coreSpawn(const char *c) const { core->spawn(core->ctx, ms_str{c, std::strlen(c)}); }

    // The password was right (the login screen has the token to show for it): their own process next.
    void signIn(uint32_t uid, const std::string &token) {
        const passwd *pw = ::getpwuid(uid);
        if (people.count(uid) && !gone.count(uid) && !greeting) return show(uid);
        if (!pw || uid == 0 || uid == ::getuid() || gone.count(uid) || greeting) return toLogin("SWITCH_FAIL That account can't sign in here");
        const std::string name = pw->pw_name;
        greeting = nowMs();
        ask("PERSON " + name + " " + token, 45000, [this, uid, name, token](bool ok, const std::string &all, std::vector<int> &fds) {
            if (!ok || fds.empty()) {
                greeting = 0;
                const std::string why = all.substr(0, all.find('\n'));
                log(0, "display: " + name + " can't be signed in: " + (why.empty() ? "no answer from myshell-userswitchd" : why));
                return toLogin(why == "ERR elsewhere" ? "SWITCH_FAIL You're signed in on another screen: sign out there first"
                                                      : "SWITCH_FAIL Your session couldn't be started");
            }
            // Their own of this, with the socket. (All one process: the number will do.)
            Relay r;
            r.core = core;
            r.person = std::exchange(fds[0], -1);
            r.personUid = uid, r.personName = name, r.personToken = token;
            ::fcntl(r.person, F_SETFL, ::fcntl(r.person, F_GETFL) | O_NONBLOCK);
            const std::string all_ = r.handOver();
            if (!core->desk_add(core->ctx, uid, all_.data(), all_.size())) {
                ::close(r.person);
                greeting = 0;
                ask("LOGOUT " + name, 30000, nullptr);
                return toLogin("SWITCH_FAIL Your session couldn't be started");
            }
            people[uid] = {name, token};
            greeted = uid, greeting = nowMs();
            log(2, "display: " + name + " signed in");
        });
    }
    // The people page's pictures: the login screen says where, the core fills them in (ms_host.node_desk). It sees none of it.
    struct Pictured {
        ms_handle node = 0;
        ms_rect at{};
        float radius = 0;
    };
    std::map<uint32_t, Pictured> pictures;
    uint32_t growing = MS_NOBODY;  // whose fills the screen, before their desk is there
    uint64_t growingAt = 0;
    void place(ms_handle h, const ms_rect &r, float radius, float opacity, uint32_t curve, float z = 1) const {
        ms_node n{};
        n.set = MS_NODE_SET_RECT | MS_NODE_SET_RADIUS | MS_NODE_SET_OPACITY | MS_NODE_SET_Z;
        n.curve = curve, n.rect = r, n.radius = radius, n.opacity = opacity, n.firm = 1, n.z = z;
        core->node_set(core->ctx, h, &n);
    }
    // Over every other picture, at once: one that shrank before it was as high, and stayed in front until this one was there.
    float highest = 1;
    void raise(ms_handle h) {
        ms_node n{};
        n.set = MS_NODE_SET_Z, n.curve = MS_CURVE_INSTANT, n.firm = 1, n.z = ++highest;
        core->node_set(core->ctx, h, &n);
    }
    void picturesGo() {
        for (const auto &[uid, p] : pictures) core->node_destroy(core->ctx, p.node);
        pictures.clear(), growing = MS_NOBODY, highest = 1;
    }
    // PICTURES <radius> [<uid> <x> <y> <w> <h>]...: all there are to be, px of the main monitor.
    void picturesAt(const std::string &line) {
        if (growing != MS_NOBODY) return;
        std::istringstream in(line);
        float radius = 0;
        in >> radius;
        std::map<uint32_t, ms_rect> want;
        uint32_t uid = 0;
        for (ms_rect r{}; want.size() < 32 && in >> uid >> r.x >> r.y >> r.w >> r.h;)
            if (people.count(uid) && !gone.count(uid) && r.w > 0 && r.h > 0 && r.w <= 16384 && r.h <= 16384 && std::abs(r.x) <= 16384 && std::abs(r.y) <= 16384) want[uid] = r;
        for (auto it = pictures.begin(); it != pictures.end();) {
            if (want.count(it->first)) ++it;
            else core->node_destroy(core->ctx, it->second.node), it = pictures.erase(it);
        }
        for (const auto &[who, r] : want) {
            Pictured &p = pictures[who];
            ms_handle &h = p.node;
            const bool same = h && !std::memcmp(&p.at, &r, sizeof r) && p.radius == radius;
            p.at = r, p.radius = radius;
            if (same) continue;  // (it may be on its way there)
            const bool fresh = !h;
            if (fresh) {
                h = core->node_create(core->ctx, MS_NODE_SNAPSHOT);
                if (!h || !core->node_desk(core->ctx, h, who)) {
                    if (h) core->node_destroy(core->ctx, h);
                    pictures.erase(who);
                    continue;
                }
                place(h, r, radius, 0, MS_CURVE_INSTANT);
            }
            place(h, r, radius, 1, fresh ? MS_CURVE_WINDOW_FADE : MS_CURVE_INSTANT);
        }
    }
    // Somebody signed in was chosen: their picture grows into the screen, and then it is the screen.
    void open(uint32_t uid) {
        const auto p = pictures.find(uid);
        const ms_rect all = screen();
        if (p == pictures.end() || all.w <= 0) return show(uid);
        growing = uid, growingAt = nowMs();
        raise(p->second.node);
        place(p->second.node, all, 0, 1, MS_CURVE_WINDOW_MORPH, highest);
    }
    // And the other way: they go to the login screen, and what was the screen shrinks to their picture.
    void close(uint32_t uid) {
        const auto p = pictures.find(uid);
        const ms_rect all = screen();
        const bool there = p != pictures.end() && all.w > 0 && growing == MS_NOBODY;
        if (there) place(p->second.node, all, 0, 1, MS_CURVE_INSTANT, ++highest);
        show(::getuid());
        if (there) place(p->second.node, p->second.at, p->second.radius, 1, MS_CURVE_WINDOW_MORPH, highest);
    }
    ms_rect screen() const {
        const ms_now *n = core->now(core->ctx);
        const auto px = [&](int32_t v) { return n->output_scale > 0 ? int32_t(std::ceil(v / n->output_scale)) : 0; };
        return {0, 0, px(n->output_px_w), px(n->output_px_h)};
    }
    void grown() {
        const uint32_t uid = std::exchange(growing, MS_NOBODY);
        if (people.count(uid) && !gone.count(uid)) return show(uid);
        picturesGo();
        toLogin("SWITCH_FAIL Your session ended");
    }
    // A desk on screen; from the login screen, which opens over it (once this call is over).
    void show(uint32_t uid) {
        core->owner_set(core->ctx, uid);
        if (uid != ::getuid()) wasOn(uid);
        const auto p = people.find(uid);
        // For root: polkit's answers, and the sound card and cameras (those stay until somebody else comes).
        ask(p == people.end() ? "ONSCREEN -" : "ONSCREEN " + p->second.name + " " + p->second.token, 5000, nullptr);
        if (p != people.end()) toLogin("SWITCH_GO");
    }
    // Their desktop is there: the login screen may go.
    void welcome() {
        log(2, "display: the desktop after " + std::to_string(nowMs() - greeting) + " ms");
        greeting = 0;
        show(std::exchange(greeted, MS_NOBODY));
    }
    // From a person's.
    void hears(uint32_t uid, std::string_view what) {
        const auto p = people.find(uid);
        if (!door || p == people.end()) return;
        if (what == "READY" && greeting && greeted == uid) return welcome();
        if (what == "SWITCH") {  // to the login screen, which has everybody
            if (core->now(core->ctx)->owner == uid) close(uid);
            return;
        }
        if (what == "LOOK") return toLogin("EVENT:LOOK " + std::to_string(uid));
        if (what != "OUT" || !gone.insert(uid).second) return;
        const bool here = core->now(core->ctx)->owner == uid;
        if (greeted == uid) greeted = MS_NOBODY, greeting = 0, toLogin("SWITCH_FAIL Your session ended");
        if (here) core->owner_set(core->ctx, ::getuid());
        ask("LOGOUT " + p->second.name, 30000, [this](bool, const std::string &, std::vector<int> &) { users(); });
    }
    void signedOut(const char *why) {
        if (person < 0) return;
        log(2, "display: " + personName + " signed out: " + why);
        leaving = true;
        nextDrop(nullptr);
        if (state != Down) down("signed out", true);
        ghostsGo();
        Out o;
        o.open(P_BYE);
        o.close();
        tellPerson(o);
        if (personRead) core->fd_unwatch(core->ctx, std::exchange(personRead, 0));
        if (personWrite) core->fd_unwatch(core->ctx, std::exchange(personWrite, 0));
        personQueue.clear();
        ::close(std::exchange(person, -1));
        for (const auto &[path, l] : listeners) core->socket_close(core->ctx, l);
        listeners.clear(), listenAsked.clear(), waiting.clear(), children.clear(), pids.clear(), recordings.clear();
        ::explicit_bzero(stash.data(), stash.size());
        stash.clear(), keys.clear(), placing.clear();
        retryAt = 0;
        if (wallpaper >= 0) ::close(std::exchange(wallpaper, -1));
        ::explicit_bzero(personToken.data(), personToken.size());
        personToken.clear();
        tellDoor("OUT");  // (this one is unloaded then)
    }
    void displayTick(uint64_t t) {
        std::vector<uint64_t> late;
        for (const auto &[n, q] : requests)
            if (t >= q.until) late.push_back(n);
        for (uint64_t n : late) finish(n);
        if (!door) return;
        for (auto it = gone.begin(); it != gone.end();) {
            if (!core->desk_remove(core->ctx, *it)) {
                ++it;  // (still on screen)
                continue;
            }
            ::explicit_bzero(people[*it].token.data(), people[*it].token.size());
            people.erase(*it);
            it = gone.erase(it);
        }
        if (greeted != MS_NOBODY && t - greeting > kWelcomeMs) {
            log(1, "display: the desktop is late: shown as it is");
            welcome();
        }
        if (growing != MS_NOBODY && (t - growingAt > 900 || gone.count(growing))) grown();
        if ((usersWanted && !busy) || (usersAt && t >= usersAt)) users();
        // Always one: behind a person's desktop it waits, locked, for whoever is next.
        if (!login && t - loginAt >= 1000) {
            loginAt = t;
            const char *bin = std::getenv("MYSHELL_LOCK_BIN");
            const std::string c = std::string("exec ") + (bin && *bin ? bin : "stillwater-lock") + " --greeter --people";
            login = core->process_spawn(core->ctx, ms_str{c.data(), c.size()}, ms_str{"login", 5});
            if (!login) log(0, "display: the login screen can't be started");
        }
    }

    // ---------- a newer one of this takes over ----------

    static constexpr const char *kDoor = "stillwater-door 2\n", *kPerson = "stillwater-person 2\n";
    std::string handOver() {
        std::ostringstream o;
        if (door) {
            o << kDoor << numbers << ' ' << login << ' ' << loginListener << ' ' << loginConn << '\n';
            for (const auto &[uid, p] : people)
                if (!gone.count(uid)) o << "person " << uid << ' ' << p.name << ' ' << p.token << '\n';
            for (uint32_t uid : gone) o << "gone " << uid << ' ' << people[uid].name << " -\n";
            return o.str();
        }
        o << kPerson << numbers << ' ' << person << ' ' << personUid << ' ' << personReady << ' ' << begun << ' ' << saidReady << '\n'
          << personName << ' ' << personToken << '\n';
        for (const auto &[h, c] : children)
            if (c.pid) o << "child " << h << ' ' << c.pid << ' ' << c.tag << '\n';
        for (const auto &[path, l] : listeners) o << "socket " << l << ' ' << path << '\n';
        for (ms_handle h : recordings) o << "recording " << h << '\n';
        for (ms_handle n : ghosts) o << "ghost " << n << '\n';
        o << "stash\n" << stash;
        return o.str();
    }
    void takeOver(const std::string &all) {
        door = all.rfind(kPerson, 0) != 0;
        if (door && all.rfind(kDoor, 0) != 0) return;  // the first
        std::istringstream in(all.substr(all.find('\n') + 1));
        if (door) {
            in >> numbers >> login >> loginListener >> loginConn;
            uint32_t uid = 0;
            for (std::string kind, name, token; in >> kind >> uid >> name >> token;) {
                people[uid] = {name, token};
                if (kind == "gone") gone.insert(uid);
            }
            usersWanted = true;  // (and with the answer the login screen says where its pictures go: ours went with the old one)
            return;
        }
        in >> numbers >> person >> personUid >> personReady >> begun >> saidReady >> personName >> personToken;
        in.ignore();
        for (std::string l; std::getline(in, l) && l != "stash";) {
            std::istringstream w(l);
            std::string kind;
            ms_handle h = 0;
            w >> kind >> h;
            if (kind == "child") {
                Process c;
                w >> c.pid;
                w.ignore();
                std::getline(w, c.tag);
                children[h] = c;
            } else if (kind == "socket") {
                std::string path;
                w.ignore();
                std::getline(w, path);
                listeners[path] = h;
            } else if (kind == "recording") recordings.insert(h);
            else if (kind == "ghost") ghosts.insert(h);
        }
        stash.assign(std::istreambuf_iterator<char>(in), {});
        if (person >= 0) personRead = core->fd_watch(core->ctx, person, 1);
    }

    // ---------- now and then ----------

    bool again = false;
    uint64_t tickedAt = 0;
    uint32_t slow = 0;

    // Where the core is in no callback of ours: what couldn't be done inside one.
    void settle() {
        if (broken && state != Down) {
            const bool left = state == Leaving;
            const std::string w = why;
            down(w, left);
        }
        if (std::exchange(again, false)) reload();
        if (std::exchange(signOut, false)) signedOut("asked for");
        if (std::exchange(personGone, false)) signedOut("their process ended");
    }
    void reload() {
        const int fd = copyOf();
        if (fd < 0) return;
        nextDrop(nullptr);
        if (state != Up) return replaceBy(fd);
        Next n;
        if (!spawn(fd, n.pid, n.sock)) return void(::close(fd));
        n.image = fd, n.since = nowMs();
        n.watch = core->fd_watch(core->ctx, n.sock, 1);
        next = n;
    }
    void ticked() {
        // This comes every 250 ms, unless the core has too much to do: what it is shown can be that.
        // Again and again, with it up: another one may ask for less.
        const uint64_t late = tickedAt ? nowMs() - tickedAt : 0;
        slow = state != Up || late < 1500 ? 0 : slow + 1;
        if (slow >= 4) slow = 0, fail("the core can't keep up with what it shows");
        settle();
        tickedAt = nowMs();
        std::erase_if(zombies, [](pid_t p) { return ::waitpid(p, nullptr, WNOHANG) != 0; });
        const uint64_t t = nowMs();
        if (display) displayTick(t), keep();
        if (retryAt && t >= retryAt) start(false);
        if (ghostsUntil && t >= ghostsUntil) ghostsGo();
        const auto since = [&](uint64_t then) { return t > then ? t - then : 0; };
        if (state == Starting && since(startedAt) > kStartMs) down("it didn't come up");
        else if (state == Up && acked < sent && since(waitSince) > (compiling ? std::max(kStartMs, hangMs) : hangMs)) down("it hangs");
        else if (state == Leaving && since(waitSince) > 5000) down("it didn't leave", true);
        if (next.pid && !next.loaded && since(next.since) > kStartMs) nextDrop("doesn't load");
        // It works here: the next sign-in may do it this way again (data/stillwater-session).
        if (state == Up && !mark.empty() && since(startedAt) > kMarkMs) ::unlink(std::exchange(mark, {}).c_str());
        // A new build: once it has held still for a tick (the linker is done).
        timespec st{};
        off_t n = 0;
        if (door || !fileSig(st, n)) return;
        const auto same = [](const timespec &a, const timespec &b) { return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec; };
        if (n == sigSize && same(st, sigTime)) return void(candidate = -1);
        if (n == candidate && same(st, candidateTime)) {
            candidate = -1;
            return reload();
        }
        candidate = n, candidateTime = st;
    }

    std::string status() const {
        static const char *const names[] = {"down", "starting", "up", "leaving"};
        const auto real = pids.find(uint64_t(pid));
        if (door) {
            std::string all;
            for (const auto &[uid, p] : people)
                if (!gone.count(uid)) all += "display: " + p.name + " signed in\n";
            const auto on = people.find(core->now(core->ctx)->owner);
            return (all.empty() ? "display: no one is in\n" : all) + "on screen: " + (on == people.end() ? "the login screen" : on->second.name);
        }
        return std::string("interface: ") + names[state] + " pid " + std::to_string(state == Down ? 0 : display ? pid_t(real == pids.end() ? 0 : real->second) : pid) + " start " + std::to_string(starts) +
               " deaths " + std::to_string(deaths) + " nodes " + std::to_string(nodes.size()) + " stash " + std::to_string(stash.size()) + " packets " +
               std::to_string(acked) + "/" + std::to_string(sent) + " moving " + std::to_string(pace.n) + " mean " + std::to_string(pace.n ? pace.sum / pace.n : 0) +
               " us most " + std::to_string(pace.most) + " over 165/120/60 Hz " + std::to_string(pace.over[0]) + "/" + std::to_string(pace.over[1]) + "/" +
               std::to_string(pace.over[2]);
    }

    void unload() {
        nextDrop(nullptr);
        if (state == Up || state == Starting) {
            leave();
            const uint64_t until = nowMs() + 5000;
            while (!broken) {
                pollfd p{sock, short(POLLIN | (queue.empty() ? 0 : POLLOUT)), 0};
                const uint64_t t = nowMs();
                if (t >= until || (::poll(&p, 1, int(until - t)) < 0 && errno != EINTR)) break;
                if (p.revents & POLLOUT) flush();
                if (p.revents & (POLLIN | POLLHUP)) read();
            }
        }
        if (state != Down) end(pid);  // down, it is among the zombies, or its number is somebody else's by now
        for (pid_t p : zombies) ::waitpid(p, nullptr, 0);  // all killed: nobody else would clear them up
        zombies.clear();
        if (sock >= 0) ::close(sock);
        state = Down;
        // What it drew stays until the next relay's interface has drawn its own; only that one can take it down then.
        ghostsMake();
        if (!display || leaving) ghostsGo();
        const std::string all = display ? handOver() : stash;
        core->stash(core->ctx, all.data(), all.size());
        if (good >= 0) ::close(good);
        if (image >= 0 && image != good) ::close(image);
    }
};

const Relay::ApplyFn Relay::kApply[kFns] = {
#define H(n, w) isSent(h_##n, w) && h_##n != h_capture_clients ? &Relay::Apply<&ms_host::n, h_##n>::run : nullptr,
#define M(n, w)
#include "abi.def"
#undef H
#undef M
};

// ---------- the core's callbacks ----------

template <auto Member, uint32_t F> struct Told;
template <class R, class... A, R (*ms_module::*Member)(void *, A...), uint32_t F> struct Told<Member, F> {
    static R call(void *self, A... a) {
        Relay &r = *static_cast<Relay *>(self);
        if (r.state == Relay::Down) {
            // Nobody there: a no to what has to have an answer.
            if constexpr (F == m_key_ask) r.core->key_answer(r.core->ctx, std::get<0>(std::tuple(a...)), 0);
            if constexpr (F == m_ask) r.core->answer(r.core->ctx, std::get<0>(std::tuple(a...)), 0);
        } else {
            Out o;
            r.now(o);
            o.open(F);
            if constexpr (F == m_key) putArgs(o, F, r.unnamed(a...));
            else putArgs(o, F, std::tuple<A...>(a...));
            o.close();
            r.send(o);
            if constexpr (F == m_key_ask) {
                const auto t = std::tuple(a...);
                r.keys[std::get<0>(t)] = {std::get<1>(t), std::get<2>(t), nowMs()};
            }
            if constexpr (F == m_canvas_shown) r.shownAt[std::get<0>(std::tuple(a...))] = nowUs();
            if constexpr (F == m_window) {
                const auto t = std::tuple(a...);
                if (std::get<0>(t) == MS_ADDED) r.placing[std::get<1>(t)->id] = r.sent;
                else if (std::get<0>(t) == MS_REMOVED) r.placing.erase(std::get<1>(t)->id);
            }
        }
        if constexpr (F == m_gesture) {
            const ms_gesture &g = *std::get<0>(std::tuple(a...));
            return g.kind == MS_GESTURE_SWIPE && g.fingers < 32 && (r.swipes >> g.fingers & 1);
        } else if constexpr (!std::is_void_v<R>) {
            return R{};
        }
    }
};

Relay &self(void *p) { return *static_cast<Relay *>(p); }

}  // namespace

extern "C" __attribute__((visibility("default"))) int myshell_module_init(const ms_host *host, const void *stash, size_t len, ms_module *out) {
    auto fail = [&](const std::string &m) {
        host->log(host->ctx, 0, ms_str{m.data(), m.size()});
        return 1;
    };
    if (host->abi_version != MS_ABI_VERSION || host->size < sizeof(ms_host)) return fail("relay: built for a newer core");
    const char *so = std::getenv("STILLWATER_INTERFACE");
    if (!so || !*so) return fail("relay: no STILLWATER_INTERFACE");
    auto *r = new Relay;
    r->core = host;
    r->plugin = so;
    if (const char *e = std::getenv("STILLWATER_INTERFACE_HOST"); e && *e) r->host = e;
    else {
        char exe[4096];
        const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof exe);
        r->host = std::string(exe, n > 0 ? size_t(n) : 0);
        r->host = r->host.substr(0, r->host.rfind('/') + 1) + "stillwater-interface";
    }
    if (exe < 0) exe = ::open(r->host.c_str(), O_PATH | O_CLOEXEC);
    if (const char *e = std::getenv("STILLWATER_INTERFACE_MARK"); e && *e) r->mark = e;
    if (const char *e = std::getenv("STILLWATER_INTERFACE_HANG_MS"); e && std::atoi(e) > 0) r->hangMs = uint64_t(std::atoi(e));
    if (const char *e = std::getenv("STILLWATER_INTERFACE_AGAIN_MS"); e && std::atoi(e) > 0) r->againMs = uint64_t(std::atoi(e));
    if (stash && len) r->stash.assign(static_cast<const char *>(stash), len);
    if (const char *e = std::getenv("STILLWATER_DISPLAY"); e && *e) {
        r->display = true;
        r->takeOver(std::exchange(r->stash, {}));
    }

    ms_module m{};
    m.abi_version = MS_ABI_VERSION;
    m.size = sizeof m;
    m.self = r;
#define H(n, w)
#define M(n, w) \
    if (isTold(m_##n, w)) m.n = &Told<&ms_module::n, m_##n>::call;
#include "abi.def"
#undef H
#undef M
    m.unload = [](void *p) {
        self(p).unload();
        delete &self(p);
    };
    m.timer = [](void *p, ms_handle) { self(p).ticked(); };
    m.fd_ready = [](void *p, ms_handle w, uint32_t events) {
        Relay &s = self(p);
        if (w && w == s.drawing) {
            s.core->fd_unwatch(s.core->ctx, std::exchange(s.drawing, 0));
            s.apply();
        } else if (w && w == s.next.watch) s.nextRead();
        else if (w && w == s.personRead) s.readPerson();
        else if (w && w == s.personWrite) s.flushPerson();
        else if (const auto q = std::find_if(s.requests.begin(), s.requests.end(), [&](const auto &e) { return w && e.second.watch == w; });
                 q != s.requests.end()) s.readRequest(q->first);
        else if (w == s.writable) s.flush();
        else if (w == s.readable && events) s.read();
        s.settle();
    };
    m.desk_shown = [](void *p, uint32_t on) {
        self(p).shown(on);
        if (!self(p).door) Told<&ms_module::desk_shown, m_desk_shown>::call(p, on);
    };
    m.desk_said = [](void *p, uint32_t uid, ms_str text) { self(p).hears(uid, {text.ptr, text.len}); };
    if (r->door) {
        m.socket_open = [](void *p, ms_handle listener, ms_handle conn, uint32_t pid, ms_str tag) {
            Relay &s = self(p);
            if (listener != s.loginListener && conn != s.loginConn) return Told<&ms_module::socket_open, m_socket_open>::call(p, listener, conn, pid, tag);
            if (conn == s.loginConn) return;  // (told again)
            // Only the one that was started here.
            if (!s.login || pid != s.core->process_pid(s.core->ctx, s.login)) return s.core->socket_close(s.core->ctx, conn);
            s.loginConn = conn;
        };
        m.socket_data = [](void *p, ms_handle conn, const char *line, size_t n) {
            Relay &s = self(p);
            if (conn == s.loginConn) s.loginSays({line, n});
            else Told<&ms_module::socket_data, m_socket_data>::call(p, conn, line, n);
        };
        m.socket_closed = [](void *p, ms_handle conn) {
            Relay &s = self(p);
            if (conn == s.loginConn) s.loginConn = 0, s.picturesGo();
            else Told<&ms_module::socket_closed, m_socket_closed>::call(p, conn);
        };
        m.process_open = [](void *p, ms_handle h, uint32_t pid, ms_str tag) {
            Relay &s = self(p);
            if (h != s.login) Told<&ms_module::process_open, m_process_open>::call(p, h, pid, tag);
        };
        m.process_exit = [](void *p, ms_handle h, int32_t status) {
            Relay &s = self(p);
            if (h == s.login) {
                s.login = 0;
                if (status || s.core->now(s.core->ctx)->owner == ::getuid()) s.log(0, "display: the login screen ended (" + std::to_string(status) + ")");
            }
        };
    } else if (r->display) {
        m.process_exit = [](void *p, ms_handle h, int32_t status) {  // (a recording's: the encoder's end counts, not the core's `cat`'s)
            if (!self(p).recordings.count(h)) Told<&ms_module::process_exit, m_process_exit>::call(p, h, status);
        };
    }
    if (r->door)
        m.settled = [](void *p, ms_handle h) {
            Relay &s = self(p);
            const auto g = s.pictures.find(s.growing);
            if (g != s.pictures.end() && g->second.node == h) s.grown();
        };
    m.output_captured = [](void *p, ms_handle request, const ms_capture *cap) {
        Told<&ms_module::output_captured, m_output_captured>::call(p, request, cap);
        if (cap && cap->fd >= 0) ::close(cap->fd);  // (it has a copy)
    };
    m.command_ask = [](void *p, uint64_t serial, ms_str text) {
        Relay &s = self(p);
        if (const std::string_view t{text.ptr, text.len}; s.door && t.starts_with("show ")) {
            const auto who = std::find_if(s.people.begin(), s.people.end(), [&](const auto &e) { return e.second.name == t.substr(5); });
            const bool login = t.substr(5) == "login";
            if (login) s.core->owner_set(s.core->ctx, ::getuid());
            else if (who != s.people.end()) s.show(who->first);
            return s.answerCommand(serial, login || who != s.people.end() ? "ok" : "not signed in");
        }
        if (s.state == Relay::Down) return s.answerCommand(serial, "the interface is down");
        s.commands.insert(serial);
        if (std::string_view(text.ptr, text.len).starts_with("pkg enable ")) s.compiling = serial;
        Out o;
        s.now(o);
        o.open(m_command_ask);
        o.num(serial), o.str(text);
        o.close();
        s.send(o);
    };
    m.command = [](void *p, ms_str text, ms_reply_fn reply, void *user) {
        Relay &s = self(p);
        if (std::string_view(text.ptr, text.len) == "reload") s.again = true;  // (at the next tick)
        const std::string t = s.status();
        reply(user, ms_str{t.data(), t.size()});
    };
    *out = m;
    r->tick = host->timer_start(host->ctx, 250, 1);
    host->window_hold(host->ctx, kHoldMs);
    if (r->door) {
        const char *path = "myshell-wm.sock";
        if (!r->loginListener) r->loginListener = host->socket_listen(host->ctx, ms_str{path, std::strlen(path)});
        r->displayTick(nowMs() + 1000);  // the login screen, at once
    } else if (!r->display || r->personReady) r->start(true);
    return 0;
}
