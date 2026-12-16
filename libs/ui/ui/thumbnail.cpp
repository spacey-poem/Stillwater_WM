// Freedesktop thumbnail cache integration for the desktop/shelf icons.
//
// Image thumbnails: looks up ~/.cache/thumbnails/{normal,large,x-large,xx-large}/<md5>.png
//   (the freedesktop.org Thumbnail Managing Standard, v0.9.0).
//   For local image files that have no entry yet we decode the image directly with Skia and
//   write a 256-px (large) entry back so other apps (Nautilus, Thunar …) see it too.
//
// Video storyboards: reads ~/.cache/thumbnails/myshell-v2/<md5>.cbor (CBOR metadata) and
//   <md5>-story.webp (WebP sprite sheet) written by the myshell telemetry service.
//   The sprite is used to cycle preview frames on icon hover.
//
// All Skia I/O – both SVG and raster – is done here directly; host_.iconRgba() is NOT used
// for any of the new thumbnail paths.

#include "ui/thumbnail.hpp"
#include "util/fsguard.hpp"
#include "util/media_kind.hpp"
#include "util/appimage.hpp"
#include "util/pe_icon.hpp"

// --- Skia ---
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkStream.h"
#include "include/core/SkDataTable.h"
#include "include/encode/SkPngEncoder.h"
#include "modules/svg/include/SkSVGDOM.h"
#include "modules/svg/include/SkSVGRenderContext.h"
#include "modules/svg/include/SkSVGSVG.h"

// --- POSIX / OS ---
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <zlib.h>

extern char **environ;

// --- C++ ---
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <atomic>
#include <vector>

