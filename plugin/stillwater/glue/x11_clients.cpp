// X11Clients (x11_clients.hpp): an X11 window's real pid, asked of Xwayland.

#include "glue/x11_clients.hpp"

#ifdef MYSHELL_HAVE_XCB

#include <xcb/xcb.h>
#include <xcb/xcbext.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <poll.h>
#include <set>
#include <sys/uio.h>
#include <vector>

namespace stillwater::iface {

namespace {
using Clock = std::chrono::steady_clock;
// All the replies one pidFor waits for, together (local socket: they take well under 1 ms).
constexpr auto kBudget = std::chrono::milliseconds(40);
// After a failed connection, the next try.
constexpr auto kRetry = std::chrono::seconds(10);
constexpr uint32_t kLocalClientPid = 2;  // XRes ClientIdMask LocalClientPID
constexpr uint8_t kXResQueryVersion = 0, kXResQueryClientIds = 4;

std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

template <class T> struct Freed {
    T *p = nullptr;
    ~Freed() { std::free(p); }
    T *operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};
}  // namespace

struct X11Clients::Impl {
    std::string display;
    xcb_connection_t *c = nullptr;
    xcb_window_t root = 0;
    uint8_t xres = 0;  // X-Resource's major opcode, 0 if the server has none
    xcb_atom_t netWmPid = 0, netWmName = 0, utf8 = 0, clientList = 0;
    xcb_atom_t netWmState = 0, stateAbove = 0, stateFullscreen = 0, stateModal = 0, netWmType = 0, typeNormal = 0, typeUtility = 0;
    std::vector<xcb_atom_t> typesOther;  // the types that are no window of their own
    Clock::time_point retryAt{};

    ~Impl() {
        if (c) xcb_disconnect(c);
    }

    // The reply to request `seq`, or null (an error, the deadline, a broken connection).
    void *wait(unsigned seq, Clock::time_point deadline) {
        xcb_flush(c);
        for (;;) {
            void *reply = nullptr;
            xcb_generic_error_t *err = nullptr;
            if (xcb_poll_for_reply(c, seq, &reply, &err)) {
                std::free(err);
                return reply;
            }
            if (xcb_connection_has_error(c)) return nullptr;
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            if (left <= 0) {
                xcb_discard_reply(c, seq);
                return nullptr;
            }
            pollfd p{xcb_get_file_descriptor(c), POLLIN, 0};
            ::poll(&p, 1, int(left));
        }
    }

    // A raw X-Resource request (no libxcb-res needed): minor opcode, then its CARD32 body.
    unsigned xresRequest(uint8_t minor, const std::vector<uint32_t> &body) {
        std::vector<uint8_t> buf(4 + body.size() * 4, 0);
        buf[1] = minor;  // [0] the major opcode and [2..3] the length: xcb fills them in
        std::memcpy(buf.data() + 4, body.data(), body.size() * 4);
        iovec parts[4]{};
        parts[2].iov_base = buf.data();
        parts[2].iov_len = buf.size();
        parts[3].iov_base = nullptr;
        parts[3].iov_len = 0;
        xcb_protocol_request_t req{2, nullptr, xres, 0};
        return xcb_send_request(c, XCB_REQUEST_CHECKED, parts + 2, &req);
    }

