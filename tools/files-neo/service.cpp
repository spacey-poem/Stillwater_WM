#include "service.hpp"
#include "picker.hpp"
#include "spawn.hpp"
#include "plugin_registry.hpp"

#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace files {
namespace {
namespace fs = std::filesystem;

constexpr const char *kFileManagerName = "org.freedesktop.FileManager1";
constexpr const char *kFileManagerPath = "/org/freedesktop/FileManager1";
constexpr const char *kPortalPath = "/org/freedesktop/portal/desktop";
enum Response : uint32_t { Success = 0, Cancelled = 1, Other = 2 };

struct Service;

// One open dialog: the portal's call (answered once), the window's process, its answer as it comes
struct Dialog {
    Service *svc = nullptr;
    sd_bus_message *call = nullptr;
    std::string handle, appId;
    sd_bus_slot *requestSlot = nullptr;
    picker::Request req;
    pid_t pid = -1;
    int out = -1, pidfd = -1;
    sd_event_source *outSrc = nullptr, *pidSrc = nullptr;
    std::string buf;
    bool closed = false, replied = false, exited = false;
    ~Dialog() {
        sd_event_source_disable_unref(outSrc);
        sd_event_source_disable_unref(pidSrc);
        if (out >= 0) ::close(out);
        if (pidfd >= 0) ::close(pidfd);
        sd_bus_slot_unref(requestSlot);
        sd_bus_message_unref(call);
    }
};

struct Service {
    sd_bus *bus = nullptr;
    sd_event *ev = nullptr;
    std::string self;
    bool debug = false;
    bool replaced = false;  // a newer service took the portal name: gone once the dialogs are
    std::list<std::unique_ptr<Dialog>> dialogs;
};

std::string selfExe() {
    char buf[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return "myshell-files-neo";
    buf[n] = 0;
    return buf;
}

bool isDir(const std::string &p) {
    struct stat st{};
    return !p.empty() && ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// Where each app last picked from: $XDG_STATE_HOME/myshell/files-neo-picker, "app\tfolder" lines
std::string lastFolderFile() {
    const char *state = std::getenv("XDG_STATE_HOME");
    const char *home = std::getenv("HOME");
    const std::string base = state && *state ? state : std::string(home ? home : "/tmp") + "/.local/state";
    return base + "/myshell/files-neo-picker";
}
std::map<std::string, std::string> loadLastFolders() {
    std::map<std::string, std::string> m;
    std::ifstream in(lastFolderFile());
    std::string l;
    while (std::getline(in, l)) {
        const size_t tab = l.find('\t');
        if (tab != std::string::npos) m[l.substr(0, tab)] = l.substr(tab + 1);
    }
    return m;
}
void saveLastFolder(const std::string &appId, const std::string &folder) {
    auto m = loadLastFolders();
    m[appId.empty() ? "_unknown" : appId] = folder;
    const std::string path = lastFolderFile();
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".new";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const auto &[k, v] : m)
            if (k.find_first_of("\t\n") == std::string::npos && v.find('\n') == std::string::npos) out << k << '\t' << v << '\n';
    }
    ::rename(tmp.c_str(), path.c_str());
}

// ── Reading the portal's options (a{sv}) ──

std::string bytesPath(sd_bus_message *m) {  // "ay", NUL-terminated
    std::string s;
    if (sd_bus_message_enter_container(m, 'a', "y") <= 0) return s;
    uint8_t c = 0;
    while (sd_bus_message_read(m, "y", &c) > 0) s += char(c);
    sd_bus_message_exit_container(m);
    // A path ends at its first NUL: what follows is no part of a name
    if (const size_t nul = s.find('\0'); nul != std::string::npos) s.resize(nul);
    return s;
}

int readFilter(sd_bus_message *m, picker::Filter *f) {  // (sa(us))
    int r = sd_bus_message_enter_container(m, 'r', "sa(us)");
    if (r <= 0) return r;
    const char *name = nullptr;
    if ((r = sd_bus_message_read(m, "s", &name)) < 0) return r;
    f->name = name ? name : "";
    if ((r = sd_bus_message_enter_container(m, 'a', "(us)")) < 0) return r;
    uint32_t type = 0;
    const char *pattern = nullptr;
    while ((r = sd_bus_message_read(m, "(us)", &type, &pattern)) > 0) f->rules.push_back({type, pattern ? pattern : ""});
    if (r < 0) return r;
    if ((r = sd_bus_message_exit_container(m)) < 0) return r;
    return sd_bus_message_exit_container(m) < 0 ? -EINVAL : 1;
}

struct Options {
    picker::Request req;
    bool haveCurrent = false;
    picker::Filter current;
    std::string currentFolder, currentFile;
};

int readOptions(sd_bus_message *m, Options *o) {
    int r = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *keyC = nullptr;
        if ((r = sd_bus_message_read(m, "s", &keyC)) < 0) return r;
        const std::string key = keyC ? keyC : "";
        const char *contents = nullptr;
        char type = 0;
        if ((r = sd_bus_message_peek_type(m, &type, &contents)) < 0) return r;
        const std::string sig = contents ? contents : "";
        auto enter = [&](const char *want) { return sig == want && sd_bus_message_enter_container(m, 'v', want) > 0; };
        bool done = false;
        if ((key == "accept_label" || key == "current_name") && enter("s")) {
            const char *s = nullptr;
            sd_bus_message_read(m, "s", &s);
            (key == "accept_label" ? o->req.acceptLabel : o->req.currentName) = s ? s : "";
            done = true;
        } else if ((key == "multiple" || key == "directory") && enter("b")) {
            int b = 0;
            sd_bus_message_read(m, "b", &b);
            (key == "multiple" ? o->req.multiple : o->req.directory) = b != 0;
            done = true;
        } else if ((key == "current_folder" || key == "current_file") && enter("ay")) {
            (key == "current_folder" ? o->currentFolder : o->currentFile) = bytesPath(m);
            done = true;
        } else if (key == "filters" && enter("a(sa(us))")) {
            if (sd_bus_message_enter_container(m, 'a', "(sa(us))") > 0) {
                picker::Filter f;
                while (readFilter(m, &f) > 0) { o->req.filters.push_back(f); f = {}; }
                sd_bus_message_exit_container(m);
            }
            done = true;
        } else if (key == "current_filter" && enter("(sa(us))")) {
            o->haveCurrent = readFilter(m, &o->current) > 0;
            done = true;
        } else if (key == "choices" && enter("a(ssa(ss)s)")) {
            if (sd_bus_message_enter_container(m, 'a', "(ssa(ss)s)") > 0) {
                while (sd_bus_message_enter_container(m, 'r', "ssa(ss)s") > 0) {
                    picker::Choice c;
                    const char *id = nullptr, *lab = nullptr, *init = nullptr;
                    sd_bus_message_read(m, "ss", &id, &lab);
                    c.id = id ? id : "", c.label = picker::label(lab ? lab : "");
                    if (sd_bus_message_enter_container(m, 'a', "(ss)") > 0) {
                        const char *oid = nullptr, *olab = nullptr;
                        while (sd_bus_message_read(m, "(ss)", &oid, &olab) > 0)
                            c.options.push_back({oid ? oid : "", picker::label(olab ? olab : "")});
                        sd_bus_message_exit_container(m);
                    }
                    sd_bus_message_read(m, "s", &init);
                    c.value = init ? init : "";
                    if (c.options.empty() && c.value != "true") c.value = "false";
                    if (!c.options.empty() && c.value.empty()) c.value = c.options[0].id;
                    sd_bus_message_exit_container(m);
                    o->req.choices.push_back(std::move(c));
                }
                sd_bus_message_exit_container(m);
            }
            done = true;
        } else if (key == "files" && enter("aay")) {
            if (sd_bus_message_enter_container(m, 'a', "ay") > 0) {
                while (true) {
                    char t = 0;
                    if (sd_bus_message_peek_type(m, &t, nullptr) <= 0 || t != 'a') break;
                    const std::string f = bytesPath(m);
                    if (!f.empty()) o->req.saveNames.push_back(fs::path(f).filename().string());
                }
                sd_bus_message_exit_container(m);
            }
            done = true;
        }
        if (done) {
            if ((r = sd_bus_message_exit_container(m)) < 0) return r;  // the variant
        } else if ((r = sd_bus_message_skip(m, "v")) < 0) {
            return r;
        }
        if ((r = sd_bus_message_exit_container(m)) < 0) return r;  // the entry
    }
    if (r < 0) return r;
    return sd_bus_message_exit_container(m);
}

