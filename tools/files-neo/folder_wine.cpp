// folder_wine.hpp: a prefix's facts from its files, and the shortcuts' targets (MS-SHLLINK).
#include "folder_wine.hpp"

#include "spawn.hpp"
#include "windows_apps.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace files::wineprefix {
namespace fs = std::filesystem;
namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool isDir(const std::string &p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool isFile(const std::string &p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool isRealDir(const std::string &p) {  // a folder, not a link to one (Wine links Desktop and friends to $HOME's)
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string quote(const std::string &s) {
    std::string q = "'";
    for (char c : s) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return q + "'";
}

void utf16ToUtf8(const unsigned char *p, size_t units, std::string *out) {
    for (size_t i = 0; i < units; ++i) {
        uint32_t c = uint32_t(p[i * 2]) | uint32_t(p[i * 2 + 1]) << 8;
        if (c == 0) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < units) {
            const uint32_t lo = uint32_t(p[i * 2 + 2]) | uint32_t(p[i * 2 + 3]) << 8;
            if (lo >= 0xDC00 && lo < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00); ++i; }
        }
        if (c < 0x80) *out += char(c);
        else if (c < 0x800) { *out += char(0xC0 | c >> 6); *out += char(0x80 | (c & 63)); }
        else if (c < 0x10000) { *out += char(0xE0 | c >> 12); *out += char(0x80 | (c >> 6 & 63)); *out += char(0x80 | (c & 63)); }
        else { *out += char(0xF0 | c >> 18); *out += char(0x80 | (c >> 12 & 63)); *out += char(0x80 | (c >> 6 & 63)); *out += char(0x80 | (c & 63)); }
    }
}

// The Windows version winecfg chose for everything ("win10") as a name; "" when it isn't set
std::string versionName(const std::string &v) {
    static const std::pair<const char *, const char *> kNames[] = {
        {"win11", "Windows 11"}, {"win10", "Windows 10"}, {"win81", "Windows 8.1"}, {"win8", "Windows 8"},
        {"win7", "Windows 7"}, {"win2008r2", "Windows Server 2008 R2"}, {"win2008", "Windows Server 2008"},
        {"vista", "Windows Vista"}, {"win2003", "Windows Server 2003"}, {"winxp64", "Windows XP"}, {"winxp", "Windows XP"},
        {"win2k", "Windows 2000"}, {"winme", "Windows ME"}, {"win98", "Windows 98"}, {"win95", "Windows 95"}};
    for (const auto &[k, n] : kNames)
        if (v == k) return n;
    return {};
}

// A value in a .reg file's key: `"name"="value"` under `[key]` (the key as the file spells it)
std::string regValue(const std::string &file, const std::string &key, const std::string &name, std::string *arch = nullptr) {
    std::ifstream in(file);
    std::string line;
    bool inKey = false;
    const std::string want = "\"" + name + "\"=\"";
    while (std::getline(in, line)) {
        if (arch && line.rfind("#arch=", 0) == 0) *arch = line.substr(6);
        if (!line.empty() && line[0] == '[') {
            if (inKey) return {};
            inKey = line.compare(0, key.size() + 2, "[" + key + "]") == 0;
            continue;
        }
        if (inKey && line.rfind(want, 0) == 0) {
            std::string v = line.substr(want.size());
            if (!v.empty() && v.back() == '"') v.pop_back();
            return v;
        }
    }
    return {};
}

bool skipShortcut(const std::string &lowerName) {
    for (const char *w : {"uninstall", "unins", "readme", "read me", "manual", "help", "website", "web site", "license", "licence",
                          "documentation", "support", "release notes", "changelog"})
        if (lowerName.find(w) != std::string::npos) return true;
    return false;
}

bool skipExe(const std::string &lowerName) {
    for (const char *w : {"unins", "uninst", "setup", "crash", "update", "helper", "redist", "dxsetup", "installer", "report",
                          "vcredist", "dotnet", "launcherpatcher"})
        if (lowerName.find(w) != std::string::npos) return true;
    return false;
}

// Wine's own stand-ins under Program Files, and Windows' folders: not anyone's program
bool skipFolder(const std::string &lowerName) {
    for (const char *w : {"common files", "internet explorer", "windows media player", "windows nt", "windowspowershell", "microsoft.net",
                          "windows defender", "windows mail", "windows photo viewer", "windows sidebar", "uninstall information",
                          "microsoft", "windowsapps", "modifiablewindowsapps", "reference assemblies", "msbuild"})
        if (lowerName == w) return true;
    return false;
}

std::string windowsPathOf(const std::string &prefix, const std::string &unixPath) {
    const std::string c = prefix + "/drive_c";
    if (unixPath.rfind(c + "/", 0) != 0) return {};
    std::string w = "C:\\" + unixPath.substr(c.size() + 1);
    std::replace(w.begin(), w.end(), '/', '\\');
    return w;
}

}  // namespace

