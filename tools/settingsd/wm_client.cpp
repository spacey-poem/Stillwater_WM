#include "wm_client.hpp"
#include "loop.hpp"
#include "util.hpp"

#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <functional>
#include <cstring>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace settingsd {

namespace {
constexpr int64_t kRetryMs = 2000;
constexpr int64_t kWindowsPollMs = 5000;
constexpr int64_t kWindowsIdleMs = 60000;
}

WmClient::WmClient(Loop &loop) : loop_(loop) {
    path_ = envOr("MYSHELL_WM_SOCKET", runtimeDir() + "/myshell-wm.sock");
}

WmClient::~WmClient() { disconnect(); }

void WmClient::start() {
    askedMs_ = monoMs();  // the list is wanted from the first connect
    connect();
    retry_ = loop_.timer(kRetryMs, [this] { if (fd_ < 0) connect(); }, kRetryMs);
    poll_ = loop_.timer(kWindowsPollMs, [this] {
        if (fd_ >= 0 && monoMs() - askedMs_ < kWindowsIdleMs) send("GET_WINDOWS\nGET_CORE_GPU");
    }, kWindowsPollMs);
}

void WmClient::connect() {
    if (fd_ >= 0 || path_.size() >= sizeof(sockaddr_un::sun_path)) return;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path_.c_str(), path_.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
        ::close(fd);
        return;
    }
    fd_ = fd;
    watch_ = loop_.watch(fd_, POLLIN, [this](short) { onReadable(); });
    send("HELLO component " + std::to_string(::getpid()));
    if (inhibit_) send("SCREENSAVER_INHIBIT 1");
    if (pendingDark_ >= 0) send("SET_DARK " + std::to_string(pendingDark_));
    pendingDark_ = -1;
    send("GET_DARK");
    if (monoMs() - askedMs_ < kWindowsIdleMs) send("GET_WINDOWS\nGET_CORE_GPU");
}

void WmClient::disconnect() {
    if (fd_ < 0) return;
    loop_.unwatch(watch_);
    ::close(fd_);
    fd_ = -1;
    in_.clear();
    haveWindows_ = false;
    coreGpu_ = {};
    dark_ = -1;  // asked again on the next connect
}

void WmClient::send(const std::string &line) {
    if (fd_ < 0) return;
    const std::string out = line + "\n";
    // Short lines on a local socket: a full buffer means the compositor is
    // stuck, and the line is dropped rather than blocking the daemon.
    if (::send(fd_, out.data(), out.size(), MSG_NOSIGNAL | MSG_DONTWAIT) < 0 && errno != EAGAIN) disconnect();
}

void WmClient::onReadable() {
    char buf[65536];
    for (;;) {
        const ssize_t n = ::recv(fd_, buf, sizeof buf, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
            disconnect();
            return;
        }
        if (n < 0) break;
        in_.append(buf, size_t(n));
    }
    size_t pos;
    while ((pos = in_.find('\n')) != std::string::npos) {
        const std::string line = in_.substr(0, pos);
        in_.erase(0, pos + 1);
        onLine(line);
        if (fd_ < 0) return;
    }
    if (in_.size() > (8u << 20)) in_.clear();
}

void WmClient::onLine(const std::string &line) {
    if (line.rfind("EVENT:PING", 0) == 0) {
        send("PONG" + line.substr(10));
    } else if (line.rfind("EVENT:DARK ", 0) == 0) {
        const int v = line.compare(11, 1, "1") == 0 ? 1 : 0;
        if (v != dark_) {
            dark_ = v;
            for (auto &fn : darkListeners_) fn();
        }
    } else if (line.rfind("EVENT:CORE_GPU ", 0) == 0) {
        int pid = 0;
        long long ms = 0, ns = 0;
        if (std::sscanf(line.c_str() + 15, "%d %lld %lld", &pid, &ms, &ns) != 3) return;
        const bool next = pid == coreGpu_.pid && ms > coreGpuMs_ && ns >= coreGpuNs_ && ms - coreGpuMs_ < kWindowsIdleMs;
        coreGpu_ = {pid, next ? double(ns - coreGpuNs_) / (double(ms - coreGpuMs_) * 1e6) : 0};
        coreGpuMs_ = ms;
        coreGpuNs_ = ns;
    } else if (!line.empty() && (line[0] == '[' || line[0] == '{')) {
        parseWindows(line);
    }
}

// GET_WINDOWS' reply ({"workspaces":[{"windows":[...]}], minimized and
// PiP lists beside): every object anywhere in it with a "pid" and an
// "app_id" is a window.
void WmClient::parseWindows(const std::string &text) {
    const stillwater::json::Value v = stillwater::json::parse(text);
    if (!v.isObject() && !v.isArray()) return;
    std::map<int, std::vector<std::string>> apps;
    std::function<void(const stillwater::json::Value &)> walk = [&](const stillwater::json::Value &n) {
        if (n.isArray()) {
            for (const auto &e : n.a) walk(e);
            return;
        }
        if (!n.isObject()) return;
        const int pid = int(n.num("pid"));
        const std::string appId = n.str("app_id");
        if (pid > 0 && !appId.empty()) {
            auto &ids = apps[pid];
            if (std::find(ids.begin(), ids.end(), appId) == ids.end()) ids.push_back(appId);
        }
        for (const auto &[k, e] : n.o)
            if (e.isArray() || e.isObject()) walk(e);
    };
    walk(v);
    apps_ = std::move(apps);
    haveWindows_ = true;
}

const std::map<int, std::vector<std::string>> &WmClient::windowApps() {
    const bool idle = monoMs() - askedMs_ >= kWindowsIdleMs;
    askedMs_ = monoMs();
    if (idle) send("GET_WINDOWS\nGET_CORE_GPU");  // the next caller gets it
    return apps_;
}

void WmClient::setScreensaverInhibited(bool on) {
    if (on == inhibit_) return;
    inhibit_ = on;
    send(std::string("SCREENSAVER_INHIBIT ") + (on ? "1" : "0"));
}

void WmClient::setDark(bool on) {
    if (fd_ < 0) {
        pendingDark_ = on ? 1 : 0;
        return;
    }
    send(std::string("SET_DARK ") + (on ? "1" : "0"));
}

bool WmClient::setAdaptivePref(const std::string &key, const std::string &value) {
    if (fd_ < 0) return false;
    send("SET_ADAPTIVE_BRIGHTNESS " + key + " " + value);
    return true;
}

}  // namespace settingsd