// MD5 (RFC 1321) – tiny self-contained implementation, used only for the
// freedesktop cache-file name: md5(file://…encoded-uri…).
// We only need lowercase hex output.
namespace {

struct Md5Ctx {
    uint32_t lo, hi;
    uint32_t a, b, c, d;
    uint8_t  buf[64];
    uint32_t block[16];
};

static uint32_t F(uint32_t x, uint32_t y, uint32_t z) { return (x & y) | (~x & z); }
static uint32_t G(uint32_t x, uint32_t y, uint32_t z) { return (x & z) | (y & ~z); }
static uint32_t H(uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; }
static uint32_t I_(uint32_t x, uint32_t y, uint32_t z) { return y ^ (x | ~z); }
static uint32_t rotl(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void md5_step(uint32_t *block, uint32_t &a, uint32_t &b, uint32_t &c, uint32_t &d) {
    uint32_t aa = a, bb = b, cc = c, dd = d;
    static const uint32_t T[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391
    };
    static const int S[] = {7,12,17,22, 5,9,14,20, 4,11,16,23, 6,10,15,21};
    for (int i = 0; i < 64; ++i) {
        uint32_t f, g2;
        if      (i < 16) { f = F(b,c,d); g2 = uint32_t(i); }
        else if (i < 32) { f = G(b,c,d); g2 = uint32_t(5*i+1) % 16; }
        else if (i < 48) { f = H(b,c,d); g2 = uint32_t(3*i+5) % 16; }
        else             { f = I_(b,c,d); g2 = uint32_t(7*i)   % 16; }
        uint32_t tmp = d; d = c; c = b;
        b += rotl(a + f + block[g2] + T[i], S[(i/16)*4 + i%4]);
        a = tmp;
    }
    a += aa; b += bb; c += cc; d += dd;
}

static void md5_process(Md5Ctx &ctx, const uint8_t *data) {
    uint32_t block[16];
    for (int i = 0; i < 16; ++i)
        block[i] = uint32_t(data[i*4]) | (uint32_t(data[i*4+1])<<8) | (uint32_t(data[i*4+2])<<16) | (uint32_t(data[i*4+3])<<24);
    md5_step(block, ctx.a, ctx.b, ctx.c, ctx.d);
}

static void md5_init(Md5Ctx &ctx) {
    ctx.lo = ctx.hi = 0;
    ctx.a = 0x67452301; ctx.b = 0xefcdab89; ctx.c = 0x98badcfe; ctx.d = 0x10325476;
}

static void md5_update(Md5Ctx &ctx, const void *data, size_t len) {
    const uint8_t *p = static_cast<const uint8_t *>(data);
    uint32_t lo = ctx.lo;
    if ((ctx.lo = lo + uint32_t(len << 3)) < lo) ++ctx.hi;
    ctx.hi += uint32_t(len >> 29);
    uint32_t used = (lo >> 3) & 0x3f;
    if (used) {
        uint32_t available = 64 - used;
        if (len < available) { memcpy(ctx.buf + used, p, len); return; }
        memcpy(ctx.buf + used, p, available);
        md5_process(ctx, ctx.buf);
        p += available; len -= available;
    }
    while (len >= 64) { md5_process(ctx, p); p += 64; len -= 64; }
    memcpy(ctx.buf, p, len);
}

static void md5_final(Md5Ctx &ctx, uint8_t out[16]) {
    uint32_t used = (ctx.lo >> 3) & 0x3f;
    ctx.buf[used++] = 0x80;
    uint32_t available = 64 - used;
    if (available < 8) { memset(ctx.buf + used, 0, available); md5_process(ctx, ctx.buf); used = 0; available = 64; }
    memset(ctx.buf + used, 0, available - 8);
    ctx.lo = ctx.lo; // already set
    ctx.buf[56] = uint8_t(ctx.lo);    ctx.buf[57] = uint8_t(ctx.lo >> 8);
    ctx.buf[58] = uint8_t(ctx.lo>>16); ctx.buf[59] = uint8_t(ctx.lo>>24);
    ctx.buf[60] = uint8_t(ctx.hi);    ctx.buf[61] = uint8_t(ctx.hi >> 8);
    ctx.buf[62] = uint8_t(ctx.hi>>16); ctx.buf[63] = uint8_t(ctx.hi>>24);
    md5_process(ctx, ctx.buf);
    for (int i = 0; i < 4; ++i) {
        out[i*4+0] = uint8_t((&ctx.a)[i]);      out[i*4+1] = uint8_t((&ctx.a)[i]>>8);
        out[i*4+2] = uint8_t((&ctx.a)[i]>>16);  out[i*4+3] = uint8_t((&ctx.a)[i]>>24);
    }
}

static std::string hexMd5(const std::string &s) {
    Md5Ctx ctx;
    md5_init(ctx);
    md5_update(ctx, s.data(), s.size());
    uint8_t digest[16];
    md5_final(ctx, digest);
    char hex[33];
    for (int i = 0; i < 16; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return std::string(hex, 32);
}

// ---- URI percent-encoding (RFC 3986 unreserved + path-safe) -------------------------

static bool isUnreserved(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c == '.' || c == '~' || c == '/';  // '/' kept for path
}

static std::string percentEncode(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (isUnreserved(char(c))) { out += char(c); }
        else { char buf[4]; snprintf(buf, 4, "%%%02X", c); out += buf; }
    }
    return out;
}

// ---- PNG tEXt metadata reader -------------------------------------------------------
// Reads Thumb::URI and Thumb::MTime from a freedesktop PNG thumbnail.
// Returns false if the PNG is not valid or the metadata does not match.
// We implement a minimal chunk scanner rather than pulling in libpng.

static bool readUint32BE(const uint8_t *p, uint32_t &v) {
    v = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    return true;
}

struct PngText { std::string key, value; };

static std::vector<PngText> scanPngText(const std::string &path) {
    std::vector<PngText> out;
    std::ifstream f(path, std::ios::binary);
    if (!f) return out;
    // PNG signature
    uint8_t sig[8];
    if (!f.read(reinterpret_cast<char *>(sig), 8)) return out;
    static const uint8_t kPngSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (memcmp(sig, kPngSig, 8) != 0) return out;
    for (;;) {
        uint8_t hdr[8];
        if (!f.read(reinterpret_cast<char *>(hdr), 8)) break;
        uint32_t len;
        readUint32BE(hdr, len);
        if (len > 0x7FFFFFFF) break;
        char type[5] = {};
        memcpy(type, hdr + 4, 4);
        if (strcmp(type, "tEXt") == 0) {
            std::vector<char> buf(len);
            if (!f.read(buf.data(), std::streamsize(len))) break;
            // Find the null separator between keyword and value
            size_t sep = 0;
            while (sep < len && buf[sep] != '\0') ++sep;
            if (sep < len) {
                PngText t;
                t.key   = std::string(buf.data(), sep);
                t.value = std::string(buf.data() + sep + 1, len - sep - 1);
                out.push_back(std::move(t));
            }
            f.seekg(4, std::ios::cur);  // skip CRC
        } else if (strcmp(type, "zTXt") == 0) {
            std::vector<uint8_t> buf(len);
            if (!f.read(reinterpret_cast<char *>(buf.data()), std::streamsize(len))) break;
            size_t sep = 0;
            while (sep < len && buf[sep] != '\0') ++sep;
            if (sep + 2 < len && buf[sep + 1] == 0) { // null separator followed by compression method 0 (deflate)
                std::string key(reinterpret_cast<char *>(buf.data()), sep);
                const uint8_t *compData = buf.data() + sep + 2;
                uLongf compLen = len - (sep + 2);
                uLongf destLen = 65536;
                std::vector<char> dest(destLen);
                if (uncompress(reinterpret_cast<Bytef *>(dest.data()), &destLen, compData, compLen) == Z_OK) {
                    PngText t;
                    t.key   = std::move(key);
                    t.value = std::string(dest.data(), destLen);
                    out.push_back(std::move(t));
                }
            }
            f.seekg(4, std::ios::cur);  // skip CRC
        } else if (strcmp(type, "IEND") == 0) {
            break;
        } else {
            f.seekg(std::streamsize(len) + 4, std::ios::cur);  // chunk data + CRC
        }
    }
    return out;
}

// ---- Minimal CBOR decoder for myshell-v2 storyboard metadata -----------------------
// Only supports the subset used by ThumbRecord::write():
//   - unsigned int (major type 0)
//   - negative int (major type 1)
//   - byte string (major type 2)
//   - text string (major type 3)
//   - array (major type 4)
//   - map (major type 5)
//   - simple/bool (major type 7, false=20, true=21)
//
// We just want: uri(str), mtime(int), story(bool), rec.s.{c,r,fw,fh,t:[int64...]}

struct CborValue {
    enum Type { Uint, Int, Bool, Text, Bytes, Array, Map, Null } type = Null;
    int64_t  i = 0;
    bool     b = false;
    std::string s;
    std::vector<CborValue> arr;
    std::vector<std::pair<CborValue, CborValue>> map;
};

struct CborReader {
    const uint8_t *p;
    const uint8_t *end;

    bool ok() const { return p <= end; }
    uint8_t byte() { return *p++; }

    uint64_t readUint(uint8_t info) {
        if (info < 24) return info;
        if (info == 24) { uint64_t v = *p++; return v; }
        if (info == 25) { uint64_t v = (uint64_t(p[0])<<8)|p[1]; p+=2; return v; }
        if (info == 26) { uint64_t v = (uint64_t(p[0])<<24)|(uint64_t(p[1])<<16)|(uint64_t(p[2])<<8)|p[3]; p+=4; return v; }
        if (info == 27) { uint64_t v=0; for(int i=0;i<8;++i){ v=(v<<8)|*p++; } return v; }
        return 0;
    }

    CborValue decode() {
        CborValue v;
        if (p >= end) return v;
        uint8_t b0 = byte();
        uint8_t major = b0 >> 5, info = b0 & 0x1f;
        if (major == 0) {
            v.type = CborValue::Uint; v.i = int64_t(readUint(info));
        } else if (major == 1) {
            v.type = CborValue::Int; v.i = -1 - int64_t(readUint(info));
        } else if (major == 2) {
            uint64_t len = readUint(info);
            v.type = CborValue::Bytes;
            if (p + len <= end) { v.s.assign(reinterpret_cast<const char *>(p), len); p += len; }
        } else if (major == 3) {
            uint64_t len = readUint(info);
            v.type = CborValue::Text;
            if (p + len <= end) { v.s.assign(reinterpret_cast<const char *>(p), len); p += len; }
        } else if (major == 4) {
            v.type = CborValue::Array;
            uint64_t n = readUint(info);
            for (uint64_t i = 0; i < n && p < end; ++i) v.arr.push_back(decode());
        } else if (major == 5) {
            v.type = CborValue::Map;
            uint64_t n = readUint(info);
            for (uint64_t i = 0; i < n && p < end; ++i) {
                CborValue k = decode(), val = decode();
                v.map.push_back({std::move(k), std::move(val)});
            }
        } else if (major == 7) {
            if (info == 20) { v.type = CborValue::Bool; v.b = false; }
            else if (info == 21) { v.type = CborValue::Bool; v.b = true; }
            else v.type = CborValue::Null;
        }
        return v;
    }
};

static const CborValue *cborGet(const CborValue &m, const char *key) {
    if (m.type != CborValue::Map) return nullptr;
    for (auto &kv : m.map) {
        if (kv.first.type == CborValue::Text && kv.first.s == key) return &kv.second;
        if (kv.first.type == CborValue::Uint || kv.first.type == CborValue::Int) {
            // integer-keyed maps (rec inner): skip
        }
    }
    return nullptr;
}

// ---- mkdir -p (like core/thumbnailcache.cpp:makeDirs) --------------------------------

static void makeDirs(const std::string &path) {
    std::string cur;
    for (char c : path) {
        cur += c;
        if (c == '/') {
            if (cur.size() > 1) ::mkdir(cur.c_str(), 0700);
        }
    }
    ::mkdir(path.c_str(), 0700);
}

// ---- env helper ----------------------------------------------------------------------
static std::string envOr(const char *var, const std::string &def) {
    const char *v = ::getenv(var);
    return (v && v[0]) ? std::string(v) : def;
}

// ---- path helpers -------------------------------------------------------------------
static std::string home() { return envOr("HOME", "/root"); }
static bool endsWith(const std::string &s, const char *sfx) {
    size_t sl = strlen(sfx);
    return s.size() >= sl && s.compare(s.size() - sl, sl, sfx) == 0;
}

}  // namespace

namespace stillwater::ui {

// ==================================================================================
// ThumbnailCache – static helpers
// ==================================================================================

std::string ThumbnailCache::cacheRoot() {
    return envOr("XDG_CACHE_HOME", home() + "/.cache") + "/thumbnails";
}

std::string ThumbnailCache::canonicalUri(const std::string &path) {
    char resolved[PATH_MAX];
    const char *rp = ::realpath(path.c_str(), resolved);
    const std::string abs = rp ? std::string(rp) : path;
    return "file://" + percentEncode(abs);
}

std::string ThumbnailCache::uriMd5(const std::string &uri) {
    return hexMd5(uri);
}

bool ThumbnailCache::isVideoMime(const std::string &mime, const std::string &path) { return stillwater::media::isVideo(mime, path); }

bool ThumbnailCache::isImageMime(const std::string &mime, const std::string &path) { return stillwater::media::isImage(mime, path); }

bool ThumbnailCache::isPdfMime(const std::string &mime, const std::string &path) { return stillwater::media::isPdf(mime, path); }

bool ThumbnailCache::isAudioMime(const std::string &mime, const std::string &path) { return stillwater::media::isAudio(mime, path); }

bool ThumbnailCache::isAppImageMime(const std::string &mime, const std::string &path) {
    return mime.find("appimage") != std::string::npos || stillwater::appimage::hasAppImageName(path);
}

bool ThumbnailCache::isWindowsExeMime(const std::string &mime, const std::string &path) {
    if (mime == "application/x-msdownload" || mime == "application/vnd.microsoft.portable-executable" ||
        mime == "application/x-ms-dos-executable" || mime == "application/x-dosexec")
        return true;
    if (path.size() < 5) return false;
    std::string ext = path.substr(path.size() - 4);
    for (auto &c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".exe";
}

static bool isThumbableMime(const std::string &mime, const std::string &path) {
    return ThumbnailCache::isImageMime(mime, path) ||
           ThumbnailCache::isVideoMime(mime, path) ||
           ThumbnailCache::isPdfMime(mime, path) ||
           ThumbnailCache::isAudioMime(mime, path);
}

// Is this path inside a mounted myshell vault (fuse.myshell-vault)?
// Thumbnails for vault files are managed by the vault daemon (stored encrypted in packs
// beside the files, exposed over FUSE as .myshell-thumbnails/<path> and .myshell-storyboards/<path>).
static bool parseVaultPath(const std::string &path, std::string &vaultMount, std::string &relPath) {
    if (path.empty() || path[0] != '/') return false;
    const stillwater::fsguard::Mount m = stillwater::fsguard::mountFor(path);
    if (m.type != "fuse.myshell-vault" || path.size() <= m.root.size()) return false;
    vaultMount = m.root;
    relPath = path.substr(m.root.size());
    if (relPath.empty() || relPath[0] != '/') return false;
    if (relPath == "/.myshell-thumbnails" || relPath.rfind("/.myshell-thumbnails/", 0) == 0 ||
        relPath == "/.myshell-storyboards" || relPath.rfind("/.myshell-storyboards/", 0) == 0) {
        return false;
    }
    return true;
}

// The vault sets user.myshell.vault.thumbnail on a file once it keeps a thumbnail of it.
static bool vaultHasThumb(const std::string &path) {
    char c;
    return ::getxattr(path.c_str(), "user.myshell.vault.thumbnail", &c, 1) > 0;
}

// ==================================================================================
// ThumbnailCache – private: PNG thumbnail lookup (freedesktop spec)
// ==================================================================================

sk_sp<SkImage> ThumbnailCache::lookupFreedesktop(const std::string &uri, const std::string &md5,
                                                  int64_t mtime, int64_t size) {
    static const char *kFlavors[] = {"xx-large", "x-large", "large", "normal"};
    const std::string root = cacheRoot();
    for (const char *flavor : kFlavors) {
        const std::string candidate = root + "/" + flavor + "/" + md5 + ".png";
        // Check existence and validate metadata
        std::vector<PngText> meta = scanPngText(candidate);
        if (meta.empty()) continue;
        std::string thumbUri, thumbMtime, thumbSize;
        for (auto &t : meta) {
            if (t.key == "Thumb::URI")   thumbUri   = t.value;
            if (t.key == "Thumb::MTime") thumbMtime = t.value;
            if (t.key == "Thumb::Size")  thumbSize  = t.value;
        }
        if (!thumbUri.empty() && thumbUri != uri) continue;
        // mtime check: the stored value must match the file's current mtime
        int64_t storedMtime = thumbMtime.empty() ? 0 : int64_t(std::stoll(thumbMtime));
        if (mtime != 0 && storedMtime != mtime) continue;
        // size check (optional field)
        if (size != 0 && !thumbSize.empty()) {
            int64_t storedSize = int64_t(std::stoll(thumbSize));
            if (storedSize != size) continue;
        }
        // Validation passed – decode the PNG
        if (sk_sp<SkData> d = SkData::MakeFromFileName(candidate.c_str())) {
            sk_sp<SkImage> img = SkImages::DeferredFromEncodedData(d);
            if (img) return img;
        }
    }
    return nullptr;
}

// ==================================================================================
// ThumbnailCache – private: write thumbnail back to freedesktop cache
// ==================================================================================

bool ThumbnailCache::contributeFreedesktop(const std::string &, const std::string &uri,
                                           const std::string &md5,
                                           const std::string &mime, int64_t mtime, int64_t size,
                                           const sk_sp<SkImage> &image) {
    if (!image) return false;

    // Scale to at most 256×256 (the "large" flavour).
    constexpr int kThumbPx = 256;
    const int srcW = image->width(), srcH = image->height();
    if (srcW <= 0 || srcH <= 0) return false;
    const float scale = std::min(1.f, std::min(float(kThumbPx) / float(srcW),
                                               float(kThumbPx) / float(srcH)));
    const int dstW = std::max(1, int(std::round(float(srcW) * scale)));
    const int dstH = std::max(1, int(std::round(float(srcH) * scale)));

    SkBitmap bm;
    bm.allocPixels(SkImageInfo::MakeN32Premul(dstW, dstH));
    bm.eraseColor(SK_ColorTRANSPARENT);
    {
        SkCanvas c(bm);
        SkPaint p;
        c.drawImageRect(image, SkRect::MakeIWH(dstW, dstH),
                        SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &p);
    }
    bm.setImmutable();

    // Build the tEXt metadata table.
    // SkPngEncoder::Options::fComments takes pairs: keyword, text, keyword, text, ...
    const std::string mtimeStr = std::to_string(mtime);
    const std::string sizeStr  = std::to_string(size);
    static const char *kSoftware = "myshell-plugin";
    // SkDataTable::MakeCopyArrays: arrays[i] is the i-th entry, lens[i] its size (including \0)
    // The PNG tEXt comment table: 2i-th entry = keyword, (2i+1)-th entry = text (no null in text value)
    // Per SkPngEncoder.h: "2i-th entry is keyword, (2i+1)-th entry is text"
    // So we pass 10 entries total (5 key-value pairs).
    static const char *keys[]   = {"Thumb::URI", "Thumb::MTime", "Thumb::Size", "Thumb::Mimetype", "Software"};
    std::vector<const void *> kvPtrs;
    std::vector<size_t>       kvSizes;
    const std::string values[] = {uri, mtimeStr, sizeStr, mime, std::string(kSoftware)};
    for (int i = 0; i < 5; ++i) {
        kvPtrs.push_back(static_cast<const void *>(keys[i]));
        kvSizes.push_back(strlen(keys[i]) + 1);
        kvPtrs.push_back(static_cast<const void *>(values[i].c_str()));
        kvSizes.push_back(values[i].size() + 1);
    }
    sk_sp<SkDataTable> comments = SkDataTable::MakeCopyArrays(kvPtrs.data(), kvSizes.data(),
                                                               int(kvPtrs.size()));

    SkPngEncoder::Options opts;
    opts.fComments = comments;

    SkDynamicMemoryWStream stream;
    SkPixmap pm;
    if (!bm.peekPixels(&pm)) return false;
    if (!SkPngEncoder::Encode(&stream, pm, opts)) return false;
    sk_sp<SkData> encoded = stream.detachAsData();
    if (!encoded || encoded->size() == 0) return false;

    // Atomic write: write to temp file (mode 0600) then rename
    const std::string dir = cacheRoot() + "/large";
    makeDirs(dir);
    const std::string dest = dir + "/" + md5 + ".png";
    const std::string tmp  = dest + ".tmp-" + std::to_string(::getpid());
    {
        int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) return false;
        const uint8_t *data = static_cast<const uint8_t *>(encoded->data());
        size_t remaining = encoded->size();
        while (remaining > 0) {
            ssize_t n = ::write(fd, data, remaining);
            if (n <= 0) { ::close(fd); ::unlink(tmp.c_str()); return false; }
            data += n; remaining -= size_t(n);
        }
        ::close(fd);
    }
    if (::rename(tmp.c_str(), dest.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

// ==================================================================================
// ThumbnailCache – private: storyboard loader (myshell-v2 format)
// ==================================================================================

std::shared_ptr<Storyboard> ThumbnailCache::loadStoryboard(const std::string &uri,
                                                            const std::string &md5,
                                                            int64_t mtime) {
    const std::string base = cacheRoot() + "/myshell-v2/" + md5;
    const std::string cborPath = base + ".cbor";
    const std::string webpPath = base + "-story.webp";

    // Read the CBOR metadata file
    std::ifstream fin(cborPath, std::ios::binary);
    if (!fin) return nullptr;
    std::vector<uint8_t> cborData((std::istreambuf_iterator<char>(fin)),
                                   std::istreambuf_iterator<char>());
    if (cborData.empty()) return nullptr;

    CborReader reader{cborData.data(), cborData.data() + cborData.size()};
    CborValue root = reader.decode();
    if (root.type != CborValue::Map) return nullptr;

    // Validate uri and mtime
    const CborValue *uriV = cborGet(root, "uri");
    if (!uriV || uriV->type != CborValue::Text || uriV->s != uri) return nullptr;
    const CborValue *mtimeV = cborGet(root, "mtime");
    if (!mtimeV) return nullptr;
    int64_t storedMtime = (mtimeV->type == CborValue::Uint) ? mtimeV->i :
                          (mtimeV->type == CborValue::Int)  ? mtimeV->i : 0;
    if (storedMtime != mtime) return nullptr;

    // Check story flag
    const CborValue *storyV = cborGet(root, "story");
    if (!storyV || storyV->type != CborValue::Bool || !storyV->b) return nullptr;

    // Parse the rec.s storyboard layout
    const CborValue *recV = cborGet(root, "rec");
    if (!recV || recV->type != CborValue::Map) return nullptr;
    const CborValue *sV = cborGet(*recV, "s");
    if (!sV || sV->type != CborValue::Map) return nullptr;

    auto getInt = [](const CborValue &m, const char *key, int def) -> int {
        const CborValue *v = cborGet(m, key);
        if (!v) return def;
        if (v->type == CborValue::Uint || v->type == CborValue::Int) return int(v->i);
        return def;
    };

    auto sb = std::make_shared<Storyboard>();
    sb->cols   = getInt(*sV, "c",  0);
    sb->rows   = getInt(*sV, "r",  0);
    sb->frameW = getInt(*sV, "fw", 0);
    sb->frameH = getInt(*sV, "fh", 0);

    // Frame time array
    const CborValue *tV = cborGet(*sV, "t");
    if (tV && tV->type == CborValue::Array) {
        for (const CborValue &tv : tV->arr) {
            if (tv.type == CborValue::Uint || tv.type == CborValue::Int)
                sb->timesMs.push_back(tv.i);
        }
    }
    sb->frames = sb->cols * sb->rows;

    // Load the WebP sprite sheet
    if (sk_sp<SkData> d = SkData::MakeFromFileName(webpPath.c_str())) {
        sb->sprite = SkImages::DeferredFromEncodedData(d);
    }
    if (!sb->valid()) return nullptr;

    return sb;
}

// ==================================================================================
// ThumbnailCache – loadIconOrImage: load SVG or raster with Skia directly
// ==================================================================================

sk_sp<SkImage> ThumbnailCache::loadIconOrImage(const std::string &path, int targetSize) {
    if (path.empty()) return nullptr;

    // Try SVG first
    if (endsWith(path, ".svg")) {
        if (sk_sp<SkData> data = SkData::MakeFromFileName(path.c_str())) {
            SkMemoryStream stream(std::move(data));
            if (sk_sp<SkSVGDOM> dom = SkSVGDOM::Builder().make(stream)) {
                const int px = targetSize > 0 ? targetSize : 96;
                SkBitmap bm;
                bm.allocPixels(SkImageInfo::MakeN32Premul(px, px));
                bm.eraseColor(SK_ColorTRANSPARENT);
                SkCanvas c(bm);
                const SkSize box = SkSize::Make(float(px), float(px));
                SkSize own = box;
                if (SkSVGSVG *root = dom->getRoot())
                    own = root->intrinsicSize(SkSVGLengthContext(box));
                if (own.isEmpty()) own = box;
                const float s = std::min(float(px) / own.width(), float(px) / own.height());
                c.translate((float(px) - own.width() * s) / 2.f,
                            (float(px) - own.height() * s) / 2.f);
                c.scale(s, s);
                dom->setContainerSize(own);
                dom->render(&c);
                bm.setImmutable();
                return bm.asImage();
            }
        }
    }

    // Raster fallback (PNG, JPEG, WebP, …)
    if (sk_sp<SkData> d = SkData::MakeFromFileName(path.c_str())) {
        return SkImages::DeferredFromEncodedData(d);
    }
    return nullptr;
}

// CBOR encoding helpers
static void writeCborUint(std::vector<uint8_t> &out, uint8_t major, uint64_t val) {
    uint8_t m = uint8_t(major << 5);
    if (val < 24) {
        out.push_back(uint8_t(m | val));
    } else if (val <= 0xFF) {
        out.push_back(uint8_t(m | 24));
        out.push_back(uint8_t(val));
    } else if (val <= 0xFFFF) {
        out.push_back(uint8_t(m | 25));
        out.push_back(uint8_t((val >> 8) & 0xFF));
        out.push_back(uint8_t(val & 0xFF));
    } else if (val <= 0xFFFFFFFF) {
        out.push_back(uint8_t(m | 26));
        out.push_back(uint8_t((val >> 24) & 0xFF));
        out.push_back(uint8_t((val >> 16) & 0xFF));
        out.push_back(uint8_t((val >> 8) & 0xFF));
        out.push_back(uint8_t(val & 0xFF));
    } else {
        out.push_back(uint8_t(m | 27));
        for (int i = 7; i >= 0; --i) {
            out.push_back(uint8_t((val >> (i * 8)) & 0xFF));
        }
    }
}

static void writeCborText(std::vector<uint8_t> &out, const std::string &s) {
    writeCborUint(out, 3, s.size());
    out.insert(out.end(), s.begin(), s.end());
}

static void writeCborInt(std::vector<uint8_t> &out, int64_t v) {
    if (v >= 0) {
        writeCborUint(out, 0, uint64_t(v));
    } else {
        writeCborUint(out, 1, uint64_t(-1 - v));
    }
}

static void writeCborBool(std::vector<uint8_t> &out, bool b) {
    out.push_back(uint8_t((7 << 5) | (b ? 21 : 20)));
}

bool ThumbnailCache::writeV2Cbor(const std::string &uri, const std::string &md5,
                                 int64_t mtime, int64_t size,
                                 int cols, int rows, int fw, int fh,
                                 const std::vector<int64_t> &timesMs) {
    std::vector<uint8_t> out;
    writeCborUint(out, 5, 6);

    writeCborText(out, "uri");
    writeCborText(out, uri);

    writeCborText(out, "mtime");
    writeCborInt(out, mtime);

    writeCborText(out, "size");
    writeCborInt(out, size);

    writeCborText(out, "poster");
    writeCborBool(out, true);

    writeCborText(out, "story");
    writeCborBool(out, (cols > 0 && rows > 0));

    writeCborText(out, "rec");
    writeCborUint(out, 5, 3);
    writeCborText(out, "v");
    writeCborInt(out, 1);
    writeCborText(out, "k");
    writeCborInt(out, 2);
    writeCborText(out, "s");

    writeCborUint(out, 5, 5);
    writeCborText(out, "c");
    writeCborInt(out, cols);
    writeCborText(out, "r");
    writeCborInt(out, rows);
    writeCborText(out, "fw");
    writeCborInt(out, fw);
    writeCborText(out, "fh");
    writeCborInt(out, fh);
    writeCborText(out, "t");
    writeCborUint(out, 4, timesMs.size());
    for (int64_t t : timesMs) {
        writeCborInt(out, t);
    }

    const std::string dir = cacheRoot() + "/myshell-v2";
    makeDirs(dir);
    const std::string dest = dir + "/" + md5 + ".cbor";
    const std::string tmp = dest + ".tmp-" + std::to_string(::getpid());
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    ssize_t n = ::write(fd, out.data(), out.size());
    ::close(fd);
    if (n != ssize_t(out.size())) {
        ::unlink(tmp.c_str());
        return false;
    }
    if (::rename(tmp.c_str(), dest.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

// myshell-thumbnailer (tools/thumbnailer): beside this program (the build tree, or $PREFIX/bin), else on PATH.
static std::string findThumbnailer() {
    static std::string cached;
    if (!cached.empty()) return cached;
    char self[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n > 0) {
        std::string dir(self, size_t(n));
        dir.resize(dir.rfind('/') + 1);
        if (::access((dir + "myshell-thumbnailer").c_str(), X_OK) == 0) return cached = dir + "myshell-thumbnailer";
    }
    const char *pathEnv = std::getenv("PATH");
    if (pathEnv) {
        std::stringstream ss(pathEnv);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            std::string p = dir + "/myshell-thumbnailer";
            if (!dir.empty() && ::access(p.c_str(), X_OK) == 0) return cached = p;
        }
    }
    return "";
}

static bool copyFileAtomic(const std::string &src, const std::string &dst) {
    int inFd = ::open(src.c_str(), O_RDONLY);
    if (inFd < 0) return false;
    const std::string tmp = dst + ".tmp-" + std::to_string(::getpid());
    int outFd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (outFd < 0) {
        ::close(inFd);
        return false;
    }
    char buf[16384];
    ssize_t n;
    bool ok = true;
    while ((n = ::read(inFd, buf, sizeof(buf))) > 0) {
        if (::write(outFd, buf, n) != n) {
            ok = false;
            break;
        }
    }
    if (n < 0) ok = false;
    ::close(inFd);
    ::close(outFd);
    if (!ok) {
        ::unlink(tmp.c_str());
        return false;
    }
    if (::rename(tmp.c_str(), dst.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

ThumbInfo ThumbnailCache::loadVaultThumbnail(const std::string &vMount, const std::string &vRel,
                                               const std::string &path, const std::string &mime) {
    ThumbInfo info;
    info.checked = true;
    info.isVideo = isVideoMime(mime, path);

    // 1. Vault poster thumbnail (.myshell-thumbnails/<path>)
    const std::string posterPath = vMount + "/.myshell-thumbnails" + vRel;
    if (sk_sp<SkData> d = SkData::MakeFromFileName(posterPath.c_str())) {
        info.image = SkImages::DeferredFromEncodedData(d);
    }

    // 2. Video storyboard (.myshell-storyboards/<path> + user.myshell.thumb.story)
    if (info.isVideo) {
        const std::string storyPath = vMount + "/.myshell-storyboards" + vRel;
        char storyBuf[4096];
        ssize_t sn = ::getxattr(path.c_str(), "user.myshell.thumb.story", storyBuf, sizeof(storyBuf) - 1);
        if (sn > 0) {
            storyBuf[sn] = '\0';
            std::string s(storyBuf);
            size_t semi = s.find(';');
            if (semi != std::string::npos) {
                int cols = 0, rows = 0, fw = 0, fh = 0;
                if (sscanf(s.substr(0, semi).c_str(), "%d,%d,%d,%d", &cols, &rows, &fw, &fh) == 4 &&
                    cols > 0 && rows > 0 && fw > 0 && fh > 0) {
                    auto sb = std::make_shared<Storyboard>();
                    sb->cols = cols;
                    sb->rows = rows;
                    sb->frameW = fw;
                    sb->frameH = fh;
                    sb->frames = cols * rows;
                    std::stringstream ss(s.substr(semi + 1));
                    std::string item;
                    while (std::getline(ss, item, ',')) {
                        if (!item.empty()) {
                            try { sb->timesMs.push_back(std::stoll(item)); } catch (...) {}
                        }
                    }
                    if (sk_sp<SkData> d = SkData::MakeFromFileName(storyPath.c_str())) {
                        sb->sprite = SkImages::DeferredFromEncodedData(d);
                    }
                    if (sb->valid()) {
                        info.story = std::move(sb);
                    }
                }
            }
        }
    }
    return info;
}

static bool writeBytesAtomic(const std::string &dst, const void *data, size_t len) {
    const std::string tmp = dst + ".tmp-" + std::to_string(::getpid());
    int outFd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (outFd < 0) return false;
    const auto *p = static_cast<const uint8_t *>(data);
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::write(outFd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(outFd);
            ::unlink(tmp.c_str());
            return false;
        }
        off += size_t(n);
    }
    ::close(outFd);
    if (::rename(tmp.c_str(), dst.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

static bool writeAllFd(int fd, const void *data, size_t len) {
    const auto *p = static_cast<const uint8_t *>(data);
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += size_t(n);
    }
    return true;
}

static bool readAllFd(int fd, void *data, size_t len) {
    auto *p = static_cast<uint8_t *>(data);
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::read(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += size_t(n);
    }
    return true;
}

bool ThumbnailCache::ensureWorker() {
    if (workerFd_ >= 0) return true;
    const std::string helper = findThumbnailer();
    if (helper.empty()) return false;

    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return false;
    ::fcntl(sv[1], F_SETFD, 0);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    const std::string fdStr = std::to_string(sv[1]);
    char *argv[] = {
        const_cast<char *>("myshell-thumbnailer"),
        const_cast<char *>("--fd"),
        const_cast<char *>(fdStr.c_str()),
        nullptr
    };

    pid_t pid = -1;
    int err = ::posix_spawnp(&pid, helper.c_str(), &actions, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(sv[1]);

    if (err != 0) {
        ::close(sv[0]);
        return false;
    }
    workerFd_ = sv[0];
    workerPid_ = pid;
    return true;
}

void ThumbnailCache::closeWorker() {
    if (workerFd_ >= 0) {
        ::close(workerFd_);
        workerFd_ = -1;
    }
    if (workerPid_ > 0) {
        int st = 0;
        ::waitpid(workerPid_, &st, 0);
        workerPid_ = -1;
    }
}

// An AppImage's icon, read from its SquashFS image (stillwater::appimage), as its thumbnail
void ThumbnailCache::processAppImageJob(const Job &job) {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    std::string work = std::string(rt && *rt ? rt : "/tmp") + "/thumb-appimage-XXXXXX";
    bool got = false;
    if (::mkdtemp(work.data())) {
        stillwater::appimage::Meta meta;
        if (stillwater::appimage::readMeta(job.path, work, &meta) && !meta.iconFile.empty()) {
            if (sk_sp<SkImage> img = loadIconOrImage(meta.iconFile, 256)) {
                const std::string uri = canonicalUri(job.path);
                contributeFreedesktop(job.path, uri, uriMd5(uri), job.mime, job.mtime, job.size, img);
                got = true;
            }
        }
        std::error_code ec;
        std::filesystem::remove_all(work, ec);
    }
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mu_);
        pending_.erase(job.path);
        if (!got) failed_.insert(job.path);
        completed_.push_back(job.path);
        cb = wakeCb_;
    }
    if (cb) cb();
}

// A Windows program's icon, read from its resources (stillwater::pe), as its thumbnail
void ThumbnailCache::processExeJob(const Job &job) {
    bool got = false;
    const std::vector<uint8_t> png = stillwater::pe::iconPng(job.path);
    if (!png.empty()) {
        const char *rt = std::getenv("XDG_RUNTIME_DIR");
        std::string tmp = std::string(rt && *rt ? rt : "/tmp") + "/thumb-exe-XXXXXX";
        const int fd = ::mkstemp(tmp.data());
        if (fd >= 0) {
            const bool written = ::write(fd, png.data(), png.size()) == ssize_t(png.size());
            ::close(fd);
            if (written) {
                if (sk_sp<SkImage> img = loadIconOrImage(tmp, 256)) {
                    const std::string uri = canonicalUri(job.path);
                    contributeFreedesktop(job.path, uri, uriMd5(uri), job.mime, job.mtime, job.size, img);
                    got = true;
                }
            }
            ::unlink(tmp.c_str());
        }
    }
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mu_);
        pending_.erase(job.path);
        if (!got) failed_.insert(job.path);
        completed_.push_back(job.path);
        cb = wakeCb_;
    }
    if (cb) cb();
}

void ThumbnailCache::processBatch(std::vector<Job> &batch) {
    // AppImages and Windows programs are read here (never over slow/remote mounts); the rest go to the thumbnailer
    for (auto it = batch.begin(); it != batch.end();) {
        if (isAppImageMime(it->mime, it->path)) {
            if (!stillwater::fsguard::slowReads(it->path)) processAppImageJob(*it);
            it = batch.erase(it);
        } else if (isWindowsExeMime(it->mime, it->path)) {
            if (!stillwater::fsguard::slowReads(it->path)) processExeJob(*it);
            it = batch.erase(it);
        } else {
            ++it;
        }
    }
    if (batch.empty()) return;

    auto failAll = [&](size_t from) {
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (size_t i = from; i < batch.size(); ++i) {
                pending_.erase(batch[i].path);
                failed_.insert(batch[i].path);
                completed_.push_back(batch[i].path);
            }
            cb = wakeCb_;
        }
        if (cb) cb();
    };

    if (!ensureWorker()) {
        failAll(0);
        return;
    }

    // Pipeline all jobs in the batch over the persistent Unix socket.
    std::vector<int64_t> ids;
    ids.reserve(batch.size());
    for (size_t i = 0; i < batch.size(); ++i) {
        const int64_t id = nextJobId_++;
        ids.push_back(id);
        std::vector<uint8_t> req;
        writeCborUint(req, 5, 3);
        writeCborText(req, "op");
        writeCborText(req, "job");
        writeCborText(req, "id");
        writeCborInt(req, id);
        writeCborText(req, "path");
        writeCborText(req, batch[i].path);

        const uint32_t beLen = htonl(uint32_t(req.size()));
        if (!writeAllFd(workerFd_, &beLen, 4) || !writeAllFd(workerFd_, req.data(), req.size())) {
            closeWorker();
            if (i == 0) {
                // Retry once on a fresh worker before failing.
                if (!ensureWorker() || !writeAllFd(workerFd_, &beLen, 4) || !writeAllFd(workerFd_, req.data(), req.size())) {
                    closeWorker();
                    failAll(0);
                    return;
                }
            } else {
                // Re-queue unsent jobs.
                std::lock_guard<std::mutex> lock(mu_);
                for (size_t k = batch.size(); k-- > i;) {
                    queue_.push_front(std::move(batch[k]));
                }
                batch.resize(i);
                break;
            }
        }
    }

    static constexpr uint32_t kMaxRespBytes = 64u * 1024u * 1024u;
    std::vector<std::pair<std::string, bool>> results;
    results.reserve(batch.size());

    for (size_t i = 0; i < batch.size(); ++i) {
        uint32_t beLen = 0;
        if (!readAllFd(workerFd_, &beLen, 4)) {
            closeWorker();
            // Mark the in-flight item that crashed the worker as failed, re-queue the rest.
            results.emplace_back(batch[i].path, false);
            {
                std::lock_guard<std::mutex> lock(mu_);
                for (size_t k = batch.size(); k-- > i + 1;) {
                    queue_.push_front(std::move(batch[k]));
                }
            }
            break;
        }
        const uint32_t respLen = ntohl(beLen);
        if (respLen == 0 || respLen > kMaxRespBytes) {
            closeWorker();
            results.emplace_back(batch[i].path, false);
            {
                std::lock_guard<std::mutex> lock(mu_);
                for (size_t k = batch.size(); k-- > i + 1;) {
                    queue_.push_front(std::move(batch[k]));
                }
            }
            break;
        }
        std::vector<uint8_t> resp(respLen);
        if (!readAllFd(workerFd_, resp.data(), respLen)) {
            closeWorker();
            results.emplace_back(batch[i].path, false);
            {
                std::lock_guard<std::mutex> lock(mu_);
                for (size_t k = batch.size(); k-- > i + 1;) {
                    queue_.push_front(std::move(batch[k]));
                }
            }
            break;
        }

        CborReader reader{resp.data(), resp.data() + resp.size()};
        CborValue root = reader.decode();
        size_t jobIdx = i;
        if (root.type == CborValue::Map) {
            if (const CborValue *idV = cborGet(root, "id");
                idV && (idV->type == CborValue::Uint || idV->type == CborValue::Int)) {
                for (size_t j = 0; j < ids.size(); ++j) {
                    if (ids[j] == idV->i) { jobIdx = j; break; }
                }
            }
        }
        const Job &job = batch[jobIdx];
        bool gotThumb = false;
        if (root.type == CborValue::Map) {
            const CborValue *opV = cborGet(root, "op");
            const CborValue *recV = cborGet(root, "rec");
            if (opV && opV->type == CborValue::Text && opV->s == "done" && recV && recV->type == CborValue::Map) {
                const std::string uri = canonicalUri(job.path);
                const std::string md5 = uriMd5(uri);
                const CborValue *pgV = cborGet(*recV, "p");  // the poster (\"pg\" is a PDF's page count)
                if (pgV && pgV->type == CborValue::Bytes && !pgV->s.empty()) {
                    if (sk_sp<SkData> data = SkData::MakeWithCopy(pgV->s.data(), pgV->s.size())) {
                        if (sk_sp<SkImage> posterImg = SkImages::DeferredFromEncodedData(data)) {
                            gotThumb = true;
                            contributeFreedesktop(job.path, uri, md5, job.mime, job.mtime, job.size, posterImg);
                            const std::string v2Dir = cacheRoot() + "/myshell-v2";
                            makeDirs(v2Dir);
                            writeBytesAtomic(v2Dir + "/" + md5 + "-poster.webp", pgV->s.data(), pgV->s.size());
                        }
                    }
                }
                const CborValue *sV = cborGet(*recV, "s");
                if (sV && sV->type == CborValue::Map) {
                    auto getInt = [](const CborValue &m, const char *key, int def) -> int {
                        const CborValue *v = cborGet(m, key);
                        if (!v) return def;
                        if (v->type == CborValue::Uint || v->type == CborValue::Int) return int(v->i);
                        return def;
                    };
                    const int cols = getInt(*sV, "c", 0);
                    const int rows = getInt(*sV, "r", 0);
                    const int fw = getInt(*sV, "fw", 0);
                    const int fh = getInt(*sV, "fh", 0);
                    std::vector<int64_t> timesMs;
                    if (const CborValue *tV = cborGet(*sV, "t"); tV && tV->type == CborValue::Array) {
                        for (const CborValue &tv : tV->arr) {
                            if (tv.type == CborValue::Uint || tv.type == CborValue::Int) timesMs.push_back(tv.i);
                        }
                    }
                    const CborValue *iV = cborGet(*sV, "i");
                    if (iV && iV->type == CborValue::Bytes && !iV->s.empty() && cols > 0 && rows > 0) {
                        const std::string v2Dir = cacheRoot() + "/myshell-v2";
                        makeDirs(v2Dir);
                        writeBytesAtomic(v2Dir + "/" + md5 + "-story.webp", iV->s.data(), iV->s.size());
                        writeV2Cbor(uri, md5, job.mtime, job.size, cols, rows, fw, fh, timesMs);
                        gotThumb = true;
                    }
                }
            }
        }
        results.emplace_back(job.path, gotThumb);
    }

    if (!results.empty()) {
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (const auto &[path, ok] : results) {
                pending_.erase(path);
                if (!ok) failed_.insert(path);
                completed_.push_back(path);
            }
            cb = wakeCb_;
        }
        if (cb) cb();
    }
}

void ThumbnailCache::processJob(const Job &job) {
    std::string vMount, vRel;
    if (parseVaultPath(job.path, vMount, vRel)) {
        ThumbInfo info = loadVaultThumbnail(vMount, vRel, job.path, job.mime);
        const bool needPoster = !info.image;
        const bool needStory = info.isVideo && !info.story;

        // If we already have everything we need (or vault thumbnail generation is disabled),
        // publish the result without asking the vault daemon to generate anything.
        if ((!needPoster && !needStory) || !vaultThumbnailsEnabled()) {
            std::function<void()> cb;
            {
                std::lock_guard<std::mutex> lock(mu_);
                readyAsync_[job.path] = CacheEntry{info, job.mtime, job.size};
                pending_.erase(job.path);
                completed_.push_back(job.path);
                cb = wakeCb_;
            }
            if (cb) cb();
            return;
        }

        // If we already have a poster while waiting for a storyboard, publish the poster now.
        if (info.image) {
            std::function<void()> cb;
            {
                std::lock_guard<std::mutex> lock(mu_);
                readyAsync_[job.path] = CacheEntry{info, job.mtime, job.size};
                completed_.push_back(job.path);
                cb = wakeCb_;
            }
            if (cb) cb();
        }

        // Ask the vault to make it (it reads the file inside the vault, no plaintext leaves it).
        // If setxattr fails (e.g. ENOTSUP, EPERM, thumbnails=0, unmounted), do not poll for 30s.
        if (::setxattr(job.path.c_str(), "user.myshell.vault.thumbnails", "make", 4, 0) != 0) {
            std::function<void()> cb;
            {
                std::lock_guard<std::mutex> lock(mu_);
                readyAsync_[job.path] = CacheEntry{info, job.mtime, job.size};
                pending_.erase(job.path);
                if (!info.image) failed_.insert(job.path);
                completed_.push_back(job.path);
                cb = wakeCb_;
            }
            if (cb) cb();
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mu_);
            vaultWatch_[job.path] = VaultWatchEntry{
                vMount, vRel, job.mime, job.mtime, job.size,
                std::chrono::steady_clock::now() + std::chrono::seconds(30)
            };
        }
        return;
    }

    const std::string uri = canonicalUri(job.path);
    const std::string md5 = uriMd5(uri);

    char tmpTemplate[] = "/tmp/myshell-th-XXXXXX";
    char *tmpDir = ::mkdtemp(tmpTemplate);
    if (!tmpDir) return;
    const std::string outDir = tmpDir;

    const std::string helper = findThumbnailer();
    if (helper.empty()) {
        ::rmdir(outDir.c_str());
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(mu_);
            pending_.erase(job.path);
            failed_.insert(job.path);
            cb = wakeCb_;
        }
        if (cb) cb();
        return;
    }

    int pipeFds[2];
    if (::pipe2(pipeFds, O_CLOEXEC) != 0) {
        ::rmdir(outDir.c_str());
        return;
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    char *argv[] = {
        const_cast<char *>("myshell-thumbnailer"),
        const_cast<char *>(job.path.c_str()),
        const_cast<char *>(outDir.c_str()),
        nullptr
    };

    pid_t pid = -1;
    int spawnErr = posix_spawnp(&pid, helper.c_str(), &actions, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(pipeFds[1]);

    std::string output;
    if (spawnErr == 0) {
        char buf[1024];
        ssize_t n;
        while ((n = ::read(pipeFds[0], buf, sizeof(buf))) > 0) {
            output.append(buf, n);
        }
        ::close(pipeFds[0]);
        int status = 0;
        ::waitpid(pid, &status, 0);
    } else {
        ::close(pipeFds[0]);
    }

    // Parse stdout for story dimensions and timestamps
    int cols = 0, rows = 0, fw = 0, fh = 0;
    std::vector<int64_t> timesMs;
    size_t storyPos = output.find("story ");
    if (storyPos != std::string::npos) {
        size_t endPos = output.find(' ', storyPos + 6);
        std::string storyStr = (endPos != std::string::npos)
            ? output.substr(storyPos + 6, endPos - (storyPos + 6))
            : output.substr(storyPos + 6);
        size_t semi = storyStr.find(';');
        if (semi != std::string::npos) {
            std::string dims = storyStr.substr(0, semi);
            std::string times = storyStr.substr(semi + 1);
            if (sscanf(dims.c_str(), "%d,%d,%d,%d", &cols, &rows, &fw, &fh) == 4) {
                std::stringstream ss(times);
                std::string item;
                while (std::getline(ss, item, ',')) {
                    if (!item.empty()) {
                        try { timesMs.push_back(std::stoll(item)); } catch (...) {}
                    }
                }
            }
        }
    }

    bool gotThumb = false;
    const std::string posterPath = outDir + "/poster.webp";
    if (sk_sp<SkData> data = SkData::MakeFromFileName(posterPath.c_str())) {
        sk_sp<SkImage> posterImg = SkImages::DeferredFromEncodedData(data);
        if (posterImg) {
            gotThumb = true;
            // 1. Contribute to freedesktop large cache (256px)
            contributeFreedesktop(job.path, uri, md5, job.mime, job.mtime, job.size, posterImg);

            // 2. Save poster to myshell-v2/<md5>-poster.webp
            std::string v2Poster = cacheRoot() + "/myshell-v2/" + md5 + "-poster.webp";
            makeDirs(cacheRoot() + "/myshell-v2");
            copyFileAtomic(posterPath, v2Poster);
        }
    }

    const std::string storyPath = outDir + "/story.webp";
    if (::access(storyPath.c_str(), R_OK) == 0 && cols > 0 && rows > 0) {
        std::string v2Story = cacheRoot() + "/myshell-v2/" + md5 + "-story.webp";
        makeDirs(cacheRoot() + "/myshell-v2");
        copyFileAtomic(storyPath, v2Story);
        writeV2Cbor(uri, md5, job.mtime, job.size, cols, rows, fw, fh, timesMs);
        gotThumb = true;
    }

    ::unlink((outDir + "/poster.webp").c_str());
    ::unlink((outDir + "/story.webp").c_str());
    ::unlink((outDir + "/hash.png").c_str());
    ::rmdir(outDir.c_str());

    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mu_);
        pending_.erase(job.path);
        if (!gotThumb) {
            failed_.insert(job.path);
        }
        completed_.push_back(job.path);
        cb = wakeCb_;
    }
    if (cb) cb();
}

void ThumbnailCache::requestGeneration(const std::string &path, const std::string &mime, int64_t mtime, int64_t size) {
    std::lock_guard<std::mutex> lock(mu_);
    if (failed_.count(path) || pending_.count(path)) return;
    pending_.insert(path);
    queue_.push_back({path, mime, mtime, size});
    cv_.notify_one();
}

void ThumbnailCache::requestDriveThumbnail(const std::string &path, const std::string &mime, int64_t mtime, int64_t size) {
    static constexpr size_t kMaxDriveWorkers = 4;
    std::lock_guard<std::mutex> lock(mu_);
    if (stopWorker_ || failed_.count(path) || pending_.count(path)) return;
    pending_.insert(path);
    driveQueue_.push_back({path, mime, mtime, size});
    if (driveWorkers_.size() < kMaxDriveWorkers && driveQueue_.size() > driveWorkers_.size()) {
        driveWorkers_.emplace_back(&ThumbnailCache::driveWorkerLoop, this);
    } else if (driveWorkers_.empty()) {
        driveWorkers_.emplace_back(&ThumbnailCache::driveWorkerLoop, this);
    }
    driveCv_.notify_one();
}

void ThumbnailCache::driveWorkerLoop() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mu_);
            driveCv_.wait(lock, [this] { return stopWorker_ || !driveQueue_.empty(); });
            if (stopWorker_) break;
            job = std::move(driveQueue_.front());
            driveQueue_.pop_front();
        }
        processDriveJob(job);
    }
}

