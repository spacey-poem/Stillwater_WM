#include "services/tray_store.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

namespace stillwater::svc {

namespace {

std::string sanitize(std::string s) {
    for (char &c : s) {
        if (c == '\n' || c == '\r') c = ' ';
    }
    return s;
}

}  // namespace

TrayStore::TrayStore(std::string path) : path_(path.empty() ? defaultPath() : std::move(path)) {}

std::string TrayStore::defaultPath() {
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return std::string(xdg) + "/stillwater/tray-items.ini";
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        return std::string(home) + "/.config/stillwater/tray-items.ini";
    }
    return {};
}

std::string TrayStore::stableId(const std::string &id, const std::string &title, const std::string &service) {
    if (!id.empty()) return id;
    if (!title.empty()) return title;
    return service;
}

int64_t TrayStore::fileMtime() const {
    if (path_.empty()) return 0;
    struct stat st{};
    if (stat(path_.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtim.tv_sec) * 1000000000LL + int64_t(st.st_mtim.tv_nsec);
}

void TrayStore::sortRecords() {
    std::sort(records_.begin(), records_.end(), [](const TrayRecord &a, const TrayRecord &b) {
        if (a.lastSeen != b.lastSeen) return a.lastSeen > b.lastSeen;
        return a.id < b.id;
    });
}

bool TrayStore::load() {
    records_.clear();
    mtime_ = fileMtime();
    if (path_.empty()) return false;
    std::ifstream in(path_);
    if (!in) return false;

    TrayRecord cur;
    bool inItem = false;
    auto flush = [&]() {
        if (inItem && !cur.id.empty()) records_.push_back(std::move(cur));
        cur = {};
        inItem = false;
    };

    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line == "[item]") {
            flush();
            inItem = true;
            continue;
        }
        if (!inItem) continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq);
        const std::string v = line.substr(eq + 1);
        if (k == "id") cur.id = v;
        else if (k == "title") cur.title = v;
        else if (k == "icon") cur.iconName = v;
        else if (k == "hidden") cur.hidden = (v == "1" || v == "true");
        else if (k == "lastSeen") {
            try { cur.lastSeen = std::stoll(v); } catch (...) {}
        }
    }
    flush();
    sortRecords();
    return true;
}

bool TrayStore::reloadIfChanged() {
    const int64_t m = fileMtime();
    if (m == mtime_) return false;
    load();
    return true;
}

bool TrayStore::save() {
    if (path_.empty()) return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(fs::path(path_).parent_path(), ec);
    const std::string tmp = path_ + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        for (const TrayRecord &r : records_) {
            if (r.id.empty()) continue;
            out << "[item]\n"
                << "id=" << sanitize(r.id) << "\n"
                << "title=" << sanitize(r.title) << "\n"
                << "icon=" << sanitize(r.iconName) << "\n"
                << "hidden=" << (r.hidden ? "1" : "0") << "\n"
                << "lastSeen=" << r.lastSeen << "\n\n";
        }
        if (!out.good()) return false;
    }
    fs::rename(tmp, path_, ec);
    if (ec) return false;
    mtime_ = fileMtime();
    return true;
}

bool TrayStore::recordSeen(const std::string &id, const std::string &title, const std::string &iconName) {
    if (id.empty()) return false;
    const int64_t now = int64_t(std::time(nullptr));
    const std::string cleanTitle = title.empty() ? id : title;
    for (TrayRecord &r : records_) {
        if (r.id == id) {
            const bool metaChanged = (r.title != cleanTitle || r.iconName != iconName);
            r.title = cleanTitle;
            r.iconName = iconName;
            // Throttle disk writes to at most once per 60s if only timestamp changed.
            const bool timeBump = (now - r.lastSeen >= 60);
            if (metaChanged || timeBump) {
                r.lastSeen = now;
                sortRecords();
                return save();
            }
            return true;
        }
    }
    records_.push_back({id, cleanTitle, iconName, false, now});
    sortRecords();
    return save();
}

bool TrayStore::setHidden(const std::string &id, bool hidden) {
    for (TrayRecord &r : records_) {
        if (r.id == id) {
            if (r.hidden == hidden) return true;
            r.hidden = hidden;
            return save();
        }
    }
    return false;
}

bool TrayStore::forget(const std::string &id) {
    const auto it = std::remove_if(records_.begin(), records_.end(), [&](const TrayRecord &r) { return r.id == id; });
    if (it == records_.end()) return false;
    records_.erase(it, records_.end());
    return save();
}

bool TrayStore::isHidden(const std::string &id) const {
    for (const TrayRecord &r : records_) {
        if (r.id == id) return r.hidden;
    }
    return false;
}

}  // namespace stillwater::svc
