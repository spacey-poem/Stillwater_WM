#include "net_usage.hpp"
#include "plugins/net_name.hpp"
#include "util/icons.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <set>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace settings {
namespace fs = std::filesystem;

namespace {

constexpr int kKeepDays = 35;
constexpr uint64_t kReresolveMs = 60000;
constexpr double kListedRate = 1024.0;
constexpr double kKiB = 1000.0;

uint64_t monoMsNow() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec) / 1000000;
}

std::string lowerStr(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string titleCap(std::string s) {
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

std::string dayKeyOffset(int deltaDays) {
    std::time_t t = std::time(nullptr) + std::time_t(deltaDays) * 86400;
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    return buf;
}

std::string formatDayLabel(int deltaDays, const char *fmt) {
    std::time_t t = std::time(nullptr) + std::time_t(deltaDays) * 86400;
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof(buf), fmt, &tm);
    std::string out(buf);
    if (!out.empty() && out[0] == '0') out.erase(0, 1);
    return out;
}

int64_t mtimeNs(const std::string &path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) return -1;
    return int64_t(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
}

std::string netusagePath() {
    const char *xdg = std::getenv("XDG_DATA_HOME");
    const char *home = std::getenv("HOME");
    const std::string base = xdg && *xdg ? xdg : std::string(home ? home : "") + "/.local/share";
    return base + "/MyShell/TelemetryService/netusage.json";
}

std::string holdFilePath() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    const std::string base = rt && *rt ? rt : "/tmp";
    return base + "/myshell/suspend-hold";
}

std::string socketPath() {
    const char *env = std::getenv("STILLWATER_NETMON_SOCKET");
    if (!env || !*env) env = std::getenv("MYSHELL_NETMON_SOCKET");
    return env && *env ? env : "/run/stillwater-netmon.sock";
}

std::string readTransferHolders(const std::string &holdPath) {
    std::ifstream f(holdPath);
    if (!f) return "";
    std::string pidLine, holders;
    if (!std::getline(f, pidLine) || !std::getline(f, holders)) return "";
    const int pid = std::atoi(pidLine.c_str());
    if (pid <= 0) return "";
    if (kill(pid, 0) != 0 && errno != EPERM) return "";
    while (!holders.empty() && (holders.back() == '\r' || holders.back() == '\n' || holders.back() == ' ')) holders.pop_back();
    return holders;
}

std::string procExe(int pid) {
    char buf[4096];
    const std::string link = "/proc/" + std::to_string(pid) + "/exe";
    const ssize_t n = readlink(link.c_str(), buf, sizeof(buf) - 1);
    if (n <= 0) return "";
    std::string path(buf, size_t(n));
    if (const size_t pos = path.rfind(" (deleted)"); pos != std::string::npos) path.resize(pos);
    return path;
}

int procPpid(int pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    if (!f) return 0;
    std::string line;
    std::getline(f, line);
    const size_t rp = line.rfind(')');
    if (rp == std::string::npos || rp + 4 >= line.size()) return 0;
    // After ') ': state ppid ...
    const char *p = line.c_str() + rp + 2;
    char state = 0;
    int ppid = 0;
    if (std::sscanf(p, "%c %d", &state, &ppid) == 2) return ppid;
    return 0;
}

bool isInterpreter(const std::string &base) {
    const std::string b = lowerStr(base);
    return b.rfind("python", 0) == 0 || b == "node" || b == "bash" || b == "sh" || b == "zsh" || b == "ruby" || b == "perl";
}

std::string procScriptName(int pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
    if (!f) return "";
    std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t i = 0;
    bool first = true;
    while (i < all.size()) {
        size_t j = all.find('\0', i);
        if (j == std::string::npos) j = all.size();
        const std::string arg = all.substr(i, j - i);
        i = j + 1;
        if (first) { first = false; continue; }
        if (arg.empty() || arg[0] == '-') continue;
        return fs::path(arg).filename().string();
    }
    return "";
}

std::string friendlyProcessName(const std::string &base) {
    if (base == "telemetry-service") return "Shell";
    if (base == "myshell-compositor" || base == "myshell-core" || base == "stillwater-core") return "Compositor";
    if (base == "scaphandre") return "Energy monitor";
    if (base == "myshell-settings" || base == "stillwater-settings") return "Settings";
    return titleCap(base);
}

