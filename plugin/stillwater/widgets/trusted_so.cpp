#include "trusted_so.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

namespace stillwater::trusted {

bool isSafeId(const std::string &s, size_t maxLen) {
    if (s.empty() || s.size() > maxLen) return false;
    for (unsigned char c : s)
        if (!std::isalnum(c) && c != '_' && c != '-') return false;
    return true;
}

bool isTrustedPluginFile(const std::filesystem::path &soPath) {
    struct stat dirSt{};
    const std::string dirStr = soPath.parent_path().string();
    if (::lstat(dirStr.c_str(), &dirSt) != 0 || !S_ISDIR(dirSt.st_mode)) return false;
    const uid_t me = ::getuid();
    if (dirSt.st_uid != 0 && dirSt.st_uid != me) return false;
    if ((dirSt.st_mode & (S_IWGRP | S_IWOTH)) != 0) return false;

    struct stat fileSt{};
    const std::string fileStr = soPath.string();
    if (::lstat(fileStr.c_str(), &fileSt) != 0 || !S_ISREG(fileSt.st_mode)) return false;
    if (fileSt.st_uid != 0 && fileSt.st_uid != me) return false;
    if ((fileSt.st_mode & (S_IWGRP | S_IWOTH)) != 0) return false;
    return true;
}

namespace {

void tryOne(const std::filesystem::path &p, const char *tag, std::unordered_set<std::string> &seen,
            const std::function<void(const std::string &)> &f) {
    if (!isTrustedPluginFile(p)) {
        std::fprintf(stderr, "%s: skipping untrusted %s\n", tag, p.c_str());
        return;
    }
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(p, ec);
    const std::string key = ec ? p.string() : canon.string();
    if (seen.insert(key).second) f(key);
}

void scanDir(const std::filesystem::path &dir, const char *tag, std::unordered_set<std::string> &seen,
             const std::function<void(const std::string &)> &f) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec))
        if (entry.path().extension() == ".so") tryOne(entry.path(), tag, seen, f);
}

}  // namespace

void forEachTrustedSo(const char *envVar, const std::string &subdir, const char *tag,
                      const std::function<void(const std::string &)> &f) {
    std::unordered_set<std::string> seen;
    if (envVar && ::getauxval(AT_SECURE) == 0 && ::getuid() == ::geteuid()) {
        if (const char *env = std::getenv(envVar); env && *env) {
            const std::string s(env);
            size_t pos = 0;
            while (pos <= s.size()) {
                const size_t colon = s.find(':', pos);
                const std::string item = s.substr(pos, colon == std::string::npos ? std::string::npos : colon - pos);
                if (!item.empty()) {
                    std::error_code ec;
                    if (std::filesystem::is_directory(item, ec)) scanDir(item, tag, seen, f);
                    else tryOne(item, tag, seen, f);
                }
                if (colon == std::string::npos) break;
                pos = colon + 1;
            }
        }
    }
    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg)
        scanDir(std::filesystem::path(xdg) / "stillwater" / subdir, tag, seen, f);
    else if (const char *home = std::getenv("HOME"); home && *home)
        scanDir(std::filesystem::path(home) / ".local" / "share" / "stillwater" / subdir, tag, seen, f);
    scanDir(std::filesystem::path("/usr/local/lib/stillwater") / subdir, tag, seen, f);
    scanDir(std::filesystem::path("/usr/lib/stillwater") / subdir, tag, seen, f);
}

}  // namespace stillwater::trusted
