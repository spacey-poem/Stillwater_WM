// Another account's agent (tools/account-agent) and the mirror of its files
// (docs/second-account.md, util/account_mirror.hpp for the lines and the allow-list).
//
// The agent runs as that account and connects to its own myshell-wm.sock, which reaches this
// plugin tagged with its uid. Its files land under $XDG_RUNTIME_DIR/myshell-accounts/<uid>/home
// (tmpfs, 0700, this account's), laid out as a home, so the plugin's file code reads them as it
// reads the primary's, through util/account.hpp. A write the plugin makes there (inotify) goes
// back as EVENT:AGENT_FILE and the agent writes it in place. `known` holds what both sides last
// agreed on, so neither echoes the other's write.
//
// The mirror goes when the agent does (the account logged out or its session ended). After a
// plugin reload the connection is replayed with its tag ("agent <pid>"): the files are still on
// disk, the watches are made again and EVENT:AGENT_RESYNC asks for everything.
//
//   msg plugin agents   the agents, their mirrors and file counts

#include "interface.hpp"
#include "util/account.hpp"
#include "util/account_mirror.hpp"
#include "util/desktop_wire.hpp"
#include "util/icons.hpp"
#include "util/polkit_wire.hpp"
#include "util/note_wire.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::iface {

namespace mir = stillwater::mirror;

namespace {

void mkdirs(const std::string &path, mode_t mode) {
    for (size_t i = 1; i <= path.size(); ++i)
        if (i == path.size() || path[i] == '/') ::mkdir(path.substr(0, i).c_str(), mode);
}

bool readWhole(const std::string &path, std::string &out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

// Written beside and renamed, so a reader never sees half a file.
bool writeWhole(const std::string &path, const std::string &data) {
    const std::string tmp = path + ".agent.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(data.data(), std::streamsize(data.size()));
        if (!out) return false;
    }
    return ::rename(tmp.c_str(), path.c_str()) == 0;
}

std::string mirrorRoot(uint32_t uid) {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/myshell-accounts/" + std::to_string(uid);
}

void removeTree(const std::string &path) {
    if (DIR *d = ::opendir(path.c_str())) {
        while (dirent *e = ::readdir(d)) {
            const std::string n = e->d_name;
            if (n == "." || n == "..") continue;
            const std::string p = path + "/" + n;
            struct stat st{};
            if (::lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) removeTree(p);
            else ::unlink(p.c_str());
        }
        ::closedir(d);
    }
    ::rmdir(path.c_str());
}

}  // namespace

// Phase 3 of the display-manager plan (docs/updates.md, docs/second-account.md): with
// MYSHELL_OWNER_AGENT=1 (the session's owner_agent=on) the session's own account also runs an
// agent, and the UI reads its files from the mirror like any other account's. Until its agent
// has sent everything, the primary's own files are read directly, as without it.
bool Interface::ownerAgent() {
    const char *v = std::getenv("MYSHELL_OWNER_AGENT");
    return v && std::string_view(v) == "1";
}

account::Paths Interface::accountPaths(uint32_t uid) const {
    if (uid != primaryUid() || ownerAgent())
        if (auto it = agents_.find(uid); it != agents_.end()) return account::mirrored(uid, it->second.home);
    return account::primary();
}

Interface::AgentAccount *Interface::agentByConn(ms_handle conn) {
    for (auto &[uid, a] : agents_)
        if (a.conn == conn) return &a;
    return nullptr;
}

const Interface::AgentAccount *Interface::agentReady(uint32_t uid) const {
    auto it = agents_.find(uid);
    return it != agents_.end() && it->second.ready ? &it->second : nullptr;
}

