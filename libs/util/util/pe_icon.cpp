#include "util/pe_icon.hpp"

#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace stillwater::pe {
namespace {

// The whole file, up to a limit (programs with icons are rarely past it; a bigger one is read
// only as far as its resources need, which the limit covers for nearly all)
constexpr size_t kMaxRead = 256u << 20;

struct Bytes {
    std::vector<uint8_t> d;
    bool has(size_t off, size_t n) const { return off <= d.size() && n <= d.size() - off; }
    uint16_t u16(size_t o) const { return has(o, 2) ? uint16_t(d[o] | d[o + 1] << 8) : 0; }
    uint32_t u32(size_t o) const {
        return has(o, 4) ? uint32_t(d[o]) | uint32_t(d[o + 1]) << 8 | uint32_t(d[o + 2]) << 16 | uint32_t(d[o + 3]) << 24 : 0;
    }
    int32_t i32(size_t o) const { return int32_t(u32(o)); }
};

bool readAll(const std::string &path, Bytes *b) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 64) return false;
    b->d.resize(size_t(std::min<std::streamoff>(n, std::streamoff(kMaxRead))));
    f.seekg(0);
    f.read(reinterpret_cast<char *>(b->d.data()), std::streamsize(b->d.size()));
    return bool(f) || f.gcount() > 0;
}

struct Section { uint32_t va, vsize, raw, rawSize; };

struct Pe {
    const Bytes &b;
    std::vector<Section> sections;
    uint32_t rsrcRva = 0;
    size_t rsrcOff = 0;  // file offset of the resource directory

    explicit Pe(const Bytes &bytes) : b(bytes) {}

    bool parse() {
        if (b.u16(0) != 0x5A4D) return false;  // "MZ"
        const uint32_t pe = b.u32(0x3C);
        if (b.u32(pe) != 0x00004550) return false;  // "PE\0\0"
        const size_t coff = pe + 4;
        const uint16_t nsec = b.u16(coff + 2);
        const uint16_t optSize = b.u16(coff + 16);
        const size_t opt = coff + 20;
        const uint16_t magic = b.u16(opt);
        size_t dirs;
        uint32_t ndirs;
        if (magic == 0x10b) dirs = opt + 96, ndirs = b.u32(opt + 92);
        else if (magic == 0x20b) dirs = opt + 112, ndirs = b.u32(opt + 108);
        else return false;
        if (ndirs < 3) return false;
        rsrcRva = b.u32(dirs + 2 * 8);
        if (!rsrcRva) return false;
        const size_t secs = opt + optSize;
        for (uint16_t i = 0; i < nsec && i < 96; ++i) {
            const size_t s = secs + size_t(i) * 40;
            if (!b.has(s, 40)) return false;
            sections.push_back({b.u32(s + 12), b.u32(s + 8), b.u32(s + 20), b.u32(s + 16)});
        }
        return rvaToOff(rsrcRva, &rsrcOff);
    }

    bool rvaToOff(uint32_t rva, size_t *off) const {
        for (const auto &s : sections) {
            const uint32_t span = std::max(s.vsize, s.rawSize);
            if (rva >= s.va && rva - s.va < span) {
                const uint64_t o = uint64_t(s.raw) + (rva - s.va);
                if (o >= b.d.size()) return false;
                *off = size_t(o);
                return true;
            }
        }
        return false;
    }

    struct Entry { uint32_t id; bool named; bool dir; uint32_t off; };

    // The entries of a resource directory at `rel` (from the resource section's start)
    std::vector<Entry> entries(uint32_t rel) const {
        std::vector<Entry> out;
        const size_t d = rsrcOff + rel;
        if (!b.has(d, 16)) return out;
        const uint32_t n = uint32_t(b.u16(d + 12)) + b.u16(d + 14);
        for (uint32_t i = 0; i < n && i < 4096; ++i) {
            const size_t e = d + 16 + size_t(i) * 8;
            if (!b.has(e, 8)) break;
            const uint32_t name = b.u32(e), to = b.u32(e + 4);
            out.push_back({name & 0x7fffffff, (name & 0x80000000u) != 0, (to & 0x80000000u) != 0, to & 0x7fffffff});
        }
        return out;
    }

    // The first data blob under a directory entry (going down the first child at each level)
    bool firstData(Entry e, size_t *off, uint32_t *size) const {
        for (int depth = 0; e.dir && depth < 4; ++depth) {
            const auto kids = entries(e.off);
            if (kids.empty()) return false;
            e = kids.front();
        }
        if (e.dir) return false;
        const size_t de = rsrcOff + e.off;
        if (!b.has(de, 16)) return false;
        if (!rvaToOff(b.u32(de), off)) return false;
        *size = b.u32(de + 4);
        return b.has(*off, *size);
    }

