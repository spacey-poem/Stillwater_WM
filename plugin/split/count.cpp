// Stands between the core and an interface layer and counts what passes (docs/split-plan.md, stage 0):
// how many messages the two would send each other as two processes, per frame, and how long the
// compositor is held. Neither side is changed; it is loaded as the plugin:
//
//   STILLWATER_COUNT_PLUGIN=/path/to/libstillwater-interface.so  STILLWATER_COUNT_OUT=/a/folder
//   myshell-core --plugin build/split/libcount.so
//
// Any probe takes it as its PLUGIN.so (scripts/probe/split_count.sh does). The counts are written each
// second. "Messages" are the calls abi.def says would be sent; bytes are their arguments' own, structs
// and strings, without headers.

#include "stillwater/plugin.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <time.h>
#include <tuple>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

enum Way { SEND, HANDLE, STATE, POINT, PIXELS, GL, LOCAL, GONE, KEEPER, EVENT, RULE, EFFECT, WAYS };
const char *const kWay[WAYS] = {"send", "handle", "state", "point", "pixels", "gl", "local", "gone", "keeper", "event", "rule", "effect"};

struct Fn {
    const char *name;
    Way way;
    bool host;
};
constexpr Fn kFns[] = {
#define H(n, w) {#n, w, true},
#define M(n, w) {#n, w, false},
#include "abi.def"
#undef H
#undef M
};
constexpr size_t N = std::size(kFns);
enum Index : size_t {
#define H(n, w) iH_##n,
#define M(n, w) iM_##n,
#include "abi.def"
#undef H
#undef M
};
// All of them, each in its place.
#define H(n, w) static_assert(offsetof(ms_host, n) == offsetof(ms_host, log) + iH_##n * sizeof(void *), "abi.def: " #n);
#define M(n, w) static_assert(offsetof(ms_module, n) == offsetof(ms_module, unload) + (iM_##n - iM_unload) * sizeof(void *), "abi.def: " #n);
#include "abi.def"
#undef H
#undef M
static_assert(sizeof(ms_host) == offsetof(ms_host, log) + iM_unload * sizeof(void *), "abi.def: a new host function is missing");
static_assert(sizeof(ms_module) == offsetof(ms_module, unload) + (N - iM_unload) * sizeof(void *), "abi.def: a new callback is missing");

constexpr bool crosses(size_t i) {
    const Way w = kFns[i].way;
    return w == SEND || w == HANDLE || w == PIXELS || w == KEEPER || w == EVENT || w == RULE;
}

ms_host real{}, mine{};
ms_module module{};
void *lib = nullptr;

uint64_t nowNs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000000 + uint64_t(t.tv_nsec);
}

// ---------- the counts ----------

struct Count {
    std::atomic<uint64_t> n{0}, bytes{0}, ns{0}, maxNs{0};  // (canvas_ready and the like come from the raster thread)
};
Count counts[N];

// The most in one frame's time (1/60 s) and in one callback, with what it was made of.
struct Pile {
    uint64_t msgs = 0, bytes = 0;
    uint32_t each[N]{};
    void add(size_t i, uint64_t b) { ++msgs, bytes += b, ++each[i]; }
};
constexpr uint64_t kFrame = 16666667;
Pile frameNow, frameMost, callNow, callMost;
size_t callMostOf = 0;
std::vector<uint32_t> frames;  // the messages of every frame that had any
uint64_t frameNo = 0, startNs = 0, writtenNs = 0, initNs = 0, dlopenNs = 0, firstPaintNs = 0;
int depth = 0;
thread_local bool compositor = false;  // on its thread

void frameRoll(uint64_t t) {
    const uint64_t no = t / kFrame;
    if (no == frameNo) return;
    if (frameNow.msgs) {
        frames.push_back(uint32_t(frameNow.msgs));
        if (frameNow.msgs > frameMost.msgs && initNs) frameMost = frameNow;
        frameNow = Pile{};
    }
    frameNo = no;
}

