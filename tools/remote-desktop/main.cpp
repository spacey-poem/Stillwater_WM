// stillwater-remote-desktop: the RemoteDesktop portal's backend
// (org.freedesktop.impl.portal.RemoteDesktop), so apps can move the pointer, click and type once
// the person allows it. D-Bus starts it on the account's own bus when xdg-desktop-portal asks.
//
//   app -> xdg-desktop-portal -> this -> myshell-wm.sock -> the interface layer -> the core
//
// Nothing is decided here: Start asks the interface layer (REMOTE_ASK), which shows its card on
// the critical overlay (plugin/stillwater/glue/remote_desktop_glue.cpp has the protocol and what
// guards it), and the input goes on as REMOTE_INPUT lines only once that said yes.
//
// The screen. An app that wants to see it too calls the ScreenCast portal's SelectSources on the
// same session; the portal passes that to the ScreenCast backend, xdg-desktop-portal-wlr, under
// the session's own handle. So CreateSession here also makes a session of that handle there: its
// share picker and its grants work as they do for any screen sharing, and Start here starts it
// and hands its streams back.
//
// Only xdg-desktop-portal may call (the owner of org.freedesktop.portal.Desktop): it is who says
// which app asks. When the app asks to persist (persist_mode >= 1) and the person clicks
// "Allow & remember", Start returns restore_data so xdg-desktop-portal issues a restore_token.
// On subsequent sessions, SelectDevices passes restore_data back and the compositor may approve
// both the share pick and control without showing either card again.
//
// Not here: ConnectToEIS (libei's own socket, the portal's version 2) and touch; input comes
// through the Notify* methods.
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr const char *kName = "org.freedesktop.impl.portal.desktop.stillwater";
constexpr const char *kPath = "/org/freedesktop/portal/desktop";
constexpr const char *kRemote = "org.freedesktop.impl.portal.RemoteDesktop";
constexpr const char *kCast = "org.freedesktop.impl.portal.ScreenCast";
constexpr const char *kSession = "org.freedesktop.impl.portal.Session";
constexpr const char *kRequest = "org.freedesktop.impl.portal.Request";
constexpr const char *kFrontend = "org.freedesktop.portal.Desktop";
constexpr uint32_t kKeyboard = 1, kPointer = 2;
constexpr uint32_t kRestoreVersion = 1;
enum Response : uint32_t { kSuccess = 0, kCancelled = 1, kFailed = 2 };
constexpr uint64_t kCastTimeoutUs = 10 * 1000000ull;

struct Stream {
    uint32_t node = 0, source = 1;  // source: 1 a monitor, 2 a window
    int x = 0, y = 0, w = 0, h = 0;
};

struct Session {
    uint32_t sid = 0;
    std::string path, app;
    uint32_t devices = kKeyboard | kPointer;
    uint32_t persistMode = 0;  // 0 none, 1 while running, 2 permanently
    bool hasRestore = false;
    bool restoreSent = false;
    bool remember = false;
    uint32_t restoreDevices = 0;
    uint32_t restoreKind = 0;  // 0 none, 1 output, 2 window
    std::string restoreTarget;
    enum { Created, Asking, Starting, Running } state = Created;
    bool cast = false;  // xdg-desktop-portal-wlr has a session of this handle
    std::vector<Stream> streams;
    sd_bus_message *start = nullptr;  // Start, unanswered
    std::string request;              // its Request object
    sd_bus_slot *slot = nullptr, *requestSlot = nullptr, *castClosed = nullptr, *castCall = nullptr;
    ~Session() {
        sd_bus_slot_unref(castCall);
        sd_bus_slot_unref(castClosed);
        sd_bus_slot_unref(requestSlot);
        sd_bus_slot_unref(slot);
        sd_bus_message_unref(start);
    }
};

sd_bus *g_bus = nullptr;
sd_event *g_event = nullptr;
std::map<std::string, std::unique_ptr<Session>> g_sessions;  // by handle
uint32_t g_nextSid = 1;
std::string g_frontend;  // the portal's unique name
std::string g_castName = "org.freedesktop.impl.portal.desktop.wlr";

int g_wm = -1;
sd_event_source *g_wmSource = nullptr;
std::string g_wmIn;

void logLine(const std::string &s) { std::fprintf(stderr, "stillwater-remote-desktop: %s\n", s.c_str()); }

