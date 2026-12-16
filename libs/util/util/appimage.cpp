#include "util/appimage.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace stillwater::appimage {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool endsWithNoCase(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() && lower(s.substr(s.size() - suffix.size())) == suffix;
}

std::string unsquashfsPath() {
    for (const char *p : {"/usr/bin/unsquashfs", "/usr/sbin/unsquashfs", "/bin/unsquashfs", "/sbin/unsquashfs"})
        if (::access(p, X_OK) == 0) return p;
    return "unsquashfs";  // $PATH
}

// Runs argv to the end with no shell, its output thrown away: the exit code, or -1.
int run(const std::vector<std::string> &args) {
    std::vector<char *> argv;
    for (const auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    const int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return -1;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// "a/./b/../c" -> "a/c"; "" when it climbs out of the image's root.
std::string normalize(const std::string &rel) {
    std::vector<std::string> parts;
    std::stringstream ss(rel);
    std::string part;
    while (std::getline(ss, part, '/')) {
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            if (parts.empty()) return "";
            parts.pop_back();
        } else {
            parts.push_back(part);
        }
    }
    std::string out;
    for (const auto &p : parts) out += (out.empty() ? "" : "/") + p;
    return out;
}

bool readHead(const std::string &path, unsigned char *buf, size_t n) {
    std::ifstream f(path, std::ios::binary);
    return f && f.read(reinterpret_cast<char *>(buf), std::streamsize(n)) && size_t(f.gcount()) == n;
}

bool isPng(const std::string &path, int *width) {
    unsigned char h[24];
    if (!readHead(path, h, sizeof h)) return false;
    if (std::memcmp(h, "\x89PNG\r\n\x1a\n", 8) != 0) return false;
    if (width) *width = int((h[16] << 24) | (h[17] << 16) | (h[18] << 8) | h[19]);
    return true;
}

bool isSvg(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string head(2048, '\0');
    f.read(head.data(), std::streamsize(head.size()));
    head.resize(size_t(f.gcount()));
    return head.find("<svg") != std::string::npos;
}

// Reads in the image: the extracted copy of rel under root, following symlinks inside the image
// (an absolute target means the image's root, never this machine's), extracting each target as
// it goes. The regular file's path relative to root, or "".
struct Image {
    std::string file, offset, root, tool;

    bool extract(const std::vector<std::string> &patterns) const {
        std::vector<std::string> args{tool, "-o", offset, "-d", root, "-f", "-no-xattrs", "-n", file};
        args.insert(args.end(), patterns.begin(), patterns.end());
        return run(args) == 0;
    }

    std::string resolve(std::string rel) const {
        for (int hop = 0; hop < 8 && !rel.empty(); ++hop) {
            const std::string at = root + "/" + rel;
            struct stat st;
            if (::lstat(at.c_str(), &st) != 0) {
                extract({rel});
                if (::lstat(at.c_str(), &st) != 0) return "";
            }
            if (S_ISREG(st.st_mode)) {
                // The extracted file must really be under root (no directory symlink on the way)
                std::error_code ec;
                const fs::path real = fs::weakly_canonical(at, ec), base = fs::weakly_canonical(root, ec);
                const std::string r = real.string(), b = base.string() + "/";
                return r.compare(0, b.size(), b) == 0 ? rel : "";
            }
            if (!S_ISLNK(st.st_mode)) return "";
            char buf[PATH_MAX];
            const ssize_t n = ::readlink(at.c_str(), buf, sizeof buf - 1);
            if (n <= 0) return "";
            const std::string target(buf, size_t(n));
            const std::string dir = rel.find('/') == std::string::npos ? "" : rel.substr(0, rel.rfind('/'));
            rel = normalize(target[0] == '/' ? target : (dir.empty() ? target : dir + "/" + target));
        }
        return "";
    }
};

}  // namespace

bool hasAppImageName(const std::string &path) { return endsWithNoCase(path, ".appimage"); }

bool hasAppImageMagic(const std::string &path) {
    unsigned char h[16];
    if (!readHead(path, h, sizeof h)) return false;
    return std::memcmp(h, "\x7f" "ELF", 4) == 0 && h[8] == 'A' && h[9] == 'I' && (h[10] == 1 || h[10] == 2);
}