// ── Answering ──

int appendFilter(sd_bus_message *m, const picker::Filter &f) {
    int r = sd_bus_message_open_container(m, 'r', "sa(us)");
    if (r >= 0) r = sd_bus_message_append(m, "s", f.name.c_str());
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "(us)");
    for (const auto &rule : f.rules)
        if (r >= 0) r = sd_bus_message_append(m, "(us)", rule.type, rule.pattern.c_str());
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    return r;
}

void reply(Dialog *d, uint32_t response, const picker::Result *res) {
    if (d->replied) return;
    d->replied = true;
    sd_bus_message *m = nullptr;
    int r = sd_bus_message_new_method_return(d->call, &m);
    if (r >= 0) r = sd_bus_message_append(m, "u", response);
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r >= 0 && res && response == Success) {
        r = sd_bus_message_open_container(m, 'e', "sv");
        if (r >= 0) r = sd_bus_message_append(m, "s", "uris");
        if (r >= 0) r = sd_bus_message_open_container(m, 'v', "as");
        if (r >= 0) r = sd_bus_message_open_container(m, 'a', "s");
        for (const auto &p : res->paths)
            if (r >= 0) r = sd_bus_message_append(m, "s", picker::uriFromPath(p).c_str());
        if (r >= 0) r = sd_bus_message_close_container(m);
        if (r >= 0) r = sd_bus_message_close_container(m);
        if (r >= 0) r = sd_bus_message_close_container(m);
        if (r >= 0 && !res->choices.empty()) {
            r = sd_bus_message_open_container(m, 'e', "sv");
            if (r >= 0) r = sd_bus_message_append(m, "s", "choices");
            if (r >= 0) r = sd_bus_message_open_container(m, 'v', "a(ss)");
            if (r >= 0) r = sd_bus_message_open_container(m, 'a', "(ss)");
            for (const auto &[id, value] : res->choices)
                if (r >= 0) r = sd_bus_message_append(m, "(ss)", id.c_str(), value.c_str());
            if (r >= 0) r = sd_bus_message_close_container(m);
            if (r >= 0) r = sd_bus_message_close_container(m);
            if (r >= 0) r = sd_bus_message_close_container(m);
        }
        if (r >= 0 && res->filter >= 0 && res->filter < int(d->req.filters.size())) {
            r = sd_bus_message_open_container(m, 'e', "sv");
            if (r >= 0) r = sd_bus_message_append(m, "s", "current_filter");
            if (r >= 0) r = sd_bus_message_open_container(m, 'v', "(sa(us))");
            if (r >= 0) r = appendFilter(m, d->req.filters[size_t(res->filter)]);
            if (r >= 0) r = sd_bus_message_close_container(m);
            if (r >= 0) r = sd_bus_message_close_container(m);
        }
        if (r >= 0) r = sd_bus_message_append(m, "{sv}", "writable", "b", 1);
    }
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_send(nullptr, m, nullptr);
    if (r < 0) std::fprintf(stderr, "myshell-files-neo: couldn't answer the portal: %s\n", strerror(-r));
    sd_bus_message_unref(m);
    sd_bus_message_unref(d->call);
    d->call = nullptr;
    d->requestSlot = sd_bus_slot_unref(d->requestSlot);
}