std::string firstExecToken(std::string exec) {
    while (!exec.empty() && exec.front() == ' ') exec.erase(exec.begin());
    if (exec.empty()) return "";
    size_t end = exec.size();
    if (exec.front() == '"') {
        exec.erase(exec.begin());
        end = exec.find('"');
    } else {
        end = exec.find(' ');
    }
    const std::string cmd = exec.substr(0, end);
    const std::string base = fs::path(cmd).filename().string();
    // Skip env / wrapper tokens when looking up the underlying binary.
    if ((base == "env" || base == "flatpak" || base == "gtk-launch") && end != std::string::npos) return "";
    return lowerStr(base);
}

}  // namespace

NetUsage::~NetUsage() { stop(); }

bool NetUsage::start() {
    if (outFd_ >= 0) return true;
    wakeFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    outFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wakeFd_ < 0 || outFd_ < 0) {
        if (wakeFd_ >= 0) close(wakeFd_);
        if (outFd_ >= 0) close(outFd_);
        wakeFd_ = outFd_ = -1;
        return false;
    }
    jsonPath_ = netusagePath();
    holdPath_ = holdFilePath();
    sockPath_ = socketPath();
    stop_ = false;
    worker_ = std::thread([this] { run(); });
    return true;
}

void NetUsage::stop() {
    stop_ = true;
    wake();
    if (worker_.joinable()) worker_.join();
    if (wakeFd_ >= 0) { close(wakeFd_); wakeFd_ = -1; }
    if (outFd_ >= 0) { close(outFd_); outFd_ = -1; }
}

void NetUsage::wake() {
    if (wakeFd_ < 0) return;
    const uint64_t one = 1;
    while (write(wakeFd_, &one, sizeof(one)) < 0 && errno == EINTR) {}
}

void NetUsage::notify() {
    if (outFd_ < 0) return;
    const uint64_t one = 1;
    while (write(outFd_, &one, sizeof(one)) < 0 && errno == EINTR) {}
}

bool NetUsage::take(NetSnapshot &out) {
    uint64_t n;
    while (outFd_ >= 0 && read(outFd_, &n, sizeof(n)) > 0) {}
    std::lock_guard<std::mutex> lk(mu_);
    if (!pendingOut_) return false;
    out = snapshot_;
    pendingOut_ = false;
    return true;
}

void NetUsage::clear() {
    clearReq_ = true;
    wake();
}

void NetUsage::publish() {
    NetSnapshot next;
    next.available = available_;
    next.rxRate = rxRate_;
    next.txRate = txRate_;
    for (const auto &[k, a] : active_) {
        if (a.rxRate + a.txRate >= kListedRate) next.now.push_back(a);
    }
    std::sort(next.now.begin(), next.now.end(), [](const NetActiveApp &a, const NetActiveApp &b) {
        return a.rxRate + a.txRate > b.rxRate + b.txRate;
    });
    next.transferHolders = readTransferHolders(holdPath_);
    next.days = baseDays_;
    const std::string today = dayKeyOffset(0);
    if (!sessionDay_.empty() && sessionDay_ == today && !sessionToday_.empty()) {
        auto &dayMap = next.days[today];
        for (const auto &[k, d] : sessionToday_) {
            auto &dst = dayMap[k];
            if (dst.key.empty()) {
                dst.key = d.key;
                dst.name = d.name;
                dst.appId = d.appId;
                dst.iconName = d.iconName;
                dst.iconPath = d.iconPath;
            }
            dst.rx += d.rx;
            dst.tx += d.tx;
        }
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (next == snapshot_) return;
        snapshot_ = std::move(next);
        pendingOut_ = true;
    }
    notify();
}

int NetUsage::connectSocket() {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (sockPath_.size() >= sizeof(addr.sun_path)) { close(fd); return -1; }
    std::memcpy(addr.sun_path, sockPath_.c_str(), sockPath_.size() + 1);
    if (connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) < 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    return fd;
}

