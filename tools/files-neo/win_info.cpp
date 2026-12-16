#include "win_info.hpp"

#include "spawn.hpp"
#include "windows_apps.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <regex>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace files::wininfo {
namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string quote(const std::string &s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

// A file read in bounded pieces
struct File {
    int fd = -1;
    uint64_t size = 0;
    explicit File(const std::string &path) {
        fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        struct stat st{};
        if (fd >= 0 && ::fstat(fd, &st) == 0) size = uint64_t(st.st_size);
    }
    ~File() { if (fd >= 0) ::close(fd); }
    std::string at(uint64_t off, size_t n) const {
        std::string b;
        if (fd < 0 || off >= size) return b;
        n = size_t(std::min<uint64_t>(n, size - off));
        b.resize(n);
        size_t got = 0;
        while (got < n) {
            const ssize_t r = ::pread(fd, b.data() + got, n - got, off_t(off + got));
            if (r <= 0) break;
            got += size_t(r);
        }
        b.resize(got);
        return b;
    }
};

uint16_t u16(const std::string &b, size_t o) { return o + 2 <= b.size() ? uint16_t(uint8_t(b[o]) | uint8_t(b[o + 1]) << 8) : 0; }
uint32_t u32(const std::string &b, size_t o) { return o + 4 <= b.size() ? uint32_t(u16(b, o)) | uint32_t(u16(b, o + 2)) << 16 : 0; }
uint64_t u64(const std::string &b, size_t o) { return uint64_t(u32(b, o)) | uint64_t(u32(b, o + 4)) << 32; }
uint16_t p16(const uint8_t *p, size_t n, size_t o) { return o + 2 <= n ? uint16_t(p[o] | p[o + 1] << 8) : 0; }
uint32_t p32(const uint8_t *p, size_t n, size_t o) { return o + 4 <= n ? uint32_t(p16(p, n, o)) | uint32_t(p16(p, n, o + 2)) << 16 : 0; }

void putUtf8(std::string &o, uint32_t c) {
    if (c < 0x80) o += char(c);
    else if (c < 0x800) { o += char(0xC0 | c >> 6); o += char(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { o += char(0xE0 | c >> 12); o += char(0x80 | (c >> 6 & 0x3F)); o += char(0x80 | (c & 0x3F)); }
    else { o += char(0xF0 | c >> 18); o += char(0x80 | (c >> 12 & 0x3F)); o += char(0x80 | (c >> 6 & 0x3F)); o += char(0x80 | (c & 0x3F)); }
}

// UTF-16LE from p[o] until a 0 or end; *next: after the 0
std::string utf16(const uint8_t *p, size_t n, size_t o, size_t end, size_t *next) {
    std::string s;
    end = std::min(end, n);
    while (o + 2 <= end) {
        uint32_t c = p16(p, n, o);
        o += 2;
        if (c == 0) break;
        if (c >= 0xD800 && c < 0xDC00 && o + 2 <= end) {
            const uint32_t d = p16(p, n, o);
            if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); o += 2; }
        }
        putUtf8(s, c);
    }
    if (next) *next = o;
    return s;
}

std::string trim(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

size_t align4(size_t x) { return (x + 3) & ~size_t(3); }

// One String of a VERSIONINFO table: its key and its text; returns where it ends
size_t versionNode(const uint8_t *p, size_t n, size_t off, int depth, bool strings, Info &info) {
    (void)depth;
    if (off + 6 > n) return n;
    const size_t len = p16(p, n, off), vlen = p16(p, n, off + 2);
    if (len < 6) return n;
    const size_t end = std::min(n, off + len);
    size_t after = 0;
    const std::string key = utf16(p, n, off + 6, end, &after);
    if (strings && vlen > 0) {
        const std::string v = trim(utf16(p, n, align4(after), end, nullptr));
        if (!v.empty() && !info.strings.count(key)) info.strings[key] = v;
    }
    return end;
}

int64_t fromFiletime(uint64_t ft) {
    if (ft == 0) return 0;
    return int64_t(ft / 10000000ull) - 11644473600ll;
}

std::string languageName(const std::string &lcid) {
    static const std::map<int, const char *> names{{0, "Any language"}, {1033, "English (US)"}, {2057, "English (UK)"}, {1031, "German"}, {1036, "French"},
                                                   {1040, "Italian"}, {3082, "Spanish"}, {1034, "Spanish"}, {1041, "Japanese"}, {1042, "Korean"},
                                                   {2052, "Chinese (Simplified)"}, {1028, "Chinese (Traditional)"}, {1049, "Russian"}, {1046, "Portuguese (Brazil)"},
                                                   {1043, "Dutch"}, {1045, "Polish"}, {1053, "Swedish"}, {1055, "Turkish"}};
    std::string out;
    std::stringstream in(lcid);
    for (std::string l; std::getline(in, l, ',');) {
        l = trim(l);
        if (l.empty()) continue;
        const auto it = names.find(std::atoi(l.c_str()));
        out += (out.empty() ? "" : ", ") + (it != names.end() ? std::string(it->second) : l);
    }
    return out;
}

void readPe(const File &f, const std::string &head, Info &info) {
    const uint32_t nt = u32(head, 0x3C);
    if (nt == 0 || nt > 1u << 20) return;
    const std::string h = f.at(nt, 24 + 240);
    if (h.size() < 24 + 96 || h.compare(0, 4, std::string("PE\0\0", 4)) != 0) return;
    info.pe = true;
    const uint16_t machine = u16(h, 4), nsec = u16(h, 6), optSize = u16(h, 20), chars = u16(h, 22);
    const uint32_t stamp = u32(h, 8);
    info.machine = machine == 0x8664 ? "x86-64" : machine == 0x14c ? "x86 (32-bit)" : machine == 0xaa64 ? "ARM64" : machine == 0x1c4 ? "ARM (32-bit)" : "Other";
    info.dll = chars & 0x2000;
    if (stamp > 946684800u && int64_t(stamp) < int64_t(std::time(nullptr)) + 86400) info.built = stamp;
    const size_t opt = 24;
    const bool plus = u16(h, opt) == 0x20b;
    info.console = u16(h, opt + 68) == 3;
    const uint32_t nDirs = std::min<uint32_t>(16, u32(h, opt + (plus ? 108 : 92)));
    const size_t dirs = opt + (plus ? 112 : 96);
    auto dir = [&](uint32_t i, uint32_t *rva, uint32_t *size) {
        *rva = i < nDirs ? u32(h, dirs + i * 8) : 0;
        *size = i < nDirs ? u32(h, dirs + i * 8 + 4) : 0;
    };
    uint32_t rsrcRva, rsrcSize, secOff, secSize, clrRva, clrSize;
    dir(2, &rsrcRva, &rsrcSize);
    dir(4, &secOff, &secSize);
    dir(14, &clrRva, &clrSize);
    info.dotnet = clrRva != 0 && clrSize != 0;
    info.signedPE = secOff != 0 && secSize >= 8 && uint64_t(secOff) + secSize <= f.size;

    // Sections: where the resources are, where the image ends (what follows is appended data)
    struct Sec { std::string name; uint32_t va, vsize, raw, rawSize; };
    std::vector<Sec> secs;
    const std::string st = f.at(nt + 24 + optSize, size_t(std::min<uint16_t>(nsec, 96)) * 40);
    uint64_t imageEnd = 0;
    for (size_t i = 0; i + 40 <= st.size(); i += 40) {
        Sec s{std::string(st.data() + i, strnlen(st.data() + i, 8)), u32(st, i + 12), u32(st, i + 8), u32(st, i + 20), u32(st, i + 16)};
        imageEnd = std::max<uint64_t>(imageEnd, uint64_t(s.raw) + s.rawSize);
        secs.push_back(s);
        if (s.name == ".wixburn") info.installer = "WiX (Burn)";
        if (s.name == ".ndata" && info.installer.empty()) info.installer = "NSIS";
    }
    // VERSIONINFO: the resource tree's type 16, first name, first language
    for (const auto &s : secs) {
        if (rsrcRva == 0 || rsrcRva < s.va || rsrcRva >= s.va + std::max(s.vsize, s.rawSize)) continue;
        const std::string r = f.at(s.raw, std::min<uint32_t>(s.rawSize, 32u << 20));
        const auto *p = reinterpret_cast<const uint8_t *>(r.data());
        const size_t n = r.size(), root = rsrcRva - s.va;
        auto entries = [&](size_t d, uint32_t wantId, bool first) -> int64_t {  // the subdirectory/data offset, or -1
            if (d + 16 > n) return -1;
            const size_t named = p16(p, n, d + 12), ids = p16(p, n, d + 14);
            for (size_t k = 0; k < std::min<size_t>(named + ids, 4096); ++k) {
                const size_t e = d + 16 + k * 8;
                if (e + 8 > n) break;
                const uint32_t name = p32(p, n, e), to = p32(p, n, e + 4);
                if (first || (!(name & 0x80000000u) && name == wantId)) return int64_t(to);
            }
            return -1;
        };
        const int64_t t = entries(root, 16, false);
        if (t < 0 || !(t & 0x80000000)) break;
        const int64_t nm = entries(root + (t & 0x7FFFFFFF), 0, true);
        if (nm < 0 || !(nm & 0x80000000)) break;
        const int64_t lg = entries(root + (nm & 0x7FFFFFFF), 0, true);
        if (lg < 0 || (lg & 0x80000000)) break;
        const size_t de = root + size_t(lg);
        const uint32_t dataRva = p32(p, n, de), dataSize = p32(p, n, de + 4);
        if (dataRva < s.va) break;
        const size_t at = dataRva - s.va;
        if (at < n && dataSize > 0) parseVersionInfo(p + at, std::min<size_t>(dataSize, n - at), info);
        break;
    }
    // An installer, by what it says of itself, else by what's appended to the image
    if (info.installer.empty()) {
        const std::string all = lower(info.strings.count("Comments") ? info.strings.at("Comments") : "") + " " +
                                lower(info.strings.count("FileDescription") ? info.strings.at("FileDescription") : "") + " " +
                                lower(info.strings.count("ProductName") ? info.strings.at("ProductName") : "");
        if (all.find("inno setup") != std::string::npos) info.installer = "Inno Setup";
        else if (all.find("nullsoft") != std::string::npos) info.installer = "NSIS";
        else if (all.find("installshield") != std::string::npos) info.installer = "InstallShield";
        else if (all.find("squirrel") != std::string::npos) info.installer = "Squirrel";
    }
    if (info.installer.empty() && imageEnd > 0 && imageEnd < f.size) {
        const std::string ov = f.at(imageEnd, 1u << 16);
        if (ov.find("rDlPtS") != std::string::npos || ov.find("Inno Setup Setup Data") != std::string::npos) info.installer = "Inno Setup";
        else if (ov.find("NullsoftInst") != std::string::npos) info.installer = "NSIS";
        else if (ov.find(std::string("7z\xBC\xAF\x27\x1C", 6)) != std::string::npos) info.installer = "7-Zip";
        else if (ov.compare(0, 4, "MSCF") == 0) info.installer = "A cabinet";
    }
}

}  // namespace

// ── Names for it ──

std::string Info::product() const {
    for (const char *k : {"ProductName", "FileDescription", "InternalName"})
        if (const auto it = strings.find(k); it != strings.end() && !it->second.empty()) return it->second;
    return subject;
}
std::string Info::company() const {
    if (const auto it = strings.find("CompanyName"); it != strings.end()) return it->second;
    return author;
}
std::string Info::version() const {
    for (const char *k : {"ProductVersion", "FileVersion"})
        if (const auto it = strings.find(k); it != strings.end() && !it->second.empty()) return it->second;
    return fixedVersion == "0.0.0.0" ? std::string() : fixedVersion;
}
std::string Info::description() const {
    std::string d;
    if (const auto it = strings.find("FileDescription"); it != strings.end() && it->second != product()) d = it->second;
    if (const auto it = strings.find("Comments"); it != strings.end()) d += (d.empty() ? "" : "\n") + it->second;
    if (msi && !comments.empty()) d += (d.empty() ? "" : "\n") + comments;
    return d;
}

// ── Reading ──

bool parseVersionInfo(const uint8_t *p, size_t n, Info &info) {
    if (n < 6) return false;
    // The root's children: StringFileInfo (strings in its tables), VarFileInfo
    const size_t len = std::min<size_t>(p16(p, n, 0), n), vlen = p16(p, n, 2);
    size_t after = 0;
    const std::string key = utf16(p, n, 6, len, &after);
    if (key != "VS_VERSION_INFO") return false;
    size_t pos = align4(after);
    if (vlen >= 52 && pos + 52 <= len && p32(p, n, pos) == 0xFEEF04BDu) {
        const uint32_t ms = p32(p, n, pos + 8), ls = p32(p, n, pos + 12);
        info.fixedVersion = std::to_string(ms >> 16) + "." + std::to_string(ms & 0xFFFF) + "." + std::to_string(ls >> 16) + "." + std::to_string(ls & 0xFFFF);
    }
    pos = align4(pos + vlen);
    for (size_t c = pos; c + 6 <= len;) {
        const size_t clen = p16(p, n, c);
        if (clen < 6) break;
        size_t ka = 0;
        const std::string ck = utf16(p, n, c + 6, std::min(len, c + clen), &ka);
        if (ck == "StringFileInfo") {
            const size_t cend = std::min(len, c + clen);
            for (size_t t = align4(ka); t + 6 <= cend;) {  // its tables
                const size_t tlen = p16(p, n, t);
                if (tlen < 6) break;
                size_t ta = 0;
                utf16(p, n, t + 6, std::min(cend, t + tlen), &ta);
                const size_t tend = std::min(cend, t + tlen);
                for (size_t s = align4(ta); s + 6 <= tend;) {  // its strings
                    const size_t next = versionNode(p, n, s, 3, true, info);
                    if (next <= s) break;
                    s = align4(next);
                }
                t = align4(t + tlen);
            }
        }
        c = align4(c + clen);
    }
    return true;
}

// A Compound File (an .msi) stream by name: the FAT chain, or the mini stream's for a small one
std::string cfbStream(const std::string &path, const std::string &want) {
    File f(path);
    const std::string h = f.at(0, 512);
    if (h.size() < 512 || h.compare(0, 8, std::string("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8)) != 0) return {};
    const uint32_t shift = u16(h, 0x1E), mshift = u16(h, 0x20);
    if (shift < 9 || shift > 12 || mshift > 8) return {};
    const uint64_t ss = 1ull << shift, mss = 1ull << mshift;
    const uint32_t nFat = u32(h, 0x2C), dirStart = u32(h, 0x30), cutoff = u32(h, 0x38), mfatStart = u32(h, 0x3C);
    uint32_t difat = u32(h, 0x44);
    // The FAT's own sectors: the header's 109, then the DIFAT chain
    std::vector<uint32_t> fatSecs;
    for (uint32_t i = 0; i < 109 && fatSecs.size() < nFat; ++i) fatSecs.push_back(u32(h, 0x4C + i * 4));
    for (int guard = 0; fatSecs.size() < nFat && difat < 0xFFFFFFFAu && guard < 4096; ++guard) {
        const std::string d = f.at((uint64_t(difat) + 1) * ss, size_t(ss));
        for (uint64_t i = 0; i + 4 < d.size() && fatSecs.size() < nFat; i += 4) fatSecs.push_back(u32(d, size_t(i)));
        difat = u32(d, size_t(ss - 4));
    }
    if (fatSecs.size() > 1u << 16) return {};
    std::vector<uint32_t> fat;
    for (uint32_t s : fatSecs) {
        const std::string d = f.at((uint64_t(s) + 1) * ss, size_t(ss));
        for (size_t i = 0; i + 4 <= d.size(); i += 4) fat.push_back(u32(d, i));
    }
    auto chain = [&](uint32_t start, uint64_t maxBytes) {
        std::string out;
        for (uint32_t s = start, guard = 0; s < 0xFFFFFFFAu && s < fat.size() && guard < 1u << 20 && out.size() < maxBytes; ++guard) {
            out += f.at((uint64_t(s) + 1) * ss, size_t(ss));
            s = fat[s];
        }
        return out;
    };
    const std::string dirs = chain(dirStart, 8u << 20);
    // The stream's entry, and the root's (the mini stream)
    uint32_t start = 0xFFFFFFFE, rootStart = 0xFFFFFFFE;
    uint64_t size = 0, rootSize = 0;
    bool found = false;
    for (size_t e = 0; e + 128 <= dirs.size(); e += 128) {
        const uint8_t type = uint8_t(dirs[e + 66]);
        const size_t nameLen = std::min<size_t>(u16(dirs, e + 64), 64);
        const auto *p = reinterpret_cast<const uint8_t *>(dirs.data() + e);
        const std::string name = nameLen >= 2 ? utf16(p, 128, 0, nameLen, nullptr) : std::string();
        if (type == 5) { rootStart = u32(dirs, e + 116); rootSize = u64(dirs, e + 120) & 0xFFFFFFFFull; }
        if (type == 2 && name == want && !found) { start = u32(dirs, e + 116); size = u64(dirs, e + 120) & 0xFFFFFFFFull; found = true; }
    }
    if (!found || size > (16u << 20)) return {};
    if (size >= cutoff) {
        std::string s = chain(start, size);
        s.resize(std::min<uint64_t>(s.size(), size));
        return s;
    }
    // In the mini stream: its own FAT, sectors of 64 bytes in the root's stream
    const std::string mfatBytes = chain(mfatStart, 4u << 20);
    std::vector<uint32_t> mfat;
    for (size_t i = 0; i + 4 <= mfatBytes.size(); i += 4) mfat.push_back(u32(mfatBytes, i));
    const std::string mini = chain(rootStart, std::min<uint64_t>(rootSize, 64u << 20));
    std::string out;
    for (uint32_t s = start, guard = 0; s < 0xFFFFFFFAu && s < mfat.size() && guard < 1u << 18 && out.size() < size; ++guard) {
        const uint64_t at = uint64_t(s) * mss;
        if (at + mss > mini.size()) break;
        out.append(mini, size_t(at), size_t(mss));
        s = mfat[s];
    }
    out.resize(std::min<uint64_t>(out.size(), size));
    return out;
}

bool parseSummaryInfo(const std::string &b, Info &info) {
    if (b.size() < 48 || u16(b, 0) != 0xFFFE) return false;
    const uint32_t sec = u32(b, 44);
    if (sec + 8 > b.size()) return false;
    const uint32_t count = std::min<uint32_t>(u32(b, sec + 4), 256);
    int codepage = 1252;
    // The code page first: it says how the strings are spelt
    for (uint32_t i = 0; i < count; ++i)
        if (u32(b, sec + 8 + i * 8) == 1) { const uint32_t o = sec + u32(b, sec + 12 + i * 8); if (u32(b, o) == 2) codepage = int16_t(u16(b, o + 4)); }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t id = u32(b, sec + 8 + i * 8), off = sec + u32(b, sec + 12 + i * 8);
        if (off + 8 > b.size()) continue;
        const uint32_t type = u32(b, off);
        if (type == 0x1E) {
            const uint32_t len = std::min<uint32_t>(u32(b, off + 4), uint32_t(b.size() - off - 8));
            std::string raw = b.substr(off + 8, len);
            raw = raw.substr(0, raw.find('\0'));
            std::string s;
            if (codepage == 65001) s = raw;
            else for (unsigned char c : raw) putUtf8(s, c);  // Latin-1, near enough for 1252
            s = trim(s);
            switch (id) {
            case 2: info.title = s; break;
            case 3: info.subject = s; break;
            case 4: info.author = s; break;
            case 5: info.keywords = s; break;
            case 6: info.comments = s; break;
            case 7: {
                const size_t semi = s.find(';');
                info.platform = s.substr(0, semi);
                if (semi != std::string::npos) info.languages = languageName(s.substr(semi + 1));
                break;
            }
            case 18: info.appName = s; break;
            default: break;
            }
        } else if (type == 0x40 && id == 12) {
            info.created = fromFiletime(u64(b, off + 4));
        }
    }
    return true;
}

Info read(const std::string &path) {
    Info info;
    File f(path);
    const std::string head = f.at(0, 4096);
    if (head.size() >= 64 && head[0] == 'M' && head[1] == 'Z') {
        readPe(f, head, info);
        if (!info.pe) info.error = "It starts like a Windows program but its headers don’t read.";
    } else if (head.size() >= 8 && head.compare(0, 8, std::string("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8)) == 0) {
        info.msi = parseSummaryInfo(cfbStream(path, "\x05SummaryInformation"), info);
        if (!info.msi) info.error = "Its summary couldn’t be read.";
        info.installer = "Windows Installer";
    } else {
        info.error = "It isn’t a Windows program: it doesn’t start as one.";
    }
    return info;
}

// ── The last run's log ──

Fix fixFor(const std::string &dll) {
    const std::string d = lower(dll.substr(0, dll.rfind('.')));
    auto starts = [&](const char *p) { return d.rfind(p, 0) == 0; };
    if (starts("msvcp140") || starts("vcruntime140") || starts("concrt140") || starts("mfc140") || starts("vccorlib140") || d == "ucrtbase")
        return {"the Visual C++ 2015–2022 runtime", "vcrun2022"};
    if (starts("msvcr120") || starts("msvcp120") || starts("mfc120")) return {"the Visual C++ 2013 runtime", "vcrun2013"};
    if (starts("msvcr110") || starts("msvcp110") || starts("mfc110")) return {"the Visual C++ 2012 runtime", "vcrun2012"};
    if (starts("msvcr100") || starts("msvcp100") || starts("mfc100")) return {"the Visual C++ 2010 runtime", "vcrun2010"};
    if (starts("msvcr90") || starts("msvcp90") || starts("mfc90")) return {"the Visual C++ 2008 runtime", "vcrun2008"};
    if (starts("msvcr80") || starts("msvcp80") || starts("mfc80")) return {"the Visual C++ 2005 runtime", "vcrun2005"};
    if (starts("d3dx9")) return {"DirectX 9’s extra libraries", "d3dx9"};
    if (starts("d3dx10")) return {"DirectX 10’s extra libraries", "d3dx10"};
    if (starts("d3dx11")) return {"DirectX 11’s extra libraries", "d3dx11_43"};
    if (d == "d3dcompiler_43") return {"DirectX’s shader compiler", "d3dcompiler_43"};
    if (d == "d3dcompiler_47") return {"DirectX’s shader compiler", "d3dcompiler_47"};
    if (starts("xinput")) return {"XInput (game pads)", "xinput"};
    if (starts("xaudio2") || starts("x3daudio") || starts("xactengine")) return {"XAudio", "xact"};
    if (starts("physx")) return {"PhysX", "physx"};
    if (d == "mscoree") return {"the .NET Framework", "dotnet48"};
    if (d == "msvbvm60") return {"the Visual Basic 6 runtime", "vb6run"};
    if (d == "vulkan-1") return {"Vulkan (the graphics driver’s)", ""};
    return {dll, ""};
}

void parseLog(const std::string &text, LogInfo &log) {
    static const std::regex missing(R"(Library ([^ ]+\.(dll|DLL|drv|ocx|OCX)) \(which is needed by)");
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        std::smatch m;
        if (std::regex_search(l, m, missing)) {
            const std::string dll = m[1];
            bool have = false;
            for (const auto &x : log.missingDlls) have = have || lower(x) == lower(dll);
            if (!have) log.missingDlls.push_back(dll);
        }
        if (l.find("Wine Mono is not installed") != std::string::npos || l.find("Wine-Mono is not installed") != std::string::npos) log.needsMono = true;
        if (!log.crashed && (l.find("Unhandled exception") != std::string::npos || l.find("Unhandled page fault") != std::string::npos ||
                             l.find("unhandled exception") != std::string::npos)) {
            log.crashed = true;
            log.crashLine = trim(l);
        }
    }
    for (const auto &d : log.missingDlls) {
        const Fix fx = fixFor(d);
        bool have = false;
        for (const auto &x : log.fixes) have = have || (x.verb == fx.verb && !fx.verb.empty()) || (fx.verb.empty() && x.what == fx.what);
        if (!have) log.fixes.push_back(fx);
    }
}

LogInfo readLog(const std::string &logPath, size_t maxLines) {
    LogInfo log;
    struct stat st{};
    if (::stat(logPath.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return log;
    log.exists = true;
    log.mtime = st.st_mtime;
    log.size = st.st_size;
    File f(logPath);
    const uint64_t keep = 1u << 20;
    std::string text = f.at(f.size > keep ? f.size - keep : 0, size_t(keep));
    parseLog(text, log);
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) lines.push_back(l);
    if (f.size > keep && !lines.empty()) lines.erase(lines.begin());  // cut mid-line
    const size_t from = lines.size() > maxLines ? lines.size() - maxLines : 0;
    log.tail.assign(lines.begin() + long(from), lines.end());
    return log;
}

std::string winetricksCommand(const std::string &prefix, bool proton, const std::string &runnerPath, const std::string &verb) {
    if (verb.empty()) return {};
    if (proton) {
        const std::string umu = winapps::umuRun();
        if (umu.empty() || runnerPath.empty()) return {};
        return "WINEPREFIX=" + quote(prefix) + " PROTONPATH=" + quote(runnerPath) + " GAMEID=umu-default " + quote(umu) + " winetricks " + verb;
    }
    const std::string wt = findExecutable("winetricks");
    if (wt.empty()) return {};
    std::string cmd = "WINEPREFIX=" + quote(prefix);
    if (!runnerPath.empty()) cmd += " WINE=" + quote(runnerPath);
    return cmd + " " + quote(wt) + " " + verb;
}

}  // namespace files::wininfo
