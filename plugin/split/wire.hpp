// What the core's side (relay.cpp, a plugin the core loads) and the interface's own process
// (process.cpp) say to each other: plugin.h's calls, as messages (docs/split-plan.md section 11).
//
// One SOCK_SEQPACKET socket. A packet is a row of records, each a Head and the call's arguments in
// their order: numbers and plain structs as they are, strings and arrays with their length, file
// descriptors beside the packet. A packet over kPacket goes in a memfd instead.
//
//   - The core tells what happened, each callback a packet, and never waits.
//   - The interface gathers what it asks for and sends it when it has handled what came: COMMIT ends
//     it, and nothing is applied before that, then all of it. COMMIT also says how many packets it
//     has handled: the relay knows by that when a new window has been placed, and a hang.
//   - The few functions with an answer (kCalls) are asked and waited for, by the interface: what it
//     had gathered goes first. The core answers at once.
//
// Both sides are built together. Nothing the process sends is believed: a record that doesn't read
// to its end is the end of the process.
#ifndef STILLWATER_SPLIT_WIRE_HPP
#define STILLWATER_SPLIT_WIRE_HPP

#include "stillwater/plugin.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <tuple>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <vector>

namespace split {

constexpr int kSocketFd = 3, kPluginFd = 4, kExeFd = 5;  // the process's, from its start
constexpr size_t kPacket = 60000;            // bytes of a packet; more goes in a memfd
constexpr size_t kPacketMost = 256u << 20;
constexpr size_t kFds = 64;                  // descriptors beside a packet

enum Way { SEND, HANDLE, STATE, POINT, PIXELS, GL, LOCAL, GONE, KEEPER, EVENT, RULE, EFFECT };
enum Fn : uint32_t {
#define H(n, w) h_##n,
#define M(n, w) m_##n,
#include "abi.def"
#undef H
#undef M
    kFns,
    // the core's own
    HELLO,   // Hello; the stash
    NOW,     // ms_now; the region's rectangles
    REPLY,   // the answer to a call
    UNLOAD,  // stash and go
    // the interface's own
    COMMIT,  // uint64: packets handled
    UP,      // its init's result
    LOADED,  // the first thing it says: its plugin is loaded, not yet started
    FENCE,   // alone in its packet, with a sync_file: what follows it, and its COMMIT, wait for the GPU
};
constexpr const char *kNames[] = {
#define H(n, w) #n,
#define M(n, w) #n,
#include "abi.def"
#undef H
#undef M
    "?", "HELLO", "NOW", "REPLY", "UNLOAD", "COMMIT", "UP", "LOADED", "FENCE"};
static_assert(std::size(kNames) == FENCE + 1);

// What is said and in which numbers: the two ends come from one build, or it is all rubbish.
constexpr uint32_t kBuild = [] {
    uint32_t h = 2166136261u;
    for (const char *n : kNames)
        for (; ; ++n) {
            h = (h ^ uint32_t(uint8_t(*n))) * 16777619u;
            if (!*n) break;
        }
    constexpr uint32_t kShape = 4;  // up by one when a record's own fields change
    return ((h ^ kShape) * 16777619u ^ uint32_t(sizeof(ms_host) + sizeof(ms_module) * 4096 + sizeof(ms_now) * 64)) * 16777619u;
}();

// Asked and waited for (process.cpp, Relay::call).
constexpr bool isCall(uint32_t fn) {
    switch (fn) {
    case h_request_json: case h_socket_listen: case h_socket_listen_fd: case h_process_spawn: case h_surface_capture: case h_icon_rgba:
    case h_output_capture: case h_record_size: case h_activation_token_new: case h_window_damage: case h_window_read: case h_window_read_open: case h_window_scroll:
    case h_pid_uid: case h_canvas_device: case h_node_share: case h_now: case h_gpu_time: return true;
    default: return false;
    }
}

// A request with a file beside it (its "file" is the process's own number for it): the look for the login screen
// (glue/login_look_glue.cpp). Only the relay of a core that is the display manager knows it.
constexpr std::string_view kLookRequest = R"({"type":"login_look","file":)";

struct Head {
    uint32_t size;  // with this
    uint32_t fn;
    uint64_t picked;  // the interface's own number for what the call makes (HANDLE), 0: none
};
struct Hello {
    uint32_t hostSize;    // the core's ms_host: what it has
    uint32_t moduleSize;  // both: are the two built from one plugin.h
    uint32_t start;       // the how manieth
    uint32_t build;       // kBuild: from the same sources
    int64_t clock;  // the core's time_ms() less CLOCK_MONOTONIC's
};

// Which pointer argument is an array, and how many times which other argument it counts (numbered
// without ctx/self). Anything else behind a const pointer is one struct, or null.
struct Array {
    uint32_t fn;
    int pointer, count, times;
};
constexpr Array kArrays[] = {
    {h_stash, 0, 1, 1},           {h_socket_send, 1, 2, 1},      {h_socket_send_fd, 1, 2, 1}, {h_proto_send, 2, 3, 1},
    {h_item_glass_boxes, 1, 2, 1}, {h_node_fused_edges, 1, 2, 1}, {h_node_shapes_f, 1, 2, 1},  {h_node_edge_outline, 1, 2, 1},
    {h_item_edge_outline, 1, 2, 1}, {h_dnd_start, 0, 1, 1},       {h_clipboard_set, 0, 1, 1},  {h_key_rules, 0, 1, 1},
    {h_output_gamma, 0, 1, 3},    {m_socket_data, 1, 2, 1},      {m_proto_request, 2, 3, 1},  {m_outputs, 0, 1, 1},
    {m_dnd_at, 3, 4, 1},          {m_dnd_drop, 4, 5, 1},         {h_canvas_show, 2, 3, 1},
};  // (pictures' are products: arrayCount)
// An int argument that is a file descriptor.
constexpr int fdArg(uint32_t fn) {
    return fn == h_socket_send_fd || fn == m_canvas_shown ? 3 : fn == h_canvas_buffer ? 2 : fn == h_wayland_listen_fd || fn == h_socket_listen_fd ? 0 : -1;
}
// Whoever is called keeps it. (Else it is closed after the call.)
constexpr bool fdKept(uint32_t fn) { return fn == h_wayland_listen_fd || fn == h_socket_listen_fd; }
// Sent on as they are. Sockets and children are to be the process's own (abi.def), but stay the
// core's for now: they outlive a crash there.
constexpr bool isSent(uint32_t fn, Way w) {
    switch (fn) {
    case h_spawn: case h_socket_send: case h_socket_close: case h_socket_set_tag: case h_socket_send_fd: case h_process_signal: return true;
    default: return (w == SEND || w == HANDLE || w == KEEPER) && !isCall(fn);
    }
}
constexpr bool isTold(uint32_t fn, Way w) {
    switch (fn) {
    case m_socket_open: case m_socket_data: case m_socket_closed: case m_process_open: case m_process_exit: return true;
    default: return w == EVENT;
    }
}

inline void closeAll(std::vector<int> &fds) {
    for (int fd : fds)
        if (fd >= 0) ::close(fd);
    fds.clear();
}

// ---------- writing ----------

struct Out {
    std::vector<char> b;
    std::vector<int> fds;  // copies: closed once sent
    size_t at = 0;         // the open record

