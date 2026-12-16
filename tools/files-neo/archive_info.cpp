#include "archive_info.hpp"

#include "file_ops.hpp"
#include "folder_survey.hpp"
#include "sevenzip.hpp"
#include "spawn.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace files::arch {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool endsWith(const std::string &s, const std::string &e) { return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }
std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
std::string nameOf(const std::string &p) { return fs::path(p).filename().string(); }
std::string folderOf(const std::string &p) {
    std::string d = fs::path(p).parent_path().string();
    return d.empty() ? "." : d;
}
int64_t fileBytes(const std::string &p) {
    struct stat st;
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) ? int64_t(st.st_size) : -1;
}
bool isDir(const std::string &p) {
    struct stat st;
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool isPicture(const std::string &name) {
    const std::string l = lower(name);
    for (const char *e : {".jpg", ".jpeg", ".png", ".webp", ".gif", ".bmp", ".avif", ".jxl"})
        if (endsWith(l, e)) return true;
    return false;
}

std::string xmlText(std::string s) {
    static const std::pair<const char *, const char *> ents[] = {{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&#39;", "'"}, {"&amp;", "&"}};
    for (const auto &[from, to] : ents) {
        for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += std::strlen(to)) s.replace(at, std::strlen(from), to);
    }
    return trim(s);
}

std::string tag(const std::string &xml, const char *name) {
    const std::string open = std::string("<") + name + ">", close = std::string("</") + name + ">";
    const size_t a = xml.find(open);
    if (a == std::string::npos) return {};
    const size_t b = xml.find(close, a + open.size());
    if (b == std::string::npos) return {};
    return xmlText(xml.substr(a + open.size(), b - a - open.size()));
}

const char *monthName(int m) {
    static const char *const k[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    return m >= 1 && m <= 12 ? k[m - 1] : "";
}

// GNU tar's listing of a compressed tarball (7-Zip sees one file in it, the tar)
bool listTar(const std::string &path, std::vector<Item> *out, std::string *err) {
    std::string text, e;
    const int rc = runWait({"tar", "-tv", "--full-time", "--numeric-owner", "--quoting-style=literal", "-f", path}, &text, nullptr, &e);
    if (rc != 0 && text.empty()) {
        *err = trim(e.substr(0, e.find('\n')));
        return false;
    }
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        Item it;
        if (parseTarLine(line, &it)) out->push_back(std::move(it));
    }
    return true;
}

// The passwords' turn when only the contents are encrypted: `7z t` on the smallest such file
int findContentPassword(const std::string &sz, const std::string &path, const std::vector<sevenzip::Entry> &entries,
                        const std::vector<std::string> &passwords) {
    const sevenzip::Entry *smallest = nullptr;
    for (const auto &e : entries)
        if (e.encrypted && !e.isDir && (!smallest || e.size < smallest->size)) smallest = &e;
    if (!smallest) return -1;
    for (size_t i = 0; i < passwords.size(); ++i) {
        std::string err;
        const int code = sevenzip::run(sz, {"t", "-spd", "-bsp0", "-bso0", "--", path, smallest->path}, passwords[i], -1, &err);
        if (sevenzip::succeeded(code)) return int(i);
    }
    return -1;
}

void findChecksum(const std::string &path, Checksum *out) {
    const std::string dir = folderOf(path), name = nameOf(path);
    std::vector<std::pair<std::string, bool>> files;  // path, its own (a bare hash counts)
    for (const char *e : {".sha256", ".sha256sum", ".sha512", ".sha512sum", ".sha1", ".sha1sum", ".md5", ".md5sum", ".DIGEST", ".asc.sha256"})
        files.push_back({path + e, true});
    for (const char *f : {"SHA256SUMS", "SHA256SUMS.txt", "sha256sums.txt", "sha256sum.txt", "SHA512SUMS", "sha512sums.txt", "SHA1SUMS",
                          "MD5SUMS", "md5sums.txt", "CHECKSUMS", "checksums.txt", "CHECKSUM", "SHASUMS256.txt"})
        files.push_back({dir + "/" + f, false});
    for (const auto &[file, own] : files) {
        if (fileBytes(file) < 0 || fileBytes(file) > (1 << 20)) continue;
        std::ifstream f(file);
        std::string line, hex, algo;
        bool found = false;
        int lines = 0;
        std::string bare;
        while (std::getline(f, line) && !found) {
            ++lines;
            if (parseChecksumLine(line, name, &hex, &algo)) found = true;
            else if (own && bare.empty()) {
                const std::string t = trim(line);
                std::string first = t.substr(0, t.find_first_of(" \t"));
                if ((first.size() == 32 || first.size() == 40 || first.size() == 64 || first.size() == 128)
                    && std::all_of(first.begin(), first.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); }))
                    bare = first;
            }
        }
        if (!found && own && !bare.empty()) {
            hex = bare;
            algo = bare.size() == 32 ? "MD5" : bare.size() == 40 ? "SHA-1" : bare.size() == 64 ? "SHA-256" : "SHA-512";
            found = true;
        }
        if (found) {
            out->file = file;
            out->want = lower(hex);
            out->algo = algo;
            out->state = Checksum::Checking;
            return;
        }
        if (own && lines > 0) {
            out->file = file;
            out->state = Checksum::NotListed;
        }
    }
}