bool isPrefix(const std::string &dir) {
    return isRealDir(dir + "/drive_c") && isFile(dir + "/system.reg");
}

Link parseLink(const unsigned char *p, size_t n) {
    Link out;
    auto u16 = [&](size_t at) -> uint32_t { return at + 2 > n ? 0 : uint32_t(p[at]) | uint32_t(p[at + 1]) << 8; };
    auto u32 = [&](size_t at) -> uint32_t {
        return at + 4 > n ? 0 : uint32_t(p[at]) | uint32_t(p[at + 1]) << 8 | uint32_t(p[at + 2]) << 16 | uint32_t(p[at + 3]) << 24;
    };
    auto cstr = [&](size_t at) {
        std::string s;
        while (at < n && p[at]) s += char(p[at++]);
        return s;
    };
    if (n < 0x4C || u32(0) != 0x4C) return out;
    const uint32_t flags = u32(0x14);
    size_t at = 0x4C;
    if (flags & 0x1) at += 2 + u16(at);  // LinkTargetIDList
    if (flags & 0x2) {                    // LinkInfo
        const size_t li = at;
        const uint32_t size = u32(li), header = u32(li + 4), liFlags = u32(li + 8);
        if (size < 0x1C || li + size > n) return out;
        if (liFlags & 0x1) {
            const uint32_t baseOff = u32(li + 16), suffixOff = u32(li + 24);
            const uint32_t baseOffW = header >= 0x24 ? u32(li + 28) : 0, suffixOffW = header >= 0x24 ? u32(li + 32) : 0;
            if (baseOffW && baseOffW < size) {
                const size_t units = (size - baseOffW) / 2;
                utf16ToUtf8(p + li + baseOffW, units, &out.windows);
                if (suffixOffW && suffixOffW < size) utf16ToUtf8(p + li + suffixOffW, (size - suffixOffW) / 2, &out.windows);
            } else if (baseOff && baseOff < size) {
                out.windows = cstr(li + baseOff);
                if (suffixOff && suffixOff < size) out.windows += cstr(li + suffixOff);
            }
        }
        at = li + size;
    }
    // StringData: name, relative path, working dir, arguments, icon location (each there by its flag)
    const bool unicode = flags & 0x80;
    auto str = [&](std::string *into) {
        const uint32_t count = u16(at);
        at += 2;
        const size_t bytes = size_t(count) * (unicode ? 2 : 1);
        if (at + bytes > n) { at = n; return; }
        if (into) {
            if (unicode) utf16ToUtf8(p + at, count, into);
            else into->assign(reinterpret_cast<const char *>(p + at), count);
        }
        at += bytes;
    };
    if (flags & 0x4) str(nullptr);
    if (flags & 0x8) str(&out.relative);
    return out;
}