void forget(Dialog *d) {
    if (!d->replied || !d->exited) return;
    auto &list = d->svc->dialogs;
    for (auto it = list.begin(); it != list.end(); ++it)
        if (it->get() == d) {
            Service *svc = d->svc;
            list.erase(it);
            if (svc->replaced && list.empty()) sd_event_exit(svc->ev, 0);
            return;
        }
}

void finish(Dialog *d) {
    picker::Result res;
    const bool answered = picker::Result::parse(d->buf, &res);
    if (d->svc->debug)
        std::fprintf(stderr, "myshell-files-neo: dialog %s: %s\n", d->handle.c_str(),
                     !answered ? "no answer" : res.accepted ? "accepted" : "cancelled");
    if (answered && res.accepted && !res.paths.empty()) {
        // Next time this app asks, it starts where this pick was made
        const std::string &first = res.paths.front();
        saveLastFolder(d->appId, !d->req.saving() && isDir(first) ? first : fs::path(first).parent_path().string());
        reply(d, Success, &res);
    } else {
        reply(d, answered || d->closed ? Cancelled : Other, nullptr);
    }
}

int onOutput(sd_event_source *s, int fd, uint32_t, void *ud) {
    auto *d = static_cast<Dialog *>(ud);
    char buf[8192];
    const ssize_t n = ::read(fd, buf, sizeof buf);
    if (n > 0) { d->buf.append(buf, size_t(n)); return 0; }
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return 0;
    d->outSrc = sd_event_source_disable_unref(d->outSrc);
    ::close(d->out);
    d->out = -1;
    finish(d);
    forget(d);
    return 0;
}

