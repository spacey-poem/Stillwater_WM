#include "util/lock_theme.hpp"

#include "util/account.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unistd.h>

namespace stillwater::locktheme {

namespace {
namespace fs = std::filesystem;

bool isId(const std::string &s) {
    return !s.empty() && s.size() <= 64 && s[0] != '.' && s[0] != '-' &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'; });
}
std::string bytesOf(const std::string &path) {
    std::error_code ec;
    if (path.empty() || !fs::is_regular_file(path, ec) || fs::file_size(path, ec) > kMost) return {};
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
const std::string &shipped() {
    static const std::string dir = [] {
        std::vector<std::string> tried;
#ifdef MYSHELL_DEV_OVERRIDES
        if (const char *v = std::getenv("STILLWATER_LOCK_THEMES"); v && *v) tried.push_back(v);
#endif
        char self[PATH_MAX];
        if (const ssize_t n = ::readlink("/proc/self/exe", self, sizeof self); n > 0 && n < ssize_t(sizeof self)) {
            const fs::path at = fs::path(std::string(self, size_t(n))).parent_path();
            tried.push_back((at / "../share/stillwater/lock-themes").lexically_normal());
            tried.push_back((at / "../../../share/stillwater/lock-themes").lexically_normal());  // lib/stillwater-core/bin
        }
        tried.insert(tried.end(), {"/usr/local/share/stillwater/lock-themes", "/usr/share/stillwater/lock-themes"});
        std::error_code ec;
        for (const auto &d : tried)
            if (fs::exists(d + "/horizon.json", ec)) return d;
        return std::string();
    }();
    return dir;
}
std::string ownDir() {
    const std::string base = account::dataHome();
    return base.empty() ? base : base + "/stillwater/lock-themes";
}
}  // namespace

std::string choicePath() { return account::configHome() + "/stillwater/lock_screen.conf"; }

std::string pathOf(const std::string &id) {
    if (!isId(id)) return {};
    std::error_code ec;
    for (const std::string &d : {shipped(), ownDir()})
        if (!d.empty() && fs::is_regular_file(d + "/" + id + ".json", ec)) return d + "/" + id + ".json";
    return {};
}

std::vector<Theme> all() {
    std::vector<Theme> out;
    std::error_code ec;
    for (const bool own : {false, true}) {
        const std::string dir = own ? ownDir() : shipped();
        std::vector<Theme> here;
        if (!dir.empty())
            for (const auto &e : fs::directory_iterator(dir, ec)) {
                const std::string id = e.path().stem().string();
                if (e.path().extension() != ".json" || !isId(id) || here.size() >= 100) continue;
                if (std::any_of(out.begin(), out.end(), [&](const Theme &t) { return t.id == id; })) continue;
                const json::Value v = json::parse(bytesOf(e.path()));
                if (v.isObject()) here.push_back({id, v.str("name").empty() ? id : v.str("name"), v.str("description"), e.path(), own});
            }
        std::sort(here.begin(), here.end(), [](const Theme &a, const Theme &b) { return (a.id != "horizon") != (b.id != "horizon") ? a.id == "horizon" : a.name < b.name; });
        out.insert(out.end(), here.begin(), here.end());
    }
    return out;
}

std::string chosen() {
    std::ifstream in(choicePath());
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("theme=", 0) == 0 && !pathOf(line.substr(6)).empty()) return line.substr(6);
        // From when lock screens were plugins: this one was, and is a theme now.
        if (line == "screen=dev.stillwater.backlit/backlit" && !pathOf("backlit").empty()) return "backlit";
    }
    return "horizon";
}

bool choose(const std::string &id) {
    if (pathOf(id).empty()) return false;
    std::error_code ec;
    const std::string to = choicePath(), part = to + ".new";
    fs::create_directories(fs::path(to).parent_path(), ec);
    std::ofstream o(part);
    o << "theme=" << id << '\n';
    if (!o.flush()) return false;
    o.close();
    fs::rename(part, to, ec);
    return !ec;
}

std::string text(const std::string &id) { return bytesOf(pathOf(id)); }

std::string chosenText() {
    if (std::string s = bytesOf(account::configHome() + "/stillwater/lock_theme.json"); !s.empty()) return s;  // (login_look.cpp put it there)
    return text(chosen());
}

}  // namespace stillwater::locktheme
