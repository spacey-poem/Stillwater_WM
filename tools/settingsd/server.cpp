#include "server.hpp"
#include "daemon.hpp"
#include "util.hpp"
#include "wire.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace settingsd {

namespace {
constexpr size_t kMaxLine = 1 << 20;
constexpr size_t kMaxOut = 8 << 20;  // a client that stops reading is dropped past this

bool matches(const std::string &value, const std::string &pattern) { return pattern == "*" || value == pattern; }
}  // namespace

Server::Server(Daemon &d) : d_(d) {
    listener_ = d_.store.listen([this](const std::string &dom, const std::string &key, const std::string *v) {
        onStoreChange(dom, key, v);
    });
}

Server::~Server() {
    d_.store.unlisten(listener_);
    for (auto &[fd, c] : clients_) ::close(fd);
    if (fd_ >= 0) {
        ::close(fd_);
        ::unlink(path_.c_str());
    }
}

bool Server::listen(const std::string &path) {
    path_ = path;
    if (path.size() >= sizeof(sockaddr_un::sun_path)) {
        std::fprintf(stderr, "settingsd: socket path too long (%zu bytes, max %zu): %s\n", path.size(),
                     sizeof(sockaddr_un::sun_path) - 1, path.c_str());
        return false;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);

    // One daemon per account: a socket that answers belongs to a running one;
    // one that doesn't is a leftover.
    const int probe = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe >= 0) {
        const bool live = ::connect(probe, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0;
        ::close(probe);
        if (live) {
            std::fprintf(stderr, "settingsd: another daemon is running on %s\n", path.c_str());
            return false;
        }
    }
    ::unlink(path.c_str());

    fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd_ < 0) return false;
    const mode_t old = ::umask(0077);
    const int r = ::bind(fd_, reinterpret_cast<sockaddr *>(&addr), sizeof addr);
    ::umask(old);
    if (r != 0 || ::listen(fd_, 16) != 0) {
        std::fprintf(stderr, "settingsd: cannot listen on %s: %s\n", path.c_str(), std::strerror(errno));
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    watch_ = d_.loop.watch(fd_, POLLIN, [this](short) { accept(); });
    return true;
}

void Server::accept() {
    for (;;) {
        const int fd = ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0) return;
        // Only this account (the socket is 0600 too).
        ucred cred{};
        socklen_t len = sizeof cred;
        if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 && cred.uid != ::getuid()) {
            ::close(fd);
            continue;
        }
        Client &c = clients_[fd];
        c.fd = fd;
        c.watch = d_.loop.watch(fd, POLLIN, [this, fd](short ev) {
            if (ev & POLLOUT) onWritable(fd);
            if (ev & (POLLIN | POLLHUP | POLLERR)) onReadable(fd);
        });
    }
}

void Server::close(int fd) {
    auto it = clients_.find(fd);
    if (it == clients_.end()) return;
    d_.loop.unwatch(it->second.watch);
    ::close(fd);
    clients_.erase(it);
}

void Server::onReadable(int fd) {
    auto it = clients_.find(fd);
    if (it == clients_.end()) return;
    char buf[16384];
    for (;;) {
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
            close(fd);
            return;
        }
        if (n < 0) break;
        it->second.in.append(buf, size_t(n));
        if (it->second.in.size() > kMaxLine * 4) {
            close(fd);
            return;
        }
    }
    size_t pos;
    while ((it = clients_.find(fd)) != clients_.end() && (pos = it->second.in.find('\n')) != std::string::npos) {
        std::string line = it->second.in.substr(0, pos);
        it->second.in.erase(0, pos + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) handle(it->second, line);
    }
    it = clients_.find(fd);
    if (it != clients_.end() && it->second.dead) close(fd);
}

// Never closes: a failed send marks the client dead, and whoever holds it
// (the read path, the broadcast) closes it once it is done with it.
void Server::flush(Client &c) {
    while (!c.out.empty() && !c.dead) {
        const ssize_t n = ::send(c.fd, c.out.data(), c.out.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR) break;
            c.dead = true;
            break;
        }
        c.out.erase(0, size_t(n));
    }
    d_.loop.modify(c.watch, short(POLLIN | (c.out.empty() ? 0 : POLLOUT)));
}

void Server::onWritable(int fd) {
    auto it = clients_.find(fd);
    if (it == clients_.end()) return;
    flush(it->second);
    if (it->second.dead) close(fd);
}

void Server::send(Client &c, const std::string &line) {
    if (c.dead) return;
    c.out += line;
    c.out += '\n';
    if (c.out.size() > kMaxOut) {
        c.dead = true;
        return;
    }
    flush(c);
}