void ThumbnailCache::processDriveJob(const Job &job) {
    ThumbInfo info;
    info.checked = true;
    info.isVideo = isVideoMime(job.mime, job.path);

    // Never decode or run myshell-thumbnailer over the Drive FUSE mount: ask Drive's
    // own thumbnail cache (user.myshell.drive.thumbnail), which returns a local file path.
    const std::string thumbPath = stillwater::fsguard::readXattr(job.path, "user.myshell.drive.thumbnail", 15000);
    if (!thumbPath.empty()) {
        info.image = loadIconOrImage(thumbPath, 256);
    }

    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(mu_);
        pending_.erase(job.path);
        if (!info.image) failed_.insert(job.path);
        readyAsync_[job.path] = CacheEntry{std::move(info), job.mtime, job.size};
        completed_.push_back(job.path);
        cb = wakeCb_;
    }
    if (cb) cb();
}

void ThumbnailCache::workerLoop() {
    static constexpr size_t kBatchMax = 8;
    auto nextVaultPoll = std::chrono::steady_clock::now();
    while (!stopWorker_) {
        std::vector<Job> batch;
        Job vaultJob;
        bool hasVault = false;
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (vaultWatch_.empty()) {
                cv_.wait(lock, [this] { return stopWorker_ || !queue_.empty(); });
            } else {
                const auto now = std::chrono::steady_clock::now();
                const auto waitUntil = std::max(now, nextVaultPoll);
                cv_.wait_until(lock, waitUntil, [this] { return stopWorker_ || !queue_.empty(); });
            }
            if (stopWorker_) break;

            const auto now = std::chrono::steady_clock::now();
            if (!vaultWatch_.empty() && now >= nextVaultPoll) {
                nextVaultPoll = now + std::chrono::milliseconds(500);
                // Check the vault's pending thumbnails, outside the lock (FUSE reads).
                auto watch = vaultWatch_;
                lock.unlock();
                std::vector<std::pair<std::string, CacheEntry>> finished;
                std::vector<std::string> expired;
                for (const auto &[p, entry] : watch) {
                    if (vaultHasThumb(p)) {
                        ThumbInfo info = loadVaultThumbnail(entry.vMount, entry.vRel, p, entry.mime);
                        finished.push_back({p, CacheEntry{std::move(info), entry.mtime, entry.size}});
                    } else if (now >= entry.deadline) {
                        expired.push_back(p);
                    }
                }
                lock.lock();
                for (auto &[p, ce] : finished) {
                    vaultWatch_.erase(p);
                    pending_.erase(p);
                    if (!ce.info.image) failed_.insert(p);
                    readyAsync_[p] = std::move(ce);
                    completed_.push_back(p);
                }
                for (const auto &p : expired) {
                    vaultWatch_.erase(p);
                    pending_.erase(p);
                    failed_.insert(p);
                    completed_.push_back(p);
                }
                if ((!finished.empty() || !expired.empty()) && wakeCb_) {
                    auto cb = wakeCb_;
                    lock.unlock();
                    cb();
                    lock.lock();
                }
            }

            if (!queue_.empty()) {
                std::string vm, vr;
                if (parseVaultPath(queue_.front().path, vm, vr)) {
                    vaultJob = std::move(queue_.front());
                    queue_.pop_front();
                    hasVault = true;
                } else {
                    while (!queue_.empty() && batch.size() < kBatchMax) {
                        if (parseVaultPath(queue_.front().path, vm, vr)) break;
                        batch.push_back(std::move(queue_.front()));
                        queue_.pop_front();
                    }
                }
            }
        }
        if (hasVault) {
            processJob(vaultJob);
        } else if (!batch.empty()) {
            processBatch(batch);
        }
    }
    closeWorker();
}

