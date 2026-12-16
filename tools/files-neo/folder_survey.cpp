// folder_survey.hpp: one walk under a folder (POSIX *at calls, links never followed), then the
// clean-up groups from its top level.
#include "folder_survey.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <unordered_map>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace files::survey {
namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool endsWith(const std::string &s, const char *suf) {
    const size_t n = std::strlen(suf);
    return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
}

bool isPartial(const std::string &lowerName) {
    for (const char *s : {".part", ".crdownload", ".download", ".partial", ".opdownload", ".!qb"})
        if (endsWith(lowerName, s)) return true;
    return false;
}

bool isPackage(const std::string &lowerName) {
    return endsWith(lowerName, ".rpm") || endsWith(lowerName, ".deb") || endsWith(lowerName, ".flatpakref") || endsWith(lowerName, ".flatpak");
}

// An archive's name without its archive suffix ("blender-4.3.tar.xz" -> "blender-4.3"); "" when it isn't one
std::string archiveStem(const std::string &name) {
    const std::string l = lower(name);
    for (const char *s : {".tar.gz", ".tar.xz", ".tar.bz2", ".tar.zst", ".tgz", ".txz", ".tbz2", ".zip", ".7z", ".rar", ".tar"})
        if (endsWith(l, s) && l.size() > std::strlen(s)) return name.substr(0, name.size() - std::strlen(s));
    return {};
}

int64_t nowSec() { return int64_t(std::time(nullptr)); }

constexpr size_t kMediaMax = 60000;  // photos and videos kept for the dates, at most

// A folder its project makes again (why, for its note); "" when it isn't one. parent: the folder it is in.
std::string rebuildable(int parent, int sub, const char *n) {
    struct stat st{};
    auto in = [&](int fd, const char *f) { return ::fstatat(fd, f, &st, AT_SYMLINK_NOFOLLOW) == 0; };
    const std::string name = n;
    if (name == "node_modules" && in(parent, "package.json")) return "npm packages: package.json beside it";
    if (in(sub, "CACHEDIR.TAG")) return name == "target" ? "Cargo’s build output" : "marked a cache (CACHEDIR.TAG)";
    if (in(sub, "CMakeCache.txt")) return "a CMake build";
    if (in(sub, "meson-info")) return "a Meson build";
    if (name == "__pycache__") return "Python’s compiled files";
    if ((name == ".venv" || name == "venv") && in(sub, "pyvenv.cfg")) return "a Python environment";
    for (const char *k : {".pytest_cache", ".mypy_cache", ".ruff_cache", ".tox", ".next", ".nuxt", ".parcel-cache", ".gradle", ".turbo"})
        if (name == k) return "a tool’s cache";
    return {};
}

constexpr size_t kRebuildMax = 300, kOldBigMax = 300;
constexpr uint64_t kOldBigBytes = uint64_t(100) << 20;

struct Walk {
    const Options &o;
    Result &r;
    std::vector<Entry> &media;
    int64_t now = 0;
    uint64_t seen = 0;
    bool stopped = false;  // cancelled
    std::chrono::steady_clock::time_point lastPost = std::chrono::steady_clock::now();
    std::function<void()> post;
    std::vector<Entry> bigFiles;  // a min-heap by bytes: the largest files at any level
    std::vector<Entry> rebuild;   // folders projects make again (the outermost)
    std::vector<Entry> oldBig;    // big files unused for a year

    bool tick() {
        if ((++seen & 255) == 0) {
            if (o.cancelled && o.cancelled()) { stopped = true; return false; }
            const auto t = std::chrono::steady_clock::now();
            if (post && t - lastPost > std::chrono::milliseconds(120)) {
                lastPost = t;
                post();
            }
        }
        if (seen >= o.maxEntries) { r.truncated = true; return false; }
        return true;
    }

    void noteMedia(const std::string &path, const char *name, const struct stat &st, int kind) {
        if ((kind != Images && kind != Videos) || media.size() >= kMediaMax) return;
        Entry en;
        en.path = path;
        en.name = name;
        en.bytes = uint64_t(st.st_size);
        en.mtime = int64_t(st.st_mtime);
        en.atime = int64_t(st.st_atime);
        en.kind = kind;
        media.push_back(std::move(en));
    }

    // A file at any level: among the largest? big and long unused?
    void noteFile(const std::string &dirPath, const char *name, const struct stat &st, int kind) {
        const uint64_t b = uint64_t(st.st_size);
        auto cmp = [](const Entry &a, const Entry &c) { return a.bytes > c.bytes; };  // min-heap
        const bool heap = b > 0 && (bigFiles.size() < 10 || b > bigFiles.front().bytes);
        const int64_t used = std::max(int64_t(st.st_mtime), int64_t(st.st_atime));
        const bool old = b >= kOldBigBytes && now - used >= 365 * 86400 && oldBig.size() < kOldBigMax;
        if (!heap && !old) return;
        Entry en;
        en.path = dirPath + "/" + name;
        en.name = name;
        en.bytes = b;
        en.mtime = int64_t(st.st_mtime);
        en.atime = int64_t(st.st_atime);
        en.kind = kind;
        if (old) {
            Entry x = en;
            x.note = "last used " + ago(used, now);
            oldBig.push_back(std::move(x));
        }
        if (heap) {
            if (bigFiles.size() >= 10) { std::pop_heap(bigFiles.begin(), bigFiles.end(), cmp); bigFiles.pop_back(); }
            bigFiles.push_back(std::move(en));
            std::push_heap(bigFiles.begin(), bigFiles.end(), cmp);
        }
    }

