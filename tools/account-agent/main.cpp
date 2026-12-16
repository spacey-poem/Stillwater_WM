// myshell-account-agent: an account's side of the compositor's Skia UI when that account is not
// the one the compositor runs as (instant user switching; docs/second-account.md).
//
// Run in that account's session, as them. It connects to their myshell-wm.sock (which the
// compositor listens on for them), says HELLO agent <pid>, and keeps the plugin's mirror of their
// files: each allow-listed file (util/account_mirror.hpp) once at start, then every change
// (inotify), and writes back what the plugin changed in the mirror. It also starts what the UI
// launches for them (EVENT:AGENT_SPAWN: apps, xdg-open, playerctl...), as them, and serves
// org.freedesktop.Notifications on their bus (the plugin's own daemon code), sending each
// notification to the plugin (util/note_wire.hpp). The plugin removes the mirror
// when this process goes.
//
// It reconnects every 2 s while the compositor is away. No options; MYSHELL_WM_SOCKET overrides
// the socket, else $XDG_RUNTIME_DIR/myshell-wm.sock.

#include <cctype>
#include "services/desktop_files.hpp"
#include "services/notify_daemon.hpp"
#include "services/polkit_agent.hpp"
#include "util/polkit_wire.hpp"

#include <systemd/sd-login.h>
#include "util/desktop_wire.hpp"
#include "util/icons.hpp"
#include "util/account_mirror.hpp"
#include "util/note_wire.hpp"

#include <memory>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace mir = stillwater::mirror;

namespace {

std::string g_home;
int g_sock = -1;
int g_inotify = -1;
std::map<int, std::string> g_dirs;           // wd -> relative folder
// Its desktop and shelf, scanned here as this account (the compositor can't read this home) and
// sent whole (DESKTOP); files in this home it shows, icons mostly, go first as BLOBs.
std::unique_ptr<stillwater::svc::DesktopFiles> g_desk;
std::set<std::string> g_blobs;
// The polkit authentication agent of this account's session: polkitd asks it, the compositor
// draws the prompt (POLKIT out, EVENT:AGENT_POLKIT back).
std::unique_ptr<stillwater::svc::PolkitAgent> g_polkit;  // sent since this connection began
std::map<std::string, std::string> g_known;  // relpath -> the content both sides have
// org.freedesktop.Notifications on this account's bus, started by EVENT:AGENT_NOTE_START.
std::unique_ptr<stillwater::svc::NotifyDaemon> g_notes;
bool g_notesReady = false;

void log(const std::string &s) { std::fprintf(stderr, "myshell-account-agent: %s\n", s.c_str()); }

std::string socketPath() {
    if (const char *s = std::getenv("MYSHELL_WM_SOCKET"); s && *s) return s;
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/myshell-wm.sock";
}

int connectTo(const std::string &path) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return ::close(fd), -1;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) return ::close(fd), -1;
    return fd;
}

bool sendLine(const std::string &line) {
    if (g_sock < 0) return false;
    std::string s = line + "\n";
    const char *p = s.data();
    size_t left = s.size();
    while (left) {
        const ssize_t n = ::send(g_sock, p, left, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        left -= size_t(n);
    }
    return true;
}

void mkdirs(const std::string &path) {
    for (size_t i = 1; i <= path.size(); ++i)
        if (i == path.size() || path[i] == '/') ::mkdir(path.substr(0, i).c_str(), 0755);
}

bool readWhole(const std::string &path, std::string &out) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || size_t(st.st_size) > mir::kMaxBytes) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return out.size() <= mir::kMaxBytes;
}

// Send rel if it changed since both sides last agreed.
void offer(const std::string &rel) {
    if (!mir::allowed(rel)) return;
    std::string data;
    if (!readWhole(g_home + "/" + rel, data)) return;
    auto k = g_known.find(rel);
    if (k != g_known.end() && k->second == data) return;
    g_known[rel] = data;
    sendLine("FILE " + rel + " " + mir::base64(data));
}