void endSession(const std::string &path, bool tell);

// ---- the compositor ----

std::string socketPath() {
    if (const char *p = std::getenv("MYSHELL_WM_SOCKET"); p && *p) return p;
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return rt && *rt ? std::string(rt) + "/myshell-wm.sock" : std::string();
}

bool wmSend(const std::string &line) {
    if (g_wm < 0) return false;
    const std::string l = line + "\n";
    for (size_t off = 0; off < l.size();) {
        const ssize_t n = send(g_wm, l.data() + off, l.size() - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;  // reading it finds the end and cleans up
        off += size_t(n);
    }
    return true;
}

void wmGone() {
    g_wmSource = sd_event_source_disable_unref(g_wmSource);
    if (g_wm >= 0) close(g_wm);
    g_wm = -1;
    g_wmIn.clear();
    std::vector<std::string> all;
    for (const auto &[path, s] : g_sessions)
        if (s->state != Session::Created || s->restoreSent) all.push_back(path);
    for (const std::string &p : all) endSession(p, true);
}

Session *bySid(uint32_t sid) {
    for (auto &[path, s] : g_sessions)
        if (s->sid == sid) return s.get();
    return nullptr;
}

void answerStart(Session &s, uint32_t response, bool streams = false);
void startAllowed(Session &s);

void wmLine(const std::string &line) {
    char ev[32];
    unsigned sid = 0;
    if (std::sscanf(line.c_str(), "EVENT:%31s %u", ev, &sid) != 2) return;
    const std::string what = ev;
    if (what == "REMOTE_ENDED" && sid == 0) {
        std::vector<std::string> all;
        for (const auto &[path, s] : g_sessions)
            if (s->state != Session::Created || s->restoreSent) all.push_back(path);
        for (const std::string &p : all) endSession(p, true);
        return;
    }
    Session *s = bySid(sid);
    if (!s) return;
    if (what == "REMOTE_ALLOWED" && s->state == Session::Asking) {
        // EVENT:REMOTE_ALLOWED <sid> [<remember:0|1> <source_kind:0|1|2> [source_target...]]
        const char *p = line.c_str();
        int n = 0;
        if (std::sscanf(p, "EVENT:%*31s %*u%n", &n) == 0 && n > 0) {
            p += n;
            unsigned rem = 0, kind = 0;
            int m = 0;
            if (std::sscanf(p, " %u %u%n", &rem, &kind, &m) == 2) {
                s->remember = rem != 0;
                s->restoreKind = kind;
                s->restoreTarget.clear();
                p += m;
                while (*p == ' ') ++p;
                if (*p) s->restoreTarget = p;
            }
        }
        startAllowed(*s);
    } else if (what == "REMOTE_DENIED" && s->state == Session::Asking) {
        logLine(line.substr(6));
        s->state = Session::Created;
        s->restoreSent = false;
        answerStart(*s, kCancelled);  // the portal closes the session of a Start that failed
    } else if (what == "REMOTE_ENDED") {
        endSession(std::string(s->path), true);
    }
}

int wmReady(sd_event_source *, int fd, uint32_t, void *) {
    char buf[4096];
    const ssize_t n = recv(fd, buf, sizeof buf, MSG_DONTWAIT);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
    if (n <= 0) return wmGone(), 0;
    g_wmIn.append(buf, size_t(n));
    for (size_t nl; (nl = g_wmIn.find('\n')) != std::string::npos;) {
        const std::string line = g_wmIn.substr(0, nl);
        g_wmIn.erase(0, nl + 1);
        wmLine(line);
    }
    return 0;
}

bool wmConnect() {
    if (g_wm >= 0) return true;
    const std::string path = socketPath();
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof a.sun_path) return false;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    if (connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || sd_event_add_io(g_event, &g_wmSource, fd, EPOLLIN, wmReady, nullptr) < 0) {
        close(fd);
        return false;
    }
    g_wm = fd;
    return wmSend("HELLO remote " + std::to_string(getpid()));
}

// ---- callers ----

// The portal's own name on the bus, asked for again when someone else calls (it restarted).
bool fromPortal(sd_bus_message *m) {
    const char *sender = sd_bus_message_get_sender(m);
    if (!sender) return false;
    if (g_frontend == sender) return true;
    sd_bus_message *r = nullptr;
    const char *owner = nullptr;
    if (sd_bus_call_method(g_bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner", nullptr, &r, "s",
                           kFrontend) >= 0 &&
        sd_bus_message_read(r, "s", &owner) >= 0 && owner)
        g_frontend = owner;
    sd_bus_message_unref(r);
    return g_frontend == sender;
}