    Out() = default;
    Out(const Out &) = delete;
    ~Out() { closeAll(fds); }

    void open(uint32_t fn, uint64_t picked = 0) {
        at = b.size();
        const Head h{0, fn, picked};
        raw(&h, sizeof h);
    }
    void close() {
        while (b.size() % 8) b.push_back(0);
        const uint32_t n = uint32_t(b.size() - at);
        std::memcpy(b.data() + at, &n, sizeof n);
    }
    void raw(const void *p, size_t n) {
        const size_t o = b.size();
        b.resize(o + n);
        if (n) std::memcpy(b.data() + o, p, n);
    }
    template <class T> void num(T v) { raw(&v, sizeof v); }
    void str(ms_str s) {
        const uint32_t n = s.ptr ? uint32_t(s.len) : 0;
        num(n);
        raw(s.ptr, n);
    }
    void str(std::string_view s) { str(ms_str{s.data(), s.size()}); }
    void fd(int f) {
        const int d = f >= 0 ? ::fcntl(f, F_DUPFD_CLOEXEC, 5) : -1;
        num<uint32_t>(d >= 0);
        if (d >= 0) fds.push_back(d);
    }
};

// ---------- reading ----------

struct In {
    const char *p, *end;
    std::vector<int> *fds;  // the packet's, taken in their order
    size_t *fdNext;
    bool bad = false;
    // Structs and arrays, copied where they are aligned; until the call returns.
    std::vector<std::unique_ptr<uint64_t[]>> kept;
    std::vector<int> lent;  // closed after it


