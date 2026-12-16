#include "file_mime.hpp"
#include "fsguard.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace files::mime {
namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> dataDirs() {
    std::vector<std::string> out;
    const char *home = std::getenv("XDG_DATA_HOME");
    const char *h = std::getenv("HOME");
    out.push_back((home && *home == '/') ? std::string(home) : std::string(h ? h : "") + "/.local/share");
    const char *dirs = std::getenv("XDG_DATA_DIRS");
    std::string d = (dirs && *dirs) ? dirs : "/usr/local/share:/usr/share";
    size_t pos = 0;
    while (pos <= d.size()) {
        const size_t e = d.find(':', pos);
        const std::string one = d.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        if (!one.empty()) out.push_back(one);
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    return out;
}

struct Entry { int weight = 0; std::string mime; size_t len = 0; };
struct Pattern { int weight; std::string mime, glob; bool cs; };

struct Db {
    std::unordered_map<std::string, Entry> literal;   // exact names ("Makefile")
    std::unordered_map<std::string, Entry> ext;       // "tar.gz", "py" (lowercase)
    std::vector<Pattern> other;                       // anything else, fnmatch'd
    std::unordered_map<std::string, std::string> icons;
};

void better(std::unordered_map<std::string, Entry> &m, const std::string &key, const Entry &e) {
    auto it = m.find(key);
    if (it == m.end() || e.weight > it->second.weight || (e.weight == it->second.weight && e.len > it->second.len)) m[key] = e;
}

const Db &db() {
    static Db d;
    static std::once_flag once;
    std::call_once(once, [] {
        // Later (lower-priority) directories first, so the user's own entries win
        auto dirs = dataDirs();
        std::reverse(dirs.begin(), dirs.end());
        for (const auto &dir : dirs) {
            std::ifstream f(dir + "/mime/globs2");
            std::string line;
            while (std::getline(f, line)) {
                if (line.empty() || line[0] == '#') continue;
                // weight:mime:glob[:flags]
                const size_t a = line.find(':');
                const size_t b = a == std::string::npos ? a : line.find(':', a + 1);
                if (b == std::string::npos) continue;
                const int weight = std::atoi(line.substr(0, a).c_str());
                const std::string mime = line.substr(a + 1, b - a - 1);
                std::string glob = line.substr(b + 1);
                bool cs = false;
                if (const size_t c = glob.find(':'); c != std::string::npos) {
                    cs = glob.find("cs", c) != std::string::npos;
                    glob = glob.substr(0, c);
                }
                if (mime == "__NOGLOBS__") continue;
                const Entry e{weight, mime, glob.size()};
                const bool wild = glob.find_first_of("*?[") != std::string::npos;
                if (!wild) {
                    better(d.literal, cs ? glob : lower(glob), e);
                } else if (glob.size() > 2 && glob[0] == '*' && glob[1] == '.' && glob.find_first_of("*?[", 1) == std::string::npos) {
                    if (cs) d.other.push_back({weight, mime, glob, true});
                    else better(d.ext, lower(glob.substr(2)), e);
                } else {
                    d.other.push_back({weight, mime, glob, cs});
                }
            }
            std::ifstream g(dir + "/mime/generic-icons");
            while (std::getline(g, line)) {
                const size_t c = line.find(':');
                if (c != std::string::npos) d.icons[line.substr(0, c)] = line.substr(c + 1);
            }
        }
    });
    return d;
}

bool validUtf8(const unsigned char *s, size_t n, bool truncated) {
    for (size_t i = 0; i < n;) {
        const unsigned char c = s[i];
        if (c == 0) return false;
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!len) return false;
        if (i + size_t(len) > n) return truncated;  // a character cut by the 4 KiB read
        for (int k = 1; k < len; ++k) if ((s[i + size_t(k)] & 0xC0) != 0x80) return false;
        if (c < 0x80 && c < 0x20 && c != '\n' && c != '\r' && c != '\t' && c != '\f' && c != 0x1b) return false;
        i += size_t(len);
    }
    return true;
}

}  // namespace