void NetUsage::readSocket(int &sock, std::string &buf, std::vector<Delta> &pending) {
    char tmp[8192];
    for (;;) {
        const ssize_t n = recv(sock, tmp, sizeof(tmp), 0);
        if (n > 0) {
            buf.append(tmp, size_t(n));
            if (!available_) { available_ = true; publish(); }
            continue;
        }
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            close(sock);
            sock = -1;
            buf.clear();
            pending.clear();
            available_ = false;
            active_.clear();
            rxRate_ = txRate_ = 0;
            publish();
            return;
        }
        break;
    }
    size_t pos = 0;
    while (true) {
        const size_t nl = buf.find('\n', pos);
        if (nl == std::string::npos) break;
        std::string_view line(buf.data() + pos, nl - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        pos = nl + 1;
        if (line.empty() || line.front() != '{') continue;
        const auto obj = stillwater::json::parse(line);
        if (!obj.isObject()) continue;
        if (const auto *tick = obj.get("tick")) {
            const int intervalMs = tick->kind == stillwater::json::Value::Number ? int(tick->n) : 2000;
            std::vector<Delta> swept = std::move(pending);
            pending.clear();
            onSwept(swept, intervalMs);
            continue;
        }
        if (!obj.get("rx") || pending.size() >= 16384) continue;
        Delta d;
        d.pid = int(obj.num("pid"));
        d.rx = uint64_t(std::max(0.0, obj.num("rx")));
        d.tx = uint64_t(std::max(0.0, obj.num("tx")));
        d.comm = obj.str("comm");
        if (const auto *g = obj.get("gone")) d.gone = g->kind == stillwater::json::Value::Bool && g->b;
        if (d.pid > 0) pending.push_back(std::move(d));
    }
    if (pos > 0) buf.erase(0, pos);
    if (buf.size() > 1048576) buf.clear();
}