void Interface::agentHello(ms_handle conn, bool replayed) {
    auto cit = clients_.find(conn);
    if (cit == clients_.end()) return;
    const uint32_t uid = cit->second.uid;
    if (uid == primaryUid() && !ownerAgent()) {  // the primary needs no mirror: its files are its own
        host.info("account agent: pid " + std::to_string(cit->second.pid) + " is the primary account's; ignored (owner_agent off)");
        return;
    }
    if (auto old = agents_.find(uid); old != agents_.end() && old->second.conn != conn) agentGone(old->second.conn);
    AgentAccount &a = agents_[uid];
    a.conn = conn;
    a.uid = uid;
    const std::string root = mirrorRoot(uid);
    mkdirs(root, 0700);
    ::chmod(root.c_str(), 0700);
    a.home = root + "/home";
    mkdirs(a.home, 0700);
    if (a.inotify < 0) {
        a.inotify = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (a.inotify >= 0) a.watch = host.fdWatch(a.inotify, 1);
    }
    for (const char *d : mir::kDirs) agentWatchDir(a, d);
    agentWatchDir(a, ".config");  // kFiles' folder (user-dirs.dirs)
    host.info("account agent: uid " + std::to_string(uid) + (replayed ? " (again, after a reload)" : "") + ", mirror " + a.home);
    if (replayed) reply(conn, "EVENT:AGENT_RESYNC");
}

void Interface::agentWatchDir(AgentAccount &a, const std::string &relDir) {
    if (a.inotify < 0) return;
    const std::string dir = a.home + "/" + relDir;
    mkdirs(dir, 0700);
    const int wd = ::inotify_add_watch(a.inotify, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE | IN_MOVED_FROM);
    if (wd >= 0) a.dirs[wd] = relDir;
}

void Interface::agentGone(ms_handle conn) {
    AgentAccount *a = agentByConn(conn);
    if (!a) return;
    const uint32_t uid = a->uid;
    if (a->watch) host.fdUnwatch(a->watch);
    if (a->inotify >= 0) ::close(a->inotify);
    agents_.erase(uid);
    notifyParked_.erase(uid);  // its list lived in the mirror
    removeTree(mirrorRoot(uid));
    host.info("account agent: uid " + std::to_string(uid) + " gone, its mirror removed");
    if (ownerUid() == uid) accountUiSwitch();  // nothing left to read theirs from: parked
}

void Interface::agentStopAll() {
    // A reload: the connections and the mirror on disk stay; the watches die with this version.
    for (auto &[uid, a] : agents_) {
        if (a.watch) host.fdUnwatch(a.watch);
        if (a.inotify >= 0) ::close(a.inotify);
    }
    agents_.clear();
}