int64_t payloadOffset(const std::string &path) {
    unsigned char h[64];
    if (!readHead(path, h, sizeof h)) return -1;
    if (std::memcmp(h, "\x7f" "ELF", 4) != 0) return -1;
    const bool le = h[5] == 1;
    auto u16 = [&](int at) -> uint64_t { return le ? (h[at] | (h[at + 1] << 8)) : ((h[at] << 8) | h[at + 1]); };
    auto u32 = [&](int at) -> uint64_t {
        uint64_t v = 0;
        for (int i = 0; i < 4; ++i) v |= uint64_t(h[at + (le ? i : 3 - i)]) << (8 * i);
        return v;
    };
    auto u64 = [&](int at) -> uint64_t {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= uint64_t(h[at + (le ? i : 7 - i)]) << (8 * i);
        return v;
    };
    if (h[4] == 2) return int64_t(u64(0x28) + u16(0x3A) * u16(0x3C));  // ELF64: e_shoff + e_shentsize * e_shnum
    if (h[4] == 1) return int64_t(u32(0x20) + u16(0x2E) * u16(0x30));  // ELF32
    return -1;
}

std::string desktopValue(const std::string &text, const std::string &key) {
    std::stringstream ss(text);
    std::string line;
    bool entry = false;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] == '[') { entry = line == "[Desktop Entry]"; continue; }
        if (!entry || line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        while (!k.empty() && k.back() == ' ') k.pop_back();
        if (k != key) continue;
        size_t v = eq + 1;
        while (v < line.size() && line[v] == ' ') ++v;
        return line.substr(v);
    }
    return "";
}

bool readMeta(const std::string &path, const std::string &workDir, Meta *out, std::string *err) {
    auto fail = [&](const char *why) { if (err) *err = why; return false; };
    *out = {};
    const int64_t off = payloadOffset(path);
    if (off <= 0) return fail("It isn’t an AppImage this can read.");
    std::error_code ec;
    fs::create_directories(workDir, ec);
    Image img{path, std::to_string(off), workDir + "/image", unsquashfsPath()};
    fs::remove_all(img.root, ec);

    // 1. The root's desktop entry and .DirIcon
    if (!img.extract({"*.desktop", ".DirIcon"})) {
        if (run({img.tool, "-help"}) < 0) return fail("Reading AppImages needs unsquashfs (the squashfs-tools package).");
        return fail("Its image couldn’t be read (an older or unusual AppImage).");
    }
    std::vector<std::string> desktops;
    for (const auto &e : fs::directory_iterator(img.root, ec)) {
        const std::string n = e.path().filename().string();
        if (n.size() > 8 && n.compare(n.size() - 8, 8, ".desktop") == 0) desktops.push_back(n);
    }
    std::sort(desktops.begin(), desktops.end());
    for (const auto &d : desktops) {
        const std::string rel = img.resolve(d);
        if (rel.empty()) continue;
        std::ifstream f(img.root + "/" + rel);
        std::stringstream ss;
        ss << f.rdbuf();
        if (desktopValue(ss.str(), "Type") != "Application" && !desktopValue(ss.str(), "Type").empty()) continue;
        out->desktopFile = d;
        out->desktop = ss.str();
        break;
    }
    out->name = desktopValue(out->desktop, "Name");
    out->iconName = desktopValue(out->desktop, "Icon");
    out->embeddedVersion = desktopValue(out->desktop, "X-AppImage-Version");

    // 2. The icon: what Icon= names, at the root and in the image's hicolor theme, and .DirIcon
    std::vector<std::string> candidates;
    const std::string &icon = out->iconName;
    if (!icon.empty() && icon.find('/') == std::string::npos && icon.find('*') == std::string::npos) {
        std::vector<std::string> patterns;
        for (const char *ext : {".svg", ".png"}) {
            patterns.push_back(icon + ext);
            patterns.push_back("usr/share/icons/hicolor/*/apps/" + icon + ext);
            patterns.push_back("usr/share/pixmaps/" + icon + ext);
        }
        img.extract(patterns);
        for (const char *ext : {".svg", ".png"}) {
            candidates.push_back(icon + ext);
            candidates.push_back("usr/share/pixmaps/" + icon + ext);
        }
        const std::string hicolor = img.root + "/usr/share/icons/hicolor";
        for (const auto &size : fs::directory_iterator(hicolor, ec))
            for (const char *ext : {".svg", ".png"})
                candidates.push_back("usr/share/icons/hicolor/" + size.path().filename().string() + "/apps/" + icon + ext);
    }
    candidates.push_back(".DirIcon");

    std::string bestSvg, bestPng;
    int bestW = -1;
    for (const auto &c : candidates) {
        struct stat st;
        if (::lstat((img.root + "/" + c).c_str(), &st) != 0) continue;
        const std::string rel = img.resolve(c);
        if (rel.empty()) continue;
        const std::string at = img.root + "/" + rel;
        int w = 0;
        if (bestSvg.empty() && isSvg(at)) bestSvg = at;
        else if (isPng(at, &w) && w > bestW) { bestW = w; bestPng = at; }
    }
    if (!bestSvg.empty()) { out->iconFile = bestSvg; out->iconSvg = true; }
    else if (!bestPng.empty()) { out->iconFile = bestPng; out->iconSvg = false; }
    return true;
}

