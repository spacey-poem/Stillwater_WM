#include "plugins/cloud_mounts.hpp"

#include "util/json.hpp"

#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace files::cloud {

namespace fs = std::filesystem;

bool validAccountId(std::string_view id) {
    constexpr std::string_view prefix = "gdrive-";
    if (id.size() <= prefix.size() || id.size() > 200 || id.substr(0, prefix.size()) != prefix) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    });
}

bool validMountpoint(std::string_view base, std::string_view mp) {
    if (base.empty() || base.front() != '/' || mp.size() <= base.size() + 1) return false;
    if (mp.substr(0, base.size()) != base || mp[base.size()] != '/') return false;
    const std::string_view name = mp.substr(base.size() + 1);
    if (name.front() == '.' || name.size() > 255) return false;
    return std::all_of(name.begin(), name.end(), [](char c) { return c != '/' && (unsigned char)c > 0x20 && c != 0x7f && c != '\\'; });
}

bool validToken(const std::string &text, std::string &why) {
    if (text.size() > 64 * 1024) return why = "the token is too large", false;
    const auto j = stillwater::json::parse(text);
    if (!j.isObject()) return why = "the token isn't a JSON object", false;
    // Missing: the helper's own default, the first of these.
    const std::string uri = j.str("token_uri");
    if (j.get("token_uri") && uri != "https://oauth2.googleapis.com/token" && uri != "https://accounts.google.com/o/oauth2/token" &&
        uri != "https://www.googleapis.com/oauth2/v4/token")
        return why = "token_uri isn't Google's", false;
    return true;
}

Claims::Claims(std::string dataRoot, std::string package)
    : root_(std::move(dataRoot)), package_(std::move(package)), file_(root_ + "/" + package_ + "/mounts") {}

std::vector<Claim> Claims::read(const std::string &file) {
    std::vector<Claim> out;
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        const size_t tab = line.find('\t');
        if (tab != std::string::npos) out.push_back({line.substr(0, tab), line.substr(tab + 1)});
    }
    return out;
}

bool Claims::write(const std::vector<Claim> &claims) const {
    std::string text;
    for (const Claim &c : claims) text += c.account + "\t" + c.mountpoint + "\n";
    std::error_code ec;
    fs::create_directories(root_ + "/" + package_, ec);
    return writePrivate(file_, text);
}

std::vector<Claim> Claims::all() const { return read(file_); }

std::optional<Claim> Claims::account(std::string_view id) const {
    for (Claim &c : all())
        if (c.account == id) return std::move(c);
    return std::nullopt;
}

bool Claims::owns(std::string_view mp) const {
    const auto v = all();
    return std::any_of(v.begin(), v.end(), [&](const Claim &c) { return c.mountpoint == mp; });
}

bool Claims::add(const Claim &c, std::string &why) {
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(root_, ec)) {
        if (e.path().filename() == package_) continue;
        for (const Claim &o : read((e.path() / "mounts").string()))
            if (o.account == c.account || o.mountpoint == c.mountpoint) return why = "this account belongs to another plugin", false;
    }
    auto mine = all();
    for (const Claim &o : mine)
        if (o.account == c.account && o.mountpoint == c.mountpoint) return true;
    std::erase_if(mine, [&](const Claim &o) { return o.account == c.account || o.mountpoint == c.mountpoint; });
    mine.push_back(c);
    if (!write(mine)) return why = "couldn't record the account", false;
    return true;
}

void Claims::remove(std::string_view account) {
    auto mine = all();
    if (std::erase_if(mine, [&](const Claim &o) { return o.account == account; })) write(mine);
}

bool readBeneath(const std::string &mp, const std::string &path, size_t limit, std::string &out) {
    out.clear();
    if (path.size() <= mp.size() + 1 || path.compare(0, mp.size(), mp) != 0 || path[mp.size()] != '/') return false;
    const int root = ::open(mp.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) return false;
    open_how how{};
    how.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY;
    how.resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS;
    const std::string rel = path.substr(mp.size() + 1);
    const int fd = int(::syscall(SYS_openat2, root, rel.c_str(), &how, sizeof how));
    ::close(root);
    if (fd < 0) return false;
    struct stat st{};
    bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    char buf[16384];
    while (ok && out.size() < limit) {
        const ssize_t n = ::read(fd, buf, std::min(sizeof buf, limit - out.size()));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) ok = false;
        if (n <= 0) break;
        out.append(buf, size_t(n));
    }
    ::close(fd);
    return ok;
}

bool writePrivate(const std::string &path, const std::string &data) {
    std::string tmp = path + ".XXXXXX";
    const int fd = ::mkostemp(tmp.data(), O_CLOEXEC);  // 0600
    if (fd < 0) return false;
    size_t at = 0;
    while (at < data.size()) {
        const ssize_t n = ::write(fd, data.data() + at, data.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        at += size_t(n);
    }
    const bool ok = at == data.size() && ::fsync(fd) == 0;
    ::close(fd);
    if (ok && ::rename(tmp.c_str(), path.c_str()) == 0) return true;
    ::unlink(tmp.c_str());
    return false;
}

}  // namespace files::cloud
