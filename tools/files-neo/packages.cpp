#include "packages.hpp"

#include "archive_info.hpp"
#include "spawn.hpp"

#include <glib.h>
#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <grp.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace files {
namespace fs = std::filesystem;
using F = Packages::Format;

namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool endsWith(const std::string &s, const std::string &e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }
bool startsWith(const std::string &s, const std::string &p) { return s.rfind(p, 0) == 0; }

std::vector<std::string> splitLines(const std::string &s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    std::string l;
    while (std::getline(in, l)) out.push_back(l);
    return out;
}

std::vector<std::string> splitOn(const std::string &s, char sep) {
    std::vector<std::string> out;
    size_t a = 0;
    for (;;) {
        const size_t b = s.find(sep, a);
        out.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return out;
}

std::string readFile(const std::string &path, size_t max = 4u << 20) {
    std::ifstream in(path, std::ios::binary);
    std::string s;
    if (!in) return s;
    s.resize(max);
    in.read(s.data(), std::streamsize(max));
    s.resize(size_t(in.gcount()));
    return s;
}

// A word for the shell, single-quoted
std::string shellQuote(const std::string &s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

// os-release's fields
std::map<std::string, std::string> osRelease() {
    std::map<std::string, std::string> m;
    std::ifstream in("/etc/os-release");
    if (!in) in.open("/usr/lib/os-release");
    std::string l;
    while (std::getline(in, l)) {
        const size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        std::string v = l.substr(eq + 1);
        if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'')) v = v.substr(1, v.size() - 2);
        m[l.substr(0, eq)] = v;
    }
    return m;
}

// A small INI reader: group -> key -> value (the first of a repeated key; localized keys skipped)
using Ini = std::map<std::string, std::map<std::string, std::string>>;
Ini parseIni(const std::string &text) {
    Ini ini;
    std::string group;
    for (auto l : splitLines(text)) {
        l = trim(l);
        if (l.empty() || l[0] == '#' || l[0] == ';') continue;
        if (l.front() == '[' && l.back() == ']') { group = l.substr(1, l.size() - 2); continue; }
        const size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = trim(l.substr(0, eq));
        if (k.find('[') != std::string::npos) continue;
        ini[group].emplace(k, trim(l.substr(eq + 1)));
    }
    return ini;
}

std::string iniGet(const Ini &ini, const std::string &g, const std::string &k) {
    const auto gi = ini.find(g);
    if (gi == ini.end()) return {};
    const auto ki = gi->second.find(k);
    return ki == gi->second.end() ? std::string() : ki->second;
}

// As FsModel::formatSize puts it ("389.6 MB"), without its model
std::string sizeText(int64_t bytes) {
    if (bytes < 1024) return std::to_string(std::max<int64_t>(0, bytes)) + " B";
    const char *units[] = {"KB", "MB", "GB", "TB"};
    double v = double(bytes) / 1024.0;
    int u = 0;
    while (v >= 1024.0 && u < 3) { v /= 1024.0; ++u; }
    char b[32];
    std::snprintf(b, sizeof b, "%.1f %s", v, units[u]);
    return b;
}

std::string dateOf(int64_t t) {
    if (t <= 0) return {};
    const time_t tt = time_t(t);
    struct tm tm{};
    localtime_r(&tt, &tm);
    char b[64];
    std::strftime(b, sizeof b, "%-d %b %Y", &tm);
    return b;
}

// Where an unpacked picture of this package goes: its own folder in the cache, by file and date
std::string iconCacheDir(const std::string &path) {
    struct stat st{};
    ::stat(path.c_str(), &st);
    const std::string key = path + "\n" + std::to_string(st.st_mtime) + "\n" + std::to_string(st.st_size);
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016zx", std::hash<std::string>{}(key));
    const char *xc = std::getenv("XDG_CACHE_HOME");
    const std::string base = xc && *xc ? std::string(xc) : std::string(std::getenv("HOME") ? std::getenv("HOME") : "/tmp") + "/.cache";
    return base + "/stillwater/pkg-icons/" + hex;
}

// The last line that says something, for a note
std::string lastWords(const std::string &err, const std::string &out) {
    for (const std::string *s : {&err, &out}) {
        auto ls = splitLines(*s);
        for (auto it = ls.rbegin(); it != ls.rend(); ++it) {
            std::string t = trim(*it);
            if (t.empty()) continue;
            for (const char *pre : {"Error: ", "E: ", "error: "})
                if (t.rfind(pre, 0) == 0) t = t.substr(std::string(pre).size());
            return t;
        }
    }
    return {};
}

// A desktop entry's Name= and Icon=
void readDesktop(const std::string &text, std::string *name, std::string *icon) {
    const Ini ini = parseIni(text);
    *name = iniGet(ini, "Desktop Entry", "Name");
    *icon = iniGet(ini, "Desktop Entry", "Icon");
}

bool isPicture(const std::string &p) {
    const std::string l = lower(p);
    return endsWith(l, ".png") || endsWith(l, ".svg") || endsWith(l, ".xpm");
}

// The pictures worth unpacking for its apps: theme icons and pixmaps, and an /opt app's logo
std::vector<std::string> iconCandidates(const Packages::Info &info) {
    std::vector<std::string> out;
    for (const auto &f : info.files) {
        if (f.dir || !isPicture(f.path) || endsWith(lower(f.path), ".xpm")) continue;
        const std::string stem = lower(fs::path(f.path).stem().string());
        const bool theme = f.path.find("/icons/hicolor/") != std::string::npos && f.path.find("/apps/") != std::string::npos;
        const bool pixmap = startsWith(f.path, "/usr/share/pixmaps/");
        const bool logo = startsWith(f.path, "/opt/") && (stem.find("logo") != std::string::npos || stem.find("icon") != std::string::npos);
        if (theme || pixmap || logo) out.push_back(f.path);
        if (out.size() >= 40) break;
    }
    return out;
}

// Of the unpacked pictures, the one for an icon name: the name's own (largest size), else a logo
std::string pickIcon(const std::vector<std::string> &have, const std::string &iconName) {
    std::string best;
    int bestScore = -1;
    const std::string want = lower(fs::path(iconName).stem().string());
    for (const auto &p : have) {
        if (!iconName.empty() && iconName[0] == '/' && endsWith(p, iconName)) return p;
        const std::string stem = lower(fs::path(p).stem().string());
        int score = -1;
        if (!want.empty() && stem == want) score = 1000;
        else if (stem.find("logo") != std::string::npos) score = 100;
        else continue;
        // Bigger is better up to 512 (hicolor/256x256/…, product_logo_256.png); an svg as good as 256
        int px = 0;
        if (endsWith(lower(p), ".svg")) px = 256;
        else if (const size_t h = p.find("/hicolor/"); h != std::string::npos) px = std::atoi(p.c_str() + h + 9);
        else
            for (size_t i = 0; i < stem.size(); ++i)
                if (std::isdigit(static_cast<unsigned char>(stem[i]))) { px = std::atoi(stem.c_str() + i); break; }
        score += std::min(px, 512);
        if (score > bestScore) { bestScore = score; best = p; }
    }
    return best;
}

// A glob pattern for cpio that matches only this name
std::string globEscape(const std::string &s) {
    std::string o;
    for (char c : s) {
        if (c == '*' || c == '?' || c == '[' || c == ']' || c == '\\') o += '\\';
        o += c;
    }
    return o;
}