void NetUsage::run() {
    loadJsonIfChanged(true);
    int sock = connectSocket();
    if (sock >= 0) available_ = true;
    broker_.open();
    publish();

    std::string buf;
    std::vector<Delta> pending;
    uint64_t lastRetry = monoMsNow();
    uint64_t lastPoll = lastRetry;

    while (!stop_) {
        if (clearReq_.exchange(false)) {
            writeClearedJson();
            publish();
        }
        if (sock < 0 || broker_.fd() < 0) {
            const uint64_t now = monoMsNow();
            if (now - lastRetry >= 10000) {
                lastRetry = now;
                broker_.open();
                if (sock < 0 && (sock = connectSocket()) >= 0) { available_ = true; publish(); }
            }
        }
        const bool moreIcons = resolveSomeIcons(4);
        pollfd fds[3] = {{wakeFd_, POLLIN, 0}, {sock, short(POLLIN | POLLERR | POLLHUP), 0}, {broker_.fd(), POLLIN, 0}};  // (-1: not looked at)
        const int timeoutMs = moreIcons ? 10 : (sock >= 0 ? 5000 : 10000);
        while (poll(fds, 3, timeoutMs) < 0 && errno == EINTR) {}
        if (stop_) break;
        if (fds[0].revents & POLLIN) {
            uint64_t n;
            while (read(wakeFd_, &n, sizeof(n)) > 0) {}
        }
        if (clearReq_.exchange(false)) {
            writeClearedJson();
            publish();
        }
        if (fds[2].revents && !broker_.read(brokered_)) lastRetry = monoMsNow() - 9000;  // it went: again in a second
        if (brokered_.size() > 16384) brokered_.clear();  // nobody sweeps: no counter
        if (sock >= 0 && (fds[1].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
            readSocket(sock, buf, pending);
        }
        const uint64_t now = monoMsNow();
        if (now - lastPoll >= 4000) {
            lastPoll = now;
            loadJsonIfChanged(false);
            publish();
        }
    }
    if (sock >= 0) close(sock);
    broker_.close();
}

void NetUsage::count(const Owner &o, double rx, double tx, std::map<std::string, std::pair<double, double>> &moved) {
    auto &m = moved[o.key];
    m.first += rx;
    m.second += tx;

    auto &t = sessionToday_[o.key];
    if (t.key.empty()) {
        t.key = o.key;
        t.name = o.name;
        t.appId = o.appId;
        t.iconName = o.iconName;
        const std::string ck = !o.appId.empty() ? o.appId : o.iconName;
        if (auto it = iconPathCache_.find(ck); it != iconPathCache_.end()) t.iconPath = it->second;
    }
    t.rx += rx;
    t.tx += tx;

    if (active_.find(o.key) == active_.end()) active_[o.key] = {o.key, o.name, o.appId, o.iconName, 0, 0};
}

void NetUsage::onSwept(const std::vector<Delta> &deltas, int intervalMs) {
    loadJsonIfChanged(false);
    const std::string today = dayKeyOffset(0);
    if (sessionDay_ != today) {
        sessionToday_.clear();
        sessionDay_ = today;
    }
    const double seconds = std::max(intervalMs, 1) / 1000.0;
    std::map<std::string, std::pair<double, double>> moved;
    for (const Delta &d : deltas) {
        if (d.pid == broker_.pid()) continue;
        const Owner o = ownerFor(d);
        if (d.gone) pids_.erase(d.pid);
        count(o, double(d.rx), double(d.tx), moved);
    }
    const auto through = std::move(brokered_);
    brokered_.clear();
    for (const auto &b : through) {
        Owner &o = brokeredBy_[b.who];
        if (o.key.empty()) {
            const auto n = stillwater::plugins::netName(b.who);
            o = {n.key, n.name, n.appId, n.icon};
        }
        count(o, double(b.down), double(b.up), moved);
    }
    rxRate_ = txRate_ = 0;
    for (auto it = active_.begin(); it != active_.end();) {
        const auto mIt = moved.find(it->first);
        const double rx = mIt != moved.end() ? mIt->second.first : 0.0;
        const double tx = mIt != moved.end() ? mIt->second.second : 0.0;
        it->second.rxRate = 0.5 * it->second.rxRate + 0.5 * (rx / seconds);
        it->second.txRate = 0.5 * it->second.txRate + 0.5 * (tx / seconds);
        if (it->second.rxRate < 1.0 && it->second.txRate < 1.0) {
            it = active_.erase(it);
            continue;
        }
        rxRate_ += it->second.rxRate;
        txRate_ += it->second.txRate;
        ++it;
    }
    publish();
}

void NetUsage::loadJsonIfChanged(bool force) {
    const int64_t m = mtimeNs(jsonPath_);
    if (!force && m == jsonMtimeNs_) return;
    jsonMtimeNs_ = m;
    baseDays_.clear();
    sessionToday_.clear();
    if (m < 0) return;

    std::ifstream f(jsonPath_);
    if (!f) return;
    std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const auto root = stillwater::json::parse(raw);
    if (!root.isObject()) return;
    const auto *days = root.get("days");
    if (!days || !days->isObject()) return;

    const std::string oldest = dayKeyOffset(-(kKeepDays - 1));
    for (const auto &[dayKey, appsVal] : days->o) {
        if (dayKey < oldest || !appsVal.isObject()) continue;
        auto &dayMap = baseDays_[dayKey];
        for (const auto &[appKey, entry] : appsVal.o) {
            if (!entry.isObject()) continue;
            NetAppTotal t;
            t.key = appKey;
            t.name = entry.str("name");
            t.appId = entry.str("appId");
            t.iconName = entry.str("icon");
            t.rx = entry.num("rx");
            t.tx = entry.num("tx");
            if (t.name.empty()) t.name = appKey;
            const std::string ck = !t.appId.empty() ? t.appId : t.iconName;
            if (auto it = iconPathCache_.find(ck); it != iconPathCache_.end()) t.iconPath = it->second;
            dayMap[appKey] = std::move(t);
        }
    }
}

bool NetUsage::resolveSomeIcons(int maxCount) {
    // Prioritize apps actually visible in Today, 7-day, and 30-day top 25 lists.
    NetSnapshot snap;
    snap.days = baseDays_;
    if (!sessionToday_.empty()) {
        const std::string today = dayKeyOffset(0);
        for (const auto &[k, d] : sessionToday_) {
            auto &dst = snap.days[today][k];
            if (dst.key.empty()) dst = d;
            else { dst.rx += d.rx; dst.tx += d.tx; }
        }
    }
    int resolved = 0;
    bool hitLimit = false;
    for (int range : {1, 7, 30}) {
        for (const auto &app : usage(snap, range)) {
            const std::string ck = !app.appId.empty() ? app.appId : app.iconName;
            if (ck.empty() || iconPathCache_.find(ck) != iconPathCache_.end()) continue;
            if (resolved >= maxCount) { hitLimit = true; break; }
            const std::string path = resolveIconPath(app.appId, app.iconName);
            ++resolved;
            if (!path.empty()) {
                for (auto &[dkey, dayMap] : baseDays_) {
                    for (auto &[ak, entry] : dayMap) {
                        const std::string eck = !entry.appId.empty() ? entry.appId : entry.iconName;
                        if (eck == ck) entry.iconPath = path;
                    }
                }
                for (auto &[ak, entry] : sessionToday_) {
                    const std::string eck = !entry.appId.empty() ? entry.appId : entry.iconName;
                    if (eck == ck) entry.iconPath = path;
                }
            }
        }
        if (hitLimit) break;
    }
    if (resolved > 0) publish();
    return hitLimit;
}

std::string NetUsage::resolveIconPath(const std::string &appId, const std::string &iconName) {
    const std::string cacheKey = !appId.empty() ? appId : iconName;
    if (cacheKey.empty()) return "";
    if (const auto it = iconPathCache_.find(cacheKey); it != iconPathCache_.end()) return it->second;
    std::string path;
    if (!appId.empty()) path = stillwater::iface::iconPathFor(appId);
    if (path.empty() && !iconName.empty()) path = stillwater::iface::iconPathFor(iconName);
    iconPathCache_[cacheKey] = path;
    return path;
}

void NetUsage::writeClearedJson() {
    baseDays_.clear();
    sessionToday_.clear();
    std::error_code ec;
    fs::create_directories(fs::path(jsonPath_).parent_path(), ec);
    const std::string tmp = jsonPath_ + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return;
        out << "{\"version\":1,\"days\":{}}";
        out.flush();
        if (!out) return;
    }
    fs::rename(tmp, jsonPath_, ec);
    jsonMtimeNs_ = mtimeNs(jsonPath_);
}