void sendAll() {
    for (const char *d : mir::kDirs) {
        DIR *dir = ::opendir((g_home + "/" + d).c_str());
        if (!dir) continue;
        while (dirent *e = ::readdir(dir)) offer(std::string(d) + "/" + e->d_name);
        ::closedir(dir);
    }
    for (const char *f : mir::kFiles) offer(f);
    sendLine("FILES_READY");
}

void watchAll() {
    g_inotify = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (g_inotify < 0) return;
    auto add = [](const std::string &rel) {
        const std::string dir = g_home + "/" + rel;
        mkdirs(dir);
        const int wd = ::inotify_add_watch(g_inotify, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE | IN_MOVED_FROM);
        if (wd >= 0) g_dirs[wd] = rel;
    };
    for (const char *d : mir::kDirs) add(d);
    add(".config");
}

void onInotify() {
    alignas(inotify_event) char buf[16384];
    for (;;) {
        const ssize_t n = ::read(g_inotify, buf, sizeof buf);
        if (n <= 0) return;
        for (ssize_t off = 0; off < n;) {
            const auto *ev = reinterpret_cast<const inotify_event *>(buf + off);
            off += ssize_t(sizeof(inotify_event) + ev->len);
            auto d = g_dirs.find(ev->wd);
            if (d == g_dirs.end() || !ev->len) continue;
            const std::string rel = d->second + "/" + ev->name;
            if (!mir::allowed(rel)) continue;
            if (ev->mask & (IN_DELETE | IN_MOVED_FROM)) {
                struct stat st{};
                if (::stat((g_home + "/" + rel).c_str(), &st) == 0) continue;  // replaced by a rename
                if (g_known.erase(rel)) sendLine("FILE_GONE " + rel);
                continue;
            }
            offer(rel);
        }
    }
}

// A file the compositor should show: as is when it is outside this home (readable to all, as
// /usr/share is), else its bytes once as BLOB <id> <base64> and "@<id>" in its place ("" when too
// big or unreadable).
std::string shipFile(const std::string &path) {
    if (path.empty() || path.rfind(g_home + "/", 0) != 0) return path;
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return "";
    const size_t dot = path.find_last_of('.'), slash = path.find_last_of('/');
    std::string ext = dot != std::string::npos && dot > slash && path.size() - dot <= 6 ? path.substr(dot) : "";
    for (char &c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
    char id[40];
    std::snprintf(id, sizeof id, "%016zx", std::hash<std::string>{}(path + "\n" + std::to_string(st.st_mtime) + "\n" + std::to_string(st.st_size)));
    const std::string name = std::string(id) + ext;
    if (!g_blobs.count(name)) {
        std::string data;
        if (!readWhole(path, data)) return "";
        sendLine("BLOB " + name + " " + mir::base64(data));
        g_blobs.insert(name);
    }
    return "@" + name;
}

void shipDesktop(stillwater::svc::DesktopSnapshot snap) {
    const auto mine = [](const std::string &p) { return p.rfind(g_home + "/", 0) == 0; };
    (void)mine;
    // Thumbnails stay on: the compositor asks for each one from this account's cache (THUMB).
    for (auto &e : snap.icons) e.icon = shipFile(e.icon);
    for (auto &e : snap.shelf) e.icon = shipFile(e.icon);
    sendLine("DESKTOP " + mir::base64(stillwater::deskwire::encode(snap)));
}

// The logind session the switch helper opened for this account (PAM service myshell-switch):
// what the polkit agent registers for. This process runs in the user manager, outside it.
void findSession() {
    // A session that is still there (online or active), never one logind is closing: the
    // user manager's environment can carry an old XDG_SESSION_ID, and after a quick sign-out
    // and back in the old session is listed until it's gone.
    auto live = [](const char *id) {
        char *state = nullptr;
        const bool ok = sd_session_get_state(id, &state) >= 0 && state && std::string(state) != "closing";
        std::free(state);
        return ok;
    };
    if (const char *s = std::getenv("XDG_SESSION_ID"); s && *s && live(s)) return;
    ::unsetenv("XDG_SESSION_ID");
    char **list = nullptr;
    const int n = sd_uid_get_sessions(::getuid(), 0, &list);
    std::string pick, any;
    for (int i = 0; i < n; ++i) {
        if (!live(list[i])) continue;
        char *service = nullptr;
        if (sd_session_get_service(list[i], &service) >= 0 && service && std::string(service) == "myshell-switch") pick = list[i];
        if (any.empty()) any = list[i];
        std::free(service);
    }
    for (int i = 0; i < n; ++i) std::free(list[i]);
    std::free(list);
    if (pick.empty()) pick = any;
    if (!pick.empty()) ::setenv("XDG_SESSION_ID", pick.c_str(), 1);
}

// `sh -c cmd`, detached (double fork: no zombie, not this process's child once it runs).
void spawn(const std::string &cmd) {
    const pid_t p = ::fork();
    if (p < 0) return log("fork failed");
    if (p == 0) {
        ::setsid();
        if (::fork() != 0) ::_exit(0);
        if (g_sock >= 0) ::close(g_sock);
        if (g_inotify >= 0) ::close(g_inotify);
        ::execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char *>(nullptr));
        ::_exit(127);
    }
    ::waitpid(p, nullptr, 0);
}