// Inside dir: the unpacked file for an installed path, if it's a regular file
std::string unpacked(const std::string &dir, const std::string &installedPath) {
    const std::string p = dir + installedPath;
    struct stat st{};
    if (::lstat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return {};
    return p;
}

// Unpacks these installed paths of a package into dir (a fresh one): rpm2cpio | cpio, or a .deb's data member | tar
bool unpackSome(const Packages::Info &info, const std::vector<std::string> &paths, const std::string &dir) {
    if (paths.empty()) return false;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    if (ec) return false;
    if (info.format == F::Rpm) {
        if (findExecutable("rpm2cpio").empty() || findExecutable("cpio").empty()) return false;
        std::vector<std::string> argv{"sh", "-c", "cd \"$1\" && f=$2 && shift 2 && rpm2cpio \"$f\" | cpio -idm --quiet --no-absolute-filenames \"$@\"",
                                      "sh", dir, info.source};
        for (const auto &p : paths) argv.push_back(globEscape("." + p));
        return runWait(argv) == 0;
    }
    if (info.format == F::Deb) {
        for (const auto &m : Packages::arMembers(info.source)) {
            if (!startsWith(m.name, "data.tar")) continue;
            const std::string ext = m.name.substr(8);
            const char *z = ext == ".gz" ? "-z" : ext == ".xz" ? "-J" : ext == ".zst" ? "--zstd" : ext == ".bz2" ? "-j" : ext == ".lzma" ? "--lzma" : "";
            std::vector<std::string> argv{"sh", "-c",
                                          std::string("f=$1 off=$2 len=$3 d=$4 && shift 4 && tail -c +\"$off\" -- \"$f\" | head -c \"$len\" | tar ") + z +
                                              " -x --no-same-owner --no-same-permissions -C \"$d\" -f - -- \"$@\"",
                                          "sh", info.source, std::to_string(m.offset + 1), std::to_string(m.size), dir};
            for (const auto &p : paths) argv.push_back("." + p);
            runWait(argv);  // a name it doesn't hold fails the run; the rest are there
            return true;
        }
    }
    return false;
}

std::string tarZ(const std::string &member) {
    const size_t dot = member.find(".tar");
    const std::string ext = dot == std::string::npos ? "" : member.substr(dot + 4);
    return ext == ".gz" ? "-z" : ext == ".xz" ? "-J" : ext == ".zst" ? "--zstd" : ext == ".bz2" ? "-j" : ext == ".lzma" ? "--lzma" : "";
}

// A .deb's member through tar: listed (-tv) or one file printed (-xO)
int debTar(const std::string &path, const Packages::ArMember &m, const std::vector<std::string> &tarArgs, std::string *out) {
    std::string script = "f=$1 off=$2 len=$3 && shift 3 && tail -c +\"$off\" -- \"$f\" | head -c \"$len\" | tar " + tarZ(m.name) + " -f - \"$@\"";
    std::vector<std::string> argv{"sh", "-c", script, "sh", path, std::to_string(m.offset + 1), std::to_string(m.size)};
    argv.insert(argv.end(), tarArgs.begin(), tarArgs.end());
    return runWait(argv, out);
}

std::string rpmVercmp(const std::string &a, const std::string &b, int *cmp) {
    const bool safe = a.find_first_of("'\\\"") == std::string::npos && b.find_first_of("'\\\"") == std::string::npos;
    std::string c;
    if (a == b) { *cmp = 0; return {}; }
    if (safe && runWait({"rpm", "--eval", "%{lua: print(rpm.vercmp('" + a + "', '" + b + "'))}"}, &c) == 0) *cmp = std::atoi(trim(c).c_str());
    else *cmp = 1;
    return {};
}

// The architecture names this machine runs, as a package family spells them
bool archRunsHere(const std::string &arch, F format) {
    if (arch.empty() || arch == "noarch" || arch == "all" || arch == "(none)") return true;
    const std::string m = Packages::machineArch();
    if (format == F::Deb) {
        static const std::map<std::string, std::string> deb{{"x86_64", "amd64"}, {"aarch64", "arm64"}, {"i686", "i386"},
                                                            {"armv7l", "armhf"}, {"ppc64le", "ppc64el"}, {"riscv64", "riscv64"}};
        const auto it = deb.find(m);
        return arch == (it != deb.end() ? it->second : m) || (m == "x86_64" && arch == "i386");
    }
    if (arch == m) return true;
    return m == "x86_64" && (arch == "i686" || arch == "i586" || arch == "i386");
}

void readRpm(Packages::Info &info, bool detailed) {
    if (findExecutable("rpm").empty()) {
        info.note = "This system has no rpm to read RPM packages with.";
        return;
    }
    std::string out, err, evr;
    const int rc = runWait({"rpm", "-qp", "--nosignature", "--nodigest", "--qf",
                            "%{NAME}\n%{VERSION}-%{RELEASE}\n%|EPOCH?{%{EPOCH}:}|%{VERSION}-%{RELEASE}\n%{ARCH}\n%{SUMMARY}\n%{URL}\n%{SIZE}\n"
                            "%{LICENSE}\n%{VENDOR}\n%{BUILDTIME}\n%{SOURCERPM}\n%{DESCRIPTION}",
                            info.source}, &out, nullptr, &err);
    if (rc != 0 || !Packages::parseRpmQuery(out, info, &evr)) {
        info.note = lastWords(err, out);
        if (info.note.empty()) info.note = "It couldn’t be read as an RPM package.";
        return;
    }
    if (endsWith(lower(info.source), ".src.rpm")) info.sourcePackage = true;
    std::string q;
    if (runWait({"rpm", "-q", "--qf", "%{VERSION}-%{RELEASE}\n%|EPOCH?{%{EPOCH}:}|%{VERSION}-%{RELEASE}\n", info.name}, &q) == 0) {
        auto ql = splitLines(q);
        if (ql.size() >= 2) {
            info.installed = true;
            info.installedVersion = ql[0];
            rpmVercmp(evr, ql[1], &info.compare);
        }
    }
    std::string files;
    runWait({"rpm", "-qp", "--nosignature", "--nodigest", "--qf", "[%{FILESIZES}\t%{FILEMODES:perms}\t%{FILENAMES}\n]", info.source}, &files);
    info.files = Packages::parseRpmFiles(files);
    for (const auto &f : info.files)
        if (startsWith(f.path, "/usr/share/applications/") && endsWith(f.path, ".desktop")) info.apps.push_back(f.path);
    if (!detailed) { info.files.clear(); return; }

    std::string kv;
    runWait({"rpm", "-Kv", info.source}, &kv, nullptr, &kv);
    Packages::parseRpmSignature(kv, info);
    if (info.sig == Packages::Sig::Good || info.sig == Packages::Sig::NoKey) {
        std::string keys;
        runWait({"rpm", "-q", "gpg-pubkey", "--qf", "%{VERSION}\t%{SUMMARY}\n"}, &keys);
        info.signer = Packages::signerFromKeys(keys, info.sigKey);
        if (info.signer.empty()) info.signer = info.vendor;
    }
    std::string scripts;
    runWait({"rpm", "-qp", "--nosignature", "--nodigest", "--scripts", info.source}, &scripts);
    info.scripts = Packages::parseRpmScripts(scripts);
}

void readDeb(Packages::Info &info, bool detailed) {
    const auto members = Packages::arMembers(info.source);
    const Packages::ArMember *control = nullptr, *data = nullptr;
    for (const auto &m : members) {
        if (startsWith(m.name, "control.tar")) control = &m;
        if (startsWith(m.name, "data.tar")) data = &m;
    }
    if (!control || !data) {
        info.note = "It couldn’t be read as a Debian package.";
        return;
    }
    std::string ctl;
    if (debTar(info.source, *control, {"-xO", "./control"}, &ctl) != 0 || ctl.empty()) debTar(info.source, *control, {"-xO", "control"}, &ctl);
    Packages::parseDebControl(ctl, info);
    info.read = !info.name.empty() && !info.version.empty();
    if (!info.read) {
        info.note = "It couldn’t be read as a Debian package.";
        return;
    }
    if (!findExecutable("dpkg-query").empty()) {
        std::string q;
        if (runWait({"dpkg-query", "-W", "-f=${db:Status-Status}\n${Version}\n", info.name}, &q) == 0) {
            auto ql = splitLines(q);
            if (ql.size() >= 2 && ql[0] == "installed") {
                info.installed = true;
                info.installedVersion = ql[1];
                if (info.version == ql[1]) info.compare = 0;
                else if (runWait({"dpkg", "--compare-versions", info.version, "gt", ql[1]}) == 0) info.compare = 1;
                else info.compare = -1;
            }
        }
    }
    std::string list;
    debTar(info.source, *data, {"-tv", "--full-time", "--numeric-owner", "--quoting-style=literal"}, &list);
    for (const auto &l : splitLines(list)) {
        arch::Item it;
        if (!arch::parseTarLine(l, &it)) continue;
        std::string name = it.arch;  // as tar names it: "./usr/bin/x"
        if (startsWith(name, "./")) name = name.substr(2);
        while (!name.empty() && name.front() == '/') name.erase(0, 1);
        if (name.empty() || name == ".") continue;
        Packages::FileEntry fe;
        fe.path = "/" + name;
        while (fe.path.size() > 1 && fe.path.back() == '/') fe.path.pop_back();
        fe.dir = it.isDir;
        fe.link = !l.empty() && l[0] == 'l';
        fe.size = std::max<int64_t>(0, it.size);
        if (fe.path == "/") continue;
        if (startsWith(fe.path, "/usr/share/applications/") && endsWith(fe.path, ".desktop")) info.apps.push_back(fe.path);
        if (info.files.size() < Packages::kMaxFiles) info.files.push_back(std::move(fe));
    }
    if (!detailed) { info.files.clear(); return; }
    // Its maintainer scripts, from the control member
    for (const char *s : {"preinst", "postinst", "prerm", "postrm"}) {
        std::string text;
        if (debTar(info.source, *control, {"-xO", std::string("./") + s}, &text) != 0 || text.empty()) continue;
        Packages::Script sc;
        sc.when = std::strcmp(s, "preinst") == 0 ? "Before installing" : std::strcmp(s, "postinst") == 0 ? "After installing"
                : std::strcmp(s, "prerm") == 0 ? "Before removing" : "After removing";
        sc.text = text;
        sc.lines = int(std::count(text.begin(), text.end(), '\n'));
        info.scripts.push_back(std::move(sc));
    }
}

void readFlatpakInstalled(Packages::Info &info) {
    if (!Packages::flatpakAvailable()) return;
    if (info.format == F::FlatpakRepo) {
        std::string out;
        runWait({"flatpak", "remotes", "--columns=name,url"}, &out);
        for (const auto &l : splitLines(out)) {
            std::istringstream in(l);
            std::string name, url;
            in >> name >> url;
            auto norm = [](std::string u) { while (!u.empty() && u.back() == '/') u.pop_back(); return u; };
            if (!url.empty() && norm(url) == norm(info.remoteUrl)) {
                info.installed = true;
                info.remoteKnown = true;
                info.installedVersion = name;  // the remote's name here
            }
        }
        return;
    }
    std::string out;
    runWait({"flatpak", "list", "--columns=ref,version,installation"}, &out);
    Packages::parseFlatpakList(out, info);
    if (!info.remoteUrl.empty()) {
        std::string rem;
        runWait({"flatpak", "remotes", "--columns=name,url"}, &rem);
        for (const auto &l : splitLines(rem)) {
            std::istringstream in(l);
            std::string name, url;
            in >> name >> url;
            auto norm = [](std::string u) { while (!u.empty() && u.back() == '/') u.pop_back(); return u; };
            if (!url.empty() && norm(url) == norm(info.remoteUrl)) { info.remoteKnown = true; info.remoteName = name; }
        }
    }
}

void readFlatpak(Packages::Info &info, bool detailed) {
    if (info.format == F::FlatpakBundle) {
        std::string png;
        if (!Packages::readFlatpakBundle(info.source, info, detailed ? &png : nullptr)) {
            info.note = "It couldn’t be read as a Flatpak bundle.";
            return;
        }
        if (!png.empty()) {
            const std::string dir = iconCacheDir(info.source);
            std::error_code ec;
            fs::create_directories(dir, ec);
            const std::string p = dir + "/icon.png";
            std::ofstream(p, std::ios::binary).write(png.data(), std::streamsize(png.size()));
            info.icon = p;
        }
    } else {
        Packages::parseFlatpakKeyfile(readFile(info.source, 1u << 20), info);
        if (!info.read) {
            info.note = info.format == F::FlatpakRepo ? "It couldn’t be read as a Flatpak repository file." : "It couldn’t be read as a Flatpak reference.";
            return;
        }
    }
    readFlatpakInstalled(info);
    if (detailed && !info.remoteUrl.empty() && !info.remoteKnown && info.format != F::FlatpakRepo)
        info.sources.push_back((info.remoteName.empty() ? std::string("A Flatpak remote") : info.remoteName) + " (" + info.remoteUrl + ")");
    if (detailed && info.format == F::FlatpakRepo && !info.installed) info.sources.push_back(info.name + " (" + info.remoteUrl + ")");
}

// The app entries' names and pictures, unpacked from the package
void readApps(Packages::Info &info) {
    std::vector<std::string> want = info.apps;
    const auto icons = iconCandidates(info);
    want.insert(want.end(), icons.begin(), icons.end());
    if (want.empty()) return;
    const std::string dir = iconCacheDir(info.source);
    bool have = !info.apps.empty() && !unpacked(dir, info.apps.front()).empty();
    if (!have) have = unpackSome(info, want, dir);
    std::vector<std::string> got;
    for (const auto &p : icons) if (!unpacked(dir, p).empty()) got.push_back(dir + p);
    for (const auto &d : info.apps) {
        Packages::AppEntry a;
        a.desktop = d;
        std::string iconName;
        if (const std::string u = unpacked(dir, d); !u.empty()) readDesktop(readFile(u, 256u << 10), &a.name, &iconName);
        if (a.name.empty()) a.name = fs::path(d).stem().string();
        a.icon = pickIcon(got, iconName.empty() ? fs::path(d).stem().string() : iconName);
        info.appEntries.push_back(std::move(a));
    }
    if (info.icon.empty() && !info.appEntries.empty()) info.icon = info.appEntries.front().icon;
    if (info.icon.empty()) info.icon = pickIcon(got, info.name);
}

Packages::Info inspectNow(const std::string &path, bool detailed) {
    Packages::Info info;
    info.source = path;
    info.format = Packages::formatOf(path);
    info.name = fs::path(path).filename().string();
    if (info.format == F::Rpm) readRpm(info, detailed);
    else if (info.format == F::Deb) readDeb(info, detailed);
    else if (Packages::isFlatpak(info.format)) readFlatpak(info, detailed);
    if (info.read && !Packages::isFlatpak(info.format)) info.archOk = archRunsHere(info.arch, info.format);
    if (detailed && info.read) {
        Packages::classify(info);
        if (!Packages::isFlatpak(info.format)) readApps(info);
        for (const auto &s : info.scripts)
            for (const auto &src : Packages::sourcesIn(s.text))
                if (std::find(info.sources.begin(), info.sources.end(), src) == info.sources.end()) info.sources.push_back(src);
        info.detailed = true;
    }
    // Why it can't be installed here
    if (info.note.empty() && info.read) {
        const auto &sys = Packages::system();
        if (Packages::isFlatpak(info.format)) {
            if (!sys.flatpak) info.note = "Flatpak isn’t set up on " + Packages::systemName() + ": install the flatpak package first.";
        } else if (info.format != sys.native) {
            info.note = std::string("This is ") + (info.format == F::Deb ? "a Debian" : "an RPM") + " package; " + Packages::systemName() +
                        " installs " + Packages::formatName(sys.native) + " packages.";
        } else if (info.sourcePackage) {
            info.note = "A source package: it holds the program’s source, to build it from; it doesn’t install the program.";
        } else if (!info.archOk) {
            info.note = "It’s made for " + info.arch + " computers; this one is " + Packages::machineArch() + ".";
        } else if (Packages::installCommand(info, sys).empty()) {
            info.note = "No package manager here can install it (dnf, zypper, apt or PackageKit).";
        }
    }
    return info;
}

}  // namespace

