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
#include <tuple>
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
    xcb_atom_t at = 0;  // _STILLWATER_AT: mark (two words), home x, y
    std::map<xcb_window_t, Top> tops;    // every top-level seen, pop-ups aside
    std::set<xcb_window_t> shown;        // of them, mapped
    std::map<xcb_window_t, std::vector<std::pair<int, int>>> laid;  // where put() had them, the last few
    std::set<xcb_window_t> hintsDirty;   // windows whose WM_NORMAL_HINTS changed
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
        const unsigned at1 = intern("_STILLWATER_AT");
        const unsigned ext = xcb_query_extension(c, 10, "X-Resource").sequence;
        auto atom = [&](unsigned seq) {
            Freed<xcb_intern_atom_reply_t> r{static_cast<xcb_intern_atom_reply_t *>(wait(seq, deadline))};
            return r ? r->atom : xcb_atom_t(0);
        };
        netWmPid = atom(a1), netWmName = atom(a2), utf8 = atom(a3), clientList = atom(a4);
        netWmState = atom(s1), stateAbove = atom(s2), stateFullscreen = atom(s3), stateModal = atom(s4);
        netWmType = atom(t1), typeNormal = atom(t2), typeUtility = atom(t3);
        at = atom(at1);
        tops.clear();
        shown.clear();
        laid.clear();
        // Told of every top-level's place from now on (anybody may ask for that).
        const uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY;
        if (root) xcb_change_window_attributes(c, root, XCB_CW_EVENT_MASK, &mask);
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
    void take(const xcb_generic_event_t *e);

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
        bool viewable = false, popup = false;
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
            in.popup = a && a->override_redirect;  // no window of ours: satellite's pop-ups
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
        if (in.viewable && !in.popup && (in.instance == want || in.cls == want)) hits.push_back(&in);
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
    // Prefer the window's actual geometry over obsolete ICCCM PSize/USSize fields.
    constexpr uint32_t kUSSize = 1u << 1, kPSize = 1u << 3;
    if (g->width > 1 && g->height > 1) out.w = g->width, out.h = g->height;
    else if (h.size() >= 5 && (h[0] & (kUSSize | kPSize)) && int32_t(h[3]) > 1 && int32_t(h[4]) > 1) out.w = int32_t(h[3]), out.h = int32_t(h[4]);
    else out.w = g->width, out.h = g->height;
    if (!o.empty() && o[0] && o[0] != x.root) {  // the owner may never be shown (Zoom's is a 1x1 helper)
        Freed<xcb_get_window_attributes_reply_t> a{
            static_cast<xcb_get_window_attributes_reply_t *>(x.wait(xcb_get_window_attributes(c, o[0]).sequence, deadline))};
        out.ofAWindow = a && a->map_state == XCB_MAP_STATE_VIEWABLE;
    }
    return true;
}

// ---- where the windows are ----

// What the server said: a place given by somebody else than us is satellite's, once the window is up; before that it is
// the app's own wish. Ours are told by override_redirect, which put() has on just then.
void X11Clients::Impl::take(const xcb_generic_event_t *e) {
    switch (e->response_type & 0x7f) {
    case XCB_CREATE_NOTIFY: {
        const auto *n = reinterpret_cast<const xcb_create_notify_event_t *>(e);
        if (n->parent != root || n->override_redirect) return;
        Top t;
        t.x = n->x, t.y = n->y, t.w = n->width, t.h = n->height;
        t.origW = n->width, t.origH = n->height;
        t.asked = {{n->x, n->y}};
        tops[n->window] = t;
        break;
    }
    case XCB_CONFIGURE_NOTIFY: {
        const auto *n = reinterpret_cast<const xcb_configure_notify_event_t *>(e);
        const auto it = tops.find(n->window);
        if (it == tops.end()) return;
        Top &t = it->second;
        if (n->override_redirect) return;  // our own put(), noted there
        if (shown.count(n->window)) {
            // Raised, or only its size: still where we put it (or did just before; what is said lags behind).
            const std::pair<int, int> at{n->x, n->y};
            const bool home = t.homeKnown && at == std::pair{t.homeX, t.homeY};
            if (const auto l = laid.find(n->window); !home && l != laid.end() && std::find(l->second.begin(), l->second.end(), at) != l->second.end()) {
                t.w = n->width, t.h = n->height;
                return;
            }
            t.homeX = n->x, t.homeY = n->y;
            t.homeKnown = true;
        } else {
            t.asked = {{n->x, n->y}};
            if (n->width > 1 && n->height > 1) t.origW = n->width, t.origH = n->height;
        }
        t.x = n->x, t.y = n->y, t.w = n->width, t.h = n->height;
        break;
    }
    case XCB_MAP_NOTIFY:
        if (const auto w = reinterpret_cast<const xcb_map_notify_event_t *>(e)->window; tops.count(w)) shown.insert(w);
        break;
    case XCB_UNMAP_NOTIFY: shown.erase(reinterpret_cast<const xcb_unmap_notify_event_t *>(e)->window); break;
    case XCB_PROPERTY_NOTIFY: {
        const auto *n = reinterpret_cast<const xcb_property_notify_event_t *>(e);
        if (n->atom == XCB_ATOM_WM_NORMAL_HINTS && tops.count(n->window)) hintsDirty.insert(n->window);
        break;
    }
    case XCB_DESTROY_NOTIFY: {
        const auto w = reinterpret_cast<const xcb_destroy_notify_event_t *>(e)->window;
        tops.erase(w);
        shown.erase(w);
        laid.erase(w);
        hintsDirty.erase(w);
        break;
    }
    default: break;  // errors too: a window that closed just before a request
    }
}