int notPortal(sd_bus_error *e) { return sd_bus_error_set(e, SD_BUS_ERROR_ACCESS_DENIED, "only xdg-desktop-portal may call this"); }

Session *find(const char *path) {
    auto it = g_sessions.find(path ? path : "");
    return it == g_sessions.end() ? nullptr : it->second.get();
}

int respond(sd_bus_message *m, uint32_t response) { return sd_bus_reply_method_return(m, "ua{sv}", response, 0u); }

// ---- a{sv} ----

// Calls fn(key, type) with the reader at each variant's value (entered); fn reads it or not.
template <class F>
int eachOption(sd_bus_message *m, F fn) {
    int r = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *key = nullptr, *type = nullptr;
        if ((r = sd_bus_message_read(m, "s", &key)) < 0) return r;
        if ((r = sd_bus_message_peek_type(m, nullptr, &type)) < 0) return r;
        if (fn(std::string(key), std::string(type ? type : ""))) {
            // read by fn, the variant and all
        } else if ((r = sd_bus_message_skip(m, "v")) < 0) {
            return r;
        }
        if ((r = sd_bus_message_exit_container(m)) < 0) return r;
    }
    return r < 0 ? r : sd_bus_message_exit_container(m);
}

// ---- Session and Request objects ----

int sessionClose(sd_bus_message *m, void *, sd_bus_error *e) {
    if (!fromPortal(m)) return notPortal(e);
    const std::string path = sd_bus_message_get_path(m);
    const int r = sd_bus_reply_method_return(m, "");
    endSession(path, false);
    return r;
}

int one(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
    return sd_bus_message_append(reply, "u", 1u);
}

const sd_bus_vtable kSessionVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", sessionClose, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("Closed", "", 0),
    SD_BUS_PROPERTY("version", "u", one, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

// The app withdrew its Start: the card goes.
int requestClose(sd_bus_message *m, void *, sd_bus_error *e) {
    if (!fromPortal(m)) return notPortal(e);
    const std::string path = sd_bus_message_get_path(m);
    const int r = sd_bus_reply_method_return(m, "");
    for (auto &[p, s] : g_sessions)
        if (s->request == path && s->start) {
            wmSend("REMOTE_END " + std::to_string(s->sid));
            s->state = Session::Created;
            s->castCall = sd_bus_slot_unref(s->castCall);
            answerStart(*s, kCancelled);
            break;
        }
    return r;
}

const sd_bus_vtable kRequestVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", requestClose, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

int ignoreReply(sd_bus_message *, void *, sd_bus_error *) { return 0; }

// tell: the portal doesn't know yet (Closed).
void endSession(const std::string &path, bool tell) {
    auto it = g_sessions.find(path);
    if (it == g_sessions.end()) return;
    std::unique_ptr<Session> s = std::move(it->second);
    g_sessions.erase(it);
    if (s->start) answerStart(*s, kFailed);
    if (s->state != Session::Created || s->restoreSent) wmSend("REMOTE_END " + std::to_string(s->sid));
    if (tell) sd_bus_emit_signal(g_bus, path.c_str(), kSession, "Closed", "");
    if (s->cast) {
        s->castClosed = sd_bus_slot_unref(s->castClosed);
        sd_bus_call_method_async(g_bus, nullptr, g_castName.c_str(), path.c_str(), kSession, "Close", ignoreReply, nullptr, "");
    }
}

// ---- the screen: the same session at xdg-desktop-portal-wlr ----

int castClosed(sd_bus_message *m, void *, sd_bus_error *) {
    endSession(sd_bus_message_get_path(m), true);
    return 0;
}

// xdg-desktop-portal-wlr made its session, or isn't there: control works either way.
int castCreated(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *create = static_cast<sd_bus_message *>(ud);  // our own CreateSession, unanswered
    const char *handle = nullptr, *path = nullptr;
    sd_bus_message_rewind(create, 1);
    sd_bus_message_read(create, "oo", &handle, &path);
    Session *s = find(path);
    uint32_t response = kFailed;
    if (sd_bus_message_is_method_error(m, nullptr)) logLine(std::string("no screen with this session: ") + sd_bus_message_get_error(m)->message);
    else sd_bus_message_read(m, "u", &response);
    if (s && response == kSuccess) {
        s->cast = true;
        sd_bus_match_signal(g_bus, &s->castClosed, g_castName.c_str(), path, kSession, "Closed", castClosed, nullptr);
    }
    respond(create, s ? kSuccess : kFailed);
    if (s) s->castCall = sd_bus_slot_unref(s->castCall);  // and `create` with it
    return 0;
}

// streams: a(ua{sv}).
int readStreams(sd_bus_message *m, std::vector<Stream> &out) {
    int r = sd_bus_message_enter_container(m, 'v', "a(ua{sv})");
    if (r < 0) return r;
    if ((r = sd_bus_message_enter_container(m, 'a', "(ua{sv})")) < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'r', "ua{sv}")) > 0) {
        Stream st;
        if ((r = sd_bus_message_read(m, "u", &st.node)) < 0) return r;
        r = eachOption(m, [&](const std::string &key, const std::string &type) {
            if (key == "source_type" && type == "u") return sd_bus_message_read(m, "v", "u", &st.source) > 0;
            if (key == "position" && type == "(ii)") return sd_bus_message_read(m, "v", "(ii)", &st.x, &st.y) > 0;
            if (key == "size" && type == "(ii)") return sd_bus_message_read(m, "v", "(ii)", &st.w, &st.h) > 0;
            return false;
        });
        if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0) return r;
        out.push_back(st);
    }
    if (r < 0 || (r = sd_bus_message_exit_container(m)) < 0) return r;
    return sd_bus_message_exit_container(m);
}