// ── The system ──

Packages::Format Packages::formatOf(const std::string &path) {
    const std::string n = lower(fs::path(path).filename().string());
    auto is = [&](const char *e) { const size_t l = std::strlen(e); return n.size() > l && n.compare(n.size() - l, l, e) == 0; };
    if (is(".rpm")) return Format::Rpm;
    if (is(".deb")) return Format::Deb;
    if (is(".flatpakref")) return Format::FlatpakRef;
    if (is(".flatpakrepo")) return Format::FlatpakRepo;
    if (is(".flatpak")) return Format::FlatpakBundle;
    return Format::None;
}

const Packages::System &Packages::system() {
    static const System s = [] {
        System s;
        // STILLWATER_PKG_SYSTEM=rpm|deb: tests and headless probes stand in for another distribution
        const char *forced = std::getenv("STILLWATER_PKG_SYSTEM");
        if (forced && std::strcmp(forced, "rpm") == 0) s.native = Format::Rpm;
        else if (forced && std::strcmp(forced, "deb") == 0) s.native = Format::Deb;
        else {
            auto os = osRelease();
            const std::string ids = " " + lower(os["ID"] + " " + os["ID_LIKE"]) + " ";
            for (const char *r : {"fedora", "rhel", "centos", "suse", "opensuse", "mageia", "openmandriva", "rocky", "almalinux"})
                if (s.native == Format::None && ids.find(std::string(" ") + r + " ") != std::string::npos) s.native = Format::Rpm;
            for (const char *d : {"debian", "ubuntu", "linuxmint", "pop", "elementary", "raspbian"})
                if (s.native == Format::None && ids.find(std::string(" ") + d + " ") != std::string::npos) s.native = Format::Deb;
            if (s.native == Format::None) {
                if (!findExecutable("rpm").empty() && (!findExecutable("dnf").empty() || !findExecutable("zypper").empty())) s.native = Format::Rpm;
                else if (!findExecutable("apt-get").empty()) s.native = Format::Deb;
            }
        }
        s.atomic = ::access("/run/ostree-booted", F_OK) == 0;
        s.flatpak = !findExecutable("flatpak").empty();
        s.dnf = !findExecutable("dnf").empty();
        s.zypper = !findExecutable("zypper").empty();
        s.yum = !findExecutable("yum").empty();
        s.apt = !findExecutable("apt").empty() || !findExecutable("apt-get").empty();
        s.pkcon = !findExecutable("pkcon").empty();
        // sudo for an administrator (wheel, sudo, admin); pkexec (the polkit prompt) otherwise
        if (::geteuid() == 0) {
            s.root = "";
        } else {
            bool admin = false;
            gid_t groups[256];
            const int n = ::getgroups(256, groups);
            for (int i = 0; i < n && !admin; ++i)
                if (const struct group *g = ::getgrgid(groups[i]))
                    admin = std::strcmp(g->gr_name, "wheel") == 0 || std::strcmp(g->gr_name, "sudo") == 0 || std::strcmp(g->gr_name, "admin") == 0;
            const bool sudo = !findExecutable("sudo").empty(), pkexec = !findExecutable("pkexec").empty();
            s.root = sudo && (admin || !pkexec) ? "sudo" : pkexec ? "pkexec" : "sudo";
        }
        return s;
    }();
    return s;
}

