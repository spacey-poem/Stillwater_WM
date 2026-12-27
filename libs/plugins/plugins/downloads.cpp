#include "plugins/downloads.hpp"

#include "plugins/signature.hpp"
#include "util/account.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

namespace stillwater::plugins {

namespace {
constexpr const char *kMarker = ".source";
}

std::string downloadsDir(const std::string &pkg) {
    const std::string home = account::dataHome();
    return home.empty() || !validPackageId(pkg) ? std::string() : home + "/stillwater/plugin-downloads/" + pkg;
}

std::string downloadDir(const std::string &pkg, const std::string &id) {
    const std::string dir = downloadsDir(pkg);
    return dir.empty() || !validLocalId(id) ? std::string() : dir + "/" + id;
}

std::string downloadKey(const DownloadDecl &d) {
    // (Not the addresses: the same files from another server are the same files.)
    std::string all;
    for (const auto &f : d.files) all += f.as + "\n" + f.member + "\n" + f.sha256 + "\n";
    return signature::sha256Hex(all.data(), all.size());
}

DownloadState downloadState(const std::string &pkg, const DownloadDecl &d) {
    const std::string dir = downloadDir(pkg, d.id);
    std::string key;
    if (dir.empty() || !readFile(dir + "/" + kMarker, key, 256)) return DownloadState::Missing;
    std::error_code ec;
    const bool whole = std::all_of(d.files.begin(), d.files.end(), [&](const DownloadFile &f) { return fs::is_regular_file(dir + "/" + f.as, ec); });
    const std::string want = downloadKey(d);
    return whole && !want.empty() && key == want ? DownloadState::Installed : DownloadState::Outdated;
}

uint64_t downloadBytes(const DownloadDecl &d) {
    uint64_t n = 0;
    for (const auto &f : d.files) n += f.size;
    return n;
}

std::string downloadHost(const DownloadDecl &d) {
    std::vector<std::string> hosts;
    for (const auto &f : d.files) {
        const std::string rest = f.url.substr(std::min(f.url.size(), std::string_view("https://").size()));
        std::string host = rest.substr(0, rest.find_first_of("/:?"));
        if (std::find(hosts.begin(), hosts.end(), host) == hosts.end()) hosts.push_back(std::move(host));
    }
    std::string out;
    for (const auto &h : hosts) out += (out.empty() ? "" : ", ") + h;
    return out;
}

bool downloadInstall(const std::string &pkg, const DownloadDecl &d, const std::vector<std::string> &files, std::string &err) {
    const std::string dir = downloadDir(pkg, d.id);
    if (dir.empty() || files.size() != d.files.size()) return err = "nowhere to put it", false;
    // (No local id has a dot: neither name is a download's.)
    const std::string fresh = dir + ".new", old = dir + ".old";
    std::error_code ec;
    fs::remove_all(fresh, ec);
    fs::remove_all(old, ec);
    fs::create_directories(fresh, ec);
    if (ec) return err = "could not make " + fresh + ": " + ec.message(), false;
    ::chmod(downloadsDir(pkg).c_str(), 0700);
    bool ok = true;
    for (size_t i = 0; ok && i < files.size(); ++i) ok = writeFileAtomic(fresh + "/" + d.files[i].as, files[i]);
    ok = ok && writeFileAtomic(fresh + "/" + kMarker, downloadKey(d));
    if (!ok) {
        fs::remove_all(fresh, ec);
        return err = "could not write to " + fresh + " (is the disk full?)", false;
    }
    const bool had = ::rename(dir.c_str(), old.c_str()) == 0;
    if (::rename(fresh.c_str(), dir.c_str()) != 0) {
        if (had) (void)!::rename(old.c_str(), dir.c_str());
        fs::remove_all(fresh, ec);
        return err = "could not put it in " + dir, false;
    }
    fs::remove_all(old, ec);
    return true;
}

bool downloadRemove(const std::string &pkg, const std::string &id) {
    const std::string dir = id.empty() ? downloadsDir(pkg) : downloadDir(pkg, id);
    if (dir.empty()) return false;
    std::error_code ec;
    fs::remove_all(dir, ec);
    return !ec;
}

std::string downloadsStamp(const std::string &pkg) {
    std::vector<std::string> all;
    std::error_code ec;
    const std::string dir = downloadsDir(pkg);
    if (dir.empty()) return {};
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        struct stat st{};
        const std::string id = it->path().filename().string();
        if (!validLocalId(id) || ::stat((it->path() / kMarker).c_str(), &st) != 0) continue;
        all.push_back(id + ":" + std::to_string(st.st_ino) + ":" + std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec));
    }
    std::sort(all.begin(), all.end());
    std::string out;
    for (const auto &s : all) out += "|" + s;
    return out;
}

}  // namespace stillwater::plugins
