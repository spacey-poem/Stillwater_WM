// Copied from the original (compositor/src/app_entry.cpp).
#include "util/app_entry.hpp"
#include "util/account.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace stillwater::iface::app_entry {

namespace {

constexpr auto kKeepFor = std::chrono::seconds(30);
// "myshell-files-picker" -> "myshell-files" -> "myshell": no further.
constexpr int kMaxShorter = 2;

std::string trim(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r");
    if (b == std::string::npos) return {};
    const auto e = s.find_last_not_of(" \t\r");
    return s.substr(b, e - b + 1);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

// The applications/ directories, most important first.
std::vector<std::string> applicationDirs() {
    std::vector<std::string> dirs;
    if (const std::string d = stillwater::account::dataHome(); !d.empty()) dirs.push_back(d + "/applications");
    const char *data = std::getenv("XDG_DATA_DIRS");
    std::stringstream list(data && *data ? data : "/usr/local/share:/usr/share");
    for (std::string dir; std::getline(list, dir, ':');)
        if (!dir.empty()) dirs.push_back(dir + "/applications");
    return dirs;
}

// The entry's answer, or nothing when there's no such file.
std::optional<bool> readEntry(const std::string &path) {
    std::ifstream in(path);
    if (!in) return std::nullopt;
    bool inEntry = false;
    for (std::string line; std::getline(in, line);) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '[') {
            inEntry = line == "[Desktop Entry]";
            continue;
        }
        if (!inEntry) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos || trim(line.substr(0, eq)) != "X-MyShell-App") continue;
        const std::string value = lower(trim(line.substr(eq + 1)));
        return value == "true" || value == "1";
    }
    return false;
}

std::optional<bool> lookUp(const std::string &id, const std::vector<std::string> &dirs) {
    for (const std::string &name : {id, lower(id)}) {
        for (const std::string &dir : dirs)
            if (auto answer = readEntry(dir + "/" + name + ".desktop")) return answer;
    }
    return std::nullopt;
}

bool decide(const std::string &appId) {
    const std::vector<std::string> dirs = applicationDirs();
    std::string id = appId;
    for (int shorter = 0; !id.empty(); ++shorter) {
        if (auto answer = lookUp(id, dirs)) return *answer;
        const auto dash = id.rfind('-');
        if (shorter >= kMaxShorter || dash == std::string::npos || dash == 0) break;
        id.resize(dash);
    }
    return false;
}

} // namespace

bool wantsShellGlass(const std::string &appId) {
    if (appId.empty()) return false;
    struct Answer { bool yes; std::chrono::steady_clock::time_point at; };
    static std::unordered_map<std::string, Answer> answers;
    const auto now = std::chrono::steady_clock::now();
    auto it = answers.find(appId);
    if (it != answers.end() && now - it->second.at < kKeepFor) return it->second.yes;
    const bool yes = decide(appId);
    answers[appId] = Answer{ yes, now };
    return yes;
}

}  // namespace stillwater::iface::app_entry