int onExit(sd_event_source *, int, uint32_t, void *ud) {
    auto *d = static_cast<Dialog *>(ud);
    ::waitpid(d->pid, nullptr, 0);  // it has exited: no wait
    d->pidSrc = sd_event_source_disable_unref(d->pidSrc);
    ::close(d->pidfd);
    d->pidfd = -1;
    d->exited = true;
    forget(d);
    return 0;
}

// The app taking its dialog back
int onClose(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *d = static_cast<Dialog *>(ud);
    d->closed = true;
    if (d->pid > 0 && !d->exited) ::kill(d->pid, SIGTERM);
    return sd_bus_reply_method_return(m, "");
}

const sd_bus_vtable kRequestVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", onClose, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

bool startDialog(Service *svc, std::unique_ptr<Dialog> d) {
    int in[2], out[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, in) < 0) return false;
    if (pipe2(out, O_CLOEXEC) < 0) { ::close(in[0]); ::close(in[1]); return false; }
    const pid_t pid = fork();
    if (pid < 0) {
        for (int fd : {in[0], in[1], out[0], out[1]}) ::close(fd);
        return false;
    }
    if (pid == 0) {
        // Above the fds being replaced first, so dup2 never clobbers one still needed
        const int a = fcntl(in[1], F_DUPFD, 10), b = fcntl(out[1], F_DUPFD, 10);
        dup2(a, 0);
        dup2(b, 3);  // the new fd has no FD_CLOEXEC
        const char *argv[] = {svc->self.c_str(), "--pick", "3", nullptr};
        execv(svc->self.c_str(), const_cast<char *const *>(argv));
        _exit(127);
    }
    ::close(in[1]);
    ::close(out[1]);
    const std::string text = d->req.serialize();
    for (size_t at = 0; at < text.size();) {
        const ssize_t n = ::send(in[0], text.data() + at, text.size() - at, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        at += size_t(n);
    }
    ::close(in[0]);
    d->svc = svc;
    d->pid = pid;
    d->out = out[0];
    d->pidfd = int(syscall(SYS_pidfd_open, pid, 0));
    Dialog *raw = d.get();
    svc->dialogs.push_back(std::move(d));
    sd_event_add_io(svc->ev, &raw->outSrc, raw->out, EPOLLIN, onOutput, raw);
    if (raw->pidfd >= 0) sd_event_add_io(svc->ev, &raw->pidSrc, raw->pidfd, EPOLLIN, onExit, raw);
    else raw->exited = true;  // no pidfd (an old kernel): init reaps it once the service is gone
    if (!raw->handle.empty())
        sd_bus_add_object_vtable(svc->bus, &raw->requestSlot, raw->handle.c_str(), "org.freedesktop.impl.portal.Request",
                                 kRequestVtable, raw);
    return true;
}