    In(const char *from, size_t n, std::vector<int> *f, size_t *next) : p(from), end(from + n), fds(f), fdNext(next) {}
    In(const In &) = delete;
    ~In() { closeAll(lent); }

    bool raw(void *to, size_t n) {
        if (bad || size_t(end - p) < n) {
            bad = true;
            return false;
        }
        if (n) std::memcpy(to, p, n);
        p += n;
        return true;
    }
    template <class T> T num() {
        T v{};
        raw(&v, sizeof v);
        return v;
    }
    ms_str str() {
        const uint32_t n = num<uint32_t>();
        if (bad || size_t(end - p) < n) {
            bad = true;
            return {"", 0};
        }
        const ms_str s{p, n};
        p += n;
        return s;
    }
    template <class T> T *room(size_t n) {
        // (the bytes are there: every element takes at least one)
        if (bad || n > size_t(end - p)) {
            bad = true;
            return nullptr;
        }
        kept.push_back(std::make_unique<uint64_t[]>((n * sizeof(T) + 7) / 8 + 1));
        return reinterpret_cast<T *>(kept.back().get());
    }
    // One the reader keeps (and closes), or has only for the call.
    int fd(bool keep) {
        if (!num<uint32_t>()) return -1;
        if (bad || *fdNext >= fds->size()) {
            bad = true;
            return -1;
        }
        const int f = std::exchange((*fds)[(*fdNext)++], -1);
        if (!keep) lent.push_back(f);
        return f;
    }
};

// ---------- the structs with something behind a pointer ----------

template <class T> constexpr bool kNested = std::is_same_v<T, ms_str> || std::is_same_v<T, ms_node> || std::is_same_v<T, ms_arg> ||
                                            std::is_same_v<T, ms_window> || std::is_same_v<T, ms_layer> || std::is_same_v<T, ms_output_info> ||
                                            std::is_same_v<T, ms_dnd_item> || std::is_same_v<T, ms_keymap> || std::is_same_v<T, ms_ask> ||
                                            std::is_same_v<T, ms_capture>;

template <class T> void putArray(Out &o, const T *a, size_t n);
template <class T> const T *getArray(In &i, size_t n);

template <class T> void putStruct(Out &o, const T &v) {
    if constexpr (std::is_same_v<T, ms_str>) {
        o.str(v);
    } else {
        o.raw(&v, sizeof v);  // its pointers too: overwritten there
        if constexpr (std::is_same_v<T, ms_node>) {
            o.str(v.set & MS_NODE_SET_ICON ? v.icon : ms_str{});
            putArray(o, v.set & MS_NODE_SET_CATCH_RECTS ? v.catch_rects : nullptr, v.ncatch);
            putArray(o, v.set & MS_NODE_SET_SHAPES ? v.shapes : nullptr, v.nshapes);
        } else if constexpr (std::is_same_v<T, ms_arg>) {
            const bool text = v.type == MS_ARG_STRING || v.type == MS_ARG_ARRAY;
            o.num<uint32_t>(text && v.data);  // (a null string is one of its own)
            if (text && v.data) o.str(ms_str{v.data, v.len});
            if (v.type == MS_ARG_FD) o.fd(v.i);
        } else if constexpr (std::is_same_v<T, ms_window>) {
            o.str(v.title), o.str(v.app_id), o.str(v.sandbox), o.str(v.identifier);
        } else if constexpr (std::is_same_v<T, ms_layer>) {
            o.str(v.name_space);
        } else if constexpr (std::is_same_v<T, ms_output_info>) {
            o.str(v.name);
        } else if constexpr (std::is_same_v<T, ms_dnd_item>) {
            o.str(v.mime), o.str(ms_str{static_cast<const char *>(v.data), v.len});
        } else if constexpr (std::is_same_v<T, ms_keymap>) {
            o.str(v.layout), o.str(v.variant), o.str(v.options), o.str(v.keymap);
        } else if constexpr (std::is_same_v<T, ms_ask>) {
            o.str(v.token);
        } else if constexpr (std::is_same_v<T, ms_capture>) {
            o.fd(v.fd);
        }
    }
}

template <class T> void getStruct(In &i, T &v) {
    if constexpr (std::is_same_v<T, ms_str>) {
        v = i.str();
    } else {
        i.raw(&v, sizeof v);
        if constexpr (std::is_same_v<T, ms_node>) {
            v.icon = i.str();
            v.nholes = v.nholes > 4 ? 4 : v.nholes;
            v.catch_rects = getArray<ms_rect>(i, v.set & MS_NODE_SET_CATCH_RECTS ? v.ncatch : 0);
            if (!v.catch_rects) v.ncatch = 0;
            v.shapes = getArray<ms_shape>(i, v.set & MS_NODE_SET_SHAPES ? v.nshapes : 0);
            if (!v.shapes) v.nshapes = 0;
        } else if constexpr (std::is_same_v<T, ms_arg>) {
            v.data = nullptr, v.len = 0;
            if (i.num<uint32_t>()) {
                const ms_str s = i.str();
                v.data = s.ptr, v.len = s.len;
            }
            if (v.type == MS_ARG_FD) v.i = i.fd(false);
        } else if constexpr (std::is_same_v<T, ms_window>) {
            v.title = i.str(), v.app_id = i.str(), v.sandbox = i.str(), v.identifier = i.str();
        } else if constexpr (std::is_same_v<T, ms_layer>) {
            v.name_space = i.str();
        } else if constexpr (std::is_same_v<T, ms_output_info>) {
            v.name = i.str();
        } else if constexpr (std::is_same_v<T, ms_dnd_item>) {
            v.mime = i.str();
            const ms_str d = i.str();
            v.data = d.ptr, v.len = d.len;
        } else if constexpr (std::is_same_v<T, ms_keymap>) {
            v.layout = i.str(), v.variant = i.str(), v.options = i.str(), v.keymap = i.str();
        } else if constexpr (std::is_same_v<T, ms_ask>) {
            v.token = i.str();
        } else if constexpr (std::is_same_v<T, ms_capture>) {
            v.fd = i.fd(true);
        }
    }
}

// Whether it is there, then its elements.
template <class T> void putArray(Out &o, const T *a, size_t n) {
    o.num<uint32_t>(a != nullptr);
    if (!a) return;
    if constexpr (kNested<T>)
        for (size_t k = 0; k < n; ++k) putStruct(o, a[k]);
    else o.raw(a, n * sizeof(T));
}
template <class T> const T *getArray(In &i, size_t n) {
    if (!i.num<uint32_t>()) return nullptr;
    T *a = i.room<T>(n);
    if (!a) return nullptr;
    if constexpr (kNested<T>)
        for (size_t k = 0; k < n && !i.bad; ++k) getStruct(i, a[k]);
    else i.raw(a, n * sizeof(T));
    return a;
}

// ---------- a call's arguments ----------

template <class Tup> size_t arrayCount(uint32_t fn, int arg, const Tup &t) {
    auto value = [&](int want) {
        size_t v = 0;
        [&]<size_t... I>(std::index_sequence<I...>) {
            (([&] {
                 if constexpr (std::is_integral_v<std::tuple_element_t<I, Tup>>)
                     if (int(I) == want) v = size_t(std::get<I>(t));
             }()),
             ...);
        }(std::make_index_sequence<std::tuple_size_v<Tup>>{});
        return v;
    };
    auto square = [](size_t w, size_t h, size_t each) { return w > 16384 || h > 16384 ? SIZE_MAX / 64 : w * h * each; };
    if (fn == h_node_pixels) return square(value(1), value(2), 4);
    if (fn == m_window_icon) return square(value(3), value(3), 4);
    if (fn == m_luminance) return square(value(1), value(2), 1);
    for (const Array &a : kArrays)
        if (a.fn == fn && a.pointer == arg) return value(a.count) * size_t(a.times);
    return 1;
}

template <class T> using Pointee = std::remove_cv_t<std::remove_pointer_t<T>>;
template <class T> using Element = std::conditional_t<std::is_void_v<Pointee<T>>, char, Pointee<T>>;
// A const pointer to data: sent. (Places for an answer and callbacks aren't.)
template <class T> constexpr bool kSent = std::is_pointer_v<T> && std::is_const_v<std::remove_pointer_t<T>>;

// Numbers and strings first, so that the arrays' counts are there when they are read.
template <class... A> void putArgs(Out &o, uint32_t fn, const std::tuple<A...> &t) {
    using Tup = std::tuple<A...>;
    [&]<size_t... I>(std::index_sequence<I...>) {
        (([&] {
             using T = std::tuple_element_t<I, Tup>;
             if constexpr (std::is_same_v<T, ms_str>) o.str(std::get<I>(t));
             else if constexpr (!std::is_pointer_v<T>) {
                 if constexpr (std::is_same_v<T, int>)
                     if (int(I) == fdArg(fn)) return o.fd(std::get<I>(t));
                 o.num(std::get<I>(t));
             }
         }()),
         ...);
        (([&] {
             using T = std::tuple_element_t<I, Tup>;
             if constexpr (kSent<T>)
                 putArray(o, static_cast<const Element<T> *>(static_cast<const void *>(std::get<I>(t))), arrayCount(fn, int(I), t));
         }()),
         ...);
    }(std::index_sequence_for<A...>{});
}
template <class... A> bool getArgs(In &i, uint32_t fn, std::tuple<A...> &t) {
    using Tup = std::tuple<A...>;
    [&]<size_t... I>(std::index_sequence<I...>) {
        (([&] {
             using T = std::tuple_element_t<I, Tup>;
             if constexpr (std::is_same_v<T, ms_str>) std::get<I>(t) = i.str();
             else if constexpr (!std::is_pointer_v<T>) {
                 if constexpr (std::is_same_v<T, int>)
                     if (int(I) == fdArg(fn)) return void(std::get<I>(t) = i.fd(fdKept(fn)));
                 std::get<I>(t) = i.num<T>();
             }
         }()),
         ...);
        (([&] {
             using T = std::tuple_element_t<I, Tup>;
             if constexpr (kSent<T>) std::get<I>(t) = getArray<Element<T>>(i, arrayCount(fn, int(I), t));
             else if constexpr (std::is_pointer_v<T>) std::get<I>(t) = nullptr;
         }()),
         ...);
    }(std::index_sequence_for<A...>{});
    return !i.bad;
}

// ---------- packets ----------

struct Packet {
    std::vector<char> b;
    std::vector<int> fds;
    size_t fdNext = 0;
    void *map = nullptr;  // a big one's memfd
    size_t mapped = 0;