bool Interface::agentCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    if (cmd != "FILE" && cmd != "FILE_GONE" && cmd != "FILES_READY" && cmd != "NOTE" && cmd != "NOTE_CLOSE" && cmd != "NOTE_READY" &&
        cmd != "PASTE" && cmd != "AGENT_HOME" && cmd != "WALL" && cmd != "WALL_DONE" && cmd != "BLOB" && cmd != "DESKTOP" && cmd != "ICON" && cmd != "POLKIT" && cmd != "THUMB")
        return false;
    AgentAccount *a = agentByConn(conn);
    if (!a) return true;  // not an agent (or the primary's): dropped
    const std::string view = mirrorRoot(a->uid) + "/view";
    if (cmd == "BLOB") {  // BLOB <id.ext> <base64>: a file of its home the UI shows (an icon)
        std::string id, b64, data;
        args >> id >> b64;
        if (id.empty() || id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz.") != std::string::npos || id[0] == '.') return true;
        if (!mir::unbase64(b64, data) || data.size() > mir::kMaxBytes) return true;
        mkdirs(view, 0700);
        writeWhole(view + "/" + id, data);
        return true;
    }
    auto local = [&](const std::string &p) { return !p.empty() && p[0] == '@' ? view + "/" + p.substr(1) : p; };
    if (cmd == "DESKTOP") {  // DESKTOP <base64 of a snapshot> (util/desktop_wire.hpp)
        std::string b64, text;
        args >> b64;
        auto snap = std::make_shared<svc::DesktopSnapshot>();
        if (!mir::unbase64(b64, text) || !deskwire::decode(text, *snap)) return true;
        for (auto &e : snap->icons) e.icon = local(e.icon);
        for (auto &e : snap->shelf) e.icon = local(e.icon);
        a->desk = std::move(snap);
        agentThumbsWanted(*a);
        if (ownerUid() == a->uid) agentDesktopApply();
        return true;
    }
    if (cmd == "THUMB") {  // THUMB <md5> <flavor|-> <base64|->
        std::string md5, flavor, b64, png;
        args >> md5 >> flavor >> b64;
        if (md5.size() != 32 || md5.find_first_not_of("0123456789abcdef") != std::string::npos) return true;
        if (flavor != "normal" && flavor != "large" && flavor != "x-large" && flavor != "xx-large") return true;  // "-": none
        if (!mir::unbase64(b64, png) || png.size() > mir::kMaxBytes) return true;
        agentThumbArrived(md5, flavor, png);
        return true;
    }
    if (cmd == "POLKIT") {  // POLKIT <base64 of a PolkitView>: its session's prompt changed
        std::string b64, text;
        args >> b64;
        auto v = std::make_shared<svc::PolkitView>();
        if (!mir::unbase64(b64, text) || !polkitwire::decode(text, *v)) return true;
        a->polkit = std::move(v);
        if (ownerUid() == a->uid) polkitShowAgent();
        return true;
    }
    if (cmd == "ICON") {  // ICON <kind> <name> <path|@blob|->
        std::string kind, name, r;
        args >> kind >> name;
        std::getline(args >> std::ws, r);
        if (ownerUid() != a->uid) return true;
        iconAgentAnswer(kind, name, r == "-" ? std::string() : local(r));
        if (r == "-") host.info("icons: uid " + std::to_string(a->uid) + "'s agent has none for " + kind + " " + name);
        if (r != "-") {  // what drew the fallback looks again (shell_ui/base/app_icons.cpp, window frames)
            skiaIconsChanged();
            windowsChanged();
        }
        return true;
    }
    if (cmd == "AGENT_HOME") {
        std::getline(args >> std::ws, a->realHome);
        return true;
    }
    if (cmd == "WALL" || cmd == "WALL_DONE") {  // WALL <offset> <base64> ... WALL_DONE <0|1>
        if (!a->wallBusy) return true;
        const std::string part = a->wallLocal + ".part";
        if (cmd == "WALL_DONE") {
            int ok = 0;
            args >> ok;
            a->wallBusy = false;
            a->wallReady = ok && ::rename(part.c_str(), a->wallLocal.c_str()) == 0;
            if (!a->wallReady) {
                ::unlink(part.c_str());
                host.warn("account agent: uid " + std::to_string(a->uid) + ": no wallpaper from " + a->wallSrc);
            }
            if (ownerUid() == a->uid) {
                desktopWallpaper_ = "\x01";  // apply it now
                desktopSync();
                themeSync(false);  // a theme seeded from the wallpaper: now it can be read
            }
            return true;
        }
        unsigned long long offset = 0;
        std::string b64, data;
        args >> offset >> b64;
        if (!mir::unbase64(b64, data)) return true;
        std::ofstream out(part, offset ? std::ios::binary | std::ios::in | std::ios::out : std::ios::binary | std::ios::trunc);
        out.seekp(std::streamoff(offset));
        out.write(data.data(), std::streamsize(data.size()));
        return true;
    }
    if (cmd == "PASTE") {  // PASTE <token> <base64>: its wl-paste is done
        uint64_t token = 0;
        std::string b64, data;
        args >> token >> b64;
        auto p = agentPastes_.find(token);
        if (p == agentPastes_.end()) return true;
        const std::string path = p->second;
        agentPastes_.erase(p);
        const bool ok = mir::unbase64(b64, data);
        if (ok) writeWhole(path, data);
        onProcessExit(token, ok ? 0 : 1);
        return true;
    }
    if (cmd == "FILES_READY") {
        const bool first = !a->ready;
        a->ready = true;
        host.info("account agent: uid " + std::to_string(a->uid) + " mirrored (" + std::to_string(a->known.size()) + " files)");
        // Its notification list is here now: the agent's daemon continues its ids and knows the live ones.
        // Not for the session's own account: the plugin's daemon already owns its bus's name.
        if (svc::NotifyStore *s = first && a->uid != primaryUid() ? notifyStoreFor(a->uid) : nullptr) {
            std::string line = "EVENT:AGENT_NOTE_START " + std::to_string(s->lastId());
            for (const auto &it : s->items()) line += " " + std::to_string(it.note.id);
            reply(conn, line);
        }
        if (first && ownerUid() == a->uid) accountUiSwitch();  // already on screen: its UI now
        return true;
    }
    if (cmd == "NOTE_READY") {
        a->noteReady = true;
        skiaBarSync();
        return true;
    }
    if (cmd == "NOTE" || cmd == "NOTE_CLOSE") {
        svc::DaemonEvent e;
        if (cmd == "NOTE") {
            std::string json;
            std::getline(args >> std::ws, json);
            if (!notewire::decode(json, e.note)) return true;
            e.kind = svc::DaemonEvent::Notify;
        } else {
            args >> e.id;
            e.kind = svc::DaemonEvent::Close;
        }
        notifyArrive(a->uid, e);
        return true;
    }
    std::string rel, b64;
    args >> rel >> b64;
    if (!mir::allowed(rel)) {
        host.log(1, "account agent: uid " + std::to_string(a->uid) + " sent a path off the list: " + rel);
        return true;
    }
    const std::string path = a->home + "/" + rel;
    if (cmd == "FILE_GONE") {
        a->known.erase(rel);
        ::unlink(path.c_str());
        if (rel == ".config/myshell/shortcuts.conf" && ownerUid() == a->uid) loadShortcuts();
        return true;
    }
    std::string data;
    if (!mir::unbase64(b64, data) || data.size() > mir::kMaxBytes) return true;
    const std::string dir(mir::dirOf(rel));
    if (!dir.empty()) mkdirs(a->home + "/" + dir, 0700);
    a->known[rel] = data;  // before the write: its inotify event is then no news
    writeWhole(path, data);
    if (rel == ".config/myshell/shortcuts.conf" && ownerUid() == a->uid) loadShortcuts();
    return true;
}