    bool connect(std::string &note) {
        if (c && !xcb_connection_has_error(c)) return true;
        if (c) {
            xcb_disconnect(c);
            c = nullptr;
        }
        if (display.empty()) {
            note = "no DISPLAY (no xwayland-satellite)";
            return false;
        }
        if (Clock::now() < retryAt) return false;
        int screen = 0;
        c = xcb_connect(display.c_str(), &screen);
        if (xcb_connection_has_error(c)) {
            xcb_disconnect(c);
            c = nullptr;
            retryAt = Clock::now() + kRetry;
            note = "can't connect to " + display;
            return false;
        }
        xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(c));
        for (int i = 0; i < screen && it.rem; ++i) xcb_screen_next(&it);
        root = it.rem ? it.data->root : 0;
        const auto deadline = Clock::now() + kBudget;
        auto intern = [&](const char *name) { return xcb_intern_atom(c, 0, uint16_t(std::strlen(name)), name).sequence; };
        const unsigned a1 = intern("_NET_WM_PID"), a2 = intern("_NET_WM_NAME"), a3 = intern("UTF8_STRING"), a4 = intern("_NET_CLIENT_LIST");
        const unsigned s1 = intern("_NET_WM_STATE"), s2 = intern("_NET_WM_STATE_ABOVE"), s3 = intern("_NET_WM_STATE_FULLSCREEN"), s4 = intern("_NET_WM_STATE_MODAL");
        const unsigned t1 = intern("_NET_WM_WINDOW_TYPE"), t2 = intern("_NET_WM_WINDOW_TYPE_NORMAL"), t3 = intern("_NET_WM_WINDOW_TYPE_UTILITY");
        std::vector<unsigned> others;
        for (const char *n : {"_NET_WM_WINDOW_TYPE_DIALOG", "_NET_WM_WINDOW_TYPE_SPLASH", "_NET_WM_WINDOW_TYPE_DOCK", "_NET_WM_WINDOW_TYPE_DESKTOP",
                              "_NET_WM_WINDOW_TYPE_TOOLBAR", "_NET_WM_WINDOW_TYPE_MENU", "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU", "_NET_WM_WINDOW_TYPE_POPUP_MENU",
                              "_NET_WM_WINDOW_TYPE_TOOLTIP", "_NET_WM_WINDOW_TYPE_NOTIFICATION", "_NET_WM_WINDOW_TYPE_COMBO", "_NET_WM_WINDOW_TYPE_DND"})
            others.push_back(intern(n));
        const unsigned ext = xcb_query_extension(c, 10, "X-Resource").sequence;
        auto atom = [&](unsigned seq) {
            Freed<xcb_intern_atom_reply_t> r{static_cast<xcb_intern_atom_reply_t *>(wait(seq, deadline))};
            return r ? r->atom : xcb_atom_t(0);
        };
        netWmPid = atom(a1), netWmName = atom(a2), utf8 = atom(a3), clientList = atom(a4);
        netWmState = atom(s1), stateAbove = atom(s2), stateFullscreen = atom(s3), stateModal = atom(s4);
        netWmType = atom(t1), typeNormal = atom(t2), typeUtility = atom(t3);
        typesOther.clear();
        for (const unsigned o : others)
            if (const xcb_atom_t a = atom(o)) typesOther.push_back(a);
        Freed<xcb_query_extension_reply_t> e{static_cast<xcb_query_extension_reply_t *>(wait(ext, deadline))};
        xres = e && e->present ? e->major_opcode : 0;
        if (xres) {  // the version this speaks (QueryClientIds is 1.2)
            Freed<void> v{wait(xresRequest(kXResQueryVersion, {(1u) | (2u << 8)}), deadline)};
            // CARD8 client_major, CARD8 client_minor, pad: packed into the first CARD32
        }
        return root != 0;
    }

    std::vector<xcb_window_t> find(const std::string &appId, const std::string &title, std::string &note, Clock::time_point deadline);

    std::string property(xcb_get_property_reply_t *r) const {
        if (!r || r->format != 8) return "";
        return std::string(static_cast<const char *>(xcb_get_property_value(r)), size_t(xcb_get_property_value_length(r)));
    }
};

X11Clients::X11Clients(std::string display) : impl_(std::make_unique<Impl>()) { impl_->display = std::move(display); }
X11Clients::~X11Clients() = default;

