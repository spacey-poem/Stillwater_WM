#include "keep_apps.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>

namespace stillwater::iface {

namespace {
// The program a command line starts: without its folder, `env` and what is set before it.
std::string programOf(const std::string &exec, std::string *path) {
    std::istringstream in(exec);
    for (std::string w; in >> w;) {
        w.erase(std::remove_if(w.begin(), w.end(), [](char c) { return c == '"' || c == '\''; }), w.end());
        const std::string name = w.substr(w.rfind('/') + 1);
        if (name == "env" || (w.find('=') != std::string::npos && w.find('/') > w.find('='))) continue;
        *path = w;
        return name;
    }
    return {};
}
}  // namespace

bool keepsOver(const std::string &conf, const std::string &desktopId, const std::string &exec) {
    std::string path;
    const std::string program = programOf(exec, &path);
    if (program.empty() || program == "flatpak" || program == "snap" || path.rfind("/snap/", 0) == 0) return false;
    // (Ubuntu's /usr/bin/firefox starts the snap)
    if (path == "firefox" || path == "/usr/bin/firefox")
        if (std::error_code ec; std::filesystem::exists("/snap/bin/firefox", ec) && !std::filesystem::is_symlink("/usr/bin/firefox", ec)) return false;
    bool all = true;
    std::istringstream in(conf);
    for (std::string l; std::getline(in, l);) {
        while (!l.empty() && std::isspace(static_cast<unsigned char>(l.back()))) l.pop_back();
        if (l.empty() || l[0] == '#') continue;
        if (l == "*") all = true;
        else if (l == "-*") all = false;
        else if (l == desktopId || l + ".desktop" == desktopId) return true;
        else if (l[0] == '-' && (l.substr(1) == desktopId || l.substr(1) + ".desktop" == desktopId)) return false;
    }
    // They serve the screen to others, by what the go-between has none of.
    for (const std::string_view p : {"sunshine", "wayvnc"})
        if (program == p) return false;
    return all;
}

// It calls itself "between-PID", after the process whose window it said last.
unsigned programBehind(unsigned pid) {
    if (!pid) return 0;
    const std::string proc = "/proc/" + std::to_string(pid);
    std::string name;
    std::getline(std::ifstream(proc + "/comm") >> std::ws, name);
    if (name.rfind("between-", 0) != 0) return 0;
    std::error_code ec;
    const std::string exe = std::filesystem::read_symlink(proc + "/exe", ec).filename().string();
    if (ec || exe.rfind("stillwater-between", 0) != 0) return 0;  // (" (deleted)" after an update)
    const unsigned long behind = std::strtoul(name.c_str() + 8, nullptr, 10);
    return behind > 1 && behind < (1ul << 23) ? unsigned(behind) : 0;
}

}  // namespace stillwater::iface