int X11Clients::fd() const { return impl_->c && !xcb_connection_has_error(impl_->c) ? xcb_get_file_descriptor(impl_->c) : -1; }

void X11Clients::pump() {
    Impl &x = *impl_;
    if (!x.c) return;
    while (Freed<xcb_generic_event_t> e{xcb_poll_for_event(x.c)}) x.take(e.p);
    if (xcb_connection_has_error(x.c)) {
        x.tops.clear(), x.shown.clear(), x.laid.clear(), x.hintsDirty.clear();
        return;
    }
    if (!x.hintsDirty.empty()) {
        std::set<xcb_window_t> dirty;
        dirty.swap(x.hintsDirty);
        const auto deadline = Clock::now() + kBudget;
        std::vector<std::pair<xcb_window_t, unsigned>> seqs;
        for (xcb_window_t w : dirty)
            if (x.tops.count(w)) seqs.emplace_back(w, xcb_get_property(x.c, 0, w, XCB_ATOM_WM_NORMAL_HINTS, XCB_GET_PROPERTY_TYPE_ANY, 0, 18).sequence);
        for (const auto &[w, seq] : seqs) {
            Freed<xcb_get_property_reply_t> r{static_cast<xcb_get_property_reply_t *>(x.wait(seq, deadline))};
            const auto it = x.tops.find(w);
            if (!r || it == x.tops.end()) continue;
            constexpr uint32_t kPMinSize = 1u << 4;
            if (r->format == 32 && xcb_get_property_value_length(r.p) >= 28) {
                const auto *p = static_cast<const uint32_t *>(xcb_get_property_value(r.p));
                if (p[0] & kPMinSize) it->second.minW = std::max(0, int32_t(p[5])), it->second.minH = std::max(0, int32_t(p[6]));
                else it->second.minW = it->second.minH = 0;
            }
        }
    }
}

const X11Clients::Top *X11Clients::top(uint32_t id) const {
    const auto it = impl_->tops.find(id);
    return it == impl_->tops.end() ? nullptr : &it->second;
}

