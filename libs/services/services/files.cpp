// What isn't on D-Bus: tailscaled's local API (HTTP over its socket; read
// when the socket comes or goes, and on NetworkManager's changes, which
// include tailscale0 going up or down) and inotify watches on the charge
// limit's state and request files and on tailscaled's socket directory.
#include "services/backends.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace stillwater::svc {

namespace {

constexpr const char *kTsDir = "/var/run/tailscale";
constexpr const char *kTsSocket = "/var/run/tailscale/tailscaled.sock";

// GET `path` from the local API; the body, "" on failure. 1 s timeouts.
std::string localApi(const char *path) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return "";
    timeval tv{1, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, kTsSocket, sizeof addr.sun_path - 1);
    std::string out;
    if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0) {
        const std::string req = std::string("GET ") + path + " HTTP/1.0\r\nHost: local-tailscaled.sock\r\n\r\n";
        if (write(fd, req.data(), req.size()) == ssize_t(req.size())) {
            char buf[8192];
            ssize_t n;
            while ((n = read(fd, buf, sizeof buf)) > 0 && out.size() < (4u << 20)) out.append(buf, size_t(n));
        }
    }
    close(fd);
    const size_t body = out.find("\r\n\r\n");
    if (out.compare(0, 12, "HTTP/1.0 200") != 0 && out.compare(0, 12, "HTTP/1.1 200") != 0) return "";
    return body == std::string::npos ? "" : out.substr(body + 4);
}

std::string lowerStr(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string pickTailscaleIp(const json::Value *node, const json::Value *fallbackRoot = nullptr) {
    auto fromArr = [](const json::Value *arr) -> std::string {
        if (!arr || !arr->isArray()) return {};
        std::string first;
        for (const json::Value &item : arr->a) {
            if (item.kind != json::Value::String || item.s.empty()) continue;
            if (item.s.find(':') == std::string::npos) return item.s;  // prefer IPv4
            if (first.empty()) first = item.s;
        }
        return first;
    };
    if (node) {
        if (std::string ip = fromArr(node->get("TailscaleIPs")); !ip.empty()) return ip;
    }
    return fallbackRoot ? fromArr(fallbackRoot->get("TailscaleIPs")) : std::string{};
}

std::string pickPeerName(const json::Value &node) {
    if (std::string h = node.str("HostName"); !h.empty()) return h;
    std::string dns = node.str("DNSName");
    const size_t dot = dns.find('.');
    if (dot != std::string::npos) dns.resize(dot);
    return dns;
}

void parseTailscaleStatus(std::string_view body, Tailscale &t) {
    const json::Value root = json::parse(body);
    if (!root.isObject()) return;
    t.state = root.str("BackendState");
    if (const json::Value *tn = root.get("CurrentTailnet"); tn && tn->isObject()) t.tailnet = tn->str("Name");
    if (const json::Value *self = root.get("Self"); self && self->isObject()) {
        t.self = pickPeerName(*self);
        t.selfIp = pickTailscaleIp(self, &root);
        t.selfOs = self->str("OS");
    } else {
        t.selfIp = pickTailscaleIp(nullptr, &root);
    }
    if (const json::Value *peers = root.get("Peer"); peers && peers->isObject()) {
        for (const auto &[id, val] : peers->o) {
            (void)id;
            if (!val.isObject()) continue;
            TailscalePeer p;
            p.name = pickPeerName(val);
            p.ip = pickTailscaleIp(&val);
            p.os = val.str("OS");
            if (const json::Value *on = val.get("Online"); on && on->kind == json::Value::Bool) p.online = on->b;
            if (const json::Value *ex = val.get("ExitNode"); ex && ex->kind == json::Value::Bool) p.exitNode = ex->b;
            p.lastSeen = val.str("LastSeen");
            if (p.online) ++t.peersOnline;
            if (!p.name.empty() || !p.ip.empty()) t.peers.push_back(std::move(p));
        }
        std::sort(t.peers.begin(), t.peers.end(), [](const TailscalePeer &a, const TailscalePeer &b) {
            if (a.online != b.online) return a.online;
            if (a.exitNode != b.exitNode) return a.exitNode;
            const std::string la = lowerStr(a.name), lb = lowerStr(b.name);
            return la != lb ? la < lb : a.ip < b.ip;
        });
    }
}

}  // namespace

void readTailscale(BusState &st) {
    Tailscale t;
    struct stat s{};
    t.available = stat(kTsSocket, &s) == 0 && S_ISSOCK(s.st_mode);
    if (t.available) parseTailscaleStatus(localApi("/localapi/v0/status"), t);
    st.status.tailscale = std::move(t);
    // Our `tailscale up/down` children that have finished (only those: the
    // core waits for its own, and waitpid(-1) would take them from it).
    std::erase_if(st.children, [](int pid) { return waitpid(pid, nullptr, WNOHANG) != 0; });
}

void tailscaleCommand(BusState &st, const Command &c) {
    if (c.kind != Command::TailscaleUp) return;
    // The CLI, as the Qt switch does: it knows the prefs dance and the
    // operator check. Its output goes nowhere; the state comes back
    // through the socket and tailscale0.
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    char arg0[] = "tailscale", up[] = "up", down[] = "down";
    char *argv[] = {arg0, c.on ? up : down, nullptr};
    pid_t pid = 0;
    if (posix_spawnp(&pid, "tailscale", &fa, nullptr, argv, environ) == 0) st.children.push_back(pid);
    posix_spawn_file_actions_destroy(&fa);
    st.dirty |= Ts;
}

void watchFiles(BusState &st) {
    if (st.inotify < 0) st.inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (st.inotify < 0) return;
    const uint32_t files = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE;
    if (st.wdCharge < 0) st.wdCharge = inotify_add_watch(st.inotify, "/run/myshell-charge-limit", files);
    if (st.wdChargeRequest < 0) st.wdChargeRequest = inotify_add_watch(st.inotify, "/run/myshell-charge-limit/request", files);
    if (st.wdTailscale < 0) st.wdTailscale = inotify_add_watch(st.inotify, kTsDir, IN_CREATE | IN_DELETE);
}

void readInotify(BusState &st) {
    alignas(inotify_event) char buf[4096];
    ssize_t n;
    while ((n = read(st.inotify, buf, sizeof buf)) > 0) {
        for (char *p = buf; p < buf + n;) {
            auto *e = reinterpret_cast<inotify_event *>(p);
            if (e->wd == st.wdTailscale) st.dirty |= Ts;
            else if (e->wd == st.wdCharge || e->wd == st.wdChargeRequest) readChargeLimit(st);
            if (e->mask & IN_IGNORED) {  // the directory went: watch again when it's back
                if (e->wd == st.wdCharge) st.wdCharge = -1;
                if (e->wd == st.wdChargeRequest) st.wdChargeRequest = -1;
                if (e->wd == st.wdTailscale) st.wdTailscale = -1;
            }
            p += sizeof(inotify_event) + e->len;
        }
    }
}

}  // namespace stillwater::svc