    // A folder: walked (its bytes), and noted when its project makes it again
    uint64_t folder(int parentFd, const char *n, const std::string &path, const struct stat &st, int depth, bool inBuild,
                    std::vector<Entry> *kidsOut) {
        const int sub = ::openat(parentFd, n, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (sub < 0) return 0;
        std::string why = inBuild || rebuild.size() >= kRebuildMax ? std::string() : rebuildable(parentFd, sub, n);
        const uint64_t bytes = dir(sub, path, depth, inBuild || !why.empty(), kidsOut);
        if (!why.empty() && bytes > 0) {
            Entry en;
            en.path = path;
            en.name = n;
            en.isDir = true;
            en.bytes = bytes;
            en.mtime = int64_t(st.st_mtime);
            en.atime = int64_t(st.st_atime);
            en.note = why;
            rebuild.push_back(std::move(en));
        }
        return bytes;
    }

    // Everything under the folder at fd (closed here, its path dirPath): its bytes, counted into r by kind.
    // kidsOut: its own largest entries (a top-level folder's, for the size map).
    uint64_t dir(int fd, const std::string &dirPath, int depth, bool inBuild = false, std::vector<Entry> *kidsOut = nullptr) {
        DIR *d = ::fdopendir(fd);
        if (!d) { ::close(fd); return 0; }
        uint64_t sum = 0;
        std::vector<Entry> kids;
        while (dirent *e = ::readdir(d)) {
            const char *n = e->d_name;
            if (n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0))) continue;
            if (!tick()) break;
            struct stat st{};
            if (::fstatat(::dirfd(d), n, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
            uint64_t b = 0;
            int k = Other;
            if (S_ISDIR(st.st_mode)) {
                ++r.folders;
                if (depth < 64) b = folder(::dirfd(d), n, dirPath + "/" + n, st, depth + 1, inBuild, nullptr);
                sum += b;
            } else {
                ++r.files;
                if (S_ISREG(st.st_mode)) {
                    b = uint64_t(st.st_size);
                    k = kindOf(n);
                    r.byKind[k] += b;
                    if (o.hidden || n[0] != '.') noteMedia(dirPath + "/" + n, n, st, k);
                    noteFile(dirPath, n, st, k);
                    r.total += b;
                    sum += b;
                }
            }
            if (kidsOut && (o.hidden || n[0] != '.')) {
                Entry en;
                en.name = n;
                en.path = dirPath + "/" + n;
                en.bytes = b;
                en.isDir = S_ISDIR(st.st_mode);
                en.kind = k;
                kids.push_back(std::move(en));
            }
            if (stopped || r.truncated) break;
        }
        ::closedir(d);
        if (kidsOut) {
            const size_t keep = std::min<size_t>(8, kids.size());
            std::partial_sort(kids.begin(), kids.begin() + long(keep), kids.end(), [](const Entry &a, const Entry &b) { return a.bytes > b.bytes; });
            kids.resize(keep);
            *kidsOut = std::move(kids);
        }
        return sum;
    }
};

bool sameContents(const std::string &a, const std::string &b, const std::function<bool()> &cancelled) {
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) return false;
    std::string ba(1 << 16, '\0'), bb(1 << 16, '\0');
    int n = 0;
    while (true) {
        fa.read(ba.data(), std::streamsize(ba.size()));
        fb.read(bb.data(), std::streamsize(bb.size()));
        const auto ga = fa.gcount(), gb = fb.gcount();
        if (ga != gb || std::memcmp(ba.data(), bb.data(), size_t(ga)) != 0) return false;
        if (ga == 0) return true;
        if ((++n & 63) == 0 && cancelled && cancelled()) return false;
    }
}

// Byte-equal copies among files: same size, then the same bytes. The original is the shortest name
// (then the oldest); each copy's note names it (as `label` gives it). false: cancelled.
bool findDuplicates(std::vector<const Entry *> files, const std::function<std::string(const Entry &)> &label,
                    const std::function<bool()> &cancelled, std::vector<Entry> *out) {
    std::map<uint64_t, std::vector<const Entry *>> bySize;
    for (const Entry *e : files)
        if (e->bytes > 0) bySize[e->bytes].push_back(e);
    uint64_t budget = uint64_t(4) << 30;  // bytes compared, at most
    for (auto &[size, v] : bySize) {
        if (v.size() < 2) continue;
        std::sort(v.begin(), v.end(), [](const Entry *a, const Entry *b) {
            return a->name.size() != b->name.size() ? a->name.size() < b->name.size()
                 : a->mtime != b->mtime             ? a->mtime < b->mtime
                                                    : a->path < b->path;
        });
        std::vector<const Entry *> originals;
        for (const Entry *e : v) {
            const Entry *same = nullptr;
            for (const Entry *orig : originals) {
                if (budget < size * 2) break;
                budget -= size * 2;
                if (sameContents(orig->path, e->path, cancelled)) { same = orig; break; }
                if (cancelled && cancelled()) return false;
            }
            if (same) {
                Entry x = *e;
                x.note = "= " + label(*same);
                out->push_back(std::move(x));
            } else {
                originals.push_back(e);
            }
        }
    }
    return true;
}

// ── EXIF: a TIFF structure (inside a JPEG's APP1, or a raw file itself) ──