Packages::Format Packages::systemFormat() { return system().native; }
bool Packages::atomic() { return system().atomic; }
bool Packages::flatpakAvailable() { return system().flatpak; }

std::string Packages::machineArch() {
    static const std::string m = [] {
        struct utsname u{};
        return ::uname(&u) == 0 ? std::string(u.machine) : std::string("x86_64");
    }();
    return m;
}

const char *Packages::formatName(Format f) {
    switch (f) {
    case Format::Rpm: return "RPM";
    case Format::Deb: return "Debian";
    case Format::FlatpakRef: case Format::FlatpakRepo: case Format::FlatpakBundle: return "Flatpak";
    case Format::None: break;
    }
    return "no";
}

std::string Packages::systemName() {
    static const std::string n = [] {
        if (const char *forced = std::getenv("STILLWATER_PKG_SYSTEM_NAME"); forced && *forced) return std::string(forced);
        auto os = osRelease();
        return os["NAME"].empty() ? std::string("This system") : os["NAME"];
    }();
    return n;
}

bool Packages::Info::installable() const {
    return read && format != Format::None && note.empty() && !installCommand(*this).empty();
}

// ── Commands for the terminal ──

std::string Packages::installCommand(const Info &info) { return installCommand(info, system()); }
std::string Packages::removeCommand(const Info &info) { return removeCommand(info, system()); }

std::string Packages::installCommand(const Info &info, const System &sys) {
    if (!info.read) return {};
    const std::string file = shellQuote("./" + fs::path(info.source).filename().string());
    const std::string root = sys.root.empty() ? "" : sys.root + " ";
    switch (info.format) {
    case Format::Rpm:
        if (sys.native != Format::Rpm || info.sourcePackage || !info.archOk) return {};
        if (sys.atomic) return root + "rpm-ostree install " + file;
        if (sys.dnf) return root + "dnf install " + file;
        if (sys.zypper) return root + "zypper install " + file;
        if (sys.yum) return root + "yum install " + file;
        if (sys.pkcon) return "pkcon install-local " + file;
        return {};
    case Format::Deb:
        if (sys.native != Format::Deb || !info.archOk) return {};
        if (sys.apt) return root + "apt install " + file;
        if (sys.pkcon) return "pkcon install-local " + file;
        return {};
    case Format::FlatpakRef:
        return sys.flatpak ? "flatpak install --from " + file : std::string();
    case Format::FlatpakBundle:
        return sys.flatpak ? "flatpak install --bundle " + file : std::string();
    case Format::FlatpakRepo: {
        if (!sys.flatpak) return {};
        std::string name;
        for (char c : lower(fs::path(info.source).stem().string()))
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') name += c;
        if (name.empty()) name = "remote";
        return "flatpak remote-add --if-not-exists --from " + shellQuote(name) + " " + file;
    }
    case Format::None: break;
    }
    return {};
}

