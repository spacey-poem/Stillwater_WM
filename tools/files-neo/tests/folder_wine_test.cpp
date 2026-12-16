// folder_wine.cpp on made-up prefixes: the Windows version, the bitness, the runner, the programs
// from shortcuts (LinkInfo, a relative path, case-blind), the fallback to Program Files, the tools' lines.
#include "folder_wine.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

namespace fs = std::filesystem;
namespace wp = files::wineprefix;

static int failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

static void put(const std::string &path, const std::string &bytes) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

static void le16(std::string &s, uint32_t v) { s += char(v & 255); s += char(v >> 8 & 255); }
static void le32(std::string &s, uint32_t v) { for (int i = 0; i < 4; ++i) s += char(v >> (8 * i) & 255); }

// A shell link: LinkInfo with an ANSI local path, or (relative given) only a Unicode relative path.
// An IDList first either way, as Windows writes them.
static std::string shortcut(const std::string &localPath, const std::string &relative = {}) {
    std::string s;
    uint32_t flags = 0x1;                     // HasLinkTargetIDList
    if (!localPath.empty()) flags |= 0x2;     // HasLinkInfo
    if (!relative.empty()) flags |= 0x8 | 0x80;  // HasRelativePath, IsUnicode
    le32(s, 0x4C);
    s += std::string(16, '\x01');             // the CLSID (not checked)
    le32(s, flags);
    s += std::string(0x4C - s.size(), '\0');
    // IDList: one item of 6 bytes, then the terminator
    le16(s, 2 + 6 + 2);
    le16(s, 6 + 2); s += "abcdef";
    le16(s, 0);
    if (!localPath.empty()) {
        const uint32_t header = 0x1C, volOff = header, volSize = 0x11;
        const uint32_t baseOff = volOff + volSize, suffixOff = baseOff + uint32_t(localPath.size()) + 1;
        const uint32_t size = suffixOff + 1;
        le32(s, size); le32(s, header); le32(s, 0x1);
        le32(s, volOff); le32(s, baseOff); le32(s, 0); le32(s, suffixOff);
        le32(s, volSize); le32(s, 3); le32(s, 0); le32(s, 0x10); s += '\0';  // VolumeID with an empty label
        s += localPath; s += '\0';
        s += '\0';  // the suffix
    }
    if (!relative.empty()) {
        le16(s, uint32_t(relative.size()));
        for (char c : relative) le16(s, uint8_t(c));
    }
    return s;
}