struct Tiff {
    const unsigned char *p;
    size_t n;
    bool le;
    uint16_t u16(size_t at) const { return at + 2 > n ? 0 : le ? uint16_t(p[at] | p[at + 1] << 8) : uint16_t(p[at] << 8 | p[at + 1]); }
    uint32_t u32(size_t at) const {
        if (at + 4 > n) return 0;
        return le ? uint32_t(p[at]) | uint32_t(p[at + 1]) << 8 | uint32_t(p[at + 2]) << 16 | uint32_t(p[at + 3]) << 24
                  : uint32_t(p[at]) << 24 | uint32_t(p[at + 1]) << 16 | uint32_t(p[at + 2]) << 8 | uint32_t(p[at + 3]);
    }
    // An ASCII entry's text (type 2) at the entry starting at e
    std::string ascii(size_t e) const {
        if (u16(e + 2) != 2) return {};
        const uint32_t count = u32(e + 4);
        if (count == 0 || count > 256) return {};
        const size_t at = count <= 4 ? e + 8 : size_t(u32(e + 8));
        if (at + count > n) return {};
        std::string s(reinterpret_cast<const char *>(p + at), count);
        while (!s.empty() && (s.back() == '\0' || s.back() == ' ')) s.pop_back();
        const size_t z = s.find('\0');
        if (z != std::string::npos) s.resize(z);
        return s;
    }
    // A SHORT or LONG entry's first value
    uint32_t uint(size_t e) const {
        const uint16_t ty = u16(e + 2);
        return ty == 3 ? u16(e + 8) : ty == 4 ? u32(e + 8) : 0;
    }
    // A RATIONAL entry's k-th value (type 5; 10 signed), or a FLOAT/DOUBLE one (11/12: what some
    // software writes instead); 0 when it isn't a number
    double rational(size_t e, uint32_t k = 0) const {
        const uint16_t ty = u16(e + 2);
        if (k >= u32(e + 4)) return 0;
        if (ty == 11) {
            const size_t at = u32(e + 4) == 1 ? e + 8 : size_t(u32(e + 8)) + size_t(k) * 4;
            const uint32_t bits = u32(at);
            float f;
            std::memcpy(&f, &bits, 4);
            return std::isfinite(f) ? double(f) : 0;
        }
        if (ty == 12) {
            const size_t at = size_t(u32(e + 8)) + size_t(k) * 8;
            if (at + 8 > n) return 0;
            const uint64_t bits = le ? uint64_t(u32(at)) | uint64_t(u32(at + 4)) << 32 : uint64_t(u32(at)) << 32 | uint64_t(u32(at + 4));
            double d;
            std::memcpy(&d, &bits, 8);
            return std::isfinite(d) ? d : 0;
        }
        if (ty != 5 && ty != 10) return 0;
        const size_t at = size_t(u32(e + 8)) + size_t(k) * 8;
        if (at + 8 > n) return 0;
        const uint32_t num = u32(at), den = u32(at + 4);
        if (den == 0) return 0;
        return ty == 10 ? double(int32_t(num)) / double(int32_t(den)) : double(num) / double(den);
    }
};

// "2024:05:12 14:30:00" -> a time_t (local); 0 when it isn't one
int64_t exifTime(const std::string &s) {
    int Y, M, D, h, m, sec;
    if (s.size() < 19 || std::sscanf(s.c_str(), "%4d:%2d:%2d %2d:%2d:%2d", &Y, &M, &D, &h, &m, &sec) != 6) return 0;
    if (Y < 1971 || Y > 2200 || M < 1 || M > 12 || D < 1 || D > 31 || h > 23 || m > 59 || sec > 60) return 0;
    struct tm t{};
    t.tm_year = Y - 1900; t.tm_mon = M - 1; t.tm_mday = D; t.tm_hour = h; t.tm_min = m; t.tm_sec = sec; t.tm_isdst = -1;
    const time_t v = std::mktime(&t);
    return v < 0 ? 0 : int64_t(v);
}