// ==================================================================================
// ThumbnailCache – private: loadThumbnail (the core path)
// ==================================================================================

ThumbInfo ThumbnailCache::loadThumbnail(const std::string &path, const std::string &mime,
                                         int64_t mtime, int64_t size) {
    ThumbInfo info;
    info.checked = true;

    // Skip special "home" and "trash:///" pseudo-entries
    if (path.empty() || path == "trash:///") return info;

    // Vault paths: thumbnails and storyboards are managed by the vault daemon
    // (.myshell-thumbnails/<path> and .myshell-storyboards/<path>) and must NEVER
    // be stored in the shared unencrypted thumbnail cache (~/.cache/thumbnails).
    std::string vMount, vRel;
    if (parseVaultPath(path, vMount, vRel)) {
        info.isVideo = isVideoMime(mime, path);

        // 1. Vault poster thumbnail (.myshell-thumbnails/<path>)
        const std::string posterPath = vMount + "/.myshell-thumbnails" + vRel;
        if (sk_sp<SkData> d = SkData::MakeFromFileName(posterPath.c_str())) {
            info.image = SkImages::DeferredFromEncodedData(d);
        }

        // 2. Video storyboard (.myshell-storyboards/<path> + user.myshell.thumb.story)
        if (info.isVideo) {
            const std::string storyPath = vMount + "/.myshell-storyboards" + vRel;
            char storyBuf[4096];
            ssize_t sn = ::getxattr(path.c_str(), "user.myshell.thumb.story", storyBuf, sizeof(storyBuf) - 1);
            if (sn > 0) {
                storyBuf[sn] = '\0';
                std::string s(storyBuf);
                size_t semi = s.find(';');
                if (semi != std::string::npos) {
                    int cols = 0, rows = 0, fw = 0, fh = 0;
                    if (sscanf(s.substr(0, semi).c_str(), "%d,%d,%d,%d", &cols, &rows, &fw, &fh) == 4 && cols > 0 && rows > 0) {
                        auto sb = std::make_shared<Storyboard>();
                        sb->cols = cols;
                        sb->rows = rows;
                        sb->frameW = fw;
                        sb->frameH = fh;
                        sb->frames = cols * rows;
                        std::stringstream ss(s.substr(semi + 1));
                        std::string item;
                        while (std::getline(ss, item, ',')) {
                            if (!item.empty()) {
                                try { sb->timesMs.push_back(std::stoll(item)); } catch (...) {}
                            }
                        }
                        if (sk_sp<SkData> d = SkData::MakeFromFileName(storyPath.c_str())) {
                            sb->sprite = SkImages::DeferredFromEncodedData(d);
                        }
                        if (sb->valid()) {
                            info.story = std::move(sb);
                        }
                    }
                }
            }
        }

        // 3. Never decode the file itself: that would pull the whole file through
        //    the vault's decryption. Ask the vault, only for media it has no
        //    thumbnail for yet (user.myshell.vault.thumbnail is set once it has one).
        if (!info.image && isThumbableMime(mime, path) && !vaultHasThumb(path)) {
            requestGeneration(path, mime, mtime, size);
        }

        return info;
    }
    // Skip non-thumbable MIME types
    const bool slow = stillwater::fsguard::slowReads(path);
    if (slow && stillwater::fsguard::stuck(path)) {
        info.checked = false;
        return info;
    }
    const bool appImage = !slow && (isAppImageMime(mime, path) || isWindowsExeMime(mime, path));  // their own icon
    if (!isThumbableMime(mime, path) && !appImage) return info;

    if (!slow && (mtime == 0 || size == 0)) {
        struct stat st;
        if (::stat(path.c_str(), &st) == 0) {
            if (mtime == 0) mtime = st.st_mtime;
            if (size == 0) size = st.st_size;
        }
    }

    info.isVideo = isVideoMime(mime, path);

    const std::string uri = canonicalUri(path);
    const std::string md5 = uriMd5(uri);

    // 1. Try the freedesktop cache (local disk only)
    if (mtime > 0 || !slow) {
        info.image = lookupFreedesktop(uri, md5, mtime, size);
    }

    // 2. For fast local images not yet in the cache: decode directly and contribute.
    //    Slow/remote mounts never decode on the UI thread (they go to the background worker).
    if (!info.image && !slow && isImageMime(mime, path)) {
        sk_sp<SkImage> decoded = loadIconOrImage(path, 256);
        if (decoded) {
            info.image = decoded;
            contributeFreedesktop(path, uri, md5, mime, mtime, size, decoded);
        }
    }

    // 3. Video storyboard
    if (info.isVideo && (mtime > 0 || !slow)) {
        info.story = loadStoryboard(uri, md5, mtime);
        // If the CBOR has a poster frame but we have no freedesktop thumb yet,
        // try loading the poster WebP from myshell-v2
        if (!info.image) {
            const std::string posterPath = cacheRoot() + "/myshell-v2/" + md5 + "-poster.webp";
            if (sk_sp<SkData> d = SkData::MakeFromFileName(posterPath.c_str())) {
                info.image = SkImages::DeferredFromEncodedData(d);
            }
        }
    }

    // If still no image (e.g. video or audio whose poster was saved to myshell-v2), check myshell-v2
    if (!info.image) {
        const std::string posterPath = cacheRoot() + "/myshell-v2/" + md5 + "-poster.webp";
        if (sk_sp<SkData> d = SkData::MakeFromFileName(posterPath.c_str())) {
            info.image = SkImages::DeferredFromEncodedData(d);
        }
    }

    // 4. Request background generation when missing (including images on slow/remote mounts)
    if ((slow && isImageMime(mime, path) && !info.image) ||
        (info.isVideo && (!info.image || !info.story)) ||
        (isPdfMime(mime, path) && !info.image) ||
        (isAudioMime(mime, path) && !info.image) ||
        (appImage && !info.image)) {
        requestGeneration(path, mime, mtime, size);
    }

    return info;
}