bool Interface::agentFdReady(ms_handle watch) {
    AgentAccount *a = nullptr;
    for (auto &[uid, acc] : agents_)
        if (acc.watch && acc.watch == watch) a = &acc;
    if (!a) return false;
    alignas(inotify_event) char buf[16384];
    for (;;) {
        const ssize_t n = ::read(a->inotify, buf, sizeof buf);
        if (n <= 0) break;
        for (ssize_t off = 0; off < n;) {
            const auto *ev = reinterpret_cast<const inotify_event *>(buf + off);
            off += ssize_t(sizeof(inotify_event) + ev->len);
            auto d = a->dirs.find(ev->wd);
            if (d == a->dirs.end() || !ev->len) continue;
            const std::string rel = d->second + "/" + ev->name;
            if (!mir::allowed(rel)) continue;
            const std::string path = a->home + "/" + rel;
            if (ev->mask & (IN_DELETE | IN_MOVED_FROM)) {
                struct stat st{};
                if (::stat(path.c_str(), &st) == 0) continue;  // replaced by a rename: its IN_MOVED_TO follows
                if (a->known.erase(rel)) reply(a->conn, "EVENT:AGENT_FILE_GONE " + rel);
                continue;
            }
            std::string data;
            if (!readWhole(path, data) || data.size() > mir::kMaxBytes) continue;
            auto k = a->known.find(rel);
            if (k != a->known.end() && k->second == data) continue;  // the agent's own write landing
            a->known[rel] = data;
            reply(a->conn, "EVENT:AGENT_FILE " + rel + " " + mir::base64(data));
        }
    }
    return true;
}