std::string Packages::removeCommand(const Info &info, const System &sys) {
    if (!info.installed) return {};
    const std::string root = sys.root.empty() ? "" : sys.root + " ";
    switch (info.format) {
    case Format::Rpm:
        if (sys.atomic) return root + "rpm-ostree uninstall " + shellQuote(info.name);
        if (sys.dnf) return root + "dnf remove " + shellQuote(info.name);
        if (sys.zypper) return root + "zypper remove " + shellQuote(info.name);
        if (sys.yum) return root + "yum remove " + shellQuote(info.name);
        if (sys.pkcon) return "pkcon remove " + shellQuote(info.name);
        return {};
    case Format::Deb:
        if (sys.apt) return root + "apt remove " + shellQuote(info.name);
        if (sys.pkcon) return "pkcon remove " + shellQuote(info.name);
        return {};
    case Format::FlatpakRef: case Format::FlatpakBundle:
        if (!sys.flatpak || info.id.empty()) return {};
        return "flatpak uninstall " + shellQuote(info.id + (info.branch.empty() ? "" : "//" + info.branch));
    case Format::FlatpakRepo:
        return sys.flatpak && !info.installedVersion.empty() ? "flatpak remote-delete " + shellQuote(info.installedVersion) : std::string();
    case Format::None: break;
    }
    return {};
}

// ── Parsers ──

bool Packages::parseRpmQuery(const std::string &out, Info &info, std::string *evr) {
    auto ls = splitLines(out);
    if (ls.size() < 11) return false;
    info.read = true;
    info.name = ls[0];
    info.version = ls[1];
    if (evr) *evr = ls[2];
    info.arch = ls[3];
    info.summary = ls[4];
    info.homepage = ls[5] == "(none)" ? "" : ls[5];
    info.size = sizeText(std::atoll(ls[6].c_str()));
    info.license = ls[7] == "(none)" ? "" : ls[7];
    info.vendor = ls[8] == "(none)" ? "" : ls[8];
    info.built = dateOf(std::atoll(ls[9].c_str()));
    if (ls[10] == "(none)") info.sourcePackage = true;
    info.description.clear();
    for (size_t i = 11; i < ls.size(); ++i) info.description += (i > 11 ? "\n" : "") + ls[i];
    info.description = trim(info.description);
    return !info.name.empty();
}

// rpm -Kv: "Header V4 RSA/SHA256 Signature, key ID be1229cf: NOKEY" (rpm 4), "… signature, key fingerprint: …: OK" (rpm 6);
// digests "Payload SHA256 digest: OK"
void Packages::parseRpmSignature(const std::string &kv, Info &info) {
    bool any = false, good = false, nokey = false, bad = false;
    for (const auto &raw : splitLines(kv)) {
        const std::string l = trim(raw);
        const size_t colon = l.rfind(": ");
        if (colon == std::string::npos) continue;
        const std::string status = trim(l.substr(colon + 2));
        const std::string low = lower(l);
        const bool sig = low.find("signature") != std::string::npos;
        const bool digest = low.find("digest") != std::string::npos;
        if (!sig && !digest) continue;
        if (status.rfind("BAD", 0) == 0) bad = true;
        if (!sig) continue;
        any = true;
        if (status == "OK") good = true;
        else if (status.rfind("NOKEY", 0) == 0 || status.rfind("NOTTRUSTED", 0) == 0 || status.rfind("NOTFOUND", 0) == 0) nokey = true;
        // The key: hex after "key ID " or "key fingerprint: "
        for (const char *mark : {"key id ", "key fingerprint: ", "key "}) {
            const size_t at = low.find(mark);
            if (at == std::string::npos) continue;
            size_t p = at + std::strlen(mark), e = p;
            while (e < l.size() && std::isxdigit(static_cast<unsigned char>(l[e]))) ++e;
            if (e - p >= 8) { info.sigKey = lower(l.substr(p, e - p)); break; }
        }
    }
    info.sig = bad ? Sig::Bad : !any ? Sig::None : (good && !nokey) ? Sig::Good : nokey ? Sig::NoKey : Sig::Unknown;
}

std::vector<Packages::Script> Packages::parseRpmScripts(const std::string &out) {
    static const std::map<std::string, std::string> names{
        {"preinstall", "Before installing"}, {"postinstall", "After installing"}, {"preuninstall", "Before removing"},
        {"postuninstall", "After removing"}, {"pretrans", "Before the transaction"}, {"posttrans", "After the transaction"},
        {"preuntrans", "Before the removal’s transaction"}, {"postuntrans", "After the removal’s transaction"}, {"verify", "When verified"}};
    std::vector<Script> scripts;
    for (const auto &l : splitLines(out)) {
        // A header: "postinstall scriptlet (using /bin/sh):", "postinstall program: /sbin/ldconfig", "triggerin scriptlet (using /bin/sh) -- foo"
        const size_t sp = l.find(' ');
        if (!l.empty() && std::islower(static_cast<unsigned char>(l[0])) && sp != std::string::npos &&
            (l.compare(sp, 10, " scriptlet") == 0 || l.compare(sp, 9, " program:") == 0)) {
            const std::string w = l.substr(0, sp);
            Script s;
            const auto it = names.find(w);
            s.when = it != names.end() ? it->second : startsWith(w, "trigger") || w.find("filetrigger") != std::string::npos ? "When other packages change" : w;
            s.text = l + "\n";
            if (l.compare(sp, 9, " program:") == 0) s.lines = 1;
            scripts.push_back(std::move(s));
            continue;
        }
        if (scripts.empty()) continue;
        scripts.back().text += l + "\n";
        if (!trim(l).empty()) ++scripts.back().lines;
    }
    std::erase_if(scripts, [](const Script &s) { return s.lines == 0; });
    return scripts;
}

std::vector<Packages::FileEntry> Packages::parseRpmFiles(const std::string &out) {
    std::vector<FileEntry> files;
    for (const auto &l : splitLines(out)) {
        const auto parts = splitOn(l, '\t');
        if (parts.size() < 3 || parts[2].empty() || parts[2][0] != '/') continue;
        FileEntry f;
        f.size = std::atoll(parts[0].c_str());
        f.dir = !parts[1].empty() && parts[1][0] == 'd';
        f.link = !parts[1].empty() && parts[1][0] == 'l';
        f.path = parts[2];
        if (files.size() < kMaxFiles) files.push_back(std::move(f));
    }
    return files;
}

// rpm -q gpg-pubkey --qf "%{VERSION}\t%{SUMMARY}\n": the version is the key's short id (rpm 4) or its fingerprint
// (rpm 6); the summary "gpg(Fedora (43) <fedora-43-primary@fedoraproject.org>)"
std::string Packages::signerFromKeys(const std::string &keysOut, const std::string &keyId) {
    if (keyId.size() < 8) return {};
    const std::string want = lower(keyId);
    for (const auto &l : splitLines(keysOut)) {
        const size_t tab = l.find('\t');
        if (tab == std::string::npos) continue;
        const std::string v = lower(trim(l.substr(0, tab)));
        if (v.size() < 8) continue;
        const bool match = v.size() <= want.size() ? endsWith(want, v) : endsWith(v, want);
        if (!match) continue;
        std::string s = trim(l.substr(tab + 1));
        if (startsWith(s, "gpg(") && endsWith(s, ")")) s = s.substr(4, s.size() - 5);
        if (const size_t lt = s.find(" <"); lt != std::string::npos) s = s.substr(0, lt);
        if (endsWith(s, " public key")) s = s.substr(0, s.size() - 11);
        return trim(s);
    }
    return {};
}