// The viewable top-levels of that class, narrowed by title when several are; none: `note` says why.
std::vector<xcb_window_t> X11Clients::Impl::find(const std::string &appId, const std::string &title, std::string &note, Clock::time_point deadline) {
    Impl &x = *this;

    // The top-levels: the WM's client list when it keeps one, and the root's children (one level
    // further for a frame without WM_CLASS of its own).
    std::vector<xcb_window_t> windows;
    const unsigned listSeq = x.clientList ? xcb_get_property(c, 0, x.root, x.clientList, XCB_ATOM_WINDOW, 0, 4096).sequence : 0;
    const unsigned treeSeq = xcb_query_tree(c, x.root).sequence;
    if (listSeq) {
        Freed<xcb_get_property_reply_t> r{static_cast<xcb_get_property_reply_t *>(x.wait(listSeq, deadline))};
        if (r && r->format == 32) {
            const auto *w = static_cast<const xcb_window_t *>(xcb_get_property_value(r.p));
            windows.assign(w, w + xcb_get_property_value_length(r.p) / 4);
        }
    }
    {
        Freed<xcb_query_tree_reply_t> r{static_cast<xcb_query_tree_reply_t *>(x.wait(treeSeq, deadline))};
        if (r) {
            const xcb_window_t *k = xcb_query_tree_children(r.p);
            windows.insert(windows.end(), k, k + xcb_query_tree_children_length(r.p));
        }
    }
    std::sort(windows.begin(), windows.end());
    windows.erase(std::unique(windows.begin(), windows.end()), windows.end());
    if (windows.empty()) {
        note = Clock::now() >= deadline ? "X server didn't answer in time" : "no X windows";
        return {};
    }

    struct Info {
        xcb_window_t id;
        bool viewable = false;
        std::string instance, cls, title;
    };
    // Everything asked at once, then read: one round trip's wait in all.
    auto describe = [&](const std::vector<xcb_window_t> &ids) {
        struct Seqs {
            unsigned attr, cls, name, wmName;
        };
        std::vector<Seqs> seqs;
        seqs.reserve(ids.size());
        for (xcb_window_t w : ids)
            seqs.push_back({xcb_get_window_attributes(c, w).sequence,
                            xcb_get_property(c, 0, w, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 0, 128).sequence,
                            x.netWmName ? xcb_get_property(c, 0, w, x.netWmName, x.utf8, 0, 256).sequence : 0,
                            xcb_get_property(c, 0, w, XCB_ATOM_WM_NAME, XCB_GET_PROPERTY_TYPE_ANY, 0, 256).sequence});
        std::vector<Info> out;
        for (size_t i = 0; i < ids.size(); ++i) {
            Info in{ids[i]};
            Freed<xcb_get_window_attributes_reply_t> a{static_cast<xcb_get_window_attributes_reply_t *>(x.wait(seqs[i].attr, deadline))};
            in.viewable = a && a->map_state == XCB_MAP_STATE_VIEWABLE;
            Freed<xcb_get_property_reply_t> k{static_cast<xcb_get_property_reply_t *>(x.wait(seqs[i].cls, deadline))};
            const std::string wmClass = x.property(k.p);  // "instance\0Class\0"
            in.instance = lower(wmClass.substr(0, wmClass.find('\0')));
            if (const size_t z = wmClass.find('\0'); z != std::string::npos) {
                in.cls = wmClass.substr(z + 1);
                in.cls = lower(in.cls.substr(0, in.cls.find('\0')));
            }
            Freed<xcb_get_property_reply_t> n{seqs[i].name ? static_cast<xcb_get_property_reply_t *>(x.wait(seqs[i].name, deadline)) : nullptr};
            Freed<xcb_get_property_reply_t> m{static_cast<xcb_get_property_reply_t *>(x.wait(seqs[i].wmName, deadline))};
            in.title = x.property(n.p);
            if (in.title.empty()) in.title = x.property(m.p);
            out.push_back(std::move(in));
        }
        return out;
    };
    std::vector<Info> infos = describe(windows);
    // Frames (a reparenting WM): their children, for the viewable ones without a class.
    std::vector<xcb_window_t> inner;
    for (const Info &in : infos)
        if (in.viewable && in.instance.empty() && in.cls.empty()) {
            Freed<xcb_query_tree_reply_t> r{static_cast<xcb_query_tree_reply_t *>(x.wait(xcb_query_tree(c, in.id).sequence, deadline))};
            if (r) {
                const xcb_window_t *k = xcb_query_tree_children(r.p);
                inner.insert(inner.end(), k, k + xcb_query_tree_children_length(r.p));
            }
        }
    if (!inner.empty())
        for (Info &in : describe(inner)) {
            in.viewable = true;  // its frame is
            infos.push_back(std::move(in));
        }

    const std::string want = lower(appId);
    std::vector<const Info *> hits;
    for (const Info &in : infos)
        if (in.viewable && (in.instance == want || in.cls == want)) hits.push_back(&in);
    if (hits.size() > 1 && !title.empty()) {
        std::vector<const Info *> named;
        for (const Info *in : hits)
            if (in->title == title) named.push_back(in);
        if (!named.empty()) hits = named;
    }
    if (hits.empty()) {
        note = Clock::now() >= deadline ? "X server didn't answer in time" : "no X window of class " + appId;
        return {};
    }

    std::vector<xcb_window_t> ids;
    for (const Info *in : hits) ids.push_back(in->id);
    return ids;
}

uint32_t X11Clients::pidFor(const std::string &appId, const std::string &title) {
    note_.clear();
    Impl &x = *impl_;
    if (appId.empty() || !x.connect(note_)) return 0;
    xcb_connection_t *c = x.c;
    const auto deadline = Clock::now() + kBudget;
    const std::vector<xcb_window_t> hits = x.find(appId, title, note_, deadline);
    if (hits.empty()) return 0;

    // Each one's pid: the server's record (XRes), else what the window says (_NET_WM_PID).
    std::set<uint32_t> pids;
    for (const xcb_window_t id : hits) {
        uint32_t pid = 0;
        if (x.xres) {
            Freed<uint8_t> r{static_cast<uint8_t *>(x.wait(x.xresRequest(kXResQueryClientIds, {1u, id, kLocalClientPid}), deadline))};
            if (r) {
                uint32_t n = 0, length = 0;
                std::memcpy(&n, r.p + 8, 4);
                std::memcpy(&length, r.p + 4, 4);
                size_t at = 32;
                const size_t end = 32 + size_t(length) * 4;
                for (uint32_t i = 0; i < n && at + 12 <= end; ++i) {
                    uint32_t mask = 0, len = 0;
                    std::memcpy(&mask, r.p + at + 4, 4);
                    std::memcpy(&len, r.p + at + 8, 4);
                    if ((mask & kLocalClientPid) && len >= 4 && at + 16 <= end) std::memcpy(&pid, r.p + at + 12, 4);
                    at += 12 + len;
                }
            }
        }
        if (!pid && x.netWmPid) {
            Freed<xcb_get_property_reply_t> r{static_cast<xcb_get_property_reply_t *>(
                x.wait(xcb_get_property(c, 0, id, x.netWmPid, XCB_ATOM_CARDINAL, 0, 1).sequence, deadline))};
            if (r && r->format == 32 && xcb_get_property_value_length(r.p) >= 4) pid = *static_cast<const uint32_t *>(xcb_get_property_value(r.p));
        }
        if (pid) pids.insert(pid);
    }
    if (pids.size() == 1) return *pids.begin();
    note_ = pids.empty() ? "no pid for class " + appId : std::to_string(pids.size()) + " processes have class " + appId;
    return 0;
}