std::string toUnix(const std::string &prefix, const std::string &windowsPath) {
    if (windowsPath.size() < 3 || windowsPath[1] != ':') return {};
    const char drive = char(std::tolower(static_cast<unsigned char>(windowsPath[0])));
    std::string at = drive == 'c' ? prefix + "/drive_c" : std::string();
    if (at.empty()) {
        std::error_code ec;
        const fs::path dev = fs::read_symlink(prefix + "/dosdevices/" + std::string(1, drive) + ":", ec);
        if (ec) return {};
        at = dev.is_absolute() ? dev.string() : (fs::path(prefix) / "dosdevices" / dev).lexically_normal().string();
        while (at.size() > 1 && at.back() == '/') at.pop_back();
    }
    std::string rest = windowsPath.substr(2);
    std::replace(rest.begin(), rest.end(), '\\', '/');
    size_t i = 0;
    while (i < rest.size()) {
        while (i < rest.size() && rest[i] == '/') ++i;
        const size_t e = rest.find('/', i);
        const std::string part = rest.substr(i, e == std::string::npos ? std::string::npos : e - i);
        i = e == std::string::npos ? rest.size() : e;
        if (part.empty() || part == ".") continue;
        if (part == "..") return {};
        const std::string direct = (at == "/" ? "" : at) + "/" + part;
        struct stat st{};
        if (::lstat(direct.c_str(), &st) == 0) { at = direct; continue; }
        // case-blind, as Windows sees it
        DIR *d = ::opendir(at.c_str());
        if (!d) return {};
        std::string found;
        const std::string want = lower(part);
        while (dirent *de = ::readdir(d))
            if (lower(de->d_name) == want) { found = de->d_name; break; }
        ::closedir(d);
        if (found.empty()) return {};
        at = (at == "/" ? "" : at) + "/" + found;
    }
    return at;
}

Info read(const std::string &dir) {
    Info info;
    if (!isPrefix(dir)) return info;
    info.prefix = true;

    // The runner: the marker windows_apps writes ("wine /usr/bin/wine", "proton /…/GE-Proton9-20")
    {
        std::ifstream m(dir + "/.stillwater-runner");
        std::string kind, path;
        if (m >> kind) {
            std::getline(m >> std::ws, path);
            info.runner = path;
        }
        info.proton = winapps::prefixKind(dir) == winapps::RunnerKind::Proton;
        if (info.proton) info.runnerLabel = info.runner.empty() ? "Proton" : fs::path(info.runner).filename().string();
        else info.runnerLabel = "Wine";
    }

    // Windows: winecfg's choice, else what Wine says it is; the bitness
    std::string arch;
    std::string product = regValue(dir + "/system.reg", "Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion", "ProductName", &arch);
    if (product.rfind("Microsoft ", 0) == 0) product = product.substr(10);
    info.windows = versionName(regValue(dir + "/user.reg", "Software\\\\Wine", "Version"));
    if (info.windows.empty()) info.windows = product;
    info.arch = arch == "win64" ? "64-bit" : arch == "win32" ? "32-bit" : "";

    // Programs: its shortcuts
    std::set<std::string> seen;
    auto addProgram = [&](const std::string &name, const std::string &exe) {
        if (exe.empty() || !seen.insert(exe).second) return;
        std::string where = windowsPathOf(dir, fs::path(exe).parent_path().string());
        struct stat st{};
        ::stat(exe.c_str(), &st);
        info.programs.push_back({name, exe, where, int64_t(st.st_mtime), int64_t(st.st_size)});
    };
    std::vector<std::string> menus = {dir + "/drive_c/ProgramData/Microsoft/Windows/Start Menu/Programs", dir + "/drive_c/users/Public/Desktop"};
    {
        std::error_code ec;
        for (fs::directory_iterator it(dir + "/drive_c/users", ec), end; !ec && it != end; it.increment(ec)) {
            const std::string u = it->path().string();
            menus.push_back(u + "/AppData/Roaming/Microsoft/Windows/Start Menu/Programs");
            menus.push_back(u + "/Start Menu/Programs");
            menus.push_back(u + "/Desktop");
        }
    }
    for (const auto &menu : menus) {
        if (!isRealDir(menu)) continue;  // Desktop is often a link to the home folder's: not the prefix's
        std::error_code ec;
        for (fs::recursive_directory_iterator it(menu, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            if (it.depth() > 4) { it.disable_recursion_pending(); continue; }
            if (it->is_symlink(ec)) { it.disable_recursion_pending(); continue; }
            const fs::path &lp = it->path();
            if (lower(lp.extension().string()) != ".lnk" || !it->is_regular_file(ec)) continue;
            const std::string name = lp.stem().string();
            if (skipShortcut(lower(name))) continue;
            std::ifstream f(lp, std::ios::binary);
            std::string bytes(64 * 1024, '\0');
            f.read(bytes.data(), std::streamsize(bytes.size()));
            const Link l = parseLink(reinterpret_cast<const unsigned char *>(bytes.data()), size_t(f.gcount()));
            std::string exe = l.windows.empty() ? std::string() : toUnix(dir, l.windows);
            if (exe.empty() && !l.relative.empty()) {
                // relative to the shortcut's folder, case-blind: through toUnix from C:\ when it lands on drive_c
                const fs::path joined = (lp.parent_path() / [&] { std::string r = l.relative; std::replace(r.begin(), r.end(), '\\', '/'); return r; }()).lexically_normal();
                const std::string w = windowsPathOf(dir, joined.string());
                exe = w.empty() ? std::string() : toUnix(dir, w);
            }
            if (exe.empty() || lower(fs::path(exe).extension().string()) != ".exe" || !isFile(exe)) continue;
            addProgram(name, exe);
            if (info.programs.size() >= 24) break;
        }
        if (info.programs.size() >= 24) break;
    }
    info.fromMenu = !info.programs.empty();

    // ...else the .exe files in Program Files, two levels down
    if (info.programs.empty()) {
        for (const char *pf : {"Program Files", "Program Files (x86)"}) {
            const std::string root = dir + "/drive_c/" + pf;
            std::error_code ec;
            for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                if (it->is_symlink(ec)) { it.disable_recursion_pending(); continue; }
                const std::string ln = lower(it->path().filename().string());
                if (it->is_directory(ec)) {
                    if (it.depth() >= 2 || (it.depth() == 0 && skipFolder(ln))) it.disable_recursion_pending();
                    continue;
                }
                if (it.depth() == 0 || fs::path(ln).extension() != ".exe" || skipExe(ln)) continue;
                addProgram(it->path().stem().string(), it->path().string());
                if (info.programs.size() >= 24) break;
            }
        }
    }
    std::sort(info.programs.begin(), info.programs.end(), [](const Program &a, const Program &b) { return lower(a.name) < lower(b.name); });
    return info;
}