int main() {
    char tmpl[] = "/tmp/folder-wine-test-XXXXXX";
    const std::string root = mkdtemp(tmpl);
    const std::string pfx = root + "/games";

    CHECK(!wp::isPrefix(pfx));
    put(pfx + "/system.reg",
        "WINE REGISTRY Version 2\n;; All keys relative to \\\\Machine\n\n#arch=win64\n\n"
        "[Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion] 1700000000\n#time=1\n\"CurrentBuild\"=\"19045\"\n"
        "\"ProductName\"=\"Microsoft Windows 10\"\n\n[Software\\\\Other] 1\n\"ProductName\"=\"nope\"\n");
    put(pfx + "/user.reg", "WINE REGISTRY Version 2\n#arch=win64\n\n[Software\\\\Wine\\\\Direct3D] 1\n\"Version\"=\"nope\"\n");
    put(pfx + "/drive_c/Program Files/Acme Paint/paint.exe", "MZ");
    put(pfx + "/drive_c/Program Files/Acme Paint/unins000.exe", "MZ");
    put(pfx + "/drive_c/Program Files (x86)/Old Game/game.exe", "MZ");
    put(pfx + "/drive_c/Program Files/Internet Explorer/iexplore.exe", "MZ");
    CHECK(wp::isPrefix(pfx));

    // No shortcuts yet: Program Files' programs, without Wine's own and uninstallers
    wp::Info a = wp::read(pfx);
    CHECK(a.prefix && !a.proton);
    CHECK(a.windows == "Windows 10");
    CHECK(a.arch == "64-bit");
    CHECK(!a.fromMenu);
    CHECK(a.programs.size() == 2);
    if (a.programs.size() == 2) {
        CHECK(a.programs[0].name == "game" && a.programs[0].where == "C:\\Program Files (x86)\\Old Game");
        CHECK(a.programs[1].name == "paint");
    }

    // Shortcuts: one by LinkInfo (other case than the files'), one by its relative path, an uninstaller, a dead one
    const std::string menu = pfx + "/drive_c/ProgramData/Microsoft/Windows/Start Menu/Programs";
    put(menu + "/Acme/Acme Paint.lnk", shortcut("C:\\PROGRAM FILES\\acme paint\\Paint.exe"));
    put(menu + "/Acme/Uninstall Acme.lnk", shortcut("C:\\Program Files\\Acme Paint\\unins000.exe"));
    put(menu + "/Gone.lnk", shortcut("C:\\Program Files\\Gone\\gone.exe"));
    put(pfx + "/drive_c/users/me/AppData/Roaming/Microsoft/Windows/Start Menu/Programs/Old Game.lnk",
        shortcut("", "..\\..\\..\\..\\..\\..\\..\\..\\Program Files (x86)\\Old Game\\game.exe"));
    // a Desktop that is a link to the home folder's: not looked in
    fs::create_directories(root + "/home-desktop");
    put(root + "/home-desktop/Elsewhere.lnk", shortcut("C:\\Program Files\\Acme Paint\\paint.exe"));
    fs::create_directory_symlink(root + "/home-desktop", pfx + "/drive_c/users/me/Desktop");
    // the user's winecfg choice wins over ProductName
    put(pfx + "/user.reg", "WINE REGISTRY Version 2\n#arch=win64\n\n[Software\\\\Wine] 1\n\"Version\"=\"win7\"\n");
    // made by windows_apps with Wine
    put(pfx + "/.stillwater-runner", "wine /usr/bin/wine\n");

    wp::Info b = wp::read(pfx);
    CHECK(b.fromMenu);
    CHECK(b.windows == "Windows 7");
    CHECK(b.runner == "/usr/bin/wine" && b.runnerLabel == "Wine");
    CHECK(b.programs.size() == 2);
    if (b.programs.size() == 2) {
        CHECK(b.programs[0].name == "Acme Paint" && b.programs[0].exe == pfx + "/drive_c/Program Files/Acme Paint/paint.exe");
        CHECK(b.programs[1].name == "Old Game" && b.programs[1].exe == pfx + "/drive_c/Program Files (x86)/Old Game/game.exe");
    }

    // toUnix: case-blind, never above C:
    CHECK(wp::toUnix(pfx, "c:\\program files\\ACME PAINT") == pfx + "/drive_c/Program Files/Acme Paint");
    CHECK(wp::toUnix(pfx, "C:\\..\\system.reg").empty());
    CHECK(wp::toUnix(pfx, "Q:\\x").empty());
    // a link cut short never reads past its bytes
    const std::string full = shortcut("C:\\Program Files\\Acme Paint\\paint.exe");
    for (size_t n = 0; n < full.size(); ++n) wp::parseLink(reinterpret_cast<const unsigned char *>(full.data()), n);
    CHECK(wp::parseLink(reinterpret_cast<const unsigned char *>(full.data()), full.size()).windows == "C:\\Program Files\\Acme Paint\\paint.exe");

    // The tools' lines: the prefix quoted, the marker's wine (when it is there)
    const std::string cfg = wp::toolCommand(pfx, b, "winecfg");
    if (::access("/usr/bin/wine", X_OK) == 0) {
        CHECK(cfg == "WINEPREFIX='" + pfx + "' '/usr/bin/wine' winecfg");
        const std::string kill = wp::toolCommand(pfx, b, "wineserver -k");
        CHECK(kill.rfind("WINEPREFIX='" + pfx + "' '", 0) == 0 && kill.size() > 3 && kill.compare(kill.size() - 3, 3, " -k") == 0);
    }
    wp::Info quoted = b;
    CHECK(wp::toolCommand(root + "/it's", quoted, "regedit").find("WINEPREFIX='" + root + "/it'\\''s'") == 0 || cfg.empty());

    // Proton's own files: a Proton prefix
    put(pfx + "/.stillwater-runner", "proton /opt/GE-Proton9-20\n");
    wp::Info c = wp::read(pfx);
    CHECK(c.proton && c.runnerLabel == "GE-Proton9-20");

    fs::remove_all(root);
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("folder_wine_test: ok\n");
    return failures ? 1 : 0;
}