int castStarted(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *s = static_cast<Session *>(ud);  // alive: its going drops this call
    uint32_t response = kFailed;
    // Refused: the app picked no source (SelectSources is what asks for one), so there is none.
    if (!sd_bus_message_is_method_error(m, nullptr) && sd_bus_message_read(m, "u", &response) >= 0 && response == kSuccess)
        eachOption(m, [&](const std::string &key, const std::string &type) {
            return key == "streams" && type == "a(ua{sv})" && readStreams(m, s->streams) >= 0;
        });
    s->state = Session::Running;
    answerStart(*s, kSuccess, true);
    s->castCall = sd_bus_slot_unref(s->castCall);
    return 0;
}

void startAllowed(Session &s) {
    s.state = Session::Starting;
    if (s.cast) {
        // Its Request object there is at our handle's path, on its own connection.
        sd_bus_message *m = nullptr;
        int r = sd_bus_message_new_method_call(g_bus, &m, g_castName.c_str(), kPath, kCast, "Start");
        if (r >= 0) r = sd_bus_message_append(m, "oossa{sv}", s.request.c_str(), s.path.c_str(), s.app.c_str(), "", 0u);
        if (r >= 0) r = sd_bus_call_async(g_bus, &s.castCall, m, castStarted, &s, kCastTimeoutUs);
        sd_bus_message_unref(m);
        if (r >= 0) return;
    }
    s.state = Session::Running;
    answerStart(s, kSuccess);
}

// restore_data: (suv), vendor "stillwater", version 1, data a{sv}.
int readRestoreData(sd_bus_message *m, bool &valid, uint32_t &devices, uint32_t &kind, std::string &target) {
    valid = false;
    devices = 0;
    kind = 0;
    target.clear();
    int r = sd_bus_message_enter_container(m, 'v', "(suv)");
    if (r < 0) return r;
    if ((r = sd_bus_message_enter_container(m, 'r', "suv")) < 0) return r;
    const char *vendor = nullptr;
    uint32_t version = 0;
    if ((r = sd_bus_message_read(m, "su", &vendor, &version)) < 0) return r;
    const char *vtype = nullptr;
    if ((r = sd_bus_message_peek_type(m, nullptr, &vtype)) < 0) return r;
    if (vendor && std::strcmp(vendor, "stillwater") == 0 && version == kRestoreVersion && vtype && std::strcmp(vtype, "a{sv}") == 0) {
        if ((r = sd_bus_message_enter_container(m, 'v', "a{sv}")) < 0) return r;
        r = eachOption(m, [&](const std::string &key, const std::string &type) {
            if (key == "devices" && type == "u") return sd_bus_message_read(m, "v", "u", &devices) > 0;
            if (key == "source_kind" && type == "u") return sd_bus_message_read(m, "v", "u", &kind) > 0;
            if (key == "source_target" && type == "s") {
                const char *t = nullptr;
                if (sd_bus_message_read(m, "v", "s", &t) <= 0) return false;
                if (t) target = t;
                return true;
            }
            return false;
        });
        if (r < 0) return r;
        if ((r = sd_bus_message_exit_container(m)) < 0) return r;
        devices &= kKeyboard | kPointer;
        if (kind > 2) kind = 0;
        if (kind == 0) target.clear();
        if (devices != 0) valid = true;
    } else {
        if ((r = sd_bus_message_skip(m, "v")) < 0) return r;
    }
    if ((r = sd_bus_message_exit_container(m)) < 0) return r;
    return sd_bus_message_exit_container(m);
}