bool parseTiff(const unsigned char *p, size_t n, Exif *out) {
    if (n < 8) return false;
    Tiff t{p, n, p[0] == 'I'};
    if (!((p[0] == 'I' && p[1] == 'I') || (p[0] == 'M' && p[1] == 'M')) || t.u16(2) != 42) return false;
    std::string make, model, dateTime, original, latRef, lonRef;
    uint32_t exifIfd = 0, gpsIfd = 0;
    double lat[3] = {}, lon[3] = {};
    bool haveLat = false, haveLon = false;
    enum Which { Ifd0, ExifIfd, GpsIfd };
    auto ifd = [&](uint32_t off, Which which) {
        if (off < 8 || off + 2 > n) return;
        const uint16_t count = t.u16(off);
        for (uint16_t i = 0; i < count && i < 512; ++i) {
            const size_t e = off + 2 + size_t(i) * 12;
            if (e + 12 > n) break;
            const uint16_t tag = t.u16(e);
            if (which == Ifd0) {
                if (tag == 0x010F) make = t.ascii(e);
                else if (tag == 0x0110) model = t.ascii(e);
                else if (tag == 0x0132) dateTime = t.ascii(e);
                else if (tag == 0x0131) out->software = t.ascii(e);
                else if (tag == 0x0112) out->orientation = int(t.uint(e));
                else if (tag == 0x8769) exifIfd = t.u32(e + 8);
                else if (tag == 0x8825) gpsIfd = t.u32(e + 8);
            } else if (which == ExifIfd) {
                if (tag == 0x9003) original = t.ascii(e);
                else if (tag == 0x9004 && original.empty()) original = t.ascii(e);
                else if (tag == 0x829A) out->exposure = t.rational(e);
                else if (tag == 0x829D) out->fnumber = t.rational(e);
                else if (tag == 0x8827) out->iso = int(t.uint(e));
                else if (tag == 0x9209) out->flash = int(t.uint(e));
                else if (tag == 0x920A) out->focal = t.rational(e);
                else if (tag == 0xA405) out->focal35 = double(t.uint(e));
                else if (tag == 0xA434) out->lens = t.ascii(e);
                else if (tag == 0xA002) out->width = int(t.uint(e));
                else if (tag == 0xA003) out->height = int(t.uint(e));
            } else {
                if (tag == 1) latRef = t.ascii(e);
                else if (tag == 3) lonRef = t.ascii(e);
                else if (tag == 2 && t.u32(e + 4) >= 3) { haveLat = true; for (uint32_t k = 0; k < 3; ++k) lat[k] = t.rational(e, k); }
                else if (tag == 4 && t.u32(e + 4) >= 3) { haveLon = true; for (uint32_t k = 0; k < 3; ++k) lon[k] = t.rational(e, k); }
            }
        }
    };
    ifd(t.u32(4), Ifd0);
    if (exifIfd) ifd(exifIfd, ExifIfd);
    if (gpsIfd) ifd(gpsIfd, GpsIfd);
    if (haveLat && haveLon) {
        double la = lat[0] + lat[1] / 60.0 + lat[2] / 3600.0, lo = lon[0] + lon[1] / 60.0 + lon[2] / 3600.0;
        if (latRef == "S") la = -la;
        if (lonRef == "W") lo = -lo;
        // 0,0 is a phone with no fix, not the Gulf of Guinea
        if (la >= -90 && la <= 90 && lo >= -180 && lo <= 180 && (std::abs(la) > 1e-6 || std::abs(lo) > 1e-6)) {
            out->gps = true;
            out->lat = la;
            out->lon = lo;
        }
    }
    if (out->lens == "----" || out->lens == "") out->lens.clear();
    out->taken = exifTime(original);
    if (!out->taken) out->taken = exifTime(dateTime);
    // The camera: its model, with the maker's first word when the model doesn't say it ("D750" -> "NIKON D750")
    std::string cam = model;
    if (!make.empty()) {
        const std::string first = make.substr(0, make.find(' '));
        static const char *const kNamed[] = {"nikon", "sony", "fujifilm", "olympus", "panasonic", "leica", "pentax", "ricoh", "hasselblad", "dji", "gopro", "sigma"};
        const std::string lf = lower(first);
        bool named = false;
        for (const char *k : kNamed) named = named || lf == k;
        if (cam.empty()) cam = make;
        else if (named && lower(cam).rfind(lf, 0) != 0) cam = first + " " + cam;
    }
    out->camera = cam;
    return out->taken != 0 || !out->camera.empty() || out->orientation > 0 || out->width > 0 || out->gps;
}

void sortTop(const std::vector<Entry> &top, Result &r) {
    std::vector<Entry> by = top;
    std::sort(by.begin(), by.end(), [](const Entry &a, const Entry &b) { return a.bytes != b.bytes ? a.bytes > b.bytes : a.name < b.name; });
    if (by.size() > 5) by.resize(5);
    r.largest = std::move(by);
    std::vector<Entry> rec = top;
    std::sort(rec.begin(), rec.end(), [](const Entry &a, const Entry &b) { return a.mtime != b.mtime ? a.mtime > b.mtime : a.name < b.name; });
    if (rec.size() > 5) rec.resize(5);
    r.recent = std::move(rec);
}

}  // namespace

const char *kindName(int k) {
    static const char *const kNames[kKinds] = {"Archives", "Installers", "Videos", "Images", "Audio", "Documents", "Code", "Other"};
    return k >= 0 && k < kKinds ? kNames[k] : "Other";
}

Kind kindOf(const std::string &fileName) {
    static const std::unordered_map<std::string, Kind> kExt = [] {
        std::unordered_map<std::string, Kind> m;
        auto put = [&](Kind k, std::initializer_list<const char *> xs) { for (const char *x : xs) m[x] = k; };
        put(Archives, {"zip", "tar", "gz", "tgz", "xz", "txz", "bz2", "tbz2", "zst", "7z", "rar", "iso", "img", "dmg", "lz", "lzma", "cab"});
        put(Installers, {"rpm", "deb", "appimage", "exe", "msi", "flatpak", "flatpakref", "snap", "run", "swapp", "apk"});
        put(Videos, {"mp4", "mkv", "webm", "avi", "mov", "m4v", "wmv", "flv", "mpg", "mpeg", "3gp", "ogv"});
        put(Images, {"png", "jpg", "jpeg", "gif", "webp", "svg", "bmp", "ico", "tif", "tiff", "heic", "heif", "avif", "jxl",
                     "cr2", "cr3", "nef", "arw", "dng", "raf", "orf", "psd", "xcf", "kra"});
        put(Audio, {"mp3", "wav", "flac", "ogg", "oga", "m4a", "aac", "opus", "wma", "aiff", "aif", "ape", "mid", "midi"});
        put(Documents, {"pdf", "doc", "docx", "odt", "xls", "xlsx", "ods", "ppt", "pptx", "odp", "txt", "md", "rtf", "epub",
                        "csv", "tex", "djvu", "mobi", "pages", "numbers", "key"});
        put(Code, {"c", "cc", "cpp", "cxx", "h", "hh", "hpp", "hxx", "rs", "py", "js", "mjs", "ts", "tsx", "jsx", "go", "java",
                   "kt", "rb", "php", "sh", "bash", "zsh", "json", "toml", "yaml", "yml", "xml", "html", "htm", "css", "scss",
                   "cmake", "o", "so", "a", "wasm", "qml", "lua", "swift", "cs", "sql", "rlib", "d", "pyc", "class", "jar", "map"});
        return m;
    }();
    const size_t dot = fileName.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= fileName.size()) return Other;
    const std::string ext = lower(fileName.substr(dot + 1));
    if (isPartial("." + ext) || ext == "part") return Other;
    const auto it = kExt.find(ext);
    return it == kExt.end() ? Other : it->second;
}

