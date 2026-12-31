#include "plugins/image.hpp"

#include "plugins/package.hpp"
#include "plugins/signature.hpp"
#include "util/account.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include "util/appimage.hpp"

#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::plugins::image {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kLocalSig = 0x04034b50, kCentralSig = 0x02014b50, kEndSig = 0x06054b50;
constexpr uint64_t kMaxImage = 512ull << 20;
constexpr size_t kMaxEntries = 4096;
constexpr size_t kMaxCentral = 4u << 20;
constexpr uint64_t kAlign = 4096;
constexpr uint16_t kAlignExtra = 0xD935;  // the extra field Android's zipalign pads with

// ---- little-endian fields ----

uint16_t u16(const unsigned char *p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t u32(const unsigned char *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
void put16(std::string &o, uint16_t v) { o += char(v & 0xff), o += char(v >> 8); }
void put32(std::string &o, uint32_t v) { put16(o, uint16_t(v & 0xffff)), put16(o, uint16_t(v >> 16)); }

// ---- CRC-32 (the ZIP one: reflected 0xEDB88320) ----

const std::array<uint32_t, 256> &crcTable() {
    static const std::array<uint32_t, 256> t = [] {
        std::array<uint32_t, 256> a{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            a[i] = c;
        }
        return a;
    }();
    return t;
}
uint32_t crcUpdate(uint32_t crc, const void *data, size_t n) {
    const auto &t = crcTable();
    const auto *p = static_cast<const unsigned char *>(data);
    crc = ~crc;
    while (n--) crc = t[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

// ---- files ----

struct Fd {
    int fd = -1;
    explicit Fd(int f) : fd(f) {}
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
    Fd(const Fd &) = delete;
};

bool preadAll(int fd, void *buf, size_t n, uint64_t at) {
    auto *p = static_cast<char *>(buf);
    while (n) {
        const ssize_t r = ::pread(fd, p, n, off_t(at));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r, n -= size_t(r), at += uint64_t(r);
    }
    return true;
}

bool writeAll(int fd, const void *buf, size_t n) {
    auto *p = static_cast<const char *>(buf);
    while (n) {
        const ssize_t r = ::write(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r, n -= size_t(r);
    }
    return true;
}

bool endsWithNoCase(const std::string &s, const char *suffix) {
    const size_t n = std::strlen(suffix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower((unsigned char)s[s.size() - n + i]) != suffix[i]) return false;
    return true;
}

// A member name that stays inside the package: relative, '/'-separated, no "." or ".." parts, no
// empty parts, printable, at most 255 bytes.
bool safeName(const std::string &n) {
    if (n.empty() || n.size() > 255 || n.front() == '/') return false;
    for (char c : n)
        if ((unsigned char)c < 0x20 || c == '\\' || c == 0x7f) return false;
    size_t at = 0;
    while (at <= n.size()) {
        const size_t end = std::min(n.find('/', at), n.size());
        const std::string part = n.substr(at, end - at);
        if (part.empty() || part == "." || part == "..") return false;
        at = end + 1;
    }
    return true;
}

std::string packagesCache() {
    const std::string c = account::cacheHome();
    return c.empty() ? std::string() : c + "/stillwater/packages";
}

uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xbf58476d1ce4e5b9ull;
}

}  // namespace

// ---- names and folders ----

Kind kindOf(const std::string &path) {
    if (endsWithNoCase(path, ".swapp")) return Kind::App;
    if (endsWithNoCase(path, ".swplugin")) return Kind::Plugin;
    if (endsWithNoCase(path, ".swlang")) return Kind::Lang;
    return Kind::None;
}

const char *extension(Kind k) {
    return k == Kind::App ? ".swapp" : k == Kind::Plugin ? ".swplugin" : k == Kind::Lang ? ".swlang" : "";
}

std::string folderFor(Kind k) {
    const std::string h = account::home();
    if (h.empty() || k == Kind::None) return {};
    if (k == Kind::App) return h + "/Applications";
    if (k == Kind::Lang) return h + "/Languages";
    return h + "/Plugins";
}

std::vector<std::string> folders() {
    std::vector<std::string> out;
    for (Kind k : {Kind::App, Kind::Plugin, Kind::Lang})
        if (std::string f = folderFor(k); !f.empty()) out.push_back(std::move(f));
    return out;
}

const Entry *Index::find(const std::string &name) const {
    for (const Entry &e : entries)
        if (e.name == name) return &e;
    return nullptr;
}

// ---- reading ----

bool readIndex(const std::string &path, Index &out, std::string &err) {
    out = {};
    Fd f(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    struct stat st{};
    if (f.fd < 0 || ::fstat(f.fd, &st) != 0 || !S_ISREG(st.st_mode)) return err = "can't open it", false;
    const uint64_t size = uint64_t(st.st_size);
    if (size > kMaxImage) return err = "larger than 512 MiB", false;
    if (size < 22) return err = "not a package image (too short)", false;
    out.fileSize = size;

    // The end record: the last 22 bytes, or earlier with a comment (up to 64 KiB of it).
    const size_t tail = size_t(std::min<uint64_t>(size, 22 + 65535));
    std::string buf(tail, '\0');
    if (!preadAll(f.fd, buf.data(), tail, size - tail)) return err = "can't read it", false;
    const auto *b = reinterpret_cast<const unsigned char *>(buf.data());
    size_t end = std::string::npos;
    for (size_t i = tail - 22 + 1; i-- > 0;)
        if (u32(b + i) == kEndSig && i + 22 + u16(b + i + 20) == tail) {
            end = i;
            break;
        }
    if (end == std::string::npos) return err = "not a package image (no ZIP directory)", false;
    const unsigned char *e = b + end;
    const uint16_t disk = u16(e + 4), cdDisk = u16(e + 6), nHere = u16(e + 8), nAll = u16(e + 10);
    const uint32_t cdSize = u32(e + 12), cdOff = u32(e + 16);
    if (disk || cdDisk || nHere != nAll) return err = "a split archive", false;
    if (nAll == 0xffff || cdSize == 0xffffffffu || cdOff == 0xffffffffu) return err = "a ZIP64 archive (not supported)", false;
    if (nAll > kMaxEntries) return err = "more than 4096 files", false;
    if (cdSize > kMaxCentral || uint64_t(cdOff) + cdSize > size - tail + end) return err = "a damaged ZIP directory", false;

    std::string cd(cdSize, '\0');
    if (!preadAll(f.fd, cd.data(), cdSize, cdOff)) return err = "can't read its directory", false;
    const auto *c = reinterpret_cast<const unsigned char *>(cd.data());
    std::set<std::string> names;
    size_t at = 0;
    for (uint16_t i = 0; i < nAll; ++i) {
        if (at + 46 > cdSize || u32(c + at) != kCentralSig) return err = "a damaged ZIP directory", false;
        const unsigned char *h = c + at;
        const uint16_t madeBy = u16(h + 4), flags = u16(h + 8), method = u16(h + 10);
        const uint32_t crc = u32(h + 16), csize = u32(h + 20), usize = u32(h + 24);
        const uint16_t nlen = u16(h + 28), xlen = u16(h + 30), clen = u16(h + 32);
        const uint32_t eattr = u32(h + 38), lho = u32(h + 42);
        if (at + 46 + nlen + xlen + clen > cdSize) return err = "a damaged ZIP directory", false;
        std::string name(reinterpret_cast<const char *>(h + 46), nlen);
        at += 46 + size_t(nlen) + xlen + clen;
        if (flags & 1) return err = name + " is encrypted", false;
        if (method != 0 || csize != usize) return err = name + " is compressed: package images are stored, not compressed", false;
        if ((madeBy >> 8) == 3 && ((eattr >> 16) & S_IFMT) == S_IFLNK) return err = name + " is a symlink", false;
        const bool isDir = !name.empty() && name.back() == '/';
        if (isDir) name.pop_back();
        if (!safeName(name)) return err = "a file name that leaves the package: " + name, false;
        if (!names.insert(name).second) return err = "two files named " + name, false;
        if (isDir) {
            if (usize) return err = "a damaged ZIP directory", false;
            continue;
        }
        // Where the bytes are: after the local header, which repeats the name.
        unsigned char lh[30];
        if (uint64_t(lho) + 30 > cdOff || !preadAll(f.fd, lh, 30, lho) || u32(lh) != kLocalSig) return err = name + ": a damaged entry", false;
        if (u16(lh + 26) != nlen) return err = name + ": a damaged entry", false;
        const uint64_t data = uint64_t(lho) + 30 + u16(lh + 26) + u16(lh + 28);
        if (data + usize > cdOff) return err = name + ": its bytes run past the archive", false;
        out.entries.push_back({name, data, usize, crc});
    }
    return true;
}

bool readMember(const std::string &path, const Index &idx, const std::string &name, std::string &out, size_t maxBytes,
                std::string &err) {
    const Entry *e = idx.find(name);
    if (!e) return err = "no " + name + " in it", false;
    if (e->size > maxBytes) return err = name + " is too large", false;
    Fd f(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    out.assign(size_t(e->size), '\0');
    if (f.fd < 0 || !preadAll(f.fd, out.data(), out.size(), e->offset)) return err = "can't read " + name, false;
    if (crcUpdate(0, out.data(), out.size()) != e->crc) return err = name + " is damaged (its checksum is wrong)", false;
    return true;
}

// ---- the folder view ----

std::string unpacked(const std::string &path, const Index &idx, const std::string &id, std::string &err) {
    const std::string root = packagesCache();
    if (root.empty()) return err = "no cache folder", std::string();
    Fd src(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    struct stat st{};
    if (src.fd < 0 || ::fstat(src.fd, &st) != 0) return err = "can't open it", std::string();
    uint64_t h = 0x84222325cbf29ce4ull;
    h = mix(h, uint64_t(st.st_dev)), h = mix(h, uint64_t(st.st_ino)), h = mix(h, uint64_t(st.st_size));
    h = mix(h, uint64_t(st.st_mtim.tv_sec)), h = mix(h, uint64_t(st.st_mtim.tv_nsec));
    char key[17];
    std::snprintf(key, sizeof key, "%016llx", (unsigned long long)h);
    const std::string dir = root + "/" + id + "-" + key;
    const std::string marker = dir + "/.unpacked";
    if (::access(marker.c_str(), F_OK) == 0) {
        ::utimensat(AT_FDCWD, dir.c_str(), nullptr, 0);  // in use: prune keeps it
        return dir;
    }

    std::error_code ec;
    fs::create_directories(root, ec);
    char tmpl[64];
    std::snprintf(tmpl, sizeof tmpl, ".tmp-%d-%ld", int(::getpid()), long(std::time(nullptr)));
    const std::string tmp = root + "/" + tmpl;
    fs::remove_all(tmp, ec);
    if (::mkdir(tmp.c_str(), 0700) != 0) return err = "can't make " + tmp, std::string();
    auto fail = [&](const std::string &why) {
        fs::remove_all(tmp, ec);
        err = why;
        return std::string();
    };
    std::vector<char> buf(1 << 16);
    for (const Entry &e : idx.entries) {
        const std::string to = tmp + "/" + e.name;
        fs::create_directories(fs::path(to).parent_path(), ec);
        Fd dst(::open(to.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644));
        if (dst.fd < 0) return fail("can't write " + e.name);
        // The bytes: copy_file_range (shared blocks where the filesystem can), else read and write.
        loff_t in = loff_t(e.offset);
        uint64_t left = e.size;
        while (left) {
            const ssize_t n = ::copy_file_range(src.fd, &in, dst.fd, nullptr, size_t(std::min<uint64_t>(left, 1u << 30)), 0);
            if (n > 0) {
                left -= uint64_t(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            while (left) {  // EXDEV, ENOSYS, EINVAL, or a short copy: the plain way
                const size_t want = size_t(std::min<uint64_t>(left, buf.size()));
                if (!preadAll(src.fd, buf.data(), want, uint64_t(in)) || !writeAll(dst.fd, buf.data(), want)) return fail("can't copy " + e.name);
                in += loff_t(want), left -= want;
            }
        }
        // Its checksum, over what landed.
        uint32_t crc = 0;
        for (uint64_t off = 0; off < e.size;) {
            const size_t want = size_t(std::min<uint64_t>(e.size - off, buf.size()));
            if (!preadAll(dst.fd, buf.data(), want, off)) return fail("can't read back " + e.name);
            crc = crcUpdate(crc, buf.data(), want);
            off += want;
        }
        if (crc != e.crc) return fail(e.name + " is damaged (its checksum is wrong)");
    }
    {
        Fd m(::open((tmp + "/.unpacked").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));
        if (m.fd < 0 || !writeAll(m.fd, path.data(), path.size())) return fail("can't write the view's marker");
    }
    if (::rename(tmp.c_str(), dir.c_str()) != 0) {
        // Another process unpacked it first: theirs is the same.
        fs::remove_all(tmp, ec);
        if (::access(marker.c_str(), F_OK) != 0) return err = "can't place " + dir, std::string();
    }
    return dir;
}

void prune(const std::vector<std::string> &keep, int64_t minAgeSec) {
    const std::string root = packagesCache();
    if (root.empty()) return;
    const std::set<std::string> kept(keep.begin(), keep.end());
    const int64_t now = int64_t(std::time(nullptr));
    std::error_code ec;
    std::vector<fs::path> gone;
    for (const auto &e : fs::directory_iterator(root, ec)) {
        const std::string p = e.path().string();
        if (kept.count(p)) continue;
        struct stat st{};
        if (::lstat(p.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        const bool tmp = e.path().filename().string().rfind(".tmp-", 0) == 0;
        if (now - int64_t(st.st_mtim.tv_sec) >= (tmp ? 3600 : minAgeSec)) gone.push_back(e.path());
    }
    for (const auto &p : gone) fs::remove_all(p, ec);
}

// ---- packing ----

namespace {

// Every regular file below dir (dot files and dot folders left out, and a signature: it is made anew),
// manifest.json first.
bool packageFiles(const std::string &dir, std::vector<std::string> &files, std::string &err) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (!name.empty() && name[0] == '.') {
            if (it->is_directory()) it.disable_recursion_pending();
            continue;
        }
        if (it->is_symlink()) return err = it->path().string() + " is a symlink", false;
        if (!it->is_regular_file()) continue;
        std::string rel = fs::relative(it->path(), dir, ec).string();
        if (!safeName(rel)) return err = "a file name that can't go in a package: " + rel, false;
        if (rel != "manifest.json" && rel != signature::kMember) files.push_back(std::move(rel));
    }
    if (ec) return err = "can't read " + dir, false;
    std::sort(files.begin(), files.end());
    files.insert(files.begin(), "manifest.json");
    if (files.size() >= kMaxEntries) return err = "more than 4096 files", false;
    return true;
}

// The files are the ones signed: each there, the same size and bytes, and no other.
template <class Read>
bool sameFiles(const signature::Signed &s, size_t count, const Read &read, std::string &err) {
    if (s.files.size() != count) return err = "its files aren't the ones that were signed", false;
    std::string data;
    for (const signature::File &f : s.files)
        if (!read(f, data) || data.size() != f.size || signature::sha256Hex(data.data(), data.size()) != f.sha256)
            return err = f.name + " isn't what was signed", false;
    return true;
}

}  // namespace

bool signer(const std::string &path, const Index &idx, std::string &key, std::string &err) {
    key.clear();
    if (!idx.find(signature::kMember)) return true;
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return err = "can't open it", false;
    struct Result {
        std::string key, err;
    };
    static std::mutex lock;
    static std::map<std::string, Result> known;  // by the file as it is now
    std::string id = path;
    for (const uint64_t v : {uint64_t(st.st_dev), uint64_t(st.st_ino), uint64_t(st.st_size), uint64_t(st.st_mtim.tv_sec), uint64_t(st.st_mtim.tv_nsec),
                             uint64_t(st.st_ctim.tv_sec), uint64_t(st.st_ctim.tv_nsec)})
        id += '/' + std::to_string(v);
    const std::lock_guard<std::mutex> l(lock);
    auto it = known.find(id);
    if (it == known.end()) {
        Result r;
        std::string text;
        signature::Signed s;
        if (readMember(path, idx, signature::kMember, text, signature::kMaxText, r.err) && signature::parse(text, s, r.err) &&
            sameFiles(s, idx.entries.size() - 1, [&](const signature::File &f, std::string &d) { return readMember(path, idx, f.name, d, size_t(kMaxImage), r.err); },
                      r.err))
            r.key = s.key;
        if (known.size() > 256) known.clear();
        it = known.emplace(id, std::move(r)).first;
    }
    key = it->second.key;
    if (key.empty()) err = it->second.err;
    return !key.empty();
}

bool folderSigner(const std::string &dir, std::string &key, std::string &err) {
    key.clear();
    std::string text;
    std::error_code ec;
    if (!fs::exists(dir + "/" + signature::kMember, ec)) return true;
    signature::Signed s;
    std::vector<std::string> files;
    if (!readFile(dir + "/" + signature::kMember, text, signature::kMaxText)) return err = "its signature can't be read", false;
    if (!signature::parse(text, s, err) || !packageFiles(dir, files, err)) return false;
    const std::set<std::string> have(files.begin(), files.end());
    if (!sameFiles(s, files.size(), [&](const signature::File &f, std::string &d) { return have.count(f.name) && readFile(dir + "/" + f.name, d, size_t(kMaxImage)); }, err))
        return false;
    key = s.key;
    return true;
}

bool signFolder(const std::string &dir, const std::string &secret, std::string &err) {
    std::vector<std::string> files;
    if (!packageFiles(dir, files, err)) return false;
    std::vector<signature::File> list;
    for (const std::string &rel : files) {
        std::string data;
        if (!readFile(dir + "/" + rel, data, size_t(kMaxImage))) return err = "can't read " + rel, false;
        list.push_back({rel, data.size(), signature::sha256Hex(data.data(), data.size())});
    }
    const std::string text = signature::make(secret, std::move(list), err);
    if (text.empty()) return false;
    const std::string to = dir + "/" + signature::kMember, tmp = dir + "/." + signature::kMember + ".new";
    Fd o(::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));
    if (o.fd < 0 || !writeAll(o.fd, text.data(), text.size()) || ::rename(tmp.c_str(), to.c_str()) != 0) return err = "can't write " + to, false;
    return true;
}

bool pack(const std::string &dir, const std::string &out, std::string &err, const std::string &secret) {
    const Kind kind = kindOf(out);
    if (kind == Kind::None) return err = "the image's name must end in .swapp, .swplugin or .swlang", false;
    std::string text;
    Manifest m;
    if (!readFile(dir + "/manifest.json", text, 256 * 1024)) return err = "no readable manifest.json in " + dir, false;
    if (!parseManifest(text, m, err)) return false;
    if (kind == Kind::App && m.appPart.empty()) return err = "an application package (.swapp) needs an app part", false;
    if (kind == Kind::Lang && m.languages.empty()) return err = "a language package (.swlang) needs contributes.languages", false;
    if (err = classConflict(m); !err.empty()) return false;  // it would be refused everywhere
    for (const std::string *part : {&m.shellPart, &m.settingsPart, &m.appPart, &m.imePart, &m.filesPart, &m.correctorPart, &m.archivePart, &m.spatialPart})
        if (!part->empty() && !fs::is_regular_file(dir + "/" + *part)) return err = "the manifest's part " + *part + " isn't in " + dir, false;

    std::vector<std::string> files;
    if (!packageFiles(dir, files, err)) return false;

    const std::string tmp = out + ".tmp";
    Fd o(::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));
    if (o.fd < 0) return err = "can't write " + tmp, false;
    std::string central;
    uint64_t pos = 0;
    constexpr uint16_t kTime = 0, kDate = (0 << 9) | (1 << 5) | 1;  // 1980-01-01: the same bytes every time
    std::vector<signature::File> list;
    if (!secret.empty()) files.push_back(signature::kMember);  // last: it lists the others as they went in
    for (const std::string &rel : files) {
        std::string data;
        if (&rel == &files.back() && !secret.empty()) {
            data = signature::make(secret, std::move(list), err);
            if (data.empty()) return ::unlink(tmp.c_str()), false;
        } else {
            if (!readFile(dir + "/" + rel, data, size_t(kMaxImage))) return ::unlink(tmp.c_str()), err = "can't read " + rel, false;
            if (!secret.empty()) list.push_back({rel, data.size(), signature::sha256Hex(data.data(), data.size())});
        }
        if (pos + data.size() > 0xffff0000ull) return ::unlink(tmp.c_str()), err = "larger than a package image may be", false;
        const uint32_t crc = crcUpdate(0, data.data(), data.size());
        // The local header, padded with an extra field so the bytes start on a 4 KiB boundary.
        const uint64_t after = pos + 30 + rel.size();
        const uint16_t xlen = uint16_t(4 + (kAlign - (after + 4) % kAlign) % kAlign);
        std::string lh;
        put32(lh, kLocalSig), put16(lh, 10), put16(lh, 0), put16(lh, 0), put16(lh, kTime), put16(lh, kDate);
        put32(lh, crc), put32(lh, uint32_t(data.size())), put32(lh, uint32_t(data.size()));
        put16(lh, uint16_t(rel.size())), put16(lh, xlen);
        lh += rel;
        put16(lh, kAlignExtra), put16(lh, uint16_t(xlen - 4));
        lh.append(xlen - 4, '\0');
        if (!writeAll(o.fd, lh.data(), lh.size()) || !writeAll(o.fd, data.data(), data.size()))
            return ::unlink(tmp.c_str()), err = "can't write " + tmp, false;
        put32(central, kCentralSig), put16(central, (3 << 8) | 20), put16(central, 10), put16(central, 0), put16(central, 0);
        put16(central, kTime), put16(central, kDate), put32(central, crc), put32(central, uint32_t(data.size()));
        put32(central, uint32_t(data.size())), put16(central, uint16_t(rel.size())), put16(central, 0), put16(central, 0);
        put16(central, 0), put16(central, 0), put32(central, uint32_t(0100644) << 16), put32(central, uint32_t(pos));
        central += rel;
        pos += lh.size() + data.size();
    }
    std::string end;
    put32(end, kEndSig), put16(end, 0), put16(end, 0), put16(end, uint16_t(files.size())), put16(end, uint16_t(files.size()));
    put32(end, uint32_t(central.size())), put32(end, uint32_t(pos)), put16(end, 0);
    if (!writeAll(o.fd, central.data(), central.size()) || !writeAll(o.fd, end.data(), end.size()) || ::fsync(o.fd) != 0)
        return ::unlink(tmp.c_str()), err = "can't write " + tmp, false;
    if (::rename(tmp.c_str(), out.c_str()) != 0) return ::unlink(tmp.c_str()), err = "can't place " + out, false;
    return true;
}

// ---- installing ----

// The package id an image says it is ("" if it can't be read).
std::string idOf(const std::string &path) {
    Index idx;
    std::string err, text;
    Manifest m;
    if (!readIndex(path, idx, err) || !readMember(path, idx, "manifest.json", text, 256 * 1024, err) || !parseManifest(text, m, err)) return {};
    return m.id;
}

namespace {

// A file name from the package's name: no slashes or control characters, not hidden.
std::string fileNameFor(const Manifest &m, Kind k) {
    std::string n;
    for (char c : m.name.empty() ? m.id : m.name)
        if ((unsigned char)c >= 0x20 && c != '/' && c != '\\' && c != 0x7f) n += c;
    while (!n.empty() && (n.front() == '.' || n.front() == ' ')) n.erase(n.begin());
    while (!n.empty() && n.back() == ' ') n.pop_back();
    if (n.empty() || n.size() > 200) n = m.id;
    return n + extension(k);
}

}  // namespace

Claim claim(const Manifest &m, const std::string &key, std::string &why) {
    why = classConflict(m);
    if (!why.empty()) return why[0] = 'I', Claim::Refused;  // "It asks to see ..."
    std::error_code ec;
    for (const std::string &r : systemRoots())
        if (fs::exists(r + "/" + m.id + "/manifest.json", ec))
            return why = "“" + m.id + "” is the name of a package that came with the system", Claim::Refused;
    // Preinstalled: an update signed by whoever signed the shipped copy, nothing else.
    std::string shippedKey, shippedVersion;
    if (!preinstalledDir(m.id, &shippedKey, &shippedVersion).empty()) {
        if (shippedKey.empty())
            return why = "“" + m.id + "” came preinstalled unsigned: only a system update replaces it", Claim::Refused;
        if (key != shippedKey)
            return why = "“" + m.id + "” came preinstalled: only an update signed by its author replaces it", Claim::Refused;
        if (appimage::compareVersions(m.version, shippedVersion) <= 0)
            return why = "The preinstalled " + m.id + " is " + shippedVersion + " already: an update has to be newer", Claim::Refused;
        return Claim::New;
    }
    EnabledList list;
    list.load();
    const std::string own = list.publisher(m.id);
    if (!own.empty()) {
        if (own == key) return Claim::New;
        return why = key.empty() ? "The one you have is signed by its author, and this isn’t signed: it may come from someone else"
                                 : "The one you have is signed by another author: this comes from someone else",
               Claim::Refused;
    }
    bool have = list.enabled(m.id);  // its grants are there, whatever became of the file
    for (const std::string &f : folders())
        for (const auto &e : fs::directory_iterator(f, ec))
            if (kindOf(e.path().string()) != Kind::None && e.is_regular_file(ec) && idOf(e.path().string()) == m.id) have = true;
    if (!have) return Claim::New;
    why = "The one you have isn’t signed, so nothing says whether this comes from the same author";
    return Claim::Unconfirmed;
}

std::string install(const std::string &src, bool move, std::string &err, std::string *replaced) {
    const Kind kind = kindOf(src);
    if (kind == Kind::None) return err = "not a package image (.swapp, .swplugin or .swlang)", std::string();
    Index idx;
    std::string text;
    Manifest m;
    if (!readIndex(src, idx, err)) return {};
    if (!readMember(src, idx, "manifest.json", text, 256 * 1024, err)) return {};
    if (!parseManifest(text, m, err)) return {};
    if (kind == Kind::App && m.appPart.empty()) return err = "an application package (.swapp) needs an app part", std::string();
    if (kind == Kind::Lang && m.languages.empty()) return err = "a language package (.swlang) needs contributes.languages", std::string();
    for (const std::string *part : {&m.shellPart, &m.settingsPart, &m.appPart, &m.imePart, &m.filesPart, &m.correctorPart, &m.archivePart, &m.spatialPart})
        if (!part->empty() && !idx.find(*part)) return err = "the manifest's part " + *part + " isn't in it", std::string();
    std::string key;
    if (!signer(src, idx, key, err)) return {};
    if (claim(m, key, err) == Claim::Refused) return {};
    err.clear();

    const std::string folder = folderFor(kind);
    if (folder.empty()) return err = "no home folder", std::string();
    std::error_code ec;
    fs::create_directories(folder, ec);
    const std::string canonSrc = fs::weakly_canonical(src, ec).string();
    if (fs::path(canonSrc).parent_path() == fs::weakly_canonical(folder, ec)) return canonSrc;  // in place already

    // The one it replaces: the same id in either folder.
    std::string old;
    for (const std::string &f : folders())
        for (const auto &e : fs::directory_iterator(f, ec)) {
            const std::string p = e.path().string();
            if (kindOf(p) != Kind::None && e.is_regular_file() && idOf(p) == m.id) old = p;
        }

    std::string dest = folder + "/" + fileNameFor(m, kind);
    // Another package's image has that name: number it.
    for (int i = 2; fs::exists(dest, ec) && dest != old && i < 100; ++i)
        dest = folder + "/" + fs::path(fileNameFor(m, kind)).stem().string() + " (" + std::to_string(i) + ")" + extension(kind);

    // In place through a temporary name in the folder (so a reader never sees half of it).
    const std::string tmp = folder + "/." + fs::path(dest).filename().string() + ".part";
    bool placed = false;
    if (move && ::rename(src.c_str(), tmp.c_str()) == 0) placed = true;
    if (!placed) {
        fs::copy_file(src, tmp, fs::copy_options::overwrite_existing, ec);
        if (ec) return err = "can't copy it into " + folder, std::string();
    }
    if (!key.empty()) {  // first: an image in place whose key isn't known would be anyone's to update
        EnabledList list;
        list.load();
        if (list.publisher(m.id) != key) {
            list.setPublisher(m.id, key);
            if (!list.save()) {
                if (!placed || ::rename(tmp.c_str(), src.c_str()) != 0) ::unlink(tmp.c_str());
                return err = "can't write " + enabledPath(), std::string();
            }
        }
    }
    if (::rename(tmp.c_str(), dest.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return err = "can't place it in " + folder, std::string();
    }
    if (move && !placed) ::unlink(src.c_str());  // moved across filesystems: copied, then the source goes
    if (!old.empty() && old != dest) ::unlink(old.c_str());
    if (replaced) *replaced = old;
    return dest;
}

}  // namespace stillwater::plugins::image