void onLine(const std::string &line) {
    std::istringstream in(line);
    std::string cmd, rel, b64;
    in >> cmd;
    if (cmd == "EVENT:PING") {
        sendLine("PONG");
    } else if (cmd == "EVENT:AGENT_RESYNC") {
        g_known.clear();
        sendAll();
    } else if (cmd == "EVENT:AGENT_FILE") {
        in >> rel >> b64;
        std::string data;
        if (!mir::allowed(rel) || !mir::unbase64(b64, data) || data.size() > mir::kMaxBytes) return;
        const std::string path = g_home + "/" + rel;
        const std::string dir(mir::dirOf(rel));
        if (!dir.empty()) mkdirs(g_home + "/" + dir);
        g_known[rel] = data;  // before the write: its inotify event is then no news
        const std::string tmp = path + ".agent.tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out.write(data.data(), std::streamsize(data.size()));
            if (!out) return log("could not write " + tmp);
        }
        if (::rename(tmp.c_str(), path.c_str()) != 0) log("could not replace " + path);
    } else if (cmd == "EVENT:AGENT_NOTE_START") {
        uint32_t last = 0, id = 0;
        in >> last;
        g_notes.reset();  // joins the old thread; the name goes with it
        g_notesReady = false;
        auto d = std::make_unique<stillwater::svc::NotifyDaemon>();
        if (!d->start(last)) return log("could not start the notification daemon");
        while (in >> id) d->remember(id);
        g_notes = std::move(d);
    } else if (cmd == "EVENT:AGENT_NOTE_ALIVE") {
        uint32_t id = 0;
        int on = 0;
        in >> id >> on;
        if (g_notes) on ? g_notes->remember(id) : g_notes->forget(id);
    } else if (cmd == "EVENT:AGENT_NOTE_CLOSED") {
        uint32_t id = 0, reason = 0;
        in >> id >> reason;
        if (g_notes) g_notes->closed(id, reason);
    } else if (cmd == "EVENT:AGENT_NOTE_ACTION") {
        uint32_t id = 0;
        std::string key;
        in >> id >> key;
        if (g_notes) g_notes->actionInvoked(id, key);
    } else if (cmd == "EVENT:AGENT_PUT" || cmd == "EVENT:AGENT_PUT_DONE") {
        // A file the UI made for them (a screenshot, a recording), in chunks: <rel> <offset> <base64>.
        // Ordinary folders only: no hidden component, nothing the mirror carries.
        in >> rel;
        if (rel.empty() || rel[0] == '.' || rel.find("/.") != std::string::npos || rel.find("..") != std::string::npos || mir::allowed(rel))
            return;
        const std::string path = g_home + "/" + rel, part = path + ".part";
        if (cmd == "EVENT:AGENT_PUT_DONE") {
            if (::rename(part.c_str(), path.c_str()) != 0) log("could not finish " + path);
            return;
        }
        unsigned long long offset = 0;
        in >> offset >> b64;
        std::string data;
        if (!mir::unbase64(b64, data)) return;
        const std::string dir(mir::dirOf(rel));
        if (!dir.empty()) mkdirs(g_home + "/" + dir);
        std::ofstream out(part, offset ? std::ios::binary | std::ios::in | std::ios::out : std::ios::binary | std::ios::trunc);
        out.seekp(std::streamoff(offset));
        out.write(data.data(), std::streamsize(data.size()));
        if (!out) log("could not write " + part);
    } else if (cmd == "EVENT:AGENT_PASTE") {  // their clipboard's text, back as PASTE <token> <base64>
        std::string token;
        in >> token;
        std::string text;
        if (FILE *f = ::popen("timeout 3 wl-paste --no-newline --type text 2>/dev/null", "r")) {
            char chunk[65536];
            for (size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0 && text.size() < mir::kMaxBytes;) text.append(chunk, n);
            ::pclose(f);
        }
        if (text.size() > mir::kMaxBytes) text.resize(mir::kMaxBytes);
        sendLine("PASTE " + token + " " + mir::base64(text));
    } else if (cmd == "EVENT:AGENT_WALL") {
        // Its wallpaper, which the compositor can't read in this home: an image file only, sent
        // as WALL <offset> <base64> chunks and WALL_DONE <0|1>.
        std::string path;
        std::getline(in >> std::ws, path);
        static const char *const kExt[] = {".jpg", ".jpeg", ".png", ".webp", ".avif", ".jxl", ".bmp", ".gif", ".tif", ".tiff", ".svg"};
        std::string lower = path;
        for (char &c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
        bool image = false;
        for (const char *e : kExt) {
            const size_t n = std::strlen(e);
            if (lower.size() > n && lower.compare(lower.size() - n, n, e) == 0) image = true;
        }
        struct stat st {};
        const bool ok = image && ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= 128ll << 20;
        std::ifstream f(ok ? path : std::string(), std::ios::binary);
        bool sent = ok && bool(f);
        unsigned long long offset = 0;
        for (std::string chunk(1 << 20, '\0'); sent;) {
            f.read(chunk.data(), std::streamsize(chunk.size()));
            const std::streamsize n = f.gcount();
            if (n <= 0) break;
            sent = sendLine("WALL " + std::to_string(offset) + " " + mir::base64(std::string_view(chunk.data(), size_t(n))));
            offset += static_cast<unsigned long long>(n);
        }
        if (!ok) log("wallpaper refused: " + path);
        sendLine(std::string("WALL_DONE ") + (sent ? "1" : "0"));
    } else if (cmd == "EVENT:AGENT_SPAWN") {
        std::string rest;
        std::getline(in >> std::ws, rest);
        if (!rest.empty()) spawn(rest);
    } else if (cmd == "EVENT:AGENT_ICON") {
        // An icon the compositor couldn't find for this account: ICON <kind> <name> <path|@blob|->.
        std::string kind, name;
        in >> kind >> name;
        if (kind.empty() || name.empty()) return;
        const std::string path = kind == "app" ? stillwater::iface::iconPathLocal(name) : stillwater::iface::themeIconPath(name, kind.c_str());
        const std::string r = shipFile(path);
        sendLine("ICON " + kind + " " + name + " " + (r.empty() ? std::string("-") : r));
    } else if (cmd == "EVENT:AGENT_POLKIT") {
        std::string what;
        in >> what;
        if (!g_polkit) return;
        if (what == "submit") {
            std::string text;
            in >> b64;
            if (mir::unbase64(b64, text)) g_polkit->submit(text);
            std::fill(text.begin(), text.end(), '\0');
        } else if (what == "cancel") {
            g_polkit->cancel();
        } else if (what == "select") {
            int i = 0;
            in >> i;
            g_polkit->selectIdentity(i);
        }
    } else if (cmd == "EVENT:AGENT_THUMB") {
        // A freedesktop thumbnail by its name (md5 of the file's URI), from this account's cache
        // (files-neo and the thumbnailers fill it): THUMB <md5> <flavor> <base64>, or "- -".
        std::string md5;
        in >> md5;
        if (md5.size() != 32 || md5.find_first_not_of("0123456789abcdef") != std::string::npos) return;
        const char *xc = std::getenv("XDG_CACHE_HOME");
        const std::string root = (xc && *xc ? std::string(xc) : g_home + "/.cache") + "/thumbnails/";
        for (const char *flavor : {"xx-large", "x-large", "large", "normal"}) {
            std::string data;
            if (readWhole(root + flavor + "/" + md5 + ".png", data)) {
                sendLine("THUMB " + md5 + " " + flavor + " " + mir::base64(data));
                return;
            }
        }
        sendLine("THUMB " + md5 + " - -");
    } else if (cmd == "EVENT:AGENT_DESKTOP") {
        if (g_desk) g_desk->refresh();
    } else if (cmd == "EVENT:AGENT_FILE_GONE") {
        in >> rel;
        if (!mir::allowed(rel)) return;
        g_known.erase(rel);
        ::unlink((g_home + "/" + rel).c_str());
    }
}

}  // namespace

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    const char *h = std::getenv("HOME");
    if (!h || !*h) {
        log("no HOME");
        return 2;
    }
    g_home = h;
    watchAll();
    g_desk = std::make_unique<stillwater::svc::DesktopFiles>();
    findSession();
    g_polkit = std::make_unique<stillwater::svc::PolkitAgent>();
    if (!g_polkit->start()) {
        log("no polkit agent (no system bus?)");
        g_polkit.reset();
    }
    const std::string path = socketPath();
    for (;;) {
        g_sock = connectTo(path);
        if (g_sock < 0) {
            ::sleep(2);
            continue;
        }
        log("connected to " + path);
        g_known.clear();
        sendLine("HELLO agent " + std::to_string(::getpid()));
        sendLine("AGENT_HOME " + g_home);
        sendAll();
        g_blobs.clear();
        if (g_desk) g_desk->refresh();  // its desktop, for this connection
        std::string buf;
        for (;;) {
            pollfd fds[5] = {{g_sock, POLLIN, 0},
                             {g_inotify, POLLIN, 0},
                             {g_notes ? g_notes->fd() : -1, POLLIN, 0},
                             {g_desk ? g_desk->fd() : -1, POLLIN, 0},
                             {g_polkit ? g_polkit->fd() : -1, POLLIN, 0}};
            // While the daemon waits for its name, look again every half second.
            if (::poll(fds, 5, g_notes && !g_notesReady ? 500 : -1) < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (g_notes && !g_notesReady && g_notes->registered()) {
                g_notesReady = true;
                sendLine("NOTE_READY");
            }
            if (fds[1].revents & POLLIN) onInotify();
            if (fds[4].revents & POLLIN) {
                stillwater::svc::PolkitView v;
                if (g_polkit->take(v)) sendLine("POLKIT " + mir::base64(stillwater::polkitwire::encode(v)));
            }
            if (fds[3].revents & POLLIN) {
                stillwater::svc::DesktopSnapshot snap;
                if (g_desk->take(snap)) shipDesktop(std::move(snap));
            }
            if (g_notes && (fds[2].revents & POLLIN))
                for (stillwater::svc::DaemonEvent &e : g_notes->take())
                    sendLine(e.kind == stillwater::svc::DaemonEvent::Close ? "NOTE_CLOSE " + std::to_string(e.id)
                                                                         : "NOTE " + stillwater::notewire::encode(e.note));
            if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                char chunk[65536];
                const ssize_t n = ::recv(g_sock, chunk, sizeof chunk, 0);
                if (n <= 0) break;
                buf.append(chunk, size_t(n));
                for (size_t nl; (nl = buf.find('\n')) != std::string::npos;) {
                    onLine(buf.substr(0, nl));
                    buf.erase(0, nl + 1);
                }
            }
        }
        ::close(g_sock);
        g_sock = -1;
        g_notes.reset();  // the compositor shows them; without it, someone else may take the name
        g_notesReady = false;
        log("disconnected; retrying");
        ::sleep(2);
    }
}