    const Entry *type(const std::vector<Entry> &top, uint32_t id) const {
        for (const auto &e : top)
            if (!e.named && e.id == id && e.dir) return &e;
        return nullptr;
    }
};

bool decodeDib(const Bytes &b, size_t off, uint32_t size, Icon *out) {
    if (size < 40) return false;
    const uint32_t hdr = b.u32(off);
    const int32_t w = b.i32(off + 4);
    const int32_t h2 = b.i32(off + 8);  // the colour bitmap and the mask, stacked
    const uint16_t bpp = b.u16(off + 14);
    const uint32_t compression = b.u32(off + 16);
    uint32_t colours = b.u32(off + 32);
    if (hdr < 40 || w <= 0 || w > 1024 || h2 <= 0 || compression != 0) return false;
    const int h = std::abs(h2) / 2 > 0 ? std::abs(h2) / 2 : std::abs(h2);
    if (h != w) return false;
    if (bpp != 32 && bpp != 24 && bpp != 8 && bpp != 4 && bpp != 1) return false;
    if (bpp <= 8 && colours == 0) colours = 1u << bpp;
    const size_t pal = off + hdr;
    const size_t palBytes = bpp <= 8 ? size_t(colours) * 4 : 0;
    const size_t xorOff = pal + palBytes;
    const size_t xorStride = ((size_t(w) * bpp + 31) / 32) * 4;
    const size_t andOff = xorOff + xorStride * size_t(h);
    const size_t andStride = ((size_t(w) + 31) / 32) * 4;
    if (!b.has(xorOff, xorStride * size_t(h)) || off + size < xorOff + xorStride * size_t(h)) return false;
    const bool haveMask = b.has(andOff, andStride * size_t(h)) && off + size >= andOff + andStride * size_t(h);

    out->size = w;
    out->rgba.assign(size_t(w) * size_t(h) * 4, 0);
    bool anyAlpha = false;
    for (int y = 0; y < h; ++y) {
        const size_t row = xorOff + size_t(h - 1 - y) * xorStride;  // bottom-up
        for (int x = 0; x < w; ++x) {
            uint8_t r = 0, g = 0, bl = 0, a = 255;
            if (bpp == 32) {
                const size_t p = row + size_t(x) * 4;
                bl = b.d[p], g = b.d[p + 1], r = b.d[p + 2], a = b.d[p + 3];
                if (a) anyAlpha = true;
            } else if (bpp == 24) {
                const size_t p = row + size_t(x) * 3;
                bl = b.d[p], g = b.d[p + 1], r = b.d[p + 2];
            } else {
                const size_t bit = size_t(x) * bpp;
                const uint8_t byte = b.d[row + bit / 8];
                const unsigned idx = (byte >> (8 - bpp - bit % 8)) & ((1u << bpp) - 1);
                if (idx < colours && b.has(pal + idx * 4, 4)) {
                    const size_t p = pal + idx * 4;
                    bl = b.d[p], g = b.d[p + 1], r = b.d[p + 2];
                }
            }
            uint8_t *o = &out->rgba[(size_t(y) * size_t(w) + size_t(x)) * 4];
            o[0] = r, o[1] = g, o[2] = bl, o[3] = a;
        }
    }
    // 32-bit with alpha: that alpha. Otherwise (or a 32-bit one whose alpha is all 0) the mask says.
    if (bpp != 32 || !anyAlpha) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                bool clear = false;
                if (haveMask) {
                    const size_t row = andOff + size_t(h - 1 - y) * andStride;
                    clear = (b.d[row + size_t(x) / 8] >> (7 - x % 8)) & 1;
                }
                out->rgba[(size_t(y) * size_t(w) + size_t(x)) * 4 + 3] = clear ? 0 : 255;
            }
        }
    }
    return true;
}

void put32be(std::vector<uint8_t> &v, uint32_t x) {
    v.push_back(uint8_t(x >> 24)), v.push_back(uint8_t(x >> 16)), v.push_back(uint8_t(x >> 8)), v.push_back(uint8_t(x));
}

void chunk(std::vector<uint8_t> &png, const char *type, const std::vector<uint8_t> &data) {
    put32be(png, uint32_t(data.size()));
    const size_t start = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    put32be(png, uint32_t(crc32(0, png.data() + start, uInt(png.size() - start))));
}

