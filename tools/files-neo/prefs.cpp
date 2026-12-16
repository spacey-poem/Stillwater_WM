#include "prefs.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace files {
namespace {

bool parseBool(const std::string &v, bool fallback) {
    if (v == "true" || v == "1") return true;
    if (v == "false" || v == "0") return false;
    return fallback;
}

float parseFloat(const std::string &v, float fallback, float lo, float hi) {
    char *end = nullptr;
    const float f = std::strtof(v.c_str(), &end);
    if (end == v.c_str() || !std::isfinite(f)) return fallback;
    return std::clamp(f, lo, hi);
}

std::string oneOf(const std::string &v, std::initializer_list<const char *> allowed, const std::string &fallback) {
    for (const char *a : allowed) if (v == a) return v;
    return fallback;
}

}  // namespace

std::string Prefs::serialize() const {
    char z[32], w[32];
    std::snprintf(z, sizeof z, "%.1f", zoom);
    std::snprintf(w, sizeof w, "%.0f", paneWidth);
    std::string s = "# Files (files-neo) view preferences\n";
    s += "viewMode=" + viewMode + "\n";
    s += "recentViewMode=" + recentViewMode + "\n";
    s += std::string("zoom=") + z + "\n";
    s += std::string("showHidden=") + (showHidden ? "true" : "false") + "\n";
    s += "sortKey=" + sortKey + "\n";
    s += std::string("sortDescending=") + (sortDescending ? "true" : "false") + "\n";
    s += "groupBy=" + groupBy + "\n";
    s += std::string("detailsPane=") + (detailsPane ? "true" : "false") + "\n";
    s += "paneTab=" + paneTab + "\n";
    s += std::string("paneWidth=") + w + "\n";
    s += std::string("sidebar=") + (sidebar ? "true" : "false") + "\n";
    s += std::string("toggleSelect=") + (toggleSelect ? "true" : "false") + "\n";
    s += std::string("extractToFolder=") + (extractToFolder ? "true" : "false") + "\n";
    s += "windowsRunner=" + windowsRunner + "\n";
    if (!currentStack.empty()) s += "currentStack=" + currentStack + "\n";
    return s;
}

Prefs Prefs::parse(const std::string &text) {
    Prefs p;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "viewMode") p.viewMode = oneOf(v, {"grid", "list"}, p.viewMode);
        else if (k == "recentViewMode") p.recentViewMode = oneOf(v, {"grid", "list"}, p.recentViewMode);
        else if (k == "zoom") p.zoom = parseFloat(v, p.zoom, 0.6f, 2.4f);
        else if (k == "showHidden") p.showHidden = parseBool(v, p.showHidden);
        else if (k == "sortKey") p.sortKey = oneOf(v, {"name", "modified", "size", "kind"}, p.sortKey);
        else if (k == "sortDescending") p.sortDescending = parseBool(v, p.sortDescending);
        else if (k == "groupBy") p.groupBy = oneOf(v, {"none", "modified", "size", "type"}, p.groupBy);
        else if (k == "detailsPane") p.detailsPane = parseBool(v, p.detailsPane);
        else if (k == "paneTab") p.paneTab = oneOf(v, {"details", "tree"}, p.paneTab);
        else if (k == "paneWidth") p.paneWidth = parseFloat(v, p.paneWidth, 200.f, 480.f);
        else if (k == "sidebar") p.sidebar = parseBool(v, p.sidebar);
        else if (k == "toggleSelect") p.toggleSelect = parseBool(v, p.toggleSelect);
        else if (k == "extractToFolder") p.extractToFolder = parseBool(v, p.extractToFolder);
        else if (k == "windowsRunner") p.windowsRunner = oneOf(v, {"auto", "wine", "proton"}, p.windowsRunner);
        else if (k == "currentStack") p.currentStack = v.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz") == std::string::npos ? v : std::string();
    }
    return p;
}

std::string Prefs::path() {
    const char *x = std::getenv("XDG_CONFIG_HOME");
    const char *h = std::getenv("HOME");
    const std::string conf = (x && *x == '/') ? std::string(x) : std::string(h ? h : "/tmp") + "/.config";
    return conf + "/myshell/files-neo.conf";
}

Prefs Prefs::load() {
    std::ifstream f(path());
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return parse(ss.str());
}

bool Prefs::save() const {
    const std::string p = path();
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(p).parent_path(), ec);
    const std::string tmp = p + ".tmp-" + std::to_string(::getpid());
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) return false;
        f << serialize();
        if (!f.flush()) { f.close(); std::filesystem::remove(tmp, ec); return false; }
    }
    std::filesystem::rename(tmp, p, ec);
    if (ec) std::filesystem::remove(tmp, ec);
    return !ec;
}

}  // namespace files