template <class T> size_t sizeOfOne(T v) {
    if constexpr (std::is_same_v<T, ms_str>) return v.len + 4;
    else if constexpr (!std::is_pointer_v<T>) return sizeof v;
    else return 0;
}
// An argument's bytes; a const struct * counts what it points to, times the count that follows it.
template <class Tup, size_t I> size_t argBytes(const Tup &a) {
    using T = std::tuple_element_t<I, Tup>;
    if constexpr (std::is_pointer_v<T>) {
        using P = std::remove_pointer_t<T>;
        const T p = std::get<I>(a);
        if constexpr (std::is_function_v<P> || !std::is_const_v<P>) return 0;  // an answer's place, or a callback
        else {
            if (!p) return 0;
            size_t n = 1;
            if constexpr (I + 1 < std::tuple_size_v<Tup>) {
                using U = std::tuple_element_t<I + 1, Tup>;
                // (item_rect_f's rect is followed by a curve, not a count)
                if constexpr ((std::is_same_v<U, uint32_t> || std::is_same_v<U, size_t>) && !std::is_same_v<std::remove_const_t<P>, ms_frect>)
                    n = size_t(std::get<I + 1>(a));
            }
            if constexpr (std::is_void_v<P>) return n;
            else return n * sizeof(P);
        }
    } else return sizeOfOne(std::get<I>(a));
}
template <class... A> size_t bytesOf(A... a) {
    const std::tuple<A...> t(a...);
    return [&]<size_t... I>(std::index_sequence<I...>) { return (size_t(0) + ... + argBytes<std::tuple<A...>, I>(t)); }(std::index_sequence_for<A...>{});
}

void note(size_t i, uint64_t t, size_t bytes) {
    counts[i].n.fetch_add(1, std::memory_order_relaxed);
    counts[i].bytes.fetch_add(bytes, std::memory_order_relaxed);
    if (!crosses(i) || !compositor) return;
    frameRoll(t);
    frameNow.add(i, bytes);
    if (depth) callNow.add(i, bytes);
}
void took(size_t i, uint64_t ns) {
    counts[i].ns.fetch_add(ns, std::memory_order_relaxed);
    if (ns > counts[i].maxNs.load(std::memory_order_relaxed)) counts[i].maxNs.store(ns, std::memory_order_relaxed);
}

void pile(FILE *f, const char *what, const Pile &p) {
    std::fprintf(f, "%s: %llu messages, %llu bytes:", what, (unsigned long long)p.msgs, (unsigned long long)p.bytes);
    std::vector<size_t> o;
    for (size_t i = 0; i < N; ++i)
        if (p.each[i]) o.push_back(i);
    std::sort(o.begin(), o.end(), [&](size_t a, size_t b) { return p.each[a] > p.each[b]; });
    for (size_t k = 0; k < o.size() && k < 10; ++k) std::fprintf(f, " %s %u", kFns[o[k]].name, p.each[o[k]]);
    std::fprintf(f, "\n");
}

void write(uint64_t t) {
    const char *out = std::getenv("STILLWATER_COUNT_OUT");
    if (!out) return;
    // A file a session and load (a reload starts a new one).
    const std::string to = std::string(out) + "/" + std::to_string(getpid()) + "-" + std::to_string(startNs / 1000000) + ".txt", tmp = to + ".new";
    FILE *f = std::fopen(tmp.c_str(), "w");
    if (!f) return;
    const double s = double(t - startNs) / 1e9;
    std::fprintf(f, "seconds %.1f\n", s);
    std::fprintf(f, "start: dlopen %.1f ms, init %.1f ms, first canvas painted %.1f ms after the start\n", double(dlopenNs) / 1e6, double(initNs) / 1e6,
                 firstPaintNs ? double(firstPaintNs - startNs) / 1e6 : 0.);
    std::vector<uint32_t> v = frames;
    std::sort(v.begin(), v.end());
    auto pct = [&](double p) { return v.empty() ? 0u : v[std::min(v.size() - 1, size_t(p * double(v.size())))]; };
    std::fprintf(f, "frames with messages %zu: median %u, 95%% %u, 99%% %u, most %u\n", v.size(), pct(.5), pct(.95), pct(.99), v.empty() ? 0 : v.back());
    pile(f, "busiest frame", frameMost);
    pile(f, (std::string("busiest callback (") + kFns[callMostOf].name + ")").c_str(), callMost);
    std::fprintf(f, "%-4s %-22s %-7s %9s %9s %11s %9s %9s\n", "", "name", "way", "calls", "a second", "bytes each", "mean us", "max us");
    std::vector<size_t> o;
    for (size_t i = 0; i < N; ++i)
        if (counts[i].n) o.push_back(i);
    std::sort(o.begin(), o.end(), [&](size_t a, size_t b) { return counts[a].n > counts[b].n; });
    for (size_t i : o) {
        const double n = double(counts[i].n);
        std::fprintf(f, "%-4s %-22s %-7s %9.0f %9.1f %11.0f %9.1f %9.0f\n", kFns[i].host ? "host" : "cb", kFns[i].name, kWay[kFns[i].way], n, n / s,
                     double(counts[i].bytes) / n, double(counts[i].ns) / n / 1e3, double(counts[i].maxNs) / 1e3);
    }
    std::fclose(f);
    std::rename(tmp.c_str(), to.c_str());
}