// ==================================================================================
// ThumbnailCache – public API
// ==================================================================================

ThumbnailCache::ThumbnailCache() {
    worker_ = std::thread(&ThumbnailCache::workerLoop, this);
}

ThumbnailCache::~ThumbnailCache() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stopWorker_ = true;
        cv_.notify_all();
        driveCv_.notify_all();
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    for (auto &t : driveWorkers_) {
        if (t.joinable()) t.join();
    }
}

void ThumbnailCache::setWakeCallback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(mu_);
    wakeCb_ = std::move(cb);
}

bool ThumbnailCache::isPending(const std::string &path) {
    std::lock_guard<std::mutex> lock(mu_);
    return pending_.count(path) != 0;
}

void ThumbnailCache::drainCompleted() {
    std::vector<std::string> toEvict;
    std::map<std::string, CacheEntry> ready;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!completed_.empty()) toEvict.swap(completed_);
        if (!readyAsync_.empty()) ready.swap(readyAsync_);
    }
    for (const auto &p : toEvict) {
        cache_.erase(p);
    }
    for (auto &[p, ce] : ready) {
        cache_[p] = std::move(ce);
    }
}

void ThumbnailCache::frame(int budget) {
    budget_ = budget;
    drainCompleted();
}

namespace {
std::atomic<uint64_t> g_retryMisses{0};
std::atomic<bool> g_vaultThumbsEnabled{true};
}