std::string toolCommand(const std::string &dir, const Info &info, const std::string &tool) {
    const std::string env = "WINEPREFIX=" + quote(dir);
    const bool kill = tool.rfind("wineserver", 0) == 0;
    if (!info.proton) {
        std::string wine = info.runner;
        if (wine.empty() || ::access(wine.c_str(), X_OK) != 0) wine = findExecutable("wine");
        if (wine.empty()) return {};
        if (kill) {
            // beside wine (or its real file), on $PATH, where distributions keep it; else wineboot's own kill
            std::error_code ec;
            std::vector<std::string> tries = {fs::path(wine).parent_path().string() + "/wineserver",
                                              fs::canonical(wine, ec).parent_path().string() + "/wineserver"};
            for (const char *n : {"wineserver", "wineserver-stable", "wineserver64"})
                if (std::string p = findExecutable(n); !p.empty()) tries.push_back(p);
            for (const char *p : {"/usr/lib/x86_64-linux-gnu/wine/wineserver", "/usr/lib64/wine/wineserver", "/usr/lib/wine/wineserver64",
                                  "/usr/lib/wine/wineserver", "/opt/wine-stable/bin/wineserver"})
                tries.push_back(p);
            for (const auto &server : tries)
                if (::access(server.c_str(), X_OK) == 0 && isFile(server)) return env + " " + quote(server) + tool.substr(10);
            return env + " " + quote(wine) + " wineboot -k";
        }
        return env + " " + quote(wine) + " " + tool;
    }
    std::string proton = info.runner;
    if (proton.empty() || !isDir(proton)) {
        const auto builds = winapps::protonBuilds();
        proton = builds.empty() ? std::string() : builds.front().path;
    }
    if (proton.empty()) return {};
    if (kill) {
        const std::string server = proton + "/files/bin/wineserver";
        if (::access(server.c_str(), X_OK) == 0) return env + " " + quote(server) + tool.substr(10);
    }
    const std::string umu = winapps::umuRun();
    if (umu.empty()) return {};
    return env + " PROTONPATH=" + quote(proton) + " GAMEID=umu-default STORE=none " + quote(umu) + " " + (kill ? "wineboot -k" : tool);
}

}  // namespace files::wineprefix
