// A process that says wild things where the interface layer should be (scripts/probe/split.sh): the
// core has to stand whatever comes. It runs as stillwater-interface would (wire.hpp).
//
//   STILLWATER_HOSTILE=values   every function that is sent, well formed, with random arguments: handles
//                               that are and aren't, NaN, huge and negative numbers, long arrays
//   STILLWATER_HOSTILE=bytes    the same with bytes changed on the way
//   STILLWATER_HOSTILE=flood    never a COMMIT
//   STILLWATER_HOSTILE=big      well behaved, but all it shows is huge: glass, shadows, pictures, windows
// Each start is another seed (its pid), or STILLWATER_HOSTILE_SEED.

#include "wire.hpp"

#include <cstdlib>
#include <cmath>
#include <poll.h>
#include <random>

namespace {
using namespace split;

std::mt19937_64 rnd;
std::vector<uint64_t> handles;  // seen in what the core said, and made here
uint64_t made = (uint64_t(1) << 52) + (uint64_t(1) << 50);
std::deque<std::vector<uint64_t>> room;  // what pointers point to, until sent

uint64_t below(uint64_t n) { return rnd() % n; }
template <class T> T number() {
    if constexpr (std::is_floating_point_v<T>) {
        const T wild[] = {T(0), T(1), T(-1), T(NAN), T(INFINITY), T(-INFINITY), T(1e30), T(-1e30), T(1e-30), T(0.5)};
        return below(3) ? T(int64_t(below(4000)) - 1000) / T(3) : wild[below(std::size(wild))];
    } else if constexpr (sizeof(T) == 8) {
        return !handles.empty() && below(8) ? T(handles[below(handles.size())]) : T(rnd() >> below(64));
    } else {
        const int64_t wild[] = {0, 1, -1, 2147483647, -2147483647 - 1, 65535, 4294967295};
        return below(4) ? T(below(below(2) ? 8 : 3000)) : T(wild[below(std::size(wild))]);
    }
}
ms_str text() {
    static const char *const some[] = {"", "w1", "w2", "overview", "xx-large", "ext_background_effect_manager_v1", "\xff\xfe", "%s%n", "/nonexistent/a.png"};
    const char *s = some[below(std::size(some))];
    return {s, std::strlen(s)};
}
// Plain structs are rows of 4-byte fields, floats or not: each gets either.
template <class T> void fill(T &v) {
    if constexpr (std::is_arithmetic_v<T>) {
        v = number<T>();
    } else if constexpr (std::is_same_v<T, ms_str>) {
        v = text();
    } else {
        auto *w = reinterpret_cast<char *>(&v);
        for (size_t k = 0; k + 4 <= sizeof v; k += 4) {
            const uint32_t u = below(2) ? number<uint32_t>() : 0;
            const float f = number<float>();
            std::memcpy(w + k, below(2) ? static_cast<const void *>(&u) : &f, 4);
        }
    }
}
template <class T> const T *some(size_t n) {
    room.emplace_back((n * sizeof(T) + 7) / 8 + 1);
    T *a = reinterpret_cast<T *>(room.back().data());
    for (size_t k = 0; k < n; ++k) {
        fill(a[k]);
        if constexpr (std::is_same_v<T, ms_node>) {
            a[k].icon = text();
            a[k].ncatch = uint32_t(below(6)), a[k].catch_rects = some<ms_rect>(a[k].ncatch);
            a[k].nshapes = uint32_t(below(12)), a[k].shapes = some<ms_shape>(a[k].nshapes);
        } else if constexpr (std::is_same_v<T, ms_arg>) {
            a[k].type = uint32_t(below(10));
            const ms_str s = text();
            a[k].data = below(4) ? s.ptr : nullptr, a[k].len = s.len;
            a[k].i = a[k].type == MS_ARG_FD ? (below(2) ? 1 : -1) : a[k].i;
        } else if constexpr (std::is_same_v<T, ms_dnd_item>) {
            a[k].mime = text();
            const ms_str s = text();
            a[k].data = s.ptr, a[k].len = s.len;
        } else if constexpr (std::is_same_v<T, ms_keymap>) {
            a[k].layout = text(), a[k].variant = text(), a[k].options = text(), a[k].keymap = {};
        }
    }
    return a;
}

template <auto Member, uint32_t F> struct Wild;
template <class R, class... A, R (*ms_host::*Member)(void *, A...), uint32_t F> struct Wild<Member, F> {
    static void run(Out &o) {
        std::tuple<A...> t;
        uint64_t own = 0;
        if constexpr (std::is_same_v<R, ms_handle>) {
            own = below(16) ? ++made : rnd();
            handles.push_back(own);
        }
        [&]<size_t... I>(std::index_sequence<I...>) {
            (([&] {
                 using T = std::tuple_element_t<I, std::tuple<A...>>;
                 if constexpr (!std::is_pointer_v<T>) {
                     fill(std::get<I>(t));
                     if constexpr (std::is_same_v<T, int>)
                         if (int(I) == fdArg(F)) std::get<I>(t) = below(2) ? 1 : -1;
                 }
             }()),
             ...);
            // An array's count: small, and true (a false one is `bytes`' to find).
            for (const Array &a : kArrays)
                if (a.fn == F)
                    (([&] {
                         if constexpr (std::is_integral_v<std::tuple_element_t<I, std::tuple<A...>>>)
                             if (int(I) == a.count) std::get<I>(t) = std::tuple_element_t<I, std::tuple<A...>>(below(20));
                     }()),
                     ...);
            if (F == h_node_pixels)
                (([&] {
                     if constexpr (std::is_same_v<std::tuple_element_t<I, std::tuple<A...>>, int32_t>) std::get<I>(t) = int32_t(below(64));
                 }()),
                 ...);
            (([&] {
                 using T = std::tuple_element_t<I, std::tuple<A...>>;
                 if constexpr (kSent<T>)
                     std::get<I>(t) = below(8) ? some<Element<T>>(arrayCount(F, int(I), t)) : nullptr;
             }()),
             ...);
        }(std::index_sequence_for<A...>{});
        o.open(F, own);
        putArgs(o, F, t);
        o.close();
    }
};
using Fnp = void (*)(Out &);
// Not: what would really do something to the machine or end the session.
constexpr bool harmless(uint32_t fn) {
    return fn != h_spawn && fn != h_record_start && fn != h_owner_set && fn != h_wayland_listen_fd && fn != h_capture_clients && fn != h_request_reload &&
           fn != h_stash && fn != h_log && fn != h_window_close;
}
const Fnp kWild[] = {
#define H(n, w) isSent(h_##n, w) && harmless(h_##n) ? &Wild<&ms_host::n, h_##n>::run : nullptr,
#define M(n, w)
#include "abi.def"
#undef H
#undef M
};

// Every size asks for the graphics memory of tens of screens.
void big(Out &o, int round) {
    static std::vector<ms_handle> nodes;
    auto side = [] { return int32_t(6000 + below(24000)); };
    if (nodes.size() < 300) {
        const uint32_t kinds[] = {MS_NODE_RECT, MS_NODE_CASTER, MS_NODE_SNAPSHOT, MS_NODE_CANVAS};
        nodes.push_back(++made);
        o.open(h_node_create, made), putArgs(o, h_node_create, std::tuple(kinds[nodes.size() % 4])), o.close();
    }
    const ms_handle one = nodes[below(nodes.size())];
    ms_node n{};
    n.set = MS_NODE_SET_RECT | MS_NODE_SET_Z | MS_NODE_SET_COLOR | MS_NODE_SET_MATERIAL | MS_NODE_SET_RIM | MS_NODE_SET_SHADOW | MS_NODE_SET_SPACE;
    n.rect = {-int32_t(below(3000)), -int32_t(below(3000)), side(), side()};
    n.z = 1.f + float(below(40)), n.color[0] = n.color[3] = 0.5f;
    n.material = uint32_t(below(3)), n.rim = 1, n.shadow = 1, n.space = MS_SPACE_SCREEN;
    o.open(h_node_set), putArgs(o, h_node_set, std::tuple(one, static_cast<const ms_node *>(&n))), o.close();
    o.open(h_canvas_size), putArgs(o, h_canvas_size, std::tuple(one, int32_t(8192), int32_t(8192), 0u)), o.close();
    for (int k = 0; k < 4 && !handles.empty(); ++k) {
        const ms_handle surface = handles[below(handles.size())];
        const ms_rect crop{0, 0, side(), side()};
        o.open(h_node_snapshot), putArgs(o, h_node_snapshot, std::tuple(one, surface, &crop)), o.close();
        ms_item i{};
        i.set = MS_ITEM_RECT | MS_ITEM_CONFIGURE | MS_ITEM_SHADOW | MS_ITEM_RIM | MS_ITEM_MATERIAL;
        i.rect = {0, 0, side(), side()}, i.configure_w = side(), i.configure_h = side();
        i.shadow = i.rim = 1, i.material = MS_MATERIAL_LIVE;
        if (round % 20 == 0) o.open(h_item_set), putArgs(o, h_item_set, std::tuple(surface, static_cast<const ms_item *>(&i))), o.close();
    }
}

}  // namespace