void Packages::parseDebControl(const std::string &control, Info &info) {
    std::string key;
    bool firstDesc = true;
    for (const auto &l : splitLines(control)) {
        if (!l.empty() && (l[0] == ' ' || l[0] == '\t')) {
            if (key != "Description") continue;
            // Policy's wrapping: a line continues the paragraph, " ." breaks it, two spaces keep the line as it is
            const std::string t = trim(l);
            const bool verbatim = l.size() > 1 && l[1] == ' ';
            if (t == ".") info.description += "\n\n";
            else if (firstDesc || info.description.empty() || info.description.back() == '\n') info.description += t;
            else info.description += (verbatim ? "\n" : " ") + t;
            firstDesc = false;
            continue;
        }
        const size_t c = l.find(':');
        if (c == std::string::npos) continue;
        key = l.substr(0, c);
        const std::string v = trim(l.substr(c + 1));
        if (key == "Package") info.name = v;
        else if (key == "Version") info.version = v;
        else if (key == "Architecture") info.arch = v;
        else if (key == "Description") info.summary = v;
        else if (key == "Homepage") info.homepage = v;
        else if (key == "Maintainer") info.vendor = v;
        else if (key == "Installed-Size") info.size = sizeText(std::atoll(v.c_str()) * 1024);
    }
}

std::vector<Packages::ArMember> Packages::arMembers(const std::string &path) {
    std::vector<ArMember> out;
    std::ifstream in(path, std::ios::binary);
    char magic[8];
    if (!in.read(magic, 8) || std::memcmp(magic, "!<arch>\n", 8) != 0) return out;
    uint64_t at = 8;
    for (int n = 0; n < 64; ++n) {
        char h[60];
        in.seekg(std::streamoff(at));
        if (!in.read(h, 60) || h[58] != '`' || h[59] != '\n') break;
        std::string name = trim(std::string(h, 16));
        if (!name.empty() && name.back() == '/') name.pop_back();
        const uint64_t size = std::strtoull(std::string(h + 48, 10).c_str(), nullptr, 10);
        out.push_back({name, at + 60, size});
        at += 60 + size + (size & 1);
    }
    return out;
}

void Packages::parseFlatpakKeyfile(const std::string &text, Info &info) {
    const Ini ini = parseIni(text);
    const std::string g = info.format == Format::FlatpakRepo ? "Flatpak Repo" : "Flatpak Ref";
    if (!ini.count(g)) return;
    auto get = [&](const char *k) { return iniGet(ini, g, k); };
    info.remoteUrl = get("Url");
    if (info.format == Format::FlatpakRepo) {
        info.name = get("Title");
        if (info.name.empty()) info.name = fs::path(info.source).stem().string();
    } else {
        info.id = get("Name");
        info.branch = get("Branch").empty() ? "stable" : get("Branch");
        info.name = get("Title").empty() ? info.id : get("Title");
        info.remoteName = get("SuggestRemoteName");
        info.isRuntime = lower(get("IsRuntime")) == "true";
        info.version = info.branch;
    }
    info.summary = get("Comment");
    info.description = get("Description");
    info.homepage = get("Homepage");
    info.keyIncluded = !get("GPGKey").empty();
    info.read = !info.remoteUrl.empty() && (info.format == Format::FlatpakRepo || !info.id.empty());
}

std::vector<Packages::Permission> Packages::flatpakPermissions(const std::string &metadata) {
    std::vector<Permission> out;
    const Ini ini = parseIni(metadata);
    auto list = [&](const char *k) {
        std::vector<std::string> v;
        for (const auto &x : splitOn(iniGet(ini, "Context", k), ';')) if (!trim(x).empty()) v.push_back(trim(x));
        return v;
    };
    for (const auto &s : list("shared")) if (s == "network") out.push_back({"The network", false});
    for (const auto &s : list("filesystems")) {
        std::string p = s;
        std::string mode;
        if (const size_t c = p.rfind(':'); c != std::string::npos) { mode = p.substr(c + 1); p = p.substr(0, c); }
        if (startsWith(p, "!")) continue;
        std::string t;
        bool notable = true;
        if (p == "host") t = "Every file";
        else if (p == "host-os") t = "The system’s programs";
        else if (p == "host-etc") t = "The system’s settings (/etc)";
        else if (p == "home") t = "Your home folder";
        else if (startsWith(p, "xdg-")) {
            static const std::map<std::string, std::string> xdg{{"xdg-download", "Downloads"}, {"xdg-documents", "Documents"}, {"xdg-pictures", "Pictures"},
                                                                {"xdg-music", "Music"}, {"xdg-videos", "Videos"}, {"xdg-desktop", "Desktop"},
                                                                {"xdg-config", "Your settings folder"}, {"xdg-run", "Session sockets"}};
            const std::string base = p.substr(0, p.find('/'));
            const auto it = xdg.find(base);
            t = it != xdg.end() ? it->second + (p.size() > base.size() ? p.substr(base.size()) : "") : p;
            notable = false;
        } else t = p;
        if (mode == "ro") t += " (read-only)";
        else if (mode == "create") t += " (made if missing)";
        out.push_back({t, notable});
    }
    for (const auto &s : list("sockets")) {
        if (s == "pulseaudio") out.push_back({"Sound", false});
        else if (s == "x11") out.push_back({"X11 (sees other X11 windows)", true});
        else if (s == "session-bus") out.push_back({"Every service in your session", true});
        else if (s == "system-bus") out.push_back({"Every system service", true});
        else if (s == "ssh-auth") out.push_back({"Your SSH keys (the agent)", true});
        else if (s == "gpg-agent") out.push_back({"Your GPG keys (the agent)", true});
        else if (s == "cups") out.push_back({"Printers", false});
        else if (s == "pcsc") out.push_back({"Smart cards", false});
    }
    for (const auto &s : list("devices")) {
        if (s == "all") out.push_back({"Every device (cameras, USB, game pads…)", true});
        else if (s == "kvm") out.push_back({"Virtual machines (KVM)", false});
        else if (s == "input") out.push_back({"Input devices", false});
    }
    for (const char *g : {"Session Bus Policy", "System Bus Policy"}) {
        const auto gi = ini.find(g);
        if (gi == ini.end()) continue;
        for (const auto &[name, how] : gi->second) {
            if (name == "org.freedesktop.Flatpak" && how == "talk") out.push_back({"Runs programs outside its sandbox", true});
            else if (name == "org.freedesktop.secrets" && how == "talk") out.push_back({"Your keyring", true});
        }
    }
    return out;
}