std::string uniqueFolder(const std::string &dir, const std::string &name) { return ops::freeName(dir, name, false); }

// The files at base/<item path> with the same sizes: how many of the archive's files are there
int64_t presentUnder(const std::string &base, const Info &in, const std::string &prefix) {
    int64_t have = 0, checked = 0;
    for (const auto &it : in.items) {
        if (it.isDir) continue;
        if (++checked > 20000) break;  // a huge one: the first 20,000 say enough
        struct stat st;
        const std::string p = base + "/" + prefix + it.path;
        if (::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (it.size < 0 || int64_t(st.st_size) == it.size)) ++have;
    }
    return have;
}

}  // namespace

bool naturalLess(const std::string &a, const std::string &b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const unsigned char ca = static_cast<unsigned char>(a[i]), cb = static_cast<unsigned char>(b[j]);
        if (std::isdigit(ca) && std::isdigit(cb)) {
            size_t ie = i, je = j;
            while (ie < a.size() && std::isdigit(static_cast<unsigned char>(a[ie]))) ++ie;
            while (je < b.size() && std::isdigit(static_cast<unsigned char>(b[je]))) ++je;
            std::string na = a.substr(i, ie - i), nb = b.substr(j, je - j);
            na.erase(0, std::min(na.find_first_not_of('0'), na.size()));
            nb.erase(0, std::min(nb.find_first_not_of('0'), nb.size()));
            if (na.size() != nb.size()) return na.size() < nb.size();
            if (na != nb) return na < nb;
            i = ie;
            j = je;
            continue;
        }
        const int la = std::tolower(ca), lb = std::tolower(cb);
        if (la != lb) return la < lb;
        ++i;
        ++j;
    }
    return a.size() - i < b.size() - j;
}

bool isComicName(const std::string &path) {
    const std::string l = lower(path);
    return endsWith(l, ".cbz") || endsWith(l, ".cbr") || endsWith(l, ".cb7") || endsWith(l, ".cbt");
}

bool isArchiveName(const std::string &path) {
    static const char *const suffixes[] = {".zip", ".7z", ".rar", ".tar", ".tgz", ".tbz", ".tbz2", ".txz", ".tzst",
                                           ".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lz", ".tar.lzma",
                                           ".iso", ".cbz", ".cbr", ".cb7", ".cbt", ".7z.001", ".zip.001", ".tar.001"};
    const std::string l = lower(nameOf(path));
    for (const char *s : suffixes)
        if (l.size() > std::strlen(s) && endsWith(l, s)) {
            // .partN.rar: only the first part is the archive
            static const std::regex part(R"(\.part0*([0-9]+)\.rar$)");
            std::smatch m;
            if (std::regex_search(l, m, part)) return std::stoi(m[1]) == 1;
            return true;
        }
    return false;
}