void NetUsage::indexDesktops() {
    desktopsIndexed_ = true;
    std::vector<std::string> dirs;
    const char *home = std::getenv("HOME");
    const std::string h = home ? home : "";
    if (const char *d = std::getenv("XDG_DATA_HOME"); d && *d) dirs.push_back(std::string(d) + "/applications");
    else if (!h.empty()) dirs.push_back(h + "/.local/share/applications");
    if (!h.empty()) dirs.push_back(h + "/.local/share/flatpak/exports/share/applications");
    dirs.emplace_back("/var/lib/flatpak/exports/share/applications");
    const char *xdgDirs = std::getenv("XDG_DATA_DIRS");
    std::string all = xdgDirs && *xdgDirs ? xdgDirs : "/usr/local/share:/usr/share";
    for (size_t s = 0; s <= all.size();) {
        size_t e = all.find(':', s);
        if (e == std::string::npos) e = all.size();
        if (e > s) dirs.push_back(all.substr(s, e - s) + "/applications");
        s = e + 1;
    }
    std::set<std::string> seenIds;
    for (const std::string &dir : dirs) {
        std::error_code ec;
        for (const auto &it : fs::recursive_directory_iterator(dir, ec)) {
            if (!it.is_regular_file(ec)) continue;
            const std::string fname = it.path().filename().string();
            if (fname.size() <= 8 || fname.compare(fname.size() - 8, 8, ".desktop") != 0) continue;
            const std::string id = fname.substr(0, fname.size() - 8);
            if (!seenIds.insert(id).second) continue;
            std::ifstream in(it.path());
            std::string line, name, icon, exec, wm;
            bool entry = false, hidden = false;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty() && line[0] == '[') entry = (line == "[Desktop Entry]");
                else if (entry) {
                    if (line.rfind("Name=", 0) == 0 && name.empty()) name = line.substr(5);
                    else if (line.rfind("Icon=", 0) == 0) icon = line.substr(5);
                    else if (line.rfind("Exec=", 0) == 0) exec = line.substr(5);
                    else if (line.rfind("StartupWMClass=", 0) == 0) wm = lowerStr(line.substr(15));
                    else if ((line == "NoDisplay=true" || line == "Hidden=true")) hidden = true;
                }
            }
            if (hidden || name.empty()) continue;
            DesktopHint hint{id, name, icon.empty() ? id : icon};
            const std::string exTok = firstExecToken(exec);
            if (!exTok.empty()) desktopByExe_.try_emplace(exTok, hint);
            if (!wm.empty()) desktopByExe_.try_emplace(wm, hint);
            desktopByExe_.try_emplace(lowerStr(id), hint);
        }
    }
}

const NetUsage::DesktopHint *NetUsage::matchExe(const std::string &exeBase) const {
    if (exeBase.empty()) return nullptr;
    const std::string low = lowerStr(exeBase);
    if (auto it = desktopByExe_.find(low); it != desktopByExe_.end()) return &it->second;
    // Match strip suffixes like "-bin" or versioned binaries (e.g. python/firefox-bin).
    if (low.size() > 4 && low.compare(low.size() - 4, 4, "-bin") == 0) {
        if (auto it = desktopByExe_.find(low.substr(0, low.size() - 4)); it != desktopByExe_.end()) return &it->second;
    }
    return nullptr;
}

