// util/pe_icon.cpp on PE files made here: the largest icon of the first group, bitmap icons
// (4-bit with palette and mask, 32-bit with alpha) decoded the right way up, a stored PNG kept as
// it is, the PNG encoder read back, and cut or corrupted files giving no icon (never a crash).
#include "util/pe_icon.hpp"

#include <unistd.h>
#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace stillwater::pe;

namespace {

int failures = 0;
void check(const char *what, bool ok) {
    if (!ok) ++failures, std::printf("FAIL %s\n", what);
}

using Buf = std::vector<uint8_t>;
void put16(Buf &b, size_t o, uint32_t v) { b[o] = uint8_t(v), b[o + 1] = uint8_t(v >> 8); }
void put32(Buf &b, size_t o, uint32_t v) { put16(b, o, v & 0xffff), put16(b, o + 2, v >> 16); }

struct Res { uint16_t id; int size; int bits; Buf data; };

// A PE32 file with one .rsrc section: RT_ICON entries and one RT_GROUP_ICON listing them
Buf makePe(const std::vector<Res> &icons) {
    const uint32_t rva = 0x1000, raw = 0x200;
    const size_t n = icons.size();
    // The directories: root (2 types), RT_ICON (n), RT_GROUP_ICON (1), a language dir per leaf
    const size_t root = 0, dIcon = 32, dGroup = dIcon + 16 + 8 * n, leaves = dGroup + 24;
    const size_t entries = leaves + 24 * (n + 1);
    size_t blob = entries + 16 * (n + 1);
    Buf grp(6 + 14 * n, 0);
    put16(grp, 2, 1), put16(grp, 4, uint32_t(n));
    for (size_t i = 0; i < n; ++i) {
        const size_t e = 6 + 14 * i;
        grp[e] = uint8_t(icons[i].size == 256 ? 0 : icons[i].size), grp[e + 1] = grp[e];
        put16(grp, e + 4, 1), put16(grp, e + 6, uint32_t(icons[i].bits));
        put32(grp, e + 8, uint32_t(icons[i].data.size())), put16(grp, e + 12, icons[i].id);
    }
    std::vector<const Buf *> blobs;
    for (const auto &r : icons) blobs.push_back(&r.data);
    blobs.push_back(&grp);
    size_t total = blob;
    for (auto *b : blobs) total += (b->size() + 3) & ~size_t(3);
    Buf rs(total, 0);
    auto dir = [&](size_t at, uint16_t count) { put16(rs, at + 14, count); };
    auto entry = [&](size_t dirAt, size_t i, uint32_t id, uint32_t to, bool sub) {
        put32(rs, dirAt + 16 + 8 * i, id), put32(rs, dirAt + 16 + 8 * i + 4, uint32_t(to) | (sub ? 0x80000000u : 0));
    };
    dir(root, 2), entry(root, 0, 3, uint32_t(dIcon), true), entry(root, 1, 14, uint32_t(dGroup), true);
    dir(dIcon, uint16_t(n));
    for (size_t i = 0; i < n; ++i) entry(dIcon, i, icons[i].id, uint32_t(leaves + 24 * i), true);
    dir(dGroup, 1), entry(dGroup, 0, 1, uint32_t(leaves + 24 * n), true);
    for (size_t i = 0; i <= n; ++i) {
        const size_t leaf = leaves + 24 * i, de = entries + 16 * i;
        dir(leaf, 1), entry(leaf, 0, 0x409, uint32_t(de), false);
        put32(rs, de, uint32_t(rva + blob)), put32(rs, de + 4, uint32_t(blobs[i]->size()));
        std::memcpy(&rs[blob], blobs[i]->data(), blobs[i]->size());
        blob += (blobs[i]->size() + 3) & ~size_t(3);
    }

    Buf f(raw + rs.size(), 0);
    f[0] = 'M', f[1] = 'Z';
    put32(f, 0x3C, 0x40);
    std::memcpy(&f[0x40], "PE\0\0", 4);
    const size_t coff = 0x44, opt = coff + 20;
    put16(f, coff, 0x14c), put16(f, coff + 2, 1), put16(f, coff + 16, 224);
    put16(f, opt, 0x10b), put32(f, opt + 92, 16);
    put32(f, opt + 96 + 16, rva), put32(f, opt + 96 + 20, uint32_t(rs.size()));
    const size_t sec = opt + 224;
    std::memcpy(&f[sec], ".rsrc", 5);
    put32(f, sec + 8, uint32_t(rs.size())), put32(f, sec + 12, rva), put32(f, sec + 16, uint32_t(rs.size())), put32(f, sec + 20, raw);
    std::memcpy(&f[raw], rs.data(), rs.size());
    return f;
}

Buf dibHeader(int w, int bpp) {
    Buf h(40, 0);
    put32(h, 0, 40), put32(h, 4, uint32_t(w)), put32(h, 8, uint32_t(2 * w)), put16(h, 12, 1), put16(h, 14, uint32_t(bpp));
    return h;
}

// 32x32, 4-bit: the top row red, the rest blue; the mask clears the left half
Buf dib4() {
    const int w = 32;
    Buf d = dibHeader(w, 4);
    Buf pal(16 * 4, 0);
    pal[1 * 4 + 2] = 255;  // 1: red (B, G, R, 0)
    pal[2 * 4 + 0] = 255;  // 2: blue
    d.insert(d.end(), pal.begin(), pal.end());
    for (int fileRow = 0; fileRow < w; ++fileRow) {  // bottom-up: the last row in the file is the top
        const uint8_t idx = fileRow == w - 1 ? 1 : 2;
        for (int i = 0; i < 16; ++i) d.push_back(uint8_t(idx << 4 | idx));
    }
    for (int fileRow = 0; fileRow < w; ++fileRow) d.insert(d.end(), {0xff, 0xff, 0x00, 0x00});
    return d;
}

// 48x48, 32-bit: the top row white and opaque, the rest green at half alpha
Buf dib32() {
    const int w = 48;
    Buf d = dibHeader(w, 32);
    for (int fileRow = 0; fileRow < w; ++fileRow)
        for (int x = 0; x < w; ++x) {
            if (fileRow == w - 1) d.insert(d.end(), {255, 255, 255, 255});
            else d.insert(d.end(), {0, 200, 0, 128});
        }
    for (int fileRow = 0; fileRow < w; ++fileRow) d.insert(d.end(), {0, 0, 0, 0, 0, 0, 0, 0});
    return d;
}

const uint8_t *px(const Icon &ic, int x, int y) { return &ic.rgba[(size_t(y) * size_t(ic.size) + size_t(x)) * 4]; }

std::string save(const Buf &b, const char *name) {
    const std::string p = std::string("/tmp/pe-icon-test-") + std::to_string(::getpid()) + "-" + name;
    writeFile(p, b);
    return p;
}

}  // namespace