int main() {
    const std::string how = std::getenv("STILLWATER_HOSTILE") ? std::getenv("STILLWATER_HOSTILE") : "values";
    const char *seed = std::getenv("STILLWATER_HOSTILE_SEED");  // (one run again)
    rnd.seed(seed ? std::strtoull(seed, nullptr, 10) : uint64_t(getpid()));
    ::fcntl(kSocketFd, F_SETFD, FD_CLOEXEC);
    uint64_t handled = 0;
    {
        Out o;
        o.open(UP), o.num<int32_t>(0), o.close();
        sendPacket(kSocketFd, Outgoing(o), true);
    }
    for (int round = 0;; ++round) {
        Packet p;
        pollfd pf{kSocketFd, POLLIN, 0};
        poll(&pf, 1, 2);
        for (int r; (r = recvPacket(kSocketFd, p, false)) != 0;) {
            if (r < 0) return 0;
            ++handled;
            // Whatever looks like a handle.
            for (size_t at = 0; at + 8 <= p.size() && handles.size() < 4000; at += 8) {
                uint64_t v;
                std::memcpy(&v, p.data() + at, 8);
                if (v && v < 100000) handles.push_back(v);
            }
            p.~Packet();
            new (&p) Packet;
        }
        Out o;
        if (how == "big") big(o, round);
        else for (int k = 0; k < 40; ++k)
            if (const Fnp f = kWild[below(std::size(kWild))]) f(o);
        if (how != "flood") o.open(COMMIT), o.num(handled), o.close();
        if (how == "bytes" && round > 5)
            for (uint64_t k = below(4); k; --k) o.b[below(o.b.size())] = char(rnd());
        if (sendPacket(kSocketFd, Outgoing(o), true) < 0) return 0;
        room.clear();
    }
}