int onPick(sd_bus_message *m, void *ud, sd_bus_error *err, const char *mode) {
    auto *svc = static_cast<Service *>(ud);
    const char *handle = nullptr, *appId = nullptr, *parent = nullptr, *title = nullptr;
    int r = sd_bus_message_read(m, "osss", &handle, &appId, &parent, &title);
    if (r < 0) return r;
    Options o;
    if ((r = readOptions(m, &o)) < 0) return r;
    picker::Request &req = o.req;
    req.mode = mode;
    req.acceptLabel = picker::label(req.acceptLabel);
    if (req.mode == "folder") req.directory = true;
    // The spec allows a current filter that isn't in the list: it goes first
    if (o.haveCurrent && (!o.current.name.empty() || !o.current.rules.empty())) {
        req.currentFilter = -1;
        for (size_t i = 0; i < req.filters.size(); ++i)
            if (req.filters[i].name == o.current.name) req.currentFilter = int(i);
        if (req.currentFilter < 0) { req.filters.insert(req.filters.begin(), o.current); req.currentFilter = 0; }
    } else if (!req.filters.empty()) {
        req.currentFilter = 0;
    }
    const std::string t = picker::label(title ? title : "");
    const bool open = req.mode == "open";
    req.title = !t.empty() ? t : open ? (req.directory ? "Select a folder" : "Open") : "Save";
    if (req.acceptLabel.empty()) req.acceptLabel = open ? (req.directory ? "Select" : "Open") : "Save";
    if (req.saving() && req.currentName.empty() && !o.currentFile.empty()) req.currentName = fs::path(o.currentFile).filename().string();
    // Where it starts: what the app asked for, else where this app last picked from, else
    // Recent (opening files) or home
    std::string folder = o.currentFolder;
    if (folder.empty() && !o.currentFile.empty()) folder = fs::path(o.currentFile).parent_path().string();
    if (!isDir(folder)) {
        const auto last = loadLastFolders();
        auto it = last.find(appId && *appId ? appId : "_unknown");
        folder = it != last.end() ? it->second : "";
    }
    if (!isDir(folder)) {
        const char *home = std::getenv("HOME");
        folder = open && !req.directory ? "recent:///" : (home ? home : "/");
    }
    req.folder = folder;
    const std::string p = parent ? parent : "";
    if (p.rfind("wayland:", 0) == 0) req.parent = p.substr(8);

    auto d = std::make_unique<Dialog>();
    d->call = sd_bus_message_ref(m);
    d->handle = handle ? handle : "";
    d->appId = appId ? appId : "";
    d->req = req;
    if (svc->debug)
        std::fprintf(stderr, "myshell-files-neo: %s dialog for %s (%s): folder \"%s\" (asked \"%s\", file \"%s\"), name \"%s\"\n", mode,
                     d->appId.c_str(), d->handle.c_str(), req.folder.c_str(), o.currentFolder.c_str(), o.currentFile.c_str(),
                     req.currentName.c_str());
    if (!startDialog(svc, std::move(d))) return sd_bus_reply_method_return(m, "ua{sv}", uint32_t(Other), 0);
    return 1;  // answered when the window is done
}

int onOpenFile(sd_bus_message *m, void *ud, sd_bus_error *e) { return onPick(m, ud, e, "open"); }
int onSaveFile(sd_bus_message *m, void *ud, sd_bus_error *e) { return onPick(m, ud, e, "save"); }
int onSaveFiles(sd_bus_message *m, void *ud, sd_bus_error *e) { return onPick(m, ud, e, "folder"); }

int getVersion(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
    return sd_bus_message_append(reply, "u", uint32_t(4));
}

