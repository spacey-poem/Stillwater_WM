#include "util/login_look.hpp"

#include <algorithm>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::look {

namespace {

constexpr const char *kFirst = "stillwater-look 1\n";
namespace fs = std::filesystem;

// Where a part goes, below the home; "" no such part.
std::string placeOf(const std::string &name) {
    if (name == "theme") return ".config/stillwater/app_theme.json";
    if (name == "conf") return ".config/MyShell/TelemetryService.conf";
    if (name == "lock") return ".config/stillwater/lock_screen.conf";
    if (name == "plugins") return ".config/stillwater/plugins.json";
    if (name == "dark") return ".dark";
    if (name == "package.swplugin") return "Plugins/look.swplugin";
    if (name == "package.swapp") return "Applications/look.swapp";
    if (name.rfind("settings:", 0) == 0) {
        const std::string id = name.substr(9);
        const auto fine = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'; };
        if (id.empty() || id.size() > 128 || id[0] == '.' || !std::all_of(id.begin(), id.end(), fine)) return {};
        return ".config/stillwater/plugins/" + id + ".json";
    }
    return {};
}

}  // namespace

std::string pack(const Parts &parts) {
    std::string head = kFirst, body;
    for (const auto &[name, bytes] : parts) head += name + ' ' + std::to_string(bytes.size()) + '\n', body += bytes;
    return head + '\n' + body;
}

bool unpack(const std::string &all, Parts &out) {
    out.clear();
    if (all.size() > kMost || all.rfind(kFirst, 0) != 0) return false;
    std::vector<std::pair<std::string, size_t>> list;
    size_t at = std::string(kFirst).size();
    for (;;) {
        const size_t end = all.find('\n', at);
        if (end == std::string::npos || end - at > 200 || list.size() > 16) return false;
        const std::string line = all.substr(at, end - at);
        at = end + 1;
        if (line.empty()) break;
        const size_t gap = line.rfind(' ');
        if (gap == std::string::npos || gap + 1 >= line.size() || line.size() - gap > 10) return false;
        size_t n = 0;
        for (size_t i = gap + 1; i < line.size(); ++i) {
            if (line[i] < '0' || line[i] > '9') return false;
            n = n * 10 + size_t(line[i] - '0');
        }
        const std::string name = line.substr(0, gap);
        if (placeOf(name).empty() || (n > kMostText && name.rfind("package.", 0) != 0)) return false;
        for (const auto &l : list)
            if (l.first == name) return false;
        list.emplace_back(name, n);
    }
    for (const auto &[name, n] : list) {
        if (all.size() - at < n) return false;
        out.emplace_back(name, all.substr(at, n));
        at += n;
    }
    return at == all.size();
}

bool layOut(const std::string &file, const std::string &home, int &dark) {
    dark = -1;
    std::string all;
    {
        std::ifstream in(file, std::ios::binary | std::ios::ate);
        const std::streamoff n = in ? std::streamoff(in.tellg()) : -1;
        if (n <= 0 || size_t(n) > kMost) return false;
        all.resize(size_t(n));
        in.seekg(0);
        if (!in.read(all.data(), n)) return false;
    }
    Parts parts;
    if (!unpack(all, parts)) return false;
    std::error_code ec;
    fs::remove_all(home, ec);
    fs::create_directories(fs::path(home).parent_path(), ec);
    if (::mkdir(home.c_str(), 0700) != 0) return false;
    // (The one place whoever draws from it may write.)
    ::mkdir((home + "/.cache").c_str(), 0700);
    for (const auto &[name, bytes] : parts) {
        if (name == "dark") {
            dark = bytes == "1" ? 1 : bytes == "0" ? 0 : -1;
            continue;
        }
        const std::string to = home + '/' + placeOf(name);
        fs::create_directories(fs::path(to).parent_path(), ec);
        std::ofstream o(to, std::ios::binary);
        o.write(bytes.data(), std::streamsize(bytes.size()));
        if (!o.flush()) return fs::remove_all(home, ec), false;
    }
    return true;
}

std::string pathOf(uint32_t uid) {
    const char *d = std::getenv("STILLWATER_DISPLAY_DIR");
    return std::string(d && *d ? d : "/var/lib/stillwater-display") + "/people/" + std::to_string(uid);
}

}  // namespace stillwater::look