std::string stemOf(const std::string &path) {
    std::string name = nameOf(path);
    const std::string l = lower(name);
    for (const char *s : {".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lzma", ".tar.lz", ".7z.001", ".zip.001", ".tar.001"}) {
        if (endsWith(l, s) && l.size() > std::strlen(s)) return name.substr(0, name.size() - std::strlen(s));
    }
    static const std::regex part(R"(\.part0*1\.rar$)", std::regex::icase);
    std::smatch m;
    if (std::regex_search(name, m, part)) return name.substr(0, size_t(m.position(0)));
    const size_t dot = name.rfind('.');
    return dot != std::string::npos && dot > 0 ? name.substr(0, dot) : name;
}

std::string formatName(const std::string &type, const std::string &innerType, bool comic) {
    const std::string t = lower(type);
    std::string base;
    if (t == "zip") base = "ZIP";
    else if (t == "7z") base = "7-Zip";
    else if (t.rfind("rar", 0) == 0) base = "RAR";
    else if (t == "tar") base = "tar";
    else if (t == "iso" || t == "udf") return "Disc image (" + std::string(t == "iso" ? "ISO" : "UDF") + ")";
    else if (t == "split") base = "Split";
    else if (!t.empty()) base = type;
    if (comic) return "Comic book" + (base.empty() ? std::string() : " (" + base + ")");
    if (!innerType.empty()) return "tar, " + innerType;
    return base.empty() ? std::string("Archive") : base + " archive";
}

std::vector<std::string> volumeParts(const std::string &path, std::vector<std::string> *missing) {
    std::vector<std::string> parts;
    const std::string dir = folderOf(path), name = nameOf(path);
    std::smatch m;
    static const std::regex numbered(R"(^(.*\.)([0-9]{3})$)");
    static const std::regex rarPart(R"(^(.*\.part)([0-9]+)(\.rar)$)", std::regex::icase);
    auto walk = [&](const std::string &head, int width, const std::string &tail, int first) {
        int last = 0;
        std::map<int, std::string> found;
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            const std::string n = it->path().filename().string();
            if (n.size() <= head.size() + tail.size() || n.compare(0, head.size(), head) != 0 || !endsWith(lower(n), lower(tail))) continue;
            const std::string mid = n.substr(head.size(), n.size() - head.size() - tail.size());
            if (mid.empty() || !std::all_of(mid.begin(), mid.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) continue;
            const int k = std::atoi(mid.c_str());
            found[k] = it->path().string();
            last = std::max(last, k);
        }
        for (int k = first; k <= last; ++k) {
            if (found.count(k)) parts.push_back(found[k]);
            else if (missing) {
                std::string num = std::to_string(k);
                while (int(num.size()) < width) num = "0" + num;
                missing->push_back(head + num + tail);
            }
        }
    };
    if (std::regex_match(name, m, numbered)) {
        walk(m[1], 3, "", 1);
    } else if (std::regex_match(name, m, rarPart)) {
        walk(m[1], int(m[2].length()), m[3], 1);
    } else if (endsWith(lower(name), ".zip") && fileBytes(dir + "/" + name.substr(0, name.size() - 4) + ".z01") >= 0) {
        walk(name.substr(0, name.size() - 3) + "z", 2, "", 1);
        parts.push_back(path);  // the .zip is the last part
    }
    if (parts.size() <= 1 && (!missing || missing->empty())) return {};
    return parts;
}