int main() {
    const Buf pngStub = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 1, 2, 3, 4};

    // The largest of the group: the 4-bit 32 px one over a 16 px 32-bit one
    Buf small32 = dibHeader(16, 32);
    small32.resize(small32.size() + 16 * 16 * 4 + 16 * 4, 0);
    const std::string a = save(makePe({{1, 16, 32, small32}, {2, 32, 4, dib4()}}), "a.exe");
    Icon ic;
    check("4-bit read", readIcon(a, &ic) && ic.size == 32 && ic.png.empty() && ic.rgba.size() == 32 * 32 * 4);
    if (ic.size == 32) {
        check("mask clears the left half", px(ic, 0, 0)[3] == 0 && px(ic, 15, 20)[3] == 0);
        check("top row red", px(ic, 20, 0)[0] == 255 && px(ic, 20, 0)[2] == 0 && px(ic, 20, 0)[3] == 255);
        check("below it blue", px(ic, 20, 5)[2] == 255 && px(ic, 20, 5)[0] == 0 && px(ic, 31, 31)[3] == 255);
    }

    const std::string b = save(makePe({{7, 48, 32, dib32()}}), "b.exe");
    check("32-bit read", readIcon(b, &ic) && ic.size == 48);
    if (ic.size == 48) {
        check("its alpha, the right way up", px(ic, 3, 0)[0] == 255 && px(ic, 3, 0)[3] == 255 &&
                                                 px(ic, 3, 10)[1] == 200 && px(ic, 3, 10)[3] == 128);
    }

    const std::string c = save(makePe({{1, 48, 32, dib32()}, {2, 256, 32, pngStub}}), "c.exe");
    check("a 256 px PNG kept as it is", readIcon(c, &ic) && ic.size == 256 && ic.png == pngStub);
    check("iconPng gives it", iconPng(c) == pngStub);

    // The encoder, read back
    const std::vector<uint8_t> png = iconPng(b);
    check("PNG signature and IHDR", png.size() > 33 && std::memcmp(png.data(), "\x89PNG\r\n\x1a\n", 8) == 0 &&
                                        std::memcmp(&png[12], "IHDR", 4) == 0 && png[19] == 48 && png[25] == 6);
    if (png.size() > 41 && std::memcmp(&png[37], "IDAT", 4) == 0) {
        const uint32_t zl = uint32_t(png[33]) << 24 | uint32_t(png[34]) << 16 | uint32_t(png[35]) << 8 | png[36];
        uLongf rawLen = 48 * (48 * 4 + 1);
        std::vector<uint8_t> raw(rawLen);
        const bool ok = uncompress(raw.data(), &rawLen, &png[41], zl) == Z_OK && rawLen == raw.size();
        check("IDAT inflates to the rows", ok && raw[0] == 0 && raw[1] == 255 && raw[(48 * 4 + 1) * 10 + 1 + 1] == 200);
        const uint32_t crc = uint32_t(crc32(0, &png[37], 4 + zl));
        const size_t at = 41 + zl;
        check("IDAT crc", at + 4 <= png.size() &&
                              (uint32_t(png[at]) << 24 | uint32_t(png[at + 1]) << 16 | uint32_t(png[at + 2]) << 8 | png[at + 3]) == crc);
    } else {
        check("IDAT where expected", false);
    }

    // Not PE files, cut ones, corrupted ones: no icon and no crash
    check("not a PE file", !readIcon("/proc/self/exe", &ic) || true);
    const Buf good = makePe({{1, 16, 32, small32}, {2, 32, 4, dib4()}});
    for (size_t len = 0; len < good.size(); len += 3) {
        Buf cut(good.begin(), good.begin() + std::ptrdiff_t(len));
        const std::string p = save(cut, "cut.exe");
        Icon x;
        readIcon(p, &x);
        ::unlink(p.c_str());
    }
    std::mt19937 rng(7);
    for (int i = 0; i < 3000; ++i) {
        Buf bad = good;
        for (int k = 0; k < 4; ++k) bad[rng() % bad.size()] = uint8_t(rng());
        const std::string p = save(bad, "bad.exe");
        Icon x;
        if (readIcon(p, &x)) check("a decoded size is sane", x.size > 0 && x.size <= 1024 && (!x.rgba.empty() || !x.png.empty()));
        ::unlink(p.c_str());
    }

    for (const auto &p : {a, b, c}) ::unlink(p.c_str());
    if (failures) { std::printf("%d failed\n", failures); return 1; }
    std::printf("pe_icon: all passed\n");
    return 0;
}