// ---------- the functions in between ----------

template <auto Member, size_t I> struct Host;
template <class R, class... A, R (*ms_host::*Member)(A...), size_t I> struct Host<Member, I> {
    static R call(A... a) {
        const uint64_t t = nowNs();
        note(I, t, bytesOf(a...));
        struct End {
            uint64_t t;
            ~End() { took(I, nowNs() - t); }
        } end{t};
        return (real.*Member)(a...);
    }
};
template <auto Member, size_t I> struct Module;
template <class R, class... A, R (*ms_module::*Member)(A...), size_t I> struct Module<Member, I> {
    static R call(A... a) {
        const uint64_t t = nowNs();
        compositor = true;
        if (I == iM_canvas_paint && !firstPaintNs) firstPaintNs = t;
        note(I, t, bytesOf(a...));
        if (depth++ == 0) callNow = Pile{};
        struct End {
            uint64_t t;
            ~End() {
                const uint64_t e = nowNs();
                took(I, e - t);
                if (--depth) return;
                if (callNow.msgs > callMost.msgs) callMost = callNow, callMostOf = I;
                if (e - writtenNs > 1000000000) writtenNs = e, write(e);
            }
        } end{t};
        return (module.*Member)(a...);
    }
};

void unload(void *self) {
    if (module.unload) module.unload(self);
    write(nowNs());
    if (lib) dlclose(lib);  // the next version's dlopen() gets a fresh one
    lib = nullptr;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int myshell_module_init(const ms_host *host, const void *stash, size_t len, ms_module *out) {
    startNs = nowNs();
    compositor = true;
    std::memcpy(&real, host, std::min(size_t(host->size), sizeof real));
    mine = real;
#define H(n, w) \
    if (real.n) mine.n = &Host<&ms_host::n, iH_##n>::call;
#define M(n, w)
#include "abi.def"
#undef H
#undef M
    auto fail = [&](const std::string &m) {
        host->log(host->ctx, 0, ms_str{m.data(), m.size()});
        return 1;
    };
    const char *path = std::getenv("STILLWATER_COUNT_PLUGIN");
    if (!path) return fail("count: no STILLWATER_COUNT_PLUGIN");
    lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    dlopenNs = nowNs() - startNs;
    if (!lib) return fail(std::string("count: ") + dlerror());
    auto init = reinterpret_cast<int (*)(const ms_host *, const void *, size_t, ms_module *)>(dlsym(lib, MS_MODULE_INIT_SYMBOL));
    const uint64_t t = nowNs();
    ++depth;
    const int rc = init ? init(&mine, stash, len, &module) : 1;
    --depth;
    initNs = nowNs() - t;
    if (rc) return rc;
    ms_module m = module;
#define H(n, w)
#define M(n, w) \
    if (module.size > offsetof(ms_module, n) && module.n) m.n = &Module<&ms_module::n, iM_##n>::call;
#include "abi.def"
#undef H
#undef M
    m.unload = &unload;
    std::memcpy(out, &m, std::min(size_t(module.size), sizeof m));
    return 0;
}