std::string ago(int64_t then, int64_t now) {
    const int64_t d = std::max<int64_t>(0, now - then);
    auto n = [](int64_t v, const char *unit) { return std::to_string(v) + " " + unit + (v == 1 ? "" : "s") + " ago"; };
    if (d < 60) return "just now";
    if (d < 3600) return n(d / 60, "minute");
    if (d < 86400) return n(d / 3600, "hour");
    if (d < 2 * 86400) return "yesterday";
    if (d < 14 * 86400) return n(d / 86400, "day");
    if (d < 60 * 86400) return n(d / (7 * 86400), "week");
    if (d < 730 * 86400) return n(d / (30 * 86400), "month");
    return n(d / (365 * 86400), "year");
}

bool parseExif(const unsigned char *p, size_t n, Exif *out) {
    *out = {};
    if (n >= 4 && (std::memcmp(p, "II*\0", 4) == 0 || std::memcmp(p, "MM\0*", 4) == 0)) return parseTiff(p, n, out);
    if (n < 4 || p[0] != 0xFF || p[1] != 0xD8) return false;
    size_t at = 2;
    while (at + 4 <= n) {
        if (p[at] != 0xFF) return false;
        const unsigned char mk = p[at + 1];
        if (mk == 0xFF) { ++at; continue; }                                    // fill
        if (mk == 0x01 || (mk >= 0xD0 && mk <= 0xD8)) { at += 2; continue; }  // no length
        if (mk == 0xDA || mk == 0xD9) return false;                           // the picture: no EXIF before it
        const size_t len = size_t(p[at + 2]) << 8 | p[at + 3];
        if (len < 2) return false;
        if (mk == 0xE1 && at + 10 <= n && std::memcmp(p + at + 4, "Exif\0\0", 6) == 0) {
            const size_t base = at + 10;
            const size_t end = std::min(n, at + 2 + len);
            return end > base && parseTiff(p + base, end - base, out);
        }
        at += 2 + len;
    }
    return false;
}

bool readExif(const std::string &path, Exif *out, size_t bytes) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    std::string buf(std::clamp<size_t>(bytes, 4096, 1u << 20), '\0');
    const ssize_t got = ::pread(fd, buf.data(), buf.size(), 0);
    ::close(fd);
    return got > 0 && parseExif(reinterpret_cast<const unsigned char *>(buf.data()), size_t(got), out);
}

int64_t dateFromName(const std::string &name) {
    auto dig = [&](size_t i, size_t k, int *v) {
        if (i + k > name.size()) return false;
        int x = 0;
        for (size_t j = i; j < i + k; ++j) {
            if (!std::isdigit(static_cast<unsigned char>(name[j]))) return false;
            x = x * 10 + (name[j] - '0');
        }
        *v = x;
        return true;
    };
    auto sep = [&](size_t i) { return i < name.size() && (name[i] == '-' || name[i] == '_' || name[i] == '.' || name[i] == ' ' || name[i] == 'T' || name[i] == ':'); };
    for (size_t i = 0; i + 8 <= name.size(); ++i) {
        if (i > 0 && std::isdigit(static_cast<unsigned char>(name[i - 1]))) continue;
        int Y = 0, M = 0, D = 0, h = 0, mi = 0, se = 0;
        size_t at = 0;
        if (dig(i, 8, &Y) && !(i + 8 < name.size() && std::isdigit(static_cast<unsigned char>(name[i + 8])))) {   // 20240512
            M = Y / 100 % 100; D = Y % 100; Y /= 10000; at = i + 8;
        } else if (dig(i, 4, &Y) && sep(i + 4) && dig(i + 5, 2, &M) && sep(i + 7) && name[i + 7] == name[i + 4] && dig(i + 8, 2, &D) &&
                   !(i + 10 < name.size() && std::isdigit(static_cast<unsigned char>(name[i + 10])))) {      // 2024-05-12
            at = i + 10;
        } else {
            continue;
        }
        if (Y < 1990 || Y > 2100 || M < 1 || M > 12 || D < 1 || D > 31) continue;
        // a time after it: 143000, 14-30-00, 14.30.00
        if (sep(at)) {
            int t = 0;
            if (dig(at + 1, 6, &t) && !(at + 7 < name.size() && std::isdigit(static_cast<unsigned char>(name[at + 7])))) {
                h = t / 10000; mi = t / 100 % 100; se = t % 100;
            } else if (dig(at + 1, 2, &h) && sep(at + 3) && dig(at + 4, 2, &mi) && sep(at + 6) && dig(at + 7, 2, &se)) {
            } else {
                h = mi = se = 0;
            }
            if (h > 23 || mi > 59 || se > 60) h = mi = se = 0;
        }
        struct tm t{};
        t.tm_year = Y - 1900; t.tm_mon = M - 1; t.tm_mday = D; t.tm_hour = h; t.tm_min = mi; t.tm_sec = se; t.tm_isdst = -1;
        const time_t v = std::mktime(&t);
        if (v > 0) return int64_t(v);
    }
    return 0;
}