const sd_bus_vtable kChooserVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("OpenFile", "osssa{sv}", "ua{sv}", onOpenFile, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SaveFile", "osssa{sv}", "ua{sv}", onSaveFile, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SaveFiles", "osssa{sv}", "ua{sv}", onSaveFiles, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("version", "u", getVersion, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

// ── FileManager1 ──

int readUris(sd_bus_message *m, std::vector<std::string> *paths) {
    char **uris = nullptr;
    int r = sd_bus_message_read_strv(m, &uris);
    if (r < 0) return r;
    const char *startup = nullptr;
    sd_bus_message_read(m, "s", &startup);
    for (char **u = uris; u && *u; ++u) {
        std::string p = (*u)[0] == '/' ? std::string(*u) : picker::pathFromUri(*u);
        while (p.size() > 1 && p.back() == '/') p.pop_back();
        if (!p.empty()) paths->push_back(p);
        free(*u);
    }
    free(uris);
    return 0;
}

int showItems(sd_bus_message *m, void *ud, bool folders, bool details) {
    auto *svc = static_cast<Service *>(ud);
    std::vector<std::string> paths;
    int r = readUris(m, &paths);
    if (r < 0) return r;
    if (folders) {
        for (const auto &p : paths) spawnDetached({svc->self, p});
    } else {
        // A window per folder, with its items selected
        std::map<std::string, std::vector<std::string>> byParent;
        for (const auto &p : paths) byParent[fs::path(p).parent_path().string()].push_back(p);
        for (const auto &[parent, items] : byParent) {
            std::vector<std::string> argv{svc->self};
            if (details) argv.push_back("--details");
            for (const auto &p : items) { argv.push_back("--select"); argv.push_back(p); }
            spawnDetached(argv);
        }
    }
    if (svc->debug) std::fprintf(stderr, "myshell-files-neo: FileManager1 shows %zu item(s)\n", paths.size());
    return sd_bus_reply_method_return(m, "");
}

int onShowFolders(sd_bus_message *m, void *ud, sd_bus_error *) { return showItems(m, ud, true, false); }
int onShowItems(sd_bus_message *m, void *ud, sd_bus_error *) { return showItems(m, ud, false, false); }
int onShowItemProperties(sd_bus_message *m, void *ud, sd_bus_error *) { return showItems(m, ud, false, true); }

const sd_bus_vtable kFileManagerVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("ShowFolders", "ass", "", onShowFolders, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ShowItems", "ass", "", onShowItems, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ShowItemProperties", "ass", "", onShowItemProperties, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

int onNameAcquired(sd_bus_message *m, void *ud, sd_bus_error *) {
    const char *name = nullptr;
    if (sd_bus_message_read(m, "s", &name) >= 0 && name && std::strcmp(name, kFileManagerName) == 0)
        std::fprintf(stderr, "myshell-files-neo: now the session's file manager (FileManager1)\n");
    return 0;
}

// The session's own copy (the plugin's supervisor starts it) replaces one D-Bus started before
// it, maybe with an older environment: that one finishes its open dialogs and leaves.
int onNameLost(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *svc = static_cast<Service *>(ud);
    const char *name = nullptr;
    if (sd_bus_message_read(m, "s", &name) < 0 || !name || std::strcmp(name, kPortalBusName) != 0) return 0;
    std::fprintf(stderr, "myshell-files-neo: a newer service took over; leaving after %zu open dialog(s)\n",
                 svc->dialogs.size());
    svc->replaced = true;
    if (svc->dialogs.empty()) sd_event_exit(svc->ev, 0);
    return 0;
}

}  // namespace

int runService(bool debug) {
    createPluginRegistry().onServiceStart();
    Service svc;
    svc.self = selfExe();
    svc.debug = debug;
    if (sd_bus_open_user(&svc.bus) < 0) {
        std::fprintf(stderr, "myshell-files-neo: no session bus\n");
        return 1;
    }
    sd_event_default(&svc.ev);
    sd_bus_slot *s1 = nullptr, *s2 = nullptr, *s3 = nullptr, *s4 = nullptr;
    sd_bus_add_object_vtable(svc.bus, &s1, kPortalPath, "org.freedesktop.impl.portal.FileChooser", kChooserVtable, &svc);
    sd_bus_add_object_vtable(svc.bus, &s2, kFileManagerPath, "org.freedesktop.FileManager1", kFileManagerVtable, &svc);
    sd_bus_match_signal(svc.bus, &s3, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameAcquired",
                        onNameAcquired, nullptr);
    sd_bus_match_signal(svc.bus, &s4, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameLost",
                        onNameLost, &svc);
    // The newest copy answers: it takes the name from a running one, which then leaves
    int r = sd_bus_request_name(svc.bus, kPortalBusName, SD_BUS_NAME_ALLOW_REPLACEMENT | SD_BUS_NAME_REPLACE_EXISTING);
    if (r < 0) std::fprintf(stderr, "myshell-files-neo: couldn't take %s: %s\n", kPortalBusName, strerror(-r));
    r = sd_bus_request_name(svc.bus, kFileManagerName,
                            SD_BUS_NAME_ALLOW_REPLACEMENT | SD_BUS_NAME_REPLACE_EXISTING | SD_BUS_NAME_QUEUE);
    if (r == 0) std::fprintf(stderr, "myshell-files-neo: another file manager holds FileManager1; waiting for it\n");
    else if (r < 0) std::fprintf(stderr, "myshell-files-neo: couldn't ask for FileManager1: %s\n", strerror(-r));
    sd_bus_set_exit_on_disconnect(svc.bus, 1);
    sd_bus_attach_event(svc.bus, svc.ev, SD_EVENT_PRIORITY_NORMAL);
    r = sd_event_loop(svc.ev);
    if (r < 0) std::fprintf(stderr, "myshell-files-neo: the service stops: %s\n", strerror(-r));
    for (auto &d : svc.dialogs)
        if (d->pid > 0 && !d->exited) ::kill(d->pid, SIGTERM);
    svc.dialogs.clear();
    sd_bus_slot_unref(s1);
    sd_bus_slot_unref(s2);
    sd_bus_slot_unref(s3);
    sd_bus_slot_unref(s4);
    sd_bus_flush_close_unref(svc.bus);
    sd_event_unref(svc.ev);
    return r < 0 ? 1 : 0;
}

}  // namespace files