void Packages::parseAppstream(const std::string &xml, Info &info) {
    // A light read: the first <name>, <summary> without a language, the newest <release version>, the description's paragraphs
    auto inner = [&](const std::string &tag, size_t from = 0) -> std::string {
        size_t a = from;
        for (;;) {
            a = xml.find("<" + tag, a);
            if (a == std::string::npos) return {};
            const size_t close = xml.find('>', a);
            if (close == std::string::npos) return {};
            const std::string open = xml.substr(a, close - a);
            const char after = xml[a + 1 + tag.size()];
            if ((after == '>' || after == ' ') && open.find("xml:lang") == std::string::npos) {
                const size_t end = xml.find("</" + tag + ">", close);
                if (end == std::string::npos) return {};
                return xml.substr(close + 1, end - close - 1);
            }
            a = close;
        }
    };
    auto strip = [](std::string s) {
        std::string o;
        bool tag = false;
        for (char c : s) {
            if (c == '<') tag = true;
            else if (c == '>') tag = false;
            else if (!tag) o += c;
        }
        for (const auto &[e, r] : std::vector<std::pair<std::string, std::string>>{{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}})
            for (size_t p; (p = o.find(e)) != std::string::npos;) o.replace(p, e.size(), r);
        return trim(o);
    };
    if (const std::string n = strip(inner("name")); !n.empty()) info.name = n;
    if (const std::string s = strip(inner("summary")); !s.empty()) info.summary = s;
    if (const std::string l = strip(inner("project_license")); !l.empty()) info.license = l;
    if (const std::string d = strip(inner("developer_name")); !d.empty()) info.vendor = d;
    else if (const std::string dev = inner("developer"); !dev.empty()) {
        if (const size_t a = dev.find("<name"); a != std::string::npos) {
            const size_t c = dev.find('>', a), e = dev.find("</name>", a);
            if (c != std::string::npos && e != std::string::npos) info.vendor = strip(dev.substr(c + 1, e - c - 1));
        }
    }
    if (const size_t r = xml.find("<release "); r != std::string::npos) {
        const size_t v = xml.find("version=\"", r), close = xml.find('>', r);
        if (v != std::string::npos && v < close) info.version = xml.substr(v + 9, xml.find('"', v + 9) - v - 9);
    }
    if (const size_t u = xml.find("<url type=\"homepage\">"); u != std::string::npos) {
        const size_t e = xml.find("</url>", u);
        if (e != std::string::npos) info.homepage = strip(xml.substr(u + 20, e - u - 20));
    }
    const std::string d = inner("description");
    if (!d.empty()) {
        std::string text;
        size_t p = 0;
        for (;;) {
            const size_t a = d.find('<', p);
            if (a == std::string::npos) break;
            const size_t c = d.find('>', a);
            if (c == std::string::npos) break;
            const std::string tag = d.substr(a + 1, c - a - 1);
            if ((tag == "p" || tag == "li") ) {
                const size_t e = d.find("</" + tag + ">", c);
                if (e == std::string::npos) break;
                text += (text.empty() ? "" : "\n") + std::string(tag == "li" ? "• " : "") + strip(d.substr(c + 1, e - c - 1));
                p = e;
            } else {
                p = c + 1;
            }
        }
        if (!text.empty()) info.description = text;
    }
}

// A bundle (flatpak build-bundle) is an OSTree static delta superblock: a GVariant whose first child, a{sv}, holds
// "ref", "origin", "runtime-repo", "metadata" (the app's keyfile), "appdata" (gzipped AppStream), "icon-64/128",
// "installed-size" (big-endian), "gpg-keys"
bool Packages::readFlatpakBundle(const std::string &path, Info &info, std::string *iconPng) {
    GError *err = nullptr;
    GMappedFile *mf = g_mapped_file_new(path.c_str(), FALSE, &err);
    if (!mf) { if (err) g_error_free(err); return false; }
    GBytes *bytes = g_mapped_file_get_bytes(mf);
    g_mapped_file_unref(mf);
    bool ok = false;
    GVariant *delta = g_variant_new_from_bytes(G_VARIANT_TYPE("(a{sv}tayay(a{sv}aya(say)sstayay)aya(uayttay)a(yaytt))"), bytes, FALSE);
    g_bytes_unref(bytes);
    g_variant_ref_sink(delta);
    if (GVariant *meta = g_variant_get_child_value(delta, 0)) {
        const char *ref = nullptr;
        if (g_variant_lookup(meta, "ref", "&s", &ref) && ref) {
            const auto parts = splitOn(ref, '/');  // app/org.example.App/x86_64/stable
            if (parts.size() == 4) {
                info.isRuntime = parts[0] == "runtime";
                info.id = parts[1];
                info.arch = parts[2];
                info.branch = parts[3];
                info.name = info.id;
                info.version = info.branch;
                ok = !info.id.empty();
            }
        }
        const char *s = nullptr;
        if (g_variant_lookup(meta, "origin", "&s", &s) && s) info.remoteUrl = s;
        guint64 size = 0;
        if (g_variant_lookup(meta, "installed-size", "t", &size)) info.size = sizeText(int64_t(GUINT64_FROM_BE(size)));
        if (g_variant_lookup(meta, "metadata", "&s", &s) && s) {
            const Ini ini = parseIni(s);
            const std::string rt = iniGet(ini, "Application", "runtime");
            if (!rt.empty()) info.runtime = rt;
            info.permissions = flatpakPermissions(s);
        }
        if (GVariant *gk = g_variant_lookup_value(meta, "gpg-keys", G_VARIANT_TYPE_BYTESTRING)) {
            info.keyIncluded = g_variant_get_size(gk) > 0;
            g_variant_unref(gk);
        }
        if (GVariant *ad = g_variant_lookup_value(meta, "appdata", G_VARIANT_TYPE_BYTESTRING)) {
            gsize n = 0;
            const auto *z = static_cast<const unsigned char *>(g_variant_get_fixed_array(ad, &n, 1));
            std::string xml;
            z_stream zs{};
            if (n > 0 && inflateInit2(&zs, 16 + MAX_WBITS) == Z_OK) {
                zs.next_in = const_cast<unsigned char *>(z);
                zs.avail_in = uInt(n);
                char buf[16384];
                int rc;
                do {
                    zs.next_out = reinterpret_cast<Bytef *>(buf);
                    zs.avail_out = sizeof buf;
                    rc = inflate(&zs, Z_NO_FLUSH);
                    xml.append(buf, sizeof buf - zs.avail_out);
                } while (rc == Z_OK && xml.size() < (4u << 20));
                inflateEnd(&zs);
            }
            g_variant_unref(ad);
            if (!xml.empty()) parseAppstream(xml, info);
        }
        if (iconPng) {
            for (const char *k : {"icon-128", "icon-64"}) {
                GVariant *ic = g_variant_lookup_value(meta, k, G_VARIANT_TYPE_BYTESTRING);
                if (!ic) continue;
                gsize n = 0;
                const auto *p = static_cast<const char *>(g_variant_get_fixed_array(ic, &n, 1));
                if (n > 8 && std::memcmp(p, "\x89PNG", 4) == 0) iconPng->assign(p, n);
                g_variant_unref(ic);
                if (!iconPng->empty()) break;
            }
        }
        g_variant_unref(meta);
    }
    g_variant_unref(delta);
    info.read = ok;
    return ok;
}