std::string sanitizeWord(const std::string &in) {
    std::string out = in;
    for (char &c : out)
        if (static_cast<unsigned char>(c) <= ' ' || c == 0x7f) c = '_';
    return out.empty() ? "-" : out;
}

std::string sanitizeTarget(const std::string &in) {
    std::string out = in;
    for (char &c : out)
        if (static_cast<unsigned char>(c) < ' ' || c == 0x7f) c = ' ';
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

void answerStart(Session &s, uint32_t response, bool streams) {
    if (!s.start) return;
    sd_bus_message *r = nullptr;
    if (sd_bus_message_new_method_return(s.start, &r) >= 0) {
        sd_bus_message_append(r, "u", response);
        sd_bus_message_open_container(r, 'a', "{sv}");
        if (response == kSuccess) {
            sd_bus_message_append(r, "{sv}", "devices", "u", s.devices);
            sd_bus_message_append(r, "{sv}", "clipboard_enabled", "b", 0);
            if (streams && !s.streams.empty()) {
                sd_bus_message_open_container(r, 'e', "sv");
                sd_bus_message_append(r, "s", "streams");
                sd_bus_message_open_container(r, 'v', "a(ua{sv})");
                sd_bus_message_open_container(r, 'a', "(ua{sv})");
                for (const Stream &st : s.streams) {
                    sd_bus_message_open_container(r, 'r', "ua{sv}");
                    sd_bus_message_append(r, "u", st.node);
                    sd_bus_message_open_container(r, 'a', "{sv}");
                    sd_bus_message_append(r, "{sv}", "source_type", "u", st.source);
                    if (st.source == 1) sd_bus_message_append(r, "{sv}", "position", "(ii)", st.x, st.y);
                    if (st.w > 0 && st.h > 0) sd_bus_message_append(r, "{sv}", "size", "(ii)", st.w, st.h);
                    sd_bus_message_close_container(r);
                    sd_bus_message_close_container(r);
                }
                sd_bus_message_close_container(r);
                sd_bus_message_close_container(r);
                sd_bus_message_close_container(r);
            }
            if (s.remember && s.persistMode >= 1) {
                sd_bus_message_open_container(r, 'e', "sv");
                sd_bus_message_append(r, "s", "restore_data");
                sd_bus_message_open_container(r, 'v', "(suv)");
                sd_bus_message_open_container(r, 'r', "suv");
                sd_bus_message_append(r, "su", "stillwater", kRestoreVersion);
                sd_bus_message_open_container(r, 'v', "a{sv}");
                sd_bus_message_open_container(r, 'a', "{sv}");
                sd_bus_message_append(r, "{sv}", "devices", "u", s.devices);
                if (streams && !s.streams.empty() && s.restoreKind && !s.restoreTarget.empty()) {
                    sd_bus_message_append(r, "{sv}", "source_kind", "u", s.restoreKind);
                    sd_bus_message_append(r, "{sv}", "source_target", "s", s.restoreTarget.c_str());
                }
                sd_bus_message_close_container(r);
                sd_bus_message_close_container(r);
                sd_bus_message_close_container(r);
                sd_bus_message_close_container(r);
                sd_bus_message_close_container(r);
            }
        }
        sd_bus_message_close_container(r);
        if (const int e = sd_bus_send(g_bus, r, nullptr); e < 0) logLine(std::string("Start's answer: ") + std::strerror(-e));
    }
    sd_bus_message_unref(r);
    s.start = sd_bus_message_unref(s.start);
    s.requestSlot = sd_bus_slot_unref(s.requestSlot);
    s.request.clear();
}

// ---- org.freedesktop.impl.portal.RemoteDesktop ----

int createSession(sd_bus_message *m, void *, sd_bus_error *e) {
    if (!fromPortal(m)) return notPortal(e);
    const char *handle = nullptr, *path = nullptr, *app = nullptr;
    int r = sd_bus_message_read(m, "oos", &handle, &path, &app);
    if (r < 0) return r;
    if (find(path)) return respond(m, kFailed);
    auto s = std::make_unique<Session>();
    s->sid = g_nextSid++;
    s->path = path;
    s->app = app;
    if ((r = sd_bus_add_object_vtable(g_bus, &s->slot, path, kSession, kSessionVtable, nullptr)) < 0) return r;
    Session *p = s.get();
    g_sessions[path] = std::move(s);
    sd_bus_message *c = nullptr;
    r = sd_bus_message_new_method_call(g_bus, &c, g_castName.c_str(), kPath, kCast, "CreateSession");
    if (r >= 0) r = sd_bus_message_append(c, "oosa{sv}", handle, path, app, 0u);
    if (r >= 0) r = sd_bus_call_async(g_bus, &p->castCall, c, castCreated, m, kCastTimeoutUs);
    sd_bus_message_unref(c);
    if (r < 0) return respond(m, kSuccess);
    // m is answered in castCreated, or when the call is dropped with the session.
    sd_bus_message_ref(m);
    sd_bus_slot_set_destroy_callback(p->castCall, [](void *ud) { sd_bus_message_unref(static_cast<sd_bus_message *>(ud)); });
    return 1;
}

int selectDevices(sd_bus_message *m, void *, sd_bus_error *e) {
    if (!fromPortal(m)) return notPortal(e);
    const char *handle = nullptr, *path = nullptr, *app = nullptr;
    int r = sd_bus_message_read(m, "oos", &handle, &path, &app);
    if (r < 0) return r;
    Session *s = find(path);
    if (!s || s->state != Session::Created) return respond(m, kFailed);
    uint32_t types = kKeyboard | kPointer;
    uint32_t persistMode = 0;
    bool hasRestore = false;
    uint32_t restoreDevices = 0, restoreKind = 0;
    std::string restoreTarget;
    r = eachOption(m, [&](const std::string &key, const std::string &type) {
        if (key == "types" && type == "u") return sd_bus_message_read(m, "v", "u", &types) > 0;
        if (key == "persist_mode" && type == "u") return sd_bus_message_read(m, "v", "u", &persistMode) > 0;
        if (key == "restore_data" && type == "(suv)") return readRestoreData(m, hasRestore, restoreDevices, restoreKind, restoreTarget) >= 0;
        return false;
    });
    if (r < 0) return r;
    types &= kKeyboard | kPointer;
    if (!types) return respond(m, kFailed);
    s->devices = types;
    s->persistMode = persistMode > 2 ? 2 : persistMode;
    s->hasRestore = hasRestore;
    s->restoreDevices = restoreDevices;
    s->restoreKind = restoreKind;
    s->restoreTarget = sanitizeTarget(restoreTarget);
    if (app && *app) s->app = app;
    // Notify the compositor before returning so a following ScreenCast.SelectSources on the
    // same combined session can auto-pick and grant the remembered target without prompting.
    if (s->hasRestore && (s->devices & ~s->restoreDevices) == 0 && wmConnect()) {
        std::string line = "REMOTE_RESTORE " + std::to_string(s->sid) + " " + std::to_string(s->devices) + " " +
                           std::to_string(s->persistMode) + " " + std::to_string(s->restoreKind) + " " + sanitizeWord(s->app);
        if (!s->restoreTarget.empty()) line += " " + s->restoreTarget;
        s->restoreSent = wmSend(line);
    }
    return respond(m, kSuccess);
}

// The answer comes when the person has given theirs (wmLine).
int startSession(sd_bus_message *m, void *, sd_bus_error *e) {
    if (!fromPortal(m)) return notPortal(e);
    const char *handle = nullptr, *path = nullptr, *app = nullptr;
    const int r = sd_bus_message_read(m, "oos", &handle, &path, &app);
    if (r < 0) return r;
    Session *s = find(path);
    if (!s || s->state != Session::Created) return respond(m, kFailed);
    s->app = app ? app : "";
    const std::string word = sanitizeWord(s->app);
    s->state = Session::Asking;
    if (!wmConnect() || !wmSend("REMOTE_ASK " + std::to_string(s->sid) + " " + std::to_string(s->devices) + " " + word + " " +
                                std::to_string(s->persistMode))) {
        logLine("no compositor at " + socketPath());
        s->state = Session::Created;
        s->restoreSent = false;
        return respond(m, kFailed);
    }
    s->request = handle;
    s->start = sd_bus_message_ref(m);
    sd_bus_add_object_vtable(g_bus, &s->requestSlot, handle, kRequest, kRequestVtable, nullptr);
    return 1;
}

// A Notify call's session and options; null: not running, or not allowed that device.
Session *notified(sd_bus_message *m, uint32_t device, sd_bus_error *e, int &r, bool *finish = nullptr) {
    if (!fromPortal(m)) return r = notPortal(e), nullptr;
    const char *path = nullptr;
    if ((r = sd_bus_message_read(m, "o", &path)) < 0) return nullptr;
    r = eachOption(m, [&](const std::string &key, const std::string &type) {
        int b = 0;
        if (!finish || key != "finish" || type != "b" || sd_bus_message_read(m, "v", "b", &b) <= 0) return false;
        *finish = b != 0;
        return true;
    });
    if (r < 0) return nullptr;
    Session *s = find(path);
    if (s && s->state == Session::Running && (s->devices & device)) return s;
    r = sd_bus_error_set(e, SD_BUS_ERROR_ACCESS_DENIED, "the session isn't allowed this");
    return nullptr;
}

std::string number(double v) {
    char b[48];
    std::snprintf(b, sizeof b, "%.4f", std::isfinite(v) ? std::fmin(std::fmax(v, -1e6), 1e6) : 0.0);
    return b;
}

int input(sd_bus_message *m, const Session &s, const std::string &event) {
    wmSend("REMOTE_INPUT " + std::to_string(s.sid) + " " + event);
    return sd_bus_reply_method_return(m, "");
}

int pointerMotion(sd_bus_message *m, void *, sd_bus_error *e) {
    int r = 0;
    double x = 0, y = 0;
    Session *s = notified(m, kPointer, e, r);
    if (!s || (r = sd_bus_message_read(m, "dd", &x, &y)) < 0) return r;
    return input(m, *s, "motion " + number(x) + " " + number(y));
}

int pointerAbsolute(sd_bus_message *m, void *, sd_bus_error *e) {
    int r = 0;
    uint32_t node = 0;
    double x = 0, y = 0;
    Session *s = notified(m, kPointer, e, r);
    if (!s || (r = sd_bus_message_read(m, "udd", &node, &x, &y)) < 0) return r;
    for (const Stream &st : s->streams)
        if (st.node == node)
            return input(m, *s, "abs " + number(x) + " " + number(y) + " " + std::to_string(st.source) + " " + std::to_string(st.x) + " " +
                                    std::to_string(st.y) + " " + std::to_string(st.w) + " " + std::to_string(st.h));
    return sd_bus_error_set(e, SD_BUS_ERROR_INVALID_ARGS, "no such stream in this session");
}

int pointerButton(sd_bus_message *m, void *, sd_bus_error *e) {
    int r = 0, button = 0;
    uint32_t state = 0;
    Session *s = notified(m, kPointer, e, r);
    if (!s || (r = sd_bus_message_read(m, "iu", &button, &state)) < 0) return r;
    // BTN_MISC up to the end of the mouse and gamepad ranges: no keys through here.
    if (button < 0x100 || button > 0x15f) return sd_bus_error_set(e, SD_BUS_ERROR_INVALID_ARGS, "not a button");
    return input(m, *s, "button " + std::to_string(button) + (state ? " 1" : " 0"));
}

int pointerAxis(sd_bus_message *m, void *, sd_bus_error *e) {
    int r = 0;
    double x = 0, y = 0;
    bool finish = false;
    Session *s = notified(m, kPointer, e, r, &finish);
    if (!s || (r = sd_bus_message_read(m, "dd", &x, &y)) < 0) return r;
    return input(m, *s, "scroll " + number(x) + " " + number(y) + (finish ? " 0" : " 1"));
}

int pointerAxisDiscrete(sd_bus_message *m, void *, sd_bus_error *e) {
    int r = 0, steps = 0;
    uint32_t axis = 0;  // 0 vertical, 1 horizontal
    Session *s = notified(m, kPointer, e, r);
    if (!s || (r = sd_bus_message_read(m, "ui", &axis, &steps)) < 0) return r;
    if (axis > 1) return sd_bus_error_set(e, SD_BUS_ERROR_INVALID_ARGS, "axis: 0 or 1");
    const std::string n = number(steps);
    return input(m, *s, axis == 1 ? "wheel " + n + " 0" : "wheel 0 " + n);
}

int keyboardKey(sd_bus_message *m, sd_bus_error *e, const char *what) {
    int r = 0, code = 0;
    uint32_t state = 0;
    Session *s = notified(m, kKeyboard, e, r);
    if (!s || (r = sd_bus_message_read(m, "iu", &code, &state)) < 0) return r;
    if (code <= 0) return sd_bus_error_set(e, SD_BUS_ERROR_INVALID_ARGS, "not a key");
    return input(m, *s, std::string(what) + " " + std::to_string(code) + (state ? " 1" : " 0"));
}
int keyboardKeycode(sd_bus_message *m, void *, sd_bus_error *e) { return keyboardKey(m, e, "key"); }
int keyboardKeysym(sd_bus_message *m, void *, sd_bus_error *e) { return keyboardKey(m, e, "keysym"); }

int deviceTypes(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
    return sd_bus_message_append(reply, "u", kKeyboard | kPointer);
}

const sd_bus_vtable kRemoteVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("CreateSession", "oosa{sv}", "ua{sv}", createSession, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SelectDevices", "oosa{sv}", "ua{sv}", selectDevices, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Start", "oossa{sv}", "ua{sv}", startSession, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("NotifyPointerMotion", "oa{sv}dd", "", pointerMotion, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("NotifyPointerMotionAbsolute", "oa{sv}udd", "", pointerAbsolute, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("NotifyPointerButton", "oa{sv}iu", "", pointerButton, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("NotifyPointerAxis", "oa{sv}dd", "", pointerAxis, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("NotifyPointerAxisDiscrete", "oa{sv}ui", "", pointerAxisDiscrete, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("NotifyKeyboardKeycode", "oa{sv}iu", "", keyboardKeycode, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("NotifyKeyboardKeysym", "oa{sv}iu", "", keyboardKeysym, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("AvailableDeviceTypes", "u", deviceTypes, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("version", "u", one, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

// The portal went (a crash, a restart): no one is left to end its sessions.
int nameChanged(sd_bus_message *m, void *, sd_bus_error *) {
    const char *name = nullptr, *was = nullptr, *now = nullptr;
    if (sd_bus_message_read(m, "sss", &name, &was, &now) < 0) return 0;
    g_frontend = now;
    if (!*was) return 0;
    std::vector<std::string> all;
    for (const auto &[path, s] : g_sessions) all.push_back(path);
    for (const std::string &p : all) endSession(p, false);
    return 0;
}

}  // namespace

int main() {
    auto check = [](int r, const char *what) {
        if (r < 0) {
            std::fprintf(stderr, "stillwater-remote-desktop: %s: %s\n", what, std::strerror(-r));
            std::exit(1);
        }
    };
    if (const char *n = std::getenv("MYSHELL_REMOTE_CAST_BACKEND"); n && *n) g_castName = n;  // test rigs
    check(sd_event_default(&g_event), "event loop");
    check(sd_bus_open_user(&g_bus), "session bus");
    check(sd_bus_add_object_vtable(g_bus, nullptr, kPath, kRemote, kRemoteVtable, nullptr), "interface");
    check(sd_bus_add_match(g_bus, nullptr,
                           "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',"
                           "arg0='org.freedesktop.portal.Desktop'",
                           nameChanged, nullptr),
          "match");
    check(sd_bus_attach_event(g_bus, g_event, SD_EVENT_PRIORITY_NORMAL), "bus");
    check(sd_bus_set_exit_on_disconnect(g_bus, 1), "bus");
    check(sd_bus_request_name(g_bus, kName, 0), kName);
    const int r = sd_event_loop(g_event);
    return r < 0 ? 1 : 0;
}