void Server::handle(Client &c, const std::string &line) {
    using wire::word;
    const auto head = wire::split(line, 1, false);
    if (head.empty()) return;
    const std::string &cmd = head[0];

    if (cmd == "PING") {
        send(c, "PONG");
    } else if (cmd == "HELLO") {
        const auto a = wire::split(line, 2, false);
        c.name = a.size() > 1 ? a[1] : "";
        send(c, "OK settingsd " + std::to_string(kProtocol));
    } else if (cmd == "DOMAINS") {
        for (const auto &[name, path] : d_.store.domains()) send(c, "DOMAIN " + word(name) + " " + wire::tail(path));
        send(c, "END");
    } else if (cmd == "GET") {
        const auto a = wire::split(line, 3, false);
        if (a.size() < 3) return send(c, "ERR usage: GET <domain> <key>");
        if (const std::string *v = d_.store.get(a[1], a[2]))
            send(c, "VALUE " + word(a[1]) + " " + word(a[2]) + " " + wire::tail(*v));
        else
            send(c, "NONE " + word(a[1]) + " " + word(a[2]));
    } else if (cmd == "DUMP") {
        const auto a = wire::split(line, 3, false);
        if (a.size() < 2) return send(c, "ERR usage: DUMP <domain> [prefix]");
        if (!d_.store.has(a[1])) return send(c, "ERR no such domain");
        for (const auto &[k, v] : d_.store.dump(a[1], a.size() > 2 ? a[2] : ""))
            send(c, "VALUE " + word(a[1]) + " " + word(k) + " " + wire::tail(v));
        send(c, "END");
    } else if (cmd == "SET") {
        const auto a = wire::split(line, 3, true);
        if (a.size() < 4 || a[2].empty()) return send(c, "ERR usage: SET <domain> <key> <value>");
        // The EVENT:CHANGED lines a set causes come before its OK on a
        // connection that watches; clients pair replies by skipping EVENT: lines.
        std::string err;
        const bool ok = d_.store.set(a[1], a[2], a[3], &err);
        send(c, ok ? "OK" : "ERR " + err);
    } else if (cmd == "UNSET") {
        const auto a = wire::split(line, 3, false);
        if (a.size() < 3) return send(c, "ERR usage: UNSET <domain> <key>");
        std::string err;
        const bool ok = d_.store.unset(a[1], a[2], &err);
        send(c, ok ? "OK" : "ERR " + err);
    } else if (cmd == "WATCH") {
        const auto a = wire::split(line, 3, false);
        if (a.size() < 2) return send(c, "ERR usage: WATCH <domain|*> [prefix]");
        if (a[1] != "*" && !d_.store.has(a[1])) return send(c, "ERR no such domain");
        c.watches.push_back({a[1], a.size() > 2 ? a[2] : ""});
        send(c, "OK");
    } else if (cmd == "UNWATCH") {
        c.watches.clear();
        send(c, "OK");
    } else if (cmd == "SERVICES") {
        for (const auto &s : d_.services()) send(c, std::string("SERVICE ") + s->name());
        send(c, "END");
    } else if (cmd == "STATE") {
        const auto a = wire::split(line, 2, false);
        Service *s = a.size() > 1 ? d_.service(a[1]) : nullptr;
        if (!s) return send(c, "ERR no such service");
        send(c, "STATE " + word(a[1]) + " " + wire::tail(s->state()));
    } else if (cmd == "SUBSCRIBE") {
        const auto a = wire::split(line, 2, false);
        if (a.size() < 2) return send(c, "ERR usage: SUBSCRIBE <service|*>");
        if (a[1] != "*" && !d_.service(a[1])) return send(c, "ERR no such service");
        c.subs.insert(a[1]);
        send(c, "OK");
        for (const auto &s : d_.services())
            if (matches(s->name(), a[1])) send(c, std::string("EVENT:STATE ") + s->name() + " " + wire::tail(s->state()));
    } else if (cmd == "UNSUBSCRIBE") {
        c.subs.clear();
        send(c, "OK");
    } else if (cmd == "DO") {
        const auto a = wire::split(line, 3, true);
        if (a.size() < 3 || a[2].empty()) return send(c, "ERR usage: DO <service> <verb> [args]");
        Service *s = d_.service(a[1]);
        if (!s) return send(c, "ERR no such service");
        std::string reply, err;
        const bool ok = s->command(a[2], a.size() > 3 ? a[3] : "", reply, err);
        send(c, ok ? (reply.empty() ? std::string("OK") : "OK " + wire::tail(reply)) : "ERR " + wire::tail(err));
    } else {
        send(c, "ERR unknown command");
    }
}

void Server::onStoreChange(const std::string &domain, const std::string &key, const std::string *value) {
    const std::string line = value ? "EVENT:CHANGED " + wire::word(domain) + " " + wire::word(key) + " " + wire::tail(*value)
                                   : "EVENT:REMOVED " + wire::word(domain) + " " + wire::word(key);
    for (auto &[fd, c] : clients_) {
        for (const Watch &w : c.watches) {
            if (!matches(domain, w.domain) || key.compare(0, w.prefix.size(), w.prefix) != 0) continue;
            send(c, line);
            break;
        }
    }
    // Dead clients are closed by their read path or the next broadcast (a
    // store change can come from inside a client's own SET).
}

void Server::broadcastState(const std::string &service, const std::string &json) {
    const std::string line = "EVENT:STATE " + service + " " + wire::tail(json);
    std::vector<int> drop;
    for (auto &[fd, c] : clients_) {
        if (c.subs.count("*") || c.subs.count(service)) send(c, line);
        if (c.dead) drop.push_back(fd);
    }
    for (int fd : drop) close(fd);
}

}  // namespace settingsd