bool parseChecksumLine(const std::string &raw, const std::string &name, std::string *hex, std::string *algo) {
    const std::string line = trim(raw);
    if (line.empty() || line[0] == '#') return false;
    auto algoOf = [](size_t n) { return n == 32 ? "MD5" : n == 40 ? "SHA-1" : n == 64 ? "SHA-256" : n == 128 ? "SHA-512" : ""; };
    auto isHex = [](const std::string &s) { return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); }); };
    // BSD: "SHA256 (name) = hex"
    if (const size_t open = line.find(" ("), close = line.rfind(") = "); open != std::string::npos && close != std::string::npos && close > open) {
        const std::string n = line.substr(open + 2, close - open - 2), h = trim(line.substr(close + 4));
        if (n == name && isHex(h) && *algoOf(h.size())) { *hex = lower(h); *algo = algoOf(h.size()); return true; }
        return false;
    }
    // GNU: "hex  name" or "hex *name"
    const size_t sp = line.find_first_of(" \t");
    if (sp == std::string::npos) return false;
    const std::string h = line.substr(0, sp);
    std::string n = trim(line.substr(sp));
    if (!n.empty() && (n[0] == '*' || n[0] == ' ')) n.erase(0, 1);
    if (n.rfind("./", 0) == 0) n.erase(0, 2);
    if (nameOf(n) != name || !isHex(h) || !*algoOf(h.size())) return false;
    *hex = lower(h);
    *algo = algoOf(h.size());
    return true;
}

