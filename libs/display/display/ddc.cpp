// See ddc.hpp.

#include "display/ddc.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <limits.h>
#include <linux/i2c-dev.h>
#include <sstream>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

namespace stillwater::iface::ddc {

namespace {

constexpr uint8_t kHostWriteAddr = kAddress << 1;  // 0x6E: the checksum starts with it
constexpr uint8_t kHostSource = 0x51;              // the host, as DDC/CI calls it
constexpr uint8_t kReplyXor = 0x50;                // a reply's checksum starts with this
constexpr int kReplyDelayMs = 40, kWriteDelayMs = 50, kTries = 4;

uint64_t nowMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1000000;
}

void sleepMs(int ms) {
    if (ms <= 0) return;
    timespec t{ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {}
}

std::vector<uint8_t> packet(std::initializer_list<uint8_t> payload) {
    std::vector<uint8_t> p{kHostSource, uint8_t(0x80 | payload.size())};
    p.insert(p.end(), payload);
    uint8_t chk = kHostWriteAddr;
    for (uint8_t b : p) chk ^= b;
    p.push_back(chk);
    return p;
}

std::string readFile(const std::string &path, size_t max = 4096) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::string s(max, '\0');
    f.read(s.data(), std::streamsize(max));
    s.resize(size_t(f.gcount()));
    return s;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

// /sys/class/drm/card<N>-<connector>, the connected one first.
std::string connectorDir(const std::string &connector) {
    std::vector<std::string> found;
    if (DIR *d = ::opendir("/sys/class/drm")) {
        const std::string tail = "-" + connector;
        while (struct dirent *e = ::readdir(d)) {
            const std::string n = e->d_name;
            if (n.rfind("card", 0) != 0 || n.size() <= 4 + tail.size() || n.compare(n.size() - tail.size(), tail.size(), tail) != 0) continue;
            const std::string num = n.substr(4, n.size() - 4 - tail.size());
            if (num.empty() || !std::all_of(num.begin(), num.end(), [](char c) { return c >= '0' && c <= '9'; })) continue;
            found.push_back("/sys/class/drm/" + n);
        }
        ::closedir(d);
    }
    std::stable_partition(found.begin(), found.end(), [](const std::string &p) { return trim(readFile(p + "/status")) == "connected"; });
    return found.empty() ? std::string() : found.front();
}

// "i2c-7" -> "/dev/i2c-7".
std::string devOf(const std::string &name) {
    if (name.rfind("i2c-", 0) != 0 || name.size() < 5) return {};
    return "/dev/" + name;
}

// An i2c-N entry directly in `dir` (DisplayPort's AUX adapter sits there).
std::string i2cChild(const std::string &dir) {
    std::string out;
    if (DIR *d = ::opendir(dir.c_str())) {
        while (struct dirent *e = ::readdir(d)) {
            const std::string n = e->d_name;
            if (n.rfind("i2c-", 0) == 0 && n.size() > 4 && std::isdigit(static_cast<unsigned char>(n[4]))) {
                out = n;
                break;
            }
        }
        ::closedir(d);
    }
    return out;
}

// The adapter belongs to a display controller (PCI class 0x03....): never
// poke a memory module's SPD EEPROM (also at 0x50) on the SMBus.
bool displayAdapter(const std::string &busName) {
    char real[PATH_MAX];
    const std::string link = "/sys/bus/i2c/devices/" + busName;
    if (!::realpath(link.c_str(), real)) return false;
    std::string p = real;
    for (int up = 0; up < 6 && p.size() > 5; ++up) {
        p = p.substr(0, p.rfind('/'));
        const std::string cls = trim(readFile(p + "/class", 64));
        if (!cls.empty()) return cls.rfind("0x03", 0) == 0;
    }
    return false;
}

bool readEdid(const std::string &dev, std::string &out) {
    const int fd = ::open(dev.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = false;
    if (::ioctl(fd, I2C_SLAVE, kEdidAddress) == 0) {
        const uint8_t zero = 0;
        uint8_t buf[128];
        if (::write(fd, &zero, 1) == 1 && ::read(fd, buf, sizeof buf) == ssize_t(sizeof buf)) {
            out.assign(reinterpret_cast<char *>(buf), sizeof buf);
            ok = true;
        }
    }
    ::close(fd);
    return ok;
}

}  // namespace

std::vector<uint8_t> getVcpRequest(uint8_t code) { return packet({0x01, code}); }

std::vector<uint8_t> setVcpRequest(uint8_t code, uint16_t value) {
    return packet({0x03, code, uint8_t(value >> 8), uint8_t(value & 0xff)});
}

bool parseVcpReply(const uint8_t *d, size_t n, uint8_t code, uint16_t &current, uint16_t &maximum, std::string *err) {
    auto fail = [&](const char *why) {
        if (err) *err = why;
        return false;
    };
    if (n < 3) return fail("short reply");
    const size_t len = d[1] & 0x7f;
    if ((d[1] & 0x80) == 0) return fail("malformed reply");
    if (len == 0) return fail("busy");  // the null message: not ready, or not supported
    if (n < len + 3) return fail("short reply");
    uint8_t chk = kReplyXor;
    for (size_t i = 0; i < len + 2; ++i) chk ^= d[i];
    if (chk != d[len + 2]) return fail("bad checksum");
    if (len < 8 || d[2] != 0x02) return fail("not a VCP reply");
    if (d[3] != 0x00) return fail("feature not supported");
    if (d[4] != code) return fail("reply for another feature");
    maximum = uint16_t(d[6] << 8 | d[7]);
    current = uint16_t(d[8] << 8 | d[9]);
    return true;
}

std::string findBus(const std::string &connector, std::string *why) {
    auto none = [&](const std::string &w) {
        if (why) *why = w;
        return std::string();
    };
    if (const char *fake = std::getenv("MYSHELL_DDC_FAKE"); fake && *fake) {
        const std::string p = std::string(fake) + "/" + connector;
        return ::access(p.c_str(), F_OK) == 0 ? "fake:" + p : none("doesn't answer DDC/CI");
    }
    const std::string dir = connectorDir(connector);
    if (dir.empty()) return none("no DRM connector " + connector);
    std::string bus;
    char real[PATH_MAX];
    if (::realpath((dir + "/ddc").c_str(), real)) {
        const std::string r = real;
        bus = r.substr(r.rfind('/') + 1);
    }
    if (bus.empty()) bus = i2cChild(dir);
    if (!bus.empty()) {
        const std::string dev = devOf(bus);
        if (::access(dev.c_str(), F_OK) != 0) return none("i2c-dev isn't loaded (" + dev + " missing)");
        return dev;
    }
    // No link (some drivers): the display adapters' bus whose EDID is this connector's.
    const std::string edid = readFile(dir + "/edid", 128);
    if (edid.size() < 128) return none("no EDID for " + connector);
    bool anyDev = false, denied = false;
    if (DIR *d = ::opendir("/sys/class/i2c-dev")) {
        std::vector<std::string> names;
        while (struct dirent *e = ::readdir(d))
            if (e->d_name[0] != '.') names.emplace_back(e->d_name);
        ::closedir(d);
        std::sort(names.begin(), names.end());
        for (const auto &n : names) {
            anyDev = true;
            if (!displayAdapter(n)) continue;
            const std::string dev = devOf(n);
            if (::access(dev.c_str(), R_OK | W_OK) != 0) {
                denied = true;
                continue;
            }
            std::string got;
            if (readEdid(dev, got) && got == edid) return dev;
        }
    }
    if (!anyDev) return none("i2c-dev isn't loaded");
    return none(denied ? "no access to the display's I2C buses" : "no I2C bus answers with its EDID");
}

Bus::~Bus() { close(); }

bool Bus::open(const std::string &bus, std::string *why) {
    close();
    path_ = bus;
    if (bus.rfind("fake:", 0) == 0) {
        fake_ = bus.substr(5);
        return true;
    }
    fd_ = ::open(bus.c_str(), O_RDWR | O_CLOEXEC);
    if (fd_ < 0) {
        if (why) *why = errno == EACCES ? "no access to " + bus + " (the ddc system service gives it)" : bus + ": " + std::strerror(errno);
        return false;
    }
    if (::ioctl(fd_, I2C_SLAVE, kAddress) < 0) {
        if (why) *why = bus + ": " + std::strerror(errno);
        close();
        return false;
    }
    return true;
}

void Bus::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    fake_.clear();
}

void Bus::pace(int ms) { readyAtMs_ = nowMs() + uint64_t(ms); }

bool Bus::transact(const std::vector<uint8_t> &req, uint8_t *reply, size_t replySize, std::string *why) {
    const uint64_t now = nowMs();
    if (readyAtMs_ > now) sleepMs(int(readyAtMs_ - now));
    if (::write(fd_, req.data(), req.size()) != ssize_t(req.size())) {
        if (why) *why = std::string("write: ") + std::strerror(errno);
        pace(kWriteDelayMs);
        return false;
    }
    if (!reply) {
        pace(kWriteDelayMs);
        return true;
    }
    sleepMs(kReplyDelayMs);
    const ssize_t n = ::read(fd_, reply, replySize);
    pace(kWriteDelayMs);
    if (n != ssize_t(replySize)) {
        if (why) *why = std::string("read: ") + (n < 0 ? std::strerror(errno) : "short");
        return false;
    }
    return true;
}

bool Bus::getVcp(uint8_t code, uint16_t &current, uint16_t &maximum, std::string *why) {
    if (!fake_.empty()) {
        sleepMs(kReplyDelayMs);
        std::istringstream in(readFile(fake_, 64));
        int cur = -1, max = -1;
        if (!(in >> cur >> max) || max <= 0) {
            if (why) *why = "doesn't answer DDC/CI";
            return false;
        }
        current = uint16_t(cur), maximum = uint16_t(max);
        return true;
    }
    if (fd_ < 0) return false;
    const auto req = getVcpRequest(code);
    std::string err = "no reply";
    for (int i = 0; i < kTries; ++i) {
        uint8_t buf[11] = {};
        if (transact(req, buf, sizeof buf, &err) && parseVcpReply(buf, sizeof buf, code, current, maximum, &err)) return true;
        if (err == "feature not supported") break;
    }
    if (why) *why = err == "busy" || err == "no reply" || err.rfind("read", 0) == 0 || err.rfind("write", 0) == 0 ? "doesn't answer DDC/CI (on in its own menu?)" : err;
    return false;
}

bool Bus::setVcp(uint8_t code, uint16_t value, std::string *why) {
    if (!fake_.empty()) {
        std::istringstream in(readFile(fake_, 64));
        int cur = 0, max = 100;
        in >> cur >> max;
        std::ofstream out(fake_, std::ios::trunc);
        out << value << ' ' << max << '\n';
        sleepMs(kWriteDelayMs);
        return bool(out);
    }
    if (fd_ < 0) return false;
    const auto req = setVcpRequest(code, value);
    std::string err;
    for (int i = 0; i < 2; ++i)
        if (transact(req, nullptr, 0, &err)) return true;
    if (why) *why = err;
    return false;
}

}  // namespace stillwater::iface::ddc