std::string versionFromName(const std::string &fileName) {
    const std::string &s = fileName;
    for (size_t i = 0; i < s.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) continue;
        if (i > 0 && std::isalnum(static_cast<unsigned char>(s[i - 1])) && !(s[i - 1] == 'v' || s[i - 1] == 'V')) continue;
        size_t j = i, dots = 0;
        while (j < s.size() && (std::isdigit(static_cast<unsigned char>(s[j])) ||
                                (s[j] == '.' && j + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[j + 1]))))) {
            if (s[j] == '.') ++dots;
            ++j;
        }
        if (dots > 0) return s.substr(i, j - i);
        i = j;
    }
    return "";
}

std::string nameFromFileName(const std::string &fileName) {
    std::string stem = fileName;
    if (hasAppImageName(stem)) stem.resize(stem.size() - 9);
    static const char *arch[] = {"x86_64", "x86-64", "amd64", "x64", "aarch64", "arm64", "armhf", "i386", "i686", "linux", "appimage"};
    std::string out, tok;
    auto stops = [&](const std::string &t) {
        if (t.empty()) return false;
        if (std::isdigit(static_cast<unsigned char>(t[0]))) return true;
        if ((t[0] == 'v' || t[0] == 'V') && t.size() > 1 && std::isdigit(static_cast<unsigned char>(t[1]))) return true;
        const std::string l = lower(t);
        for (const char *a : arch) if (l == a) return true;
        return false;
    };
    size_t i = 0;
    while (i <= stem.size()) {
        const size_t j = stem.find_first_of("-_ ", i);
        tok = stem.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (stops(tok)) break;
        if (!tok.empty()) out += (out.empty() ? "" : " ") + tok;
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return out.empty() ? stem : out;
}

int compareVersions(const std::string &a, const std::string &b) {
    auto tokens = [](const std::string &s) {
        std::vector<std::string> t;
        std::string cur;
        int kind = 0;  // 1 digits, 2 letters
        for (char c : s) {
            const int k = std::isdigit(static_cast<unsigned char>(c)) ? 1 : std::isalpha(static_cast<unsigned char>(c)) ? 2 : 0;
            if (k != kind && !cur.empty()) { t.push_back(cur); cur.clear(); }
            kind = k;
            if (k) cur += c;
        }
        if (!cur.empty()) t.push_back(cur);
        return t;
    };
    const auto ta = tokens(a), tb = tokens(b);
    for (size_t i = 0; i < std::max(ta.size(), tb.size()); ++i) {
        if (i >= ta.size()) return -1;
        if (i >= tb.size()) return 1;
        const bool da = std::isdigit(static_cast<unsigned char>(ta[i][0])), db = std::isdigit(static_cast<unsigned char>(tb[i][0]));
        if (da && db) {
            std::string x = ta[i], y = tb[i];
            x.erase(0, std::min(x.find_first_not_of('0'), x.size() - 1));
            y.erase(0, std::min(y.find_first_not_of('0'), y.size() - 1));
            if (x.size() != y.size()) return x.size() < y.size() ? -1 : 1;
            if (x != y) return x < y ? -1 : 1;
        } else if (da != db) {
            return da ? 1 : -1;  // 1.0.1 > 1.0beta
        } else if (ta[i] != tb[i]) {
            return ta[i] < tb[i] ? -1 : 1;
        }
    }
    return 0;
}

bool isVersionLike(const std::string &v) {
    if (v.empty() || !std::isdigit(static_cast<unsigned char>(v[0]))) return false;
    bool dot = false, allDigits = true;
    for (char c : v) {
        if (c == '.') dot = true;
        else if (!std::isdigit(static_cast<unsigned char>(c))) allDigits = false;
    }
    return dot || allDigits;
}

}  // namespace stillwater::appimage
