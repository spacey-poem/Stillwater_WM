// The person's sealed settings (docs/storage.md "Sealed settings"): what decides over the session's safety, or tells of the
// person, kept by root's stillwater-storaged so that no other program of theirs can read, change, delete or put back an old one.
//
//   <state>/<uid>/settings/<name, '/' as '@'>   records: u32 size | nonce[12] | text | tag[16]   (root's, 0600)
//
// One record, or more added after it (`add`). Each is AES-256-GCM under a key derived from the storage key; the account, the name
// and the record's number are bound in, so a file copied, renamed or with its lines moved doesn't open. Which program may do what with
// which: `may()`. No other name is taken.
#pragma once

#include "keystore.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace stillwater::storage::settings {

constexpr size_t kMostText = 256 * 1024, kMostFile = 4u << 20, kMostFiles = 300;

enum Do : unsigned { Read = 1, First = 2, Write = 4, Add = 8, Drop = 16 };  // First: written where there is none yet

struct Rule {
    const char *role, *name;  // a name that ends with '/': all under it
    unsigned what;
};
constexpr Rule kRules[] = {
    {"settings", "agent", Read | Write},             // which model reads the person's windows, and where it is
    {"agent", "agent", Read | First},
    {"interface", "agent", Read | First},            // the card says who gets it
    {"agent", "agent-key", Read | Write | Drop},     // the servers' keys: that program's alone
    {"agent", "agent-history", Read | First},        // (says that the old files came in)
    {"settings", "agent-history", Read | First},
    {"agent", "agent-history/", First | Add | Drop}, // what it did
    {"settings", "agent-history/", Read | First | Drop},
    {"interface", "capture", Read | Write},          // who may capture the screen
};

// As a part of a file's name: letters, digits, '-', '.', one '/' in between.
inline bool isName(const std::string &n) {
    if (n.empty() || n.size() > 80 || n[0] == '/' || n[0] == '.' || n.back() == '/' || std::count(n.begin(), n.end(), '/') > 1 || n.find("/.") != std::string::npos) return false;
    return std::all_of(n.begin(), n.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '/'; });
}

inline unsigned may(const std::string &role, const std::string &name) {
    for (const Rule &r : kRules) {
        const std::string n = r.name;
        if (role == r.role && (n == name || (n.back() == '/' && name.size() > n.size() && name.compare(0, n.size(), n) == 0))) return r.what;
    }
    return 0;
}

class Store {
public:
    // `dir`: made by the caller, root's alone.
    Store(std::string dir, uint32_t uid, const Master &master) : dir_(std::move(dir)), uid_(uid) { ok_ = settingsKey(master, key_); }
    ~Store() { wipe(key_.data(), key_.size()); }
    Store(const Store &) = delete;

    bool has(const std::string &name) const { return ::access(path(name).c_str(), F_OK) == 0; }

    // "" , or why not. A last line cut off by a power failure is left out.
    std::string read(const std::string &name, std::string &text) const {
        std::string file;
        if (!ok_ || !load(name, file)) return "can't read it";
        text.clear();
        std::string part;
        size_t n = 0;
        for (const auto &[at, size] : records(file)) {
            if (!openText(key_, what(name, n++), file.substr(at, size), part)) return wipe(text), "it was changed by something else";
            text += part;
            wipe(part);
        }
        return {};
    }

    std::string write(const std::string &name, const std::string &text) const {
        if (!room(name)) return "too many";
        const std::string sealed = ok_ && text.size() <= kMostText ? sealText(key_, what(name, 0), text) : "";
        if (sealed.empty()) return "can't seal it";
        const std::string to = path(name), tmp = to + ".new", data = head(sealed.size()) + sealed;
        const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
        bool good = fd >= 0 && ::write(fd, data.data(), data.size()) == ssize_t(data.size()) && ::fsync(fd) == 0;
        if (fd >= 0) good = ::close(fd) == 0 && good;
        if (good) good = ::rename(tmp.c_str(), to.c_str()) == 0;
        if (!good) ::unlink(tmp.c_str());
        return good ? "" : "can't write it";
    }

    std::string add(const std::string &name, const std::string &text) const {
        std::string file;  // (none: forgotten by the person while it was written. It stays so)
        if (!ok_ || text.size() > kMostText || !load(name, file)) return "can't add to it";
        const auto all = records(file);
        const size_t end = all.empty() ? 0 : all.back().first + all.back().second;
        const std::string sealed = sealText(key_, what(name, all.size()), text), data = head(sealed.size()) + sealed;
        if (sealed.empty() || end + data.size() > kMostFile) return sealed.empty() ? "can't seal it" : "it is full";
        const int fd = ::open(path(name).c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
        const bool good = fd >= 0 && ::ftruncate(fd, off_t(end)) == 0 && ::pwrite(fd, data.data(), data.size(), off_t(end)) == ssize_t(data.size());
        if (fd >= 0) ::close(fd);
        return good ? "" : "can't write it";
    }

    bool drop(const std::string &name) const { return ::unlink(path(name).c_str()) == 0; }

    // The names under `prefix` ("agent-history/"), each with its file's size.
    std::vector<std::pair<std::string, size_t>> list(const std::string &prefix) const {
        std::vector<std::pair<std::string, size_t>> out;
        if (DIR *d = ::opendir(dir_.c_str())) {
            while (const dirent *e = ::readdir(d)) {
                std::string n = e->d_name;
                std::replace(n.begin(), n.end(), '@', '/');
                struct stat st {};
                if (isName(n) && !n.ends_with(".new") && n.size() > prefix.size() && n.compare(0, prefix.size(), prefix) == 0 && ::stat(path(n).c_str(), &st) == 0) out.emplace_back(n, size_t(st.st_size));
            }
            ::closedir(d);
        }
        std::sort(out.begin(), out.end());
        return out;
    }

private:
    std::string path(std::string name) const {
        std::replace(name.begin(), name.end(), '/', '@');
        return dir_ + "/" + name;
    }
    std::string what(const std::string &name, size_t n) const { return "stillwater setting " + std::to_string(uid_) + " " + name + " " + std::to_string(n); }
    static std::string head(size_t n) {
        const uint32_t v = uint32_t(n);
        return std::string(reinterpret_cast<const char *>(&v), sizeof v);
    }
    bool load(const std::string &name, std::string &file) const {
        std::ifstream f(path(name), std::ios::binary);
        if (!f) return false;
        file.assign(std::istreambuf_iterator<char>(f), {});
        return file.size() <= kMostFile;
    }
    // Where each whole one is, and how long.
    static std::vector<std::pair<size_t, size_t>> records(const std::string &file) {
        std::vector<std::pair<size_t, size_t>> out;
        for (size_t at = 0; at + 4 <= file.size();) {
            uint32_t n = 0;
            std::memcpy(&n, file.data() + at, 4);
            if (n > file.size() - at - 4) break;
            out.emplace_back(at + 4, n);
            at += 4 + n;
        }
        return out;
    }
    bool room(const std::string &name) const { return has(name) || list("").size() < kMostFiles; }

    std::string dir_;
    uint32_t uid_;
    Master key_{};
    bool ok_ = false;
};

}  // namespace stillwater::storage::settings