// The account on screen, or its files, changed: the Skia UI reads from that account. The
// primary's from its home; another's from its mirror once its agent has sent everything; with
// no agent the bar parks and that account's own shell draws its bars.
void Interface::accountUiSwitch() {
    const uint32_t owner = ownerUid();
    const bool primary = owner == primaryUid();
    // The session's own account through its agent (owner_agent): the mirror once it's ready,
    // its own files before; it never parks.
    const bool mirrored = agentReady(owner) && (!primary || ownerAgent());
    // Another account whose files haven't arrived yet reads its (empty) mirror, never the
    // primary's: until then everything shows defaults, not the primary's desktop, wallpaper,
    // theme or scratchpad.
    const account::Paths want = mirrored ? accountPaths(owner)
                              : primary  ? account::primary()
                                         : account::mirrored(owner, mirrorRoot(owner) + "/home");
    const bool changed = account::current().uid != want.uid || account::current().home != want.home;
    const bool leavingPrimary = changed && account::current().uid == primaryUid() && want.uid != primaryUid();
    if (leavingPrimary) primaryDark_ = settings_.uiDark;
    if (changed) account::setCurrent(want);
    // Light/dark is the account's: its own recorded flag (light before it has one), the
    // primary's own when it returns. The system's settings stay the primary's.
    // Another account's is read again once its files have come (its mirror is empty before:
    // light meanwhile, and nothing is written back until then, see themeSync).
    const std::string darkKey = std::to_string(owner) + "/" + (mirrored ? "1" : "0");
    if (scheme_ && darkKey != darkAdoptedFor_) {
        darkAdoptedFor_ = darkKey;
        const int d = primary ? primaryDark_ : std::max(0, accountDarkFlag());
        if (d >= 0) scheme_->adopt(d == 1);
    }
    // The scratchpad (a plugin app) keeps its pages in the account's plugin storage: an account
    // that still has the old scratchpad's file gets it carried over once (glue/ext_glue.cpp).
    scratchpadMigrate();
    // The whole look from this account's TelemetryService.conf (blur, frames, theme), not only
    // what differs from the last account's.
    if (changed) appearanceApply(true);
    // Shortcuts and key remaps are the person's (Settings > Input > Keyboard).
    if (changed || mirrored) loadShortcuts();
    bool iconsDirty = false;
    // The desktop (icons, widgets, their layout file, the shelf and Trash) was built from the
    // last account's paths: rebuild it from this one's, or it keeps showing theirs.
    // Rebuilt for each account, and again once another account's files have arrived (before,
    // there is none: desktopStart waits for them).
    if (const std::string key = std::to_string(owner) + "/" + (mirrored ? "1" : "0"); key != deskBuiltFor_) {
        deskBuiltFor_ = key;
        desktopStop();
        desktopStart();
        // The icons handed to the core were files of the last account's (or this one's last
        // mirror, removed at sign-out): sent again from this one's.
        iconsSent_.clear();
        iconsDirty = true;
    }
    // Its icons and desktop through its agent when the plugin can't read its home.
    setIconAgentMode(mirrored);
    if (iconsDirty) {
        skiaIconsChanged();
        windowsChanged();
    }
    if (mirrored) agentDesktopApply();
    polkitShowAgent();  // its pending request (or none: another account's is put away)
    if (!primary && !mirrored) {
        if (skiaBar_) skiaBarStop();
        skiaBarParked_ = true;
        desktopSync();
        return;
    }
    const bool wasOn = skiaBar_ != nullptr || skiaBarParked_;
    if (skiaBar_ && changed) skiaBarStop();
    skiaBarParked_ = false;
    if (!skiaBar_) {
        if (wasOn) skiaBarOn_ = true;
        skiaBarStart();  // else only if the account's skia_bar.conf says on (or MYSHELL_NO_SHELL)
    }
    notifySwitchAccount();
    desktopSync();
    host.info(std::string("account UI: uid ") + std::to_string(owner) + (mirrored ? " from its mirror" : " (the primary, its own files)"));
}

bool Interface::uiViaAgent() const {
    const uint32_t owner = ownerUid();
    return agentReady(owner) && (owner != primaryUid() || ownerAgent());
}

void Interface::agentIconFlush() {
    auto asks = iconAgentTake();
    if (asks.empty()) return;
    auto it = agents_.find(ownerUid());
    if (it == agents_.end() || !it->second.conn) return;
    host.info("icons: asked uid " + std::to_string(it->first) + "'s agent for " + std::to_string(asks.size()) + " (first: " + asks[0].first + " " + asks[0].second + ")");
    for (const auto &[kind, name] : asks)
        if (kind.find_first_of(" \n") == std::string::npos && name.find_first_of(" \n") == std::string::npos)
            reply(it->second.conn, "EVENT:AGENT_ICON " + kind + " " + name);
}

std::string Interface::agentWallpaper(uint32_t uid, const std::string &src) {
    if (src.empty() || uid == primaryUid() || ::access(src.c_str(), R_OK) == 0) return src;
    auto it = agents_.find(uid);
    if (it == agents_.end()) return src;  // nothing better to try
    AgentAccount &a = it->second;
    if (a.wallSrc == src) return a.wallReady ? a.wallLocal : std::string();
    // A new one: outside the mirrored home (nothing reads .cache there), named by its extension
    // so the core's decoder can tell the format.
    const size_t dot = src.find_last_of('.'), slash = src.find_last_of('/');
    const std::string ext = dot != std::string::npos && (slash == std::string::npos || dot > slash) ? src.substr(dot) : "";
    const std::string dir = a.home.substr(0, a.home.find_last_of('/'));  // myshell-accounts/<uid>
    if (!a.wallLocal.empty()) ::unlink(a.wallLocal.c_str());
    a.wallSrc = src;
    a.wallLocal = dir + "/wallpaper" + ext;
    a.wallBusy = true;
    a.wallReady = false;
    reply(a.conn, "EVENT:AGENT_WALL " + src);
    return {};
}