// flatpak list --columns=ref,version,installation: "app/org.example.App/x86_64/stable\t1.2\tsystem"
void Packages::parseFlatpakList(const std::string &out, Info &info) {
    for (const auto &l : splitLines(out)) {
        std::vector<std::string> cols = splitOn(l, '\t');
        if (cols.size() < 2) {
            cols.clear();
            std::istringstream in(l);
            for (std::string w; in >> w;) cols.push_back(w);
        }
        if (cols.empty()) continue;
        const auto ref = splitOn(cols[0], '/');
        if (ref.size() != 4 || ref[1] != info.id) continue;
        if (!info.branch.empty() && ref[3] != info.branch) continue;
        if (!info.arch.empty() && ref[2] != info.arch) continue;
        info.installed = true;
        info.installedVersion = cols.size() >= 3 ? cols[1] : (cols.size() == 2 && cols[1] != "system" && cols[1] != "user" ? cols[1] : "");
        info.installation = cols.size() >= 3 ? cols[2] : (cols.size() == 2 && (cols[1] == "system" || cols[1] == "user") ? cols[1] : "");
        if (info.installedVersion.empty()) info.installedVersion = ref[3];
        // A bundle carries its version (its AppStream release); a reference only its branch
        if (info.format == Format::FlatpakBundle && info.version != info.branch && !info.version.empty()) {
            info.compare = info.version == info.installedVersion ? 0 : arch::naturalLess(info.installedVersion, info.version) ? 1 : -1;
        } else {
            info.compare = 0;
        }
        return;
    }
}

void Packages::classify(Info &info) {
    std::map<std::string, int64_t> dirs;
    info.fileCount = 0;
    for (const auto &f : info.files) {
        if (f.dir) continue;
        ++info.fileCount;
        const std::string &p = f.path;
        const std::string base = fs::path(p).filename().string();
        for (const char *bin : {"/usr/bin/", "/usr/sbin/", "/bin/", "/sbin/", "/usr/local/bin/"})
            if (startsWith(p, bin) && p.find('/', std::strlen(bin)) == std::string::npos) info.commands.push_back(base);
        for (const char *unit : {"/usr/lib/systemd/system/", "/lib/systemd/system/", "/usr/lib/systemd/user/", "/etc/systemd/system/"})
            if (startsWith(p, unit) && (endsWith(base, ".service") || endsWith(base, ".timer") || endsWith(base, ".socket")) &&
                p.find('/', std::strlen(unit)) == std::string::npos)
                info.services.push_back(base + (startsWith(p, "/usr/lib/systemd/user/") ? " (yours)" : ""));
        for (const char *repo : {"/etc/yum.repos.d/", "/etc/zypp/repos.d/", "/etc/apt/sources.list.d/"})
            if (startsWith(p, repo) && std::find(info.sources.begin(), info.sources.end(), p) == info.sources.end()) info.sources.push_back(p);
        // Where most of it goes: the first three levels (/usr/share/code, /opt/google/chrome)
        size_t cut = 0;
        for (int k = 0; k < 3 && cut != std::string::npos; ++k) cut = p.find('/', cut + 1);
        if (cut != std::string::npos) ++dirs[p.substr(0, cut)];
    }
    std::sort(info.commands.begin(), info.commands.end());
    info.commands.erase(std::unique(info.commands.begin(), info.commands.end()), info.commands.end());
    info.mainDir.clear();
    info.mainDirCount = 0;
    for (const auto &[d, n] : dirs)
        if (n > info.mainDirCount && d != "/usr/share/doc" && d != "/usr/share/man" && d != "/usr/share/locale") { info.mainDir = d; info.mainDirCount = n; }
}

// The software sources a script writes: /etc/yum.repos.d/x.repo, /etc/apt/sources.list.d/x.list, zypper's
std::vector<std::string> Packages::sourcesIn(const std::string &script) {
    std::vector<std::string> out;
    for (const char *dir : {"/etc/yum.repos.d/", "/etc/zypp/repos.d/", "/etc/apt/sources.list.d/"}) {
        size_t p = 0;
        while ((p = script.find(dir, p)) != std::string::npos) {
            size_t e = p + std::strlen(dir);
            while (e < script.size() && (std::isalnum(static_cast<unsigned char>(script[e])) || script[e] == '.' || script[e] == '-' || script[e] == '_')) ++e;
            std::string path = script.substr(p, e - p);
            if (endsWith(path, ".repo") || endsWith(path, ".list") || endsWith(path, ".sources")) {
                if (std::find(out.begin(), out.end(), path) == out.end()) out.push_back(path);
            }
            p = e;
        }
    }
    return out;
}

// ── The worker ──

Packages::Info Packages::inspectFile(const std::string &path, bool detailed) { return inspectNow(path, detailed); }

bool Packages::launchApp(const std::string &desktopFile) {
    if (!findExecutable("gio").empty()) return spawnDetached({"gio", "launch", desktopFile});
    return spawnDetached({"gtk-launch", fs::path(desktopFile).filename().string()});
}

bool Packages::launchFlatpak(const std::string &id) { return !id.empty() && spawnDetached({"flatpak", "run", id}); }

Packages::Packages(std::function<void()> wake) {
    sh_->wake = std::move(wake);
    std::thread([sh = sh_] { loop(sh); }).detach();
}

Packages::~Packages() {
    {
        std::lock_guard lk(sh_->mu);
        sh_->stop = true;
        sh_->jobs.clear();
    }
    sh_->cv.notify_all();
}

void Packages::loop(std::shared_ptr<Shared> sh) {
    for (;;) {
        std::function<Result()> job;
        {
            std::unique_lock lk(sh->mu);
            sh->cv.wait(lk, [&] { return sh->stop || !sh->jobs.empty(); });
            if (sh->stop) return;
            job = std::move(sh->jobs.front());
            sh->jobs.pop_front();
        }
        Result r = job();
        std::function<void()> wake;
        {
            std::lock_guard lk(sh->mu);
            if (sh->stop) return;
            sh->done.push_back(std::move(r));
            wake = sh->wake;
        }
        if (wake) wake();
    }
}

void Packages::inspect(const std::string &path, bool detailed) {
    asked_.insert(path);
    if (detailed) askedDetailed_.insert(path);
    {
        std::lock_guard lk(sh_->mu);
        sh_->jobs.push_back([path, detailed] { return Result{path, inspectNow(path, detailed)}; });
    }
    sh_->cv.notify_one();
}

std::vector<Packages::Result> Packages::poll() {
    std::vector<Result> out;
    {
        std::lock_guard lk(sh_->mu);
        out.swap(sh_->done);
    }
    for (auto &r : out) {
        if (r.info.format == Format::None) continue;
        auto it = cache_.find(r.source);
        if (it != cache_.end() && it->second.detailed && !r.info.detailed) {
            // A quick read after a detailed one: its standing is newer, the rest stays
            it->second.installed = r.info.installed;
            it->second.installedVersion = r.info.installedVersion;
            it->second.installation = r.info.installation;
            it->second.compare = r.info.compare;
            it->second.note = r.info.note;
        } else {
            cache_[r.source] = r.info;
        }
    }
    return out;
}

const Packages::Info *Packages::info(const std::string &path) const {
    const auto it = cache_.find(path);
    return it != cache_.end() ? &it->second : nullptr;
}

const Packages::Info *Packages::ask(const std::string &path) {
    if (!cache_.count(path) && !asked_.count(path)) inspect(path);
    return info(path);
}

const Packages::Info *Packages::askDetailed(const std::string &path) {
    if (!askedDetailed_.count(path)) inspect(path, true);
    return info(path);
}

void Packages::forget(const std::string &path) {
    asked_.erase(path);
    askedDetailed_.erase(path);
}

}  // namespace files