bool isScreenshot(const std::string &name) {
    const std::string l = lower(name);
    return l.find("screenshot") != std::string::npos || l.find("screen shot") != std::string::npos ||
           l.find("scrnshot") != std::string::npos || l.find("screen_shot") != std::string::npos;
}

Result run(const std::string &dirPath, const Options &o) {
    Result r;
    r.shallow = o.shallow;
    const int64_t now = o.now ? o.now : nowSec();
    std::vector<Entry> top;
    std::vector<Entry> media;
    Walk w{o, r, media, now, 0, false, std::chrono::steady_clock::now(), {}, {}, {}, {}};
    std::string root = dirPath;  // its path without a trailing slash ("" for /)
    while (!root.empty() && root.back() == '/') root.pop_back();
    std::vector<std::pair<std::string, std::vector<Entry>>> inside;
    w.post = [&] {
        if (!o.progress) return;
        Result partial = r;
        sortTop(top, partial);
        o.progress(partial);
    };

    const int fd = ::open(dirPath.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) { r.done = true; return r; }
    DIR *d = ::fdopendir(fd);
    if (!d) { ::close(fd); r.done = true; return r; }
    while (dirent *e = ::readdir(d)) {
        const std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        if (!o.hidden && n[0] == '.') continue;
        struct stat st{};
        if (::fstatat(::dirfd(d), n.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        Entry en;
        en.name = n;
        en.path = root + "/" + n;
        en.mtime = int64_t(st.st_mtime);
        en.atime = int64_t(st.st_atime);
        en.isDir = S_ISDIR(st.st_mode);
        ++r.topLevel;
        if (en.isDir) {
            ++r.folders;
            if (!o.shallow && !w.stopped && !r.truncated) {
                std::vector<Entry> kids;
                en.bytes = w.folder(::dirfd(d), n.c_str(), en.path, st, 1, false, &kids);
                if (!kids.empty()) inside.emplace_back(en.path, std::move(kids));
            }
        } else {
            ++r.files;
            en.kind = kindOf(n);
            if (S_ISREG(st.st_mode)) {
                en.bytes = uint64_t(st.st_size);
                r.byKind[en.kind] += en.bytes;
                r.total += en.bytes;
                w.noteMedia(en.path, n.c_str(), st, en.kind);
                w.noteFile(root, n.c_str(), st, en.kind);
            }
        }
        top.push_back(std::move(en));
        if (w.stopped) break;
        if (!r.truncated) w.tick();  // the top level is listed whole, past the cap too
        if (w.stopped) break;
    }
    ::closedir(d);
    if (w.stopped) return r;
    sortTop(top, r);

    // ── Is it a downloads folder, or one of photos? By name, or by what lies in it ──
    std::string base;
    {
        std::string a = dirPath;
        while (a.size() > 1 && a.back() == '/') a.pop_back();
        auto same = [&](std::string b) {
            while (b.size() > 1 && b.back() == '/') b.pop_back();
            return !b.empty() && a == b;
        };
        const size_t sl = a.rfind('/');
        base = lower(sl == std::string::npos ? a : a.substr(sl + 1));
        size_t loose = 0, fetched = 0;
        for (const auto &en : top) {
            if (en.isDir) continue;
            ++loose;
            const std::string l = lower(en.name);
            if (en.kind == Installers || en.kind == Archives || isPartial(l)) ++fetched;
        }
        r.downloadsLike = same(o.downloadsDir) || base == "downloads" || (loose >= 10 && fetched * 10 >= loose * 4);
        static const char *const kPhotoNames[] = {"pictures", "photos", "images", "videos", "movies", "camera", "dcim",
                                                  "screenshots", "wallpapers", "camera roll", "photo library"};
        bool byName = same(o.picturesDir) || same(o.videosDir);
        for (const char *k : kPhotoNames) byName = byName || base == k;
        r.media.like = !r.downloadsLike && !media.empty() &&
                       (byName || (media.size() >= 12 && uint64_t(media.size()) * 10 >= r.files * 6));
    }
    auto cancelled = [&] { return o.cancelled && o.cancelled(); };
    std::vector<Group> groups;
    const std::string rootSlash = root + "/";
    auto rel = [&](const Entry &e) { return e.path.rfind(rootSlash, 0) == 0 ? e.path.substr(rootSlash.size()) : e.name; };

    // ── Very large: where the space goes ──
    r.big.like = !o.shallow && (r.total >= o.bigBytes || r.files >= o.bigFiles);
    if (r.big.like) {
        std::vector<Entry> t = top;
        std::sort(t.begin(), t.end(), [](const Entry &a, const Entry &b) { return a.bytes != b.bytes ? a.bytes > b.bytes : a.name < b.name; });
        if (t.size() > 16) t.resize(16);
        for (const auto &e : t) {
            if (!e.isDir) continue;
            for (auto &in : inside)
                if (in.first == e.path) { r.big.inside.push_back(std::move(in)); break; }
        }
        r.big.top = std::move(t);
        r.big.files = w.bigFiles;
        std::sort(r.big.files.begin(), r.big.files.end(), [](const Entry &a, const Entry &b) { return a.bytes > b.bytes; });
        for (auto &e : r.big.files) e.note = rel(e);
    }

    // ── Unsorted: its loose files, a folder each kind (or date) would go in ──
    {
        std::vector<const Entry *> loose;
        size_t kinds[kKinds] = {};
        for (const auto &e : top)
            if (!e.isDir && e.bytes > 0 && !isPartial(lower(e.name))) { loose.push_back(&e); ++kinds[e.kind]; }
        int many = 0;
        for (int k = 0; k < kKinds; ++k) if (k != Other && kinds[k] >= 3) ++many;
        const bool codeHeavy = kinds[Code] * 10 >= loose.size() * 3;  // a project's own files: not a mess
        r.tidy.loose = loose.size();
        r.tidy.like = !r.downloadsLike && !r.media.like && !codeHeavy &&
                      ((loose.size() >= 30 && many >= 3) || (base == "desktop" && loose.size() >= 15));
        if (r.tidy.like) {
            // a folder there already takes them, by any of its usual names
            static const std::vector<const char *> kFolders[kKinds] = {
                {"Archives"}, {"Installers"}, {"Videos", "Movies"}, {"Images", "Pictures", "Photos"}, {"Audio", "Music"},
                {"Documents", "Docs"}, {"Code"}, {}};
            std::map<std::string, std::string> dirs;  // lower name -> its own spelling
            for (const auto &e : top) if (e.isDir) dirs[lower(e.name)] = e.name;
            auto place = [&](std::vector<Tidy::Move> &plan, const std::string &want, bool alsoAlt, int kind, const Entry &e) {
                std::string folder = want;
                bool exists = false;
                const auto it = dirs.find(lower(want));
                if (it != dirs.end()) { folder = it->second; exists = true; }
                else if (alsoAlt)
                    for (const char *alt : kFolders[kind])
                        if (auto a = dirs.find(lower(alt)); a != dirs.end()) { folder = a->second; exists = true; break; }
                for (auto &m : plan)
                    if (m.folder == folder) { m.names.push_back(e.name); m.bytes += e.bytes; return; }
                plan.push_back({folder, exists, {e.name}, e.bytes});
            };
            for (const Entry *e : loose) {
                if (e->kind == Other || kinds[e->kind] < 2) { ++r.tidy.stay; continue; }
                place(r.tidy.byKind, kFolders[e->kind][0], true, e->kind, *e);
            }
            // by date: months over 15 months or less, else years
            int64_t lo = 0, hi = 0;
            for (const Entry *e : loose) { lo = lo ? std::min(lo, e->mtime) : e->mtime; hi = std::max(hi, e->mtime); }
            const bool months = hi - lo <= 15 * 31 * 86400;
            for (const Entry *e : loose) {
                const time_t t = time_t(e->mtime);
                struct tm lt{};
                localtime_r(&t, &lt);
                char b[32];
                if (months) std::snprintf(b, sizeof b, "%04d-%02d", lt.tm_year + 1900, lt.tm_mon + 1);
                else std::snprintf(b, sizeof b, "%04d", lt.tm_year + 1900);
                place(r.tidy.byDate, b, false, Other, *e);
            }
            auto order = [](std::vector<Tidy::Move> &v, bool byCount) {
                std::sort(v.begin(), v.end(), [&](const Tidy::Move &a, const Tidy::Move &b) {
                    return byCount ? (a.names.size() != b.names.size() ? a.names.size() > b.names.size() : a.folder < b.folder) : a.folder > b.folder;
                });
                for (auto &m : v) std::sort(m.names.begin(), m.names.end());
            };
            order(r.tidy.byKind, true);
            order(r.tidy.byDate, false);  // newest first
        }
    }

    // ── Photos: when each was taken, by what ──
    if (r.media.like) {
        Media &m = r.media;
        for (const auto &e : media) {
            if (e.kind == Images) { ++m.photos; m.photoBytes += e.bytes; }
            else { ++m.videos; m.videoBytes += e.bytes; }
            if (isScreenshot(e.name)) ++m.screenshots;
        }
        if (o.progress) { Result partial = r; o.progress(partial); }  // the counts, before the dates
        std::map<std::string, uint32_t> cameras;
        size_t reads = 0;
        for (size_t i = 0; i < media.size(); ++i) {
            Entry &e = media[i];
            if ((i & 63) == 0 && cancelled()) return r;
            e.taken = dateFromName(e.name);
            const std::string l = lower(e.name);
            const bool exifKind = e.kind == Images && (endsWith(l, ".jpg") || endsWith(l, ".jpeg") || endsWith(l, ".tif") || endsWith(l, ".tiff") ||
                                                       endsWith(l, ".dng") || endsWith(l, ".nef") || endsWith(l, ".arw") || endsWith(l, ".cr2"));
            if (exifKind && reads < 8000) {
                ++reads;
                Exif x;
                if (readExif(e.path, &x)) {
                    if (x.taken) e.taken = x.taken;  // the camera's clock over the name's
                    if (!x.camera.empty()) ++cameras[x.camera];
                }
            }
            if (!e.taken) e.taken = e.mtime;
        }
        std::map<int, uint32_t> months;
        for (const auto &e : media) {
            const time_t t = time_t(e.taken);
            struct tm lt{};
            localtime_r(&t, &lt);
            ++months[(lt.tm_year + 1900) * 100 + lt.tm_mon + 1];
            if (!m.first || e.taken < m.first) m.first = e.taken;
            if (e.taken > m.last) m.last = e.taken;
        }
        m.months.assign(months.begin(), months.end());
        m.cameras.assign(cameras.begin(), cameras.end());
        std::sort(m.cameras.begin(), m.cameras.end(), [](const auto &a, const auto &b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
        if (m.cameras.size() > 4) m.cameras.resize(4);
        std::vector<const Entry *> byTaken;
        byTaken.reserve(media.size());
        for (const auto &e : media) byTaken.push_back(&e);
        const size_t keep = std::min<size_t>(24, byTaken.size());
        std::partial_sort(byTaken.begin(), byTaken.begin() + long(keep), byTaken.end(),
                          [](const Entry *a, const Entry *b) { return a->taken != b->taken ? a->taken > b->taken : a->path < b->path; });
        for (size_t i = 0; i < keep; ++i) m.latest.push_back(*byTaken[i]);
        m.dated = true;
        if (o.progress) { Result partial = r; o.progress(partial); }

        // Its clean-up: copies anywhere under it, old screenshots
        Group dup{"dup", "Duplicates", "The same picture or video as another one in here", {}, 0};
        {
            std::vector<const Entry *> all;
            for (const auto &e : media) all.push_back(&e);
            if (!findDuplicates(all, rel, o.cancelled, &dup.items)) return r;
        }
        groups.push_back(std::move(dup));
        Group shots{"shots", "Screenshots " + std::to_string(o.oldDays) + " days old",
                    "Taken " + std::to_string(o.oldDays) + " days ago or more", {}, 0};
        for (const auto &e : media) {
            if (!isScreenshot(e.name) || now - e.taken < int64_t(o.oldDays) * 86400) continue;
            Entry x = e;
            x.note = "taken " + ago(e.taken, now);
            shots.items.push_back(std::move(x));
        }
        groups.push_back(std::move(shots));
    } else if (o.progress) {
        Result partial = r;
        o.progress(partial);
    }

    // ── Downloads' clean-up: its own files only ──
    if (r.downloadsLike) {
        std::set<std::string> dirNames;
        for (const auto &en : top) if (en.isDir) dirNames.insert(en.name);

        Group inst{"inst", "Installers already installed", "Packages that are on this computer at this version or newer", {}, 0};
        if (o.installed) {
            int asked = 0;
            for (const auto &en : top) {
                if (en.isDir || !isPackage(lower(en.name)) || asked >= 40) continue;
                ++asked;
                if (cancelled()) return r;
                const std::string note = o.installed(en.path);
                if (note.empty()) continue;
                Entry x = en;
                x.note = note;
                inst.items.push_back(std::move(x));
            }
        }
        groups.push_back(std::move(inst));

        Group arch{"arch", "Archives already extracted", "Each has a folder of the same name beside it", {}, 0};
        for (const auto &en : top) {
            if (en.isDir) continue;
            const std::string stem = archiveStem(en.name);
            if (stem.empty() || !dirNames.count(stem)) continue;
            Entry x = en;
            x.note = stem + "/ beside it";
            arch.items.push_back(std::move(x));
        }
        groups.push_back(std::move(arch));

        Group part{"part", "Unfinished downloads", "Partial files that nothing has written to for 10 minutes", {}, 0};
        for (const auto &en : top) {
            if (en.isDir || !isPartial(lower(en.name)) || now - en.mtime < 600) continue;
            Entry x = en;
            x.note = "stopped " + ago(en.mtime, now);
            part.items.push_back(std::move(x));
        }
        groups.push_back(std::move(part));

        Group dup{"dup", "Duplicates", "The same contents as another file here, like “report (1).pdf”", {}, 0};
        {
            std::vector<const Entry *> files;
            for (const auto &en : top)
                if (!en.isDir && !isPartial(lower(en.name))) files.push_back(&en);  // a download still coming isn't a copy
            if (!findDuplicates(files, [](const Entry &e) { return e.name; }, o.cancelled, &dup.items)) return r;
        }
        groups.push_back(std::move(dup));

        Group old{"old", "Unused for " + std::to_string(o.oldDays) + " days or more",
                  "Not opened or changed in " + std::to_string(o.oldDays) + " days", {}, 0};
        for (const auto &en : top) {
            if (en.isDir) continue;
            const int64_t used = std::max(en.mtime, en.atime);
            if (now - used < int64_t(o.oldDays) * 86400) continue;
            Entry x = en;
            x.note = "last used " + ago(used, now);
            old.items.push_back(std::move(x));
        }
        groups.push_back(std::move(old));
    }

    // ── Very large's clean-up (its own kind's take precedence): what projects rebuild, big files long unused ──
    if (r.big.like && !r.downloadsLike && !r.media.like) {
        Group build{"build", "Made again by their projects", "Caches and build output; the space comes back when the trash is emptied", {}, 0};
        for (auto e : w.rebuild) {
            e.note = rel(e) + " · " + e.note;
            build.items.push_back(std::move(e));
        }
        groups.push_back(std::move(build));
        Group oldBig{"oldbig", "Big files unused for a year", "100 MB and up, not opened or changed in a year", {}, 0};
        for (auto e : w.oldBig) {
            // one inside a folder above goes with it
            bool within = false;
            for (const auto &b : w.rebuild) within = within || e.path.rfind(b.path + "/", 0) == 0;
            if (within) continue;
            e.note = rel(e) + " · " + e.note;
            oldBig.items.push_back(std::move(e));
        }
        groups.push_back(std::move(oldBig));
    }

    // Each file in one group at most, the first that has it
    std::set<std::string> taken;
    for (auto &g : groups) {
        std::erase_if(g.items, [&](const Entry &e) { return taken.count(e.path) > 0; });
        for (const auto &e : g.items) { taken.insert(e.path); g.bytes += e.bytes; }
        std::sort(g.items.begin(), g.items.end(), [](const Entry &a, const Entry &b) { return a.bytes > b.bytes; });
        if (!g.items.empty()) {
            r.cleanupBytes += g.bytes;
            r.cleanup.push_back(std::move(g));
        }
    }
    r.done = true;
    return r;
}

}  // namespace files::survey