std::string byName(const std::string &name) {
    if (name.empty()) return {};
    const Db &d = db();
    if (auto it = d.literal.find(name); it != d.literal.end()) return it->second.mime;
    const std::string lname = lower(name);
    if (auto it = d.literal.find(lname); it != d.literal.end()) return it->second.mime;
    // The longest extension first: "a.tar.gz" tries "tar.gz", then "gz"
    for (size_t dot = lname.find('.'); dot != std::string::npos; dot = lname.find('.', dot + 1)) {
        if (auto it = d.ext.find(lname.substr(dot + 1)); it != d.ext.end()) return it->second.mime;
    }
    const Pattern *best = nullptr;
    for (const auto &p : d.other) {
        if (fnmatch(p.glob.c_str(), p.cs ? name.c_str() : lname.c_str(), 0) != 0) continue;
        if (!best || p.weight > best->weight || (p.weight == best->weight && p.glob.size() > best->glob.size())) best = &p;
    }
    return best ? best->mime : std::string();
}

std::string byContent(const std::string &path) {
    if (files::fsguard::slowReads(path) || files::fsguard::stuck(path)) return {};
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) return {};
    unsigned char b[4096];
    ssize_t n;
    do { n = ::read(fd, b, sizeof b); } while (n < 0 && errno == EINTR);
    struct stat st{};
    const bool regular = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    ::close(fd);
    if (n < 0 || !regular) return {};
    if (n == 0) return "application/x-zerosize";
    const size_t len = size_t(n);
    auto starts = [&](const char *sig, size_t at = 0) {
        const size_t sl = std::strlen(sig);
        return len >= at + sl && std::memcmp(b + at, sig, sl) == 0;
    };
    if (starts("%PDF-")) return "application/pdf";
    if (starts("\x89PNG\r\n\x1a\n")) return "image/png";
    if (len >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) return "image/jpeg";
    if (starts("GIF87a") || starts("GIF89a")) return "image/gif";
    if (starts("RIFF") && starts("WEBP", 8)) return "image/webp";
    if (starts("RIFF") && starts("WAVE", 8)) return "audio/x-wav";
    if (starts("PK\x03\x04")) return "application/zip";
    if (len >= 2 && b[0] == 0x1F && b[1] == 0x8B) return "application/gzip";
    if (starts("\xFD" "7zXZ")) return "application/x-xz";
    if (starts("7z\xBC\xAF\x27\x1C")) return "application/x-7z-compressed";
    if (starts("BZh")) return "application/x-bzip2";
    if (starts("\x28\xB5\x2F\xFD")) return "application/zstd";
    if (len >= 64 && b[0] == 'M' && b[1] == 'Z') return "application/x-msdownload";  // a DOS / Windows program
    if (starts("SQLite format 3")) return "application/vnd.sqlite3";
    if (starts("OggS")) return "audio/ogg";
    if (starts("fLaC")) return "audio/flac";
    if (starts("ID3")) return "audio/mpeg";
    if (starts("\x1A\x45\xDF\xA3")) return "video/x-matroska";
    if (starts("ftyp", 4)) return starts("M4A", 8) ? "audio/mp4" : "video/mp4";
    if (starts("\x7F" "ELF")) {
        const unsigned type = len > 17 ? unsigned(b[16]) | (unsigned(b[17]) << 8) : 0;  // e_type (little-endian)
        return type == 3 ? "application/x-sharedlib" : type == 1 ? "application/x-object" : "application/x-executable";
    }
    if (starts("#!")) {
        // The interpreter: "#!/usr/bin/env python3" or "#!/bin/bash"
        std::string first(reinterpret_cast<const char *>(b) + 2, std::min<size_t>(len - 2, 200));
        first = first.substr(0, first.find('\n'));
        std::istringstream in(first);
        std::string prog, arg;
        in >> prog >> arg;
        std::string name = prog.substr(prog.rfind('/') + 1);
        if (name == "env") name = arg;
        if (name.rfind("python", 0) == 0) return name.find('2') != std::string::npos ? "text/x-python" : "text/x-python3";
        if (name.rfind("perl", 0) == 0) return "application/x-perl";
        if (name.rfind("ruby", 0) == 0) return "application/x-ruby";
        if (name == "node" || name == "nodejs" || name == "deno" || name == "bun") return "application/javascript";
        if (name == "php") return "application/x-php";
        if (name == "lua") return "text/x-lua";
        return "application/x-shellscript";
    }
    std::string head = lower(std::string(reinterpret_cast<const char *>(b), std::min<size_t>(len, 256)));
    const size_t lead = head.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
    if (lead != std::string::npos) head = head.substr(lead);
    if (head.rfind("<?xml", 0) == 0) return head.find("<svg") != std::string::npos ? "image/svg+xml" : "application/xml";
    if (head.rfind("<!doctype html", 0) == 0 || head.rfind("<html", 0) == 0) return "text/html";
    if (head.rfind("{\\rtf", 0) == 0) return "text/rtf";
    if (validUtf8(b, len, len == sizeof b)) return "text/plain";
    return "application/octet-stream";
}