NetUsage::Owner NetUsage::ownerFor(const Delta &d) {
    const uint64_t nowMs = monoMsNow();
    if (auto it = pids_.find(d.pid); it != pids_.end() && (d.gone || nowMs - it->second.resolvedMs < kReresolveMs)) {
        return it->second.owner;
    }
    if (!desktopsIndexed_) indexDesktops();

    const std::string exe = d.gone ? "" : procExe(d.pid);
    Owner out;
    if (!exe.empty()) {
        std::string base = fs::path(exe).filename().string();
        if (isInterpreter(base)) {
            if (const std::string sc = procScriptName(d.pid); !sc.empty()) base = sc;
        }
        if (const DesktopHint *h = matchExe(base)) {
            out = {"app:" + h->id, h->name, h->id, h->icon};
        } else {
            // Walk up ancestors to credit helper subprocesses (e.g. Chrome/IDE workers) to their parent app.
            int cur = procPpid(d.pid);
            for (int depth = 0; cur > 1 && depth < 10; ++depth) {
                const std::string pexe = procExe(cur);
                if (!pexe.empty()) {
                    const std::string pbase = fs::path(pexe).filename().string();
                    if (const DesktopHint *ph = matchExe(pbase)) {
                        out = {"app:" + ph->id, ph->name, ph->id, ph->icon};
                        break;
                    }
                }
                const int nxt = procPpid(cur);
                if (nxt == cur) break;
                cur = nxt;
            }
            if (out.key.empty()) {
                out = {"app:" + base, friendlyProcessName(base), base, base};
            }
        }
    } else if (auto it = pids_.find(d.pid); it != pids_.end()) {
        return it->second.owner;
    } else {
        const std::string comm = d.comm.empty() ? "unknown" : d.comm;
        out = {"proc:" + comm, titleCap(comm), "", comm};
        if (comm == "stillwater-netd") {  // the broker's, not watched just now
            const auto n = stillwater::plugins::netName({});
            out = {n.key, n.name, n.appId, n.icon};
        }
    }
    pids_[d.pid] = {out, nowMs};
    return out;
}

std::vector<NetAppTotal> NetUsage::usage(const NetSnapshot &s, int days) {
    std::map<std::string, NetAppTotal> sum;
    for (int i = 0; i < std::max(days, 1); ++i) {
        const std::string k = dayKeyOffset(-i);
        const auto dIt = s.days.find(k);
        if (dIt == s.days.end()) continue;
        for (const auto &[appKey, val] : dIt->second) {
            auto &dst = sum[appKey];
            if (dst.name.empty()) {
                dst.key = val.key;
                dst.name = val.name;
                dst.appId = val.appId;
                dst.iconName = val.iconName;
                dst.iconPath = val.iconPath;
            }
            if (dst.iconPath.empty() && !val.iconPath.empty()) dst.iconPath = val.iconPath;
            dst.rx += val.rx;
            dst.tx += val.tx;
        }
    }
    std::vector<NetAppTotal> out;
    out.reserve(sum.size());
    for (auto &[k, v] : sum) {
        if (v.rx + v.tx >= 1000.0) out.push_back(std::move(v));
    }
    std::sort(out.begin(), out.end(), [](const NetAppTotal &a, const NetAppTotal &b) {
        return a.rx + a.tx > b.rx + b.tx;
    });
    if (out.size() > 25) out.resize(25);
    return out;
}

std::vector<NetDayTotal> NetUsage::daily(const NetSnapshot &s, int days) {
    std::vector<NetDayTotal> out;
    const int n = std::max(days, 1);
    out.reserve(size_t(n));
    for (int i = n - 1; i >= 0; --i) {
        const std::string key = dayKeyOffset(-i);
        double rx = 0, tx = 0;
        if (const auto dIt = s.days.find(key); dIt != s.days.end()) {
            for (const auto &[k, val] : dIt->second) {
                rx += val.rx;
                tx += val.tx;
            }
        }
        out.push_back({key, formatDayLabel(-i, "%d %b"), formatDayLabel(-i, "%a %d %b"), rx, tx});
    }
    return out;
}

std::string NetUsage::formatBytes(double bytes) {
    char buf[64];
    if (bytes < kKiB) {
        std::snprintf(buf, sizeof(buf), "%.0f B", std::round(std::max(0.0, bytes)));
        return buf;
    }
    static constexpr const char *kUnits[] = {"KB", "MB", "GB", "TB"};
    double v = bytes / kKiB;
    size_t u = 0;
    while (v >= kKiB && u + 1 < std::size(kUnits)) { v /= kKiB; ++u; }
    std::snprintf(buf, sizeof(buf), v < 10.0 ? "%.1f %s" : "%.0f %s", v, kUnits[u]);
    return buf;
}

}  // namespace settings