    Packet() = default;
    Packet(Packet &&o) noexcept
        : b(std::move(o.b)), fds(std::exchange(o.fds, {})), fdNext(o.fdNext), map(std::exchange(o.map, nullptr)), mapped(o.mapped) {}
    Packet &operator=(Packet &&) = delete;
    ~Packet() {
        closeAll(fds);
        if (map) ::munmap(map, mapped);
    }
    const char *data() const { return map ? static_cast<const char *>(map) : b.data(); }
    size_t size() const { return map ? mapped : b.size(); }
};

struct Big {  // instead of a packet's records: they are in the first descriptor
    uint32_t zero, magic;
    uint64_t size;
};
constexpr uint32_t kBig = 0x42494721;

// A packet ready to go: again and again until the socket takes it.
struct Outgoing {
    std::vector<char> b;
    std::vector<int> fds;
    Outgoing(Out &o) {
        fds = std::exchange(o.fds, {});
        if (o.b.size() <= kPacket) {
            b = std::exchange(o.b, {});
            return;
        }
        const int m = ::memfd_create("stillwater-split", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        const Big big{0, kBig, o.b.size()};
        bool ok = m >= 0;
        for (size_t at = 0; ok && at < o.b.size();) {
            const ssize_t n = ::write(m, o.b.data() + at, o.b.size() - at);
            if (n > 0) at += size_t(n);
            else ok = n < 0 && errno == EINTR;
        }
        // Sealed: what is read there can't change on the way.
        if (ok) ::fcntl(m, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
        fds.insert(fds.begin(), m);
        b.assign(reinterpret_cast<const char *>(&big), reinterpret_cast<const char *>(&big) + sizeof big);
        o.b.clear();
    }
    Outgoing(Outgoing &&o) noexcept : b(std::move(o.b)), fds(std::exchange(o.fds, {})) {}
    Outgoing &operator=(Outgoing &&) = delete;
    ~Outgoing() { closeAll(fds); }
};

// 1: sent, 0: the socket is full (only with `wait` false), -1: the other end is gone.
inline int sendPacket(int sock, const Outgoing &o, bool wait) {
    iovec v{const_cast<char *>(o.b.data()), o.b.size()};
    msghdr m{};
    m.msg_iov = &v, m.msg_iovlen = 1;
    alignas(cmsghdr) char c[CMSG_SPACE(sizeof(int) * (kFds + 1))];
    if (!o.fds.empty()) {
        const size_t n = sizeof(int) * std::min(o.fds.size(), kFds + 1);
        std::memset(c, 0, sizeof c);
        m.msg_control = c, m.msg_controllen = CMSG_SPACE(n);
        cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS, h->cmsg_len = CMSG_LEN(n);
        std::memcpy(CMSG_DATA(h), o.fds.data(), n);
    }
    for (;;) {
        if (::sendmsg(sock, &m, MSG_NOSIGNAL | (wait ? 0 : MSG_DONTWAIT)) >= 0) return 1;
        if (errno == EINTR) continue;
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS || errno == ETOOMANYREFS ? 0 : -1;
    }
}

// 1: a packet, 0: none there (only with `wait` false), -1: the other end is gone, or sent rubbish.
inline int recvPacket(int sock, Packet &p, bool wait) {
    p.b.resize(kPacket + 4096);
    iovec v{p.b.data(), p.b.size()};
    msghdr m{};
    m.msg_iov = &v, m.msg_iovlen = 1;
    alignas(cmsghdr) char c[CMSG_SPACE(sizeof(int) * 253)];
    m.msg_control = c, m.msg_controllen = sizeof c;
    ssize_t n;
    do n = ::recvmsg(sock, &m, MSG_CMSG_CLOEXEC | (wait ? 0 : MSG_DONTWAIT));
    while (n < 0 && errno == EINTR);
    if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
    for (cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS) continue;
        const size_t k = (h->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t j = 0; j < k; ++j) {
            int fd;
            std::memcpy(&fd, CMSG_DATA(h) + j * sizeof(int), sizeof fd);
            p.fds.push_back(fd);
        }
    }
    if (n == 0 || (m.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) return -1;
    p.b.resize(size_t(n));
    Big big;
    if (size_t(n) == sizeof big) {
        std::memcpy(&big, p.b.data(), sizeof big);
        if (big.zero == 0 && big.magic == kBig) {
            struct stat s {};
            // (unsealed, its sender could change or cut it under us)
            const int want = F_SEAL_WRITE | F_SEAL_SHRINK, f = p.fds.empty() ? -1 : p.fds[0];
            if (f < 0 || ::fstat(f, &s) != 0 || (::fcntl(f, F_GET_SEALS) & want) != want || uint64_t(s.st_size) != big.size || !big.size ||
                big.size > kPacketMost)
                return -1;
            void *a = ::mmap(nullptr, size_t(big.size), PROT_READ, MAP_PRIVATE, f, 0);
            if (a == MAP_FAILED) return -1;
            p.map = a, p.mapped = size_t(big.size);
            ::close(f);
            p.fds.erase(p.fds.begin());
        }
    }
    return 1;
}

// Its records, one after the other: f(head, in). False: it isn't one.
template <class F> bool eachRecord(Packet &p, F &&f) {
    const char *d = p.data();
    for (size_t at = 0; at < p.size();) {
        Head h;
        if (p.size() - at < sizeof h) return false;
        std::memcpy(&h, d + at, sizeof h);
        if (h.size < sizeof h || h.size > p.size() - at) return false;
        In in(d + at + sizeof h, h.size - sizeof h, &p.fds, &p.fdNext);
        f(h, in);
        if (in.bad) return false;
        at += h.size;
    }
    return true;
}

}  // namespace split

#endif