uint64_t fnv(const std::string &s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}

}  // namespace

bool readIcon(const std::string &path, Icon *out) {
    Bytes b;
    if (!readAll(path, &b)) return false;
    Pe pe(b);
    if (!pe.parse()) return false;
    const auto top = pe.entries(0);
    const auto *groups = pe.type(top, 14);  // RT_GROUP_ICON
    const auto *icons = pe.type(top, 3);    // RT_ICON
    if (!groups || !icons) return false;
    const auto groupList = pe.entries(groups->off);
    if (groupList.empty()) return false;
    size_t goff;
    uint32_t gsize;
    if (!pe.firstData(groupList.front(), &goff, &gsize) || gsize < 6) return false;
    const uint16_t count = b.u16(goff + 4);
    // The largest entry (0 means 256), then the deepest colour
    int bestSize = 0, bestBits = -1;
    uint16_t bestId = 0;
    for (uint16_t i = 0; i < count && 6 + size_t(i + 1) * 14 <= gsize; ++i) {
        const size_t e = goff + 6 + size_t(i) * 14;
        const int sz = b.d[e] ? b.d[e] : 256;
        const int bits = b.u16(e + 6);
        if (sz > bestSize || (sz == bestSize && bits > bestBits)) bestSize = sz, bestBits = bits, bestId = b.u16(e + 12);
    }
    if (!bestSize) return false;
    for (const auto &e : pe.entries(icons->off)) {
        if (e.named || e.id != bestId) continue;
        size_t off;
        uint32_t size;
        if (!pe.firstData(e, &off, &size) || size < 8) return false;
        if (std::memcmp(&b.d[off], "\x89PNG\r\n\x1a\n", 8) == 0) {
            out->size = bestSize;
            out->png.assign(b.d.begin() + std::ptrdiff_t(off), b.d.begin() + std::ptrdiff_t(off + size));
            out->rgba.clear();
            return true;
        }
        return decodeDib(b, off, size, out);
    }
    return false;
}

std::vector<uint8_t> encodePng(const uint8_t *rgba, int width, int height) {
    if (!rgba || width <= 0 || height <= 0) return {};
    std::vector<uint8_t> raw;
    raw.reserve(size_t(height) * (size_t(width) * 4 + 1));
    for (int y = 0; y < height; ++y) {
        raw.push_back(0);  // filter: none
        raw.insert(raw.end(), rgba + size_t(y) * size_t(width) * 4, rgba + size_t(y + 1) * size_t(width) * 4);
    }
    uLongf zlen = compressBound(uLong(raw.size()));
    std::vector<uint8_t> z(zlen);
    if (compress2(z.data(), &zlen, raw.data(), uLong(raw.size()), 6) != Z_OK) return {};
    z.resize(zlen);
    std::vector<uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    std::vector<uint8_t> ihdr;
    put32be(ihdr, uint32_t(width)), put32be(ihdr, uint32_t(height));
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8-bit RGBA, deflate, no filter set, no interlace
    chunk(png, "IHDR", ihdr);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", {});
    return png;
}

std::vector<uint8_t> iconPng(const std::string &path) {
    Icon icon;
    if (!readIcon(path, &icon)) return {};
    if (!icon.png.empty()) return icon.png;
    return encodePng(icon.rgba.data(), icon.size, icon.size);
}

bool writeFile(const std::string &path, const std::vector<uint8_t> &data) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp" + std::to_string(::getpid());
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
        if (!f) { std::filesystem::remove(tmp, ec); return false; }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) std::filesystem::remove(tmp, ec);
    return !ec;
}

std::string cachedIconPng(const std::string &path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return "";
    const char *x = std::getenv("XDG_CACHE_HOME");
    const char *h = std::getenv("HOME");
    const std::string cache = (x && *x == '/') ? std::string(x) : std::string(h ? h : "/tmp") + "/.cache";
    char name[64];
    std::snprintf(name, sizeof name, "%016llx.png",
                  static_cast<unsigned long long>(fnv(path + '\n' + std::to_string(st.st_size) + '\n' + std::to_string(st.st_mtime))));
    const std::string out = cache + "/stillwater/exe-icons/" + name;
    const std::string none = out + ".none";  // read once and found nothing: not read again
    if (::access(out.c_str(), R_OK) == 0) return out;
    if (::access(none.c_str(), F_OK) == 0) return "";
    const std::vector<uint8_t> png = iconPng(path);
    if (png.empty()) { writeFile(none, {}); return ""; }
    return writeFile(out, png) ? out : std::string();
}

}  // namespace stillwater::pe