void ThumbnailCache::retryMisses() { g_retryMisses.fetch_add(1); }
void ThumbnailCache::setVaultThumbnailsEnabled(bool on) { g_vaultThumbsEnabled.store(on); }
bool ThumbnailCache::vaultThumbnailsEnabled() { return g_vaultThumbsEnabled.load(); }

void ThumbnailCache::invalidatePrefix(const std::string &prefix) {
    if (prefix.empty()) return;
    for (auto it = cache_.begin(); it != cache_.end();) {
        if (it->first.rfind(prefix, 0) == 0) it = cache_.erase(it);
        else ++it;
    }
    std::lock_guard<std::mutex> lock(mu_);
    for (auto it = failed_.begin(); it != failed_.end();) {
        if (it->rfind(prefix, 0) == 0) it = failed_.erase(it);
        else ++it;
    }
    for (auto it = readyAsync_.begin(); it != readyAsync_.end();) {
        if (it->first.rfind(prefix, 0) == 0) it = readyAsync_.erase(it);
        else ++it;
    }
}

ThumbInfo ThumbnailCache::get(const std::string &path, const std::string &mime,
                               int64_t mtime, int64_t size, bool &needWake) {
    if (const uint64_t r = g_retryMisses.load(); r != retrySeen_) {
        retrySeen_ = r;
        for (auto it = cache_.begin(); it != cache_.end();) it = it->second.info.image ? std::next(it) : cache_.erase(it);
        std::lock_guard<std::mutex> lock(mu_);
        failed_.clear();
    }
    drainCompleted();

    // Return a cached result without spending budget, unless mtime/size changed
    auto it = cache_.find(path);
    if (it != cache_.end()) {
        const CacheEntry &ce = it->second;
        const bool sameMeta = (mtime == 0 && size == 0) || (ce.mtime == mtime && ce.size == size);
        if (ce.info.checked && sameMeta) return ce.info;
    }

    std::string vMount, vRel;
    const bool isVault = parseVaultPath(path, vMount, vRel);
    const bool isDrive = !isVault && stillwater::fsguard::isDrive(path);
    if (isVault || isDrive) {
        const bool video = isVideoMime(mime, path);
        if (!isThumbableMime(mime, path)) {
            ThumbInfo info;
            info.checked = true;
            info.isVideo = video;
            cache_[path] = CacheEntry{info, mtime, size};
            return info;
        }
        bool isPend = false;
        bool isFail = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            isPend = pending_.count(path) != 0;
            isFail = failed_.count(path) != 0;
        }
        if (isPend) {
            ThumbInfo info;
            info.isVideo = video;
            info.checked = false;
            return info;
        }
        if (isFail) {
            ThumbInfo info;
            info.isVideo = video;
            info.checked = true;
            cache_[path] = CacheEntry{info, mtime, size};
            return info;
        }
        if (budget_ <= 0) {
            needWake = true;
            return it != cache_.end() ? it->second.info : ThumbInfo{};
        }
        --budget_;
        if (isDrive) requestDriveThumbnail(path, mime, mtime, size);
        else requestGeneration(path, mime, mtime, size);
        ThumbInfo info;
        info.isVideo = video;
        info.checked = false;
        return info;
    }

    if (budget_ <= 0) {
        needWake = true;
        return it != cache_.end() ? it->second.info : ThumbInfo{};
    }
    --budget_;

    ThumbInfo info = loadThumbnail(path, mime, mtime, size);
    cache_[path] = CacheEntry{info, mtime, size};
    return info;
}

}  // namespace stillwater::ui