bool X11Clients::asksOf(const std::string &appId, const std::string &title, Asks &out) {
    Impl &x = *impl_;
    std::string note;
    if (appId.empty() || !x.connect(note)) return false;
    xcb_connection_t *c = x.c;
    const auto deadline = Clock::now() + kBudget;
    const std::vector<xcb_window_t> hits = x.find(appId, title, note, deadline);
    if (hits.size() != 1) return false;
    const xcb_window_t id = hits.front();
    // All asked at once, then read.
    auto get = [&](xcb_atom_t prop, uint32_t longs) { return prop ? xcb_get_property(c, 0, id, prop, XCB_GET_PROPERTY_TYPE_ANY, 0, longs).sequence : 0u; };
    const unsigned state = get(x.netWmState, 32), type = get(x.netWmType, 32), hints = get(XCB_ATOM_WM_NORMAL_HINTS, 18), owner = get(XCB_ATOM_WM_TRANSIENT_FOR, 1);
    const unsigned geo = xcb_get_geometry(c, id).sequence;
    bool answered = true;
    auto words = [&](unsigned seq) {
        std::vector<uint32_t> v;
        if (!seq) return v;
        Freed<xcb_get_property_reply_t> r{static_cast<xcb_get_property_reply_t *>(x.wait(seq, deadline))};
        if (!r) answered = false;
        else if (r->format == 32) {
            const auto *p = static_cast<const uint32_t *>(xcb_get_property_value(r.p));
            v.assign(p, p + xcb_get_property_value_length(r.p) / 4);
        }
        return v;
    };
    out = Asks{};
    for (const uint32_t a : words(state)) {
        out.above |= a == x.stateAbove;
        out.fullscreen |= a == x.stateFullscreen;
        out.modal |= a == x.stateModal;
    }
    // The first type the server's window managers would know decides (toolkits add their own before it).
    for (const uint32_t a : words(type)) {
        if (a == x.typeUtility || a == x.typeNormal) break;
        if (std::find(x.typesOther.begin(), x.typesOther.end(), a) != x.typesOther.end()) {
            out.companion = false;
            break;
        }
    }
    const std::vector<uint32_t> h = words(hints), o = words(owner);
    Freed<xcb_get_geometry_reply_t> g{static_cast<xcb_get_geometry_reply_t *>(x.wait(geo, deadline))};
    if (!g || !answered) return false;
    constexpr uint32_t kUSSize = 1u << 1, kPSize = 1u << 3;
    if (h.size() >= 5 && (h[0] & (kUSSize | kPSize)) && int32_t(h[3]) > 1 && int32_t(h[4]) > 1) out.w = int32_t(h[3]), out.h = int32_t(h[4]);
    else out.w = g->width, out.h = g->height;
    if (!o.empty() && o[0] && o[0] != x.root) {  // the owner may never be shown (Zoom's is a 1x1 helper)
        Freed<xcb_get_window_attributes_reply_t> a{
            static_cast<xcb_get_window_attributes_reply_t *>(x.wait(xcb_get_window_attributes(c, o[0]).sequence, deadline))};
        out.ofAWindow = a && a->map_state == XCB_MAP_STATE_VIEWABLE;
    }
    return true;
}

}  // namespace stillwater::iface

#else  // no xcb: X11 windows keep satellite's pid

namespace stillwater::iface {
struct X11Clients::Impl {};
X11Clients::X11Clients(std::string) {}
X11Clients::~X11Clients() = default;
uint32_t X11Clients::pidFor(const std::string &, const std::string &) {
    note_ = "built without xcb";
    return 0;
}
bool X11Clients::asksOf(const std::string &, const std::string &, Asks &) { return false; }
}  // namespace stillwater::iface

#endif