std::string comment(const std::string &mime) {
    if (mime.empty() || mime.find('/') == std::string::npos || mime.find("..") != std::string::npos) return {};
    static std::mutex mu;
    static std::unordered_map<std::string, std::string> cache;
    {
        std::lock_guard l(mu);
        if (auto it = cache.find(mime); it != cache.end()) return it->second;
    }
    std::string found;
    for (const auto &dir : dataDirs()) {
        std::ifstream f(dir + "/mime/" + mime + ".xml");
        if (!f) continue;
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string xml = ss.str();
        // The first <comment> without xml:lang (the English one)
        const size_t at = xml.find("<comment>");
        if (at == std::string::npos) continue;
        const size_t end = xml.find("</comment>", at);
        if (end == std::string::npos) continue;
        found = xml.substr(at + 9, end - at - 9);
        break;
    }
    if (!found.empty()) found[0] = char(std::toupper(static_cast<unsigned char>(found[0])));
    std::lock_guard l(mu);
    cache[mime] = found;
    return found;
}

std::string genericIcon(const std::string &mime) {
    const Db &d = db();
    if (auto it = d.icons.find(mime); it != d.icons.end()) return it->second;
    const std::string major = mime.substr(0, mime.find('/'));
    if (major == "text" || major == "image" || major == "audio" || major == "video") return major + "-x-generic";
    return "text-x-generic";
}

bool inherits(const std::string &mime, const std::string &parent) {
    if (mime.empty() || parent.empty()) return false;
    if (mime == parent) return true;
    struct Tree {
        std::unordered_map<std::string, std::vector<std::string>> parents;
        std::unordered_map<std::string, std::string> aliases;
    };
    static const Tree tree = [] {
        Tree t;
        auto dirs = dataDirs();
        // The first directory that says something about a type wins, as with globs2: read the
        // most important last, replacing
        for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
            std::ifstream sub(*it + "/mime/subclasses");
            std::string a, b;
            while (sub >> a >> b) t.parents[a].push_back(b);
            std::ifstream al(*it + "/mime/aliases");
            while (al >> a >> b) t.aliases[a] = b;
        }
        return t;
    }();
    auto canon = [&](const std::string &m) {
        auto a = tree.aliases.find(m);
        return a == tree.aliases.end() ? m : a->second;
    };
    const std::string want = canon(parent);
    std::vector<std::string> todo{canon(mime)};
    std::unordered_set<std::string> seen;
    while (!todo.empty()) {
        const std::string m = todo.back();
        todo.pop_back();
        if (m == want) return true;
        if (!seen.insert(m).second) continue;
        auto p = tree.parents.find(m);
        if (p != tree.parents.end())
            for (const auto &q : p->second) todo.push_back(canon(q));
    }
    // Every text type is text/plain; everything is application/octet-stream
    if (want == "text/plain" && mime.rfind("text/", 0) == 0) return true;
    return want == "application/octet-stream";
}

}  // namespace files::mime