uint32_t X11Clients::topFor(const std::string &appId, const std::string &title, uint64_t mark, const std::set<uint32_t> &taken, int w, int h) {
    Impl &x = *impl_;
    std::string note;
    if (appId.empty() || !x.connect(note)) return 0;
    xcb_connection_t *c = x.c;
    const auto deadline = Clock::now() + kBudget;
    struct Found {
        xcb_window_t id = 0;
        unsigned at = 0, hints = 0, geo = 0;
        int x = 0, y = 0, w = 0, h = 0;
        std::vector<uint32_t> hint, was;
    };
    std::vector<Found> all;
    for (const xcb_window_t id : x.find(appId, title, note, deadline))
        if (!taken.count(id))
            all.push_back({id, xcb_get_property(c, 0, id, x.at, XCB_ATOM_INTEGER, 0, 4).sequence,
                           xcb_get_property(c, 0, id, XCB_ATOM_WM_NORMAL_HINTS, XCB_GET_PROPERTY_TYPE_ANY, 0, 18).sequence, xcb_get_geometry(c, id).sequence});
    auto words = [&](unsigned seq) {
        Freed<xcb_get_property_reply_t> r{static_cast<xcb_get_property_reply_t *>(x.wait(seq, deadline))};
        if (!r || r->format != 32) return std::vector<uint32_t>{};
        const auto *p = static_cast<const uint32_t *>(xcb_get_property_value(r.p));
        return std::vector<uint32_t>(p, p + xcb_get_property_value_length(r.p) / 4);
    };
    bool answered = true;
    for (Found &f : all) {
        f.was = words(f.at);
        f.hint = words(f.hints);
        Freed<xcb_get_geometry_reply_t> g{static_cast<xcb_get_geometry_reply_t *>(x.wait(f.geo, deadline))};
        if (g) f.x = g->x, f.y = g->y, f.w = g->width, f.h = g->height;
        else answered = false;
    }
    if (all.empty() || !answered) return 0;
    auto marked = [&](const Found &f) { return f.was.size() == 4 && (uint64_t(f.was[0]) << 32 | f.was[1]) == mark; };
    // The one marked before; else of the size (when known), else the first made.
    const bool matchSize = w > 1 && h > 1;
    std::sort(all.begin(), all.end(), [&](const Found &a, const Found &b) {
        auto key = [&](const Found &f) { return std::make_tuple(!marked(f), matchSize && std::abs(f.w - w) + std::abs(f.h - h) > 4, f.id); };
        return key(a) < key(b);
    });
    const Found &f = all.front();
    pump();
    const bool fresh = !x.tops.count(f.id);  // there before we were
    Top &t = x.tops[f.id];
    if (fresh) t.x = f.x, t.y = f.y, t.w = f.w, t.h = f.h, t.origW = f.w, t.origH = f.h, x.shown.insert(f.id);
    const uint32_t propMask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_change_window_attributes(c, f.id, XCB_CW_EVENT_MASK, &propMask);
    constexpr uint32_t kPMinSize = 1u << 4;
    if (f.hint.size() >= 7 && (f.hint[0] & kPMinSize)) t.minW = std::max(0, int32_t(f.hint[5])), t.minH = std::max(0, int32_t(f.hint[6]));
    else t.minW = t.minH = 0;
    if (marked(f)) {
        t.homeX = int32_t(f.was[2]), t.homeY = int32_t(f.was[3]), t.homeKnown = true;
        t.asked.reset();  // long since placed
        return f.id;
    }
    // Only what the app says it chose, itself or its person; many say so with 0, 0 and mean nothing by it.
    // Prefer initial geometry (CreateNotify / pre-map ConfigureNotify, else current geometry) over obsolete ICCCM PSize/USSize.
    constexpr uint32_t kUSPosition = 1u << 0, kPPosition = 1u << 2, kUSSize = 1u << 1, kPSize = 1u << 3;
    const uint32_t flags = f.hint.size() >= 5 ? f.hint[0] : 0;
    if (!(flags & (kUSPosition | kPPosition))) t.asked.reset();
    else if (!t.asked || (!t.asked->first && !t.asked->second)) t.asked = {{int32_t(f.hint[1]), int32_t(f.hint[2])}};
    if (t.asked && !t.asked->first && !t.asked->second) t.asked.reset();
    if (t.origW > 1 && t.origH > 1) t.askW = t.origW, t.askH = t.origH;
    else if (f.w > 1 && f.h > 1) t.askW = f.w, t.askH = f.h;
    else if (flags & (kUSSize | kPSize)) t.askW = std::max(0, int32_t(f.hint[3])), t.askH = std::max(0, int32_t(f.hint[4]));
    if (t.askW <= 1 || t.askH <= 1) t.askW = f.w, t.askH = f.h;
    return f.id;
}

void X11Clients::put(uint32_t id, int px, int py, uint64_t mark) {
    Impl &x = *impl_;
    const auto it = x.tops.find(id);
    if (it == x.tops.end() || !x.c) return;
    Top &t = it->second;
    const uint32_t on = 1, off = 0, at[2] = {uint32_t(px), uint32_t(py)};
    const uint32_t said[4] = {uint32_t(mark >> 32), uint32_t(mark), uint32_t(t.homeX), uint32_t(t.homeY)};
    xcb_change_window_attributes(x.c, id, XCB_CW_OVERRIDE_REDIRECT, &on);
    xcb_configure_window(x.c, id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, at);
    xcb_change_window_attributes(x.c, id, XCB_CW_OVERRIDE_REDIRECT, &off);
    if (x.at) xcb_change_property(x.c, XCB_PROP_MODE_REPLACE, id, x.at, XCB_ATOM_INTEGER, 32, 4, said);
    xcb_flush(x.c);
    t.x = px, t.y = py;
    auto &l = x.laid[id];
    if (l.size() >= 8) l.erase(l.begin());
    l.emplace_back(px, py);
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
uint32_t X11Clients::topFor(const std::string &, const std::string &, uint64_t, const std::set<uint32_t> &, int, int) { return 0; }
const X11Clients::Top *X11Clients::top(uint32_t) const { return nullptr; }
void X11Clients::put(uint32_t, int, int, uint64_t) {}
int X11Clients::fd() const { return -1; }
void X11Clients::pump() {}
}  // namespace stillwater::iface

#endif