bool parseTarLine(const std::string &line, Item *out) {
    // "-rw-r--r-- 0/0     4 2026-12-14 13:08:35 top/one.txt"
    size_t at = 0;
    std::string f[5];
    for (int k = 0; k < 5; ++k) {
        while (at < line.size() && line[at] == ' ') ++at;
        const size_t e = line.find(' ', at);
        if (e == std::string::npos) return false;
        f[k] = line.substr(at, e - at);
        at = e + 1;
    }
    if (f[0].size() < 10 || at >= line.size()) return false;
    // --full-time's fraction drops its trailing zeros and pads with spaces ("13:28:00.059572  name"):
    // those spaces aren't the name's
    if (const size_t dot = f[4].find('.'); dot != std::string::npos)
        for (size_t pad = f[4].size(); pad < dot + 8 && at < line.size() && line[at] == ' '; ++pad) ++at;
    std::string name = line.substr(at);
    const char type = f[0][0];
    if (type == 'l') name = name.substr(0, name.find(" -> "));
    if (type == 'h') name = name.substr(0, name.find(" link to "));
    Item it;
    it.arch = name;
    it.isDir = type == 'd';
    it.size = it.isDir ? 0 : (f[2].find(',') != std::string::npos ? 0 : std::atoll(f[2].c_str()));
    std::tm tm{};
    if (std::sscanf((f[3] + " " + f[4]).c_str(), "%d-%d-%d %d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) >= 5) {
        tm.tm_year -= 1900;
        tm.tm_mon -= 1;
        tm.tm_isdst = -1;
        it.mtime = int64_t(std::mktime(&tm));
    }
    *out = std::move(it);
    return true;
}

void parseComicInfo(const std::string &xml, ComicInfo *out) {
    out->series = tag(xml, "Series");
    out->number = tag(xml, "Number");
    out->title = tag(xml, "Title");
    out->writer = tag(xml, "Writer");
    out->artist = tag(xml, "Penciller");
    if (out->artist.empty()) out->artist = tag(xml, "Artist");
    out->summary = tag(xml, "Summary");
    const std::string year = tag(xml, "Year"), month = tag(xml, "Month");
    if (!year.empty()) out->published = (month.empty() ? std::string() : std::string(monthName(std::atoi(month.c_str()))) + " ") + year;
}

Info read(const std::string &path, const std::vector<std::string> &passwords, bool typed) {
    Info in;
    in.probed = true;
    in.stem = stemOf(path);
    in.comic = isComicName(path);
    in.fileSize = std::max<int64_t>(0, fileBytes(path));
    in.parts = volumeParts(path, &in.missing);
    if (!in.parts.empty()) {
        in.fileSize = 0;
        for (const auto &p : in.parts) in.fileSize += std::max<int64_t>(0, fileBytes(p));
    }
    findChecksum(path, &in.checksum);

    const std::string sz = sevenzip::find();
    if (sz.empty()) {
        in.error = "7-Zip isn’t installed (the 7zip package): Files reads archives with it.";
        return in;
    }
    sevenzip::Listing l = sevenzip::list(sz, path, {});
    if (sevenzip::isPasswordError(l.err)) {
        in.namesEncrypted = in.contentEncrypted = true;
        bool found = false;
        for (size_t i = 0; i < passwords.size() && !found; ++i) {
            sevenzip::Listing attempt = sevenzip::list(sz, path, passwords[i]);
            if (sevenzip::isPasswordError(attempt.err)) continue;
            l = std::move(attempt);
            in.password = passwords[i];
            in.passwordUsed = int(i);
            found = true;
        }
        if (!found) {
            in.needsPassword = true;
            in.wrongPassword = typed;
            in.type = "7z";
            const std::string ln = lower(nameOf(path));
            if (endsWith(ln, ".rar") || endsWith(ln, ".cbr")) in.type = "Rar5";
            in.format = formatName(in.type, {}, in.comic);
            return in;
        }
    }
    if (!sevenzip::succeeded(l.code) && l.entries.empty()) {
        const std::string why = sevenzip::reason(l.err);
        if (why.find("Missing volume") != std::string::npos || why.find("Unexpected end") != std::string::npos)
            in.volumeError = "A part is missing: " + why;
        if (why.find("Can not open the file as archive") != std::string::npos || why.find("Cannot open the file as archive") != std::string::npos)
            in.error = "Files can’t read this archive: it’s damaged, or a kind 7-Zip doesn’t know.";
        else
            in.error = why.empty() ? "7-Zip couldn’t read this archive." : why;
        return in;
    }
    if (const std::string why = sevenzip::reason(l.err); why.find("Missing volume") != std::string::npos || why.find("Unexpected end") != std::string::npos)
        in.volumeError = "A part is missing: " + why;

    auto prop = [&](const char *k) { auto it = l.props.find(k); return it == l.props.end() ? std::string() : it->second; };
    in.type = prop("Type");
    in.comment = prop("Comment");
    in.solid = prop("Solid") == "+";
    in.method = prop("Method");

    std::string innerType;
    std::vector<Item> raw;
    if (sevenzip::isCompressedTar(l)) {
        std::string err;
        if (listTar(path, &raw, &err)) {
            in.compressedTar = true;
            innerType = in.type;
            in.method = in.type;
        }
    }
    if (!in.compressedTar) {
        for (const auto &e : l.entries) {
            Item it;
            it.arch = e.path;
            it.isDir = e.isDir;
            it.size = e.isDir ? 0 : e.size;
            it.packed = e.packed;
            it.mtime = e.mtime / 1000;
            it.encrypted = e.encrypted;
            if (it.encrypted && !in.namesEncrypted) in.contentEncrypted = true;
            if (in.method.empty() && !e.isDir && !e.method.empty()) in.method = e.method;
            raw.push_back(std::move(it));
        }
        if (in.contentEncrypted && !in.namesEncrypted) {
            const int k = findContentPassword(sz, path, l.entries, passwords);
            if (k >= 0) {
                in.password = passwords[size_t(k)];
                in.passwordUsed = k;
            } else if (typed) {
                in.wrongPassword = true;
            }
        }
    }
    in.format = formatName(in.type, innerType, in.comic);

    // The items, at their paths; names that climb out set aside; folders the files imply added
    std::set<std::string> have;
    for (auto &it : raw) {
        if (sevenzip::unsafeName(it.arch)) {
            if (in.unsafe.size() < 5) in.unsafe.push_back(it.arch);
            ++in.unsafeCount;
            continue;
        }
        std::string p = sevenzip::pathFor(it.arch);
        if (p.empty()) continue;
        p.erase(0, 1);
        if (have.count(p)) continue;
        if (in.items.size() >= kMaxItems) { in.truncated = true; break; }
        for (size_t s = p.find('/'); s != std::string::npos; s = p.find('/', s + 1)) {
            const std::string parent = p.substr(0, s);
            if (have.insert(parent).second) {
                Item d;
                d.path = d.arch = parent;
                d.isDir = d.implied = true;
                d.size = 0;
                d.mtime = it.mtime;
                in.items.push_back(std::move(d));
            }
        }
        have.insert(p);
        it.path = p;
        in.items.push_back(std::move(it));
    }
    std::vector<std::pair<int64_t, int>> sizes;
    for (int i = 0; i < int(in.items.size()); ++i) {
        const Item &it = in.items[size_t(i)];
        const size_t slash = it.path.rfind('/');
        in.children[slash == std::string::npos ? std::string() : it.path.substr(0, slash)].push_back(i);
        if (it.isDir) { ++in.folders; continue; }
        ++in.files;
        in.unpacked += std::max<int64_t>(0, it.size);
        in.newest = std::max(in.newest, it.mtime);
        in.kindBytes[survey::kindOf(nameOf(it.path))] += std::max<int64_t>(0, it.size);
        sizes.push_back({it.size, i});
    }
    for (auto &[dir, kids] : in.children) {
        std::sort(kids.begin(), kids.end(), [&](int a, int b) {
            const Item &x = in.items[size_t(a)], &y = in.items[size_t(b)];
            if (x.isDir != y.isDir) return x.isDir;
            return naturalLess(nameOf(x.path), nameOf(y.path));
        });
    }
    std::sort(sizes.begin(), sizes.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    for (size_t i = 0; i < sizes.size() && i < 5; ++i) in.largest.push_back(sizes[i].second);

    const auto &top = in.children[""];
    in.topCount = int(top.size());
    if (top.size() == 1 && in.items[size_t(top[0])].isDir) in.oneFolder = in.items[size_t(top[0])].path;
    const std::string dir = folderOf(path);
    if (in.oneFolder.empty()) in.extractInto = uniqueFolder(dir, in.stem.empty() ? "Extracted" : in.stem);

    // Extracted already: a folder beside it with its files (by name and size)
    if (in.files > 0) {
        std::vector<std::pair<std::string, std::string>> bases;  // folder, prefix inside it
        if (!in.oneFolder.empty() && isDir(dir + "/" + in.oneFolder)) bases.push_back({dir, ""});
        if (!in.stem.empty() && isDir(dir + "/" + in.stem)) bases.push_back({dir + "/" + in.stem, ""});
        int64_t best = 0;
        std::string bestDir;
        for (const auto &[base, prefix] : bases) {
            const int64_t n = presentUnder(base, in, prefix);
            if (n > best) {
                best = n;
                bestDir = !in.oneFolder.empty() && base == dir ? dir + "/" + in.oneFolder : base;
            }
        }
        if (best > 0) {
            in.extracted = bestDir;
            in.extractedHave = best;
            in.extractedOf = std::min<int64_t>(in.files, 20000);
        }
    }

    // Writable when opened as a folder: what myshell-archive updates in place
    in.writable = (in.type == "zip" || in.type == "7z" || in.type == "tar") && !in.compressedTar && in.parts.empty()
               && ::access(path.c_str(), W_OK) == 0 && ::access(dir.c_str(), W_OK) == 0;

    // Comic books: the pictures in reading order, ComicInfo.xml
    if (in.comic) {
        std::vector<int> pages;
        int infoItem = -1;
        for (int i = 0; i < int(in.items.size()); ++i) {
            const Item &it = in.items[size_t(i)];
            if (it.isDir) continue;
            if (isPicture(it.path) && it.path.find("__MACOSX") == std::string::npos) pages.push_back(i);
            if (lower(nameOf(it.path)) == "comicinfo.xml") infoItem = i;
        }
        std::sort(pages.begin(), pages.end(), [&](int a, int b) { return naturalLess(in.items[size_t(a)].path, in.items[size_t(b)].path); });
        in.comicInfo.pages = std::move(pages);
        if (infoItem >= 0) {
            std::string xml, err;
            if (peek(path, in, in.items[size_t(infoItem)], 256 * 1024, &xml, &err)) {
                auto keep = std::move(in.comicInfo.pages);
                parseComicInfo(xml, &in.comicInfo);
                in.comicInfo.pages = std::move(keep);
            }
        }
    }
    return in;
}

Checksum checksum(const std::string &path, const Checksum &found) {
    Checksum out = found;
    if (found.state != Checksum::Checking) return out;
    const char *tool = found.algo == "MD5" ? "md5sum" : found.algo == "SHA-1" ? "sha1sum" : found.algo == "SHA-512" ? "sha512sum" : "sha256sum";
    std::string text;
    if (runWait({tool, "--", path}, &text) != 0) {
        out.state = Checksum::Failed;
        return out;
    }
    out.got = lower(text.substr(0, text.find_first_of(" \t\n")));
    if (out.got.rfind("\\", 0) == 0) out.got.erase(0, 1);  // a name with a backslash: coreutils escapes the line
    out.state = out.got == out.want ? Checksum::Match : Checksum::Mismatch;
    return out;
}

bool peek(const std::string &path, const Info &info, const Item &item, size_t maxBytes, std::string *out, std::string *err) {
    out->clear();
    if (item.isDir) return false;
    if (item.size > int64_t(maxBytes)) { *err = "too big to peek"; return false; }
    if (info.compressedTar) {
        if (runWait({"tar", "-xOf", path, "--", item.arch}, out) != 0 && out->empty()) { *err = "tar couldn’t read it"; return false; }
        if (out->size() > maxBytes) out->resize(maxBytes);
        return true;
    }
    const std::string sz = sevenzip::find();
    if (sz.empty()) { *err = "no 7-Zip"; return false; }
    const int fd = ::memfd_create("peek", MFD_CLOEXEC);
    if (fd < 0) { *err = "memfd"; return false; }
    std::string e;
    const int code = sevenzip::run(sz, {"e", "-so", "-spd", "-bsp0", "--", path, item.arch}, info.password, fd, &e);
    struct stat st;
    if (sevenzip::succeeded(code) && ::fstat(fd, &st) == 0) {
        out->resize(std::min<size_t>(size_t(st.st_size), maxBytes));
        if (::pread(fd, out->data(), out->size(), 0) != ssize_t(out->size())) out->clear();
    }
    ::close(fd);
    if (!sevenzip::succeeded(code)) {
        *err = sevenzip::isPasswordError(e) ? "needs the password" : sevenzip::reason(e);
        return false;
    }
    return true;
}

TestResult test(const std::string &path, const std::string &password) {
    TestResult r;
    const std::string sz = sevenzip::find();
    if (sz.empty()) { r.message = "7-Zip isn’t installed."; return r; }
    const int fd = ::memfd_create("test", MFD_CLOEXEC);
    std::string err;
    const int code = sevenzip::run(sz, {"t", "-bsp0", "--", path}, password, fd, &err);
    std::string text;
    struct stat st;
    if (fd >= 0 && ::fstat(fd, &st) == 0 && st.st_size > 0) {
        text.resize(size_t(std::min<off_t>(st.st_size, 4 << 20)));
        if (::pread(fd, text.data(), text.size(), 0) != ssize_t(text.size())) text.clear();
    }
    if (fd >= 0) ::close(fd);
    std::istringstream lines(text + "\n" + err);
    std::string line;
    std::set<std::string> seen;
    while (std::getline(lines, line)) {
        line = trim(line);
        if (line.rfind("ERROR:", 0) != 0) continue;
        const size_t sep = line.rfind(" : ");
        if (sep == std::string::npos) continue;
        const std::string name = trim(line.substr(sep + 3));
        if (!name.empty() && seen.insert(name).second && r.bad.size() < 50) r.bad.push_back(name);
    }
    if (code == 0) {
        r.ok = true;
        r.message = "Every file reads back correctly.";
    } else if (sevenzip::isPasswordError(err) || sevenzip::isPasswordError(text)) {
        r.message = "It needs its password to be tested.";
    } else if (!r.bad.empty()) {
        r.message = std::to_string(r.bad.size()) + (r.bad.size() == 1 ? " file is" : " files are") + " damaged.";
    } else {
        const std::string why = sevenzip::reason(err.empty() ? text : err);
        r.message = why.empty() ? "7-Zip found a problem." : why;
    }
    return r;
}

}  // namespace files::arch