ms_handle Interface::pasteInto(const std::string &path, const std::string &tag) {
    const uint32_t owner = ownerUid();
    if (owner == primaryUid()) return host.processSpawn("exec wl-paste --no-newline --type text > '" + path + "'", tag);
    auto it = agents_.find(owner);
    if (it == agents_.end()) return 0;
    const ms_handle token = (uint64_t(1) << 62) | ++agentPasteSeq_;  // far from any core handle
    agentPastes_[token] = path;
    reply(it->second.conn, "EVENT:AGENT_PASTE " + std::to_string(token));
    return token;
}

void Interface::spawnAs(uint32_t uid, const std::string &cmd) {
    if (uid == primaryUid() || uid == 0xffffffffu) {
        host.spawn(cmd);
        return;
    }
    auto it = agents_.find(uid);
    if (it == agents_.end()) {
        host.log(1, "spawn: uid " + std::to_string(uid) + " has no account agent; not started: " + cmd);
        return;
    }
    if (cmd.find('\n') != std::string::npos) {  // one line on the wire
        host.log(1, "spawn: a command with a newline, not sent to the agent");
        return;
    }
    // Paths into its mirror are its own home's on its side.
    std::string out = cmd;
    const AgentAccount &a = it->second;
    if (!a.realHome.empty())
        for (size_t at; (at = out.find(a.home)) != std::string::npos;) out.replace(at, a.home.size(), a.realHome);
    reply(a.conn, "EVENT:AGENT_SPAWN " + out);
}

bool Interface::agentHandOver(const std::string &path) {
    const uint32_t owner = ownerUid();
    if (owner == primaryUid()) return false;
    auto it = agents_.find(owner);
    if (it == agents_.end() || path.rfind(it->second.home + "/", 0) != 0) return false;
    const std::string rel = path.substr(it->second.home.size() + 1);
    // Never a hidden component: the agent writes only ordinary folders this way (Pictures, Videos).
    if (rel.find("..") != std::string::npos || rel[0] == '.' || rel.find("/.") != std::string::npos || mir::allowed(rel)) return false;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    constexpr size_t kChunk = 1u << 20;  // 1.4 MB of base64 a line
    std::string buf(kChunk, '\0');
    uint64_t offset = 0;
    while (in) {
        in.read(buf.data(), std::streamsize(kChunk));
        const size_t n = size_t(in.gcount());
        if (!n) break;
        reply(it->second.conn, "EVENT:AGENT_PUT " + rel + " " + std::to_string(offset) + " " + mir::base64(std::string_view(buf.data(), n)));
        offset += n;
    }
    reply(it->second.conn, "EVENT:AGENT_PUT_DONE " + rel);
    ::unlink(path.c_str());
    host.info("account agent: handed " + rel + " (" + std::to_string(offset) + " bytes) to uid " + std::to_string(owner));
    return true;
}

std::string Interface::agentMsg(std::string_view args) {
    if (args == "paste") {  // headless check: the clipboard's text into $XDG_RUNTIME_DIR/myshell-agent-paste
        const char *rt = std::getenv("XDG_RUNTIME_DIR");
        const std::string path = std::string(rt && *rt ? rt : "/tmp") + "/myshell-agent-paste";
        return pasteInto(path, "agent-paste") ? "pasting into " + path : "no paste for this account";
    }
    if (agents_.empty()) return "no account agents";
    std::string out;
    for (const auto &[uid, a] : agents_) {
        if (!out.empty()) out += "\n";
        out += "uid " + std::to_string(uid) + (a.ready ? " ready" : " syncing") + ", " + std::to_string(a.known.size()) +
               " files, mirror " + a.home + (ownerUid() == uid ? " (on screen)" : "");
    }
    return out;
}

}  // namespace stillwater::iface
