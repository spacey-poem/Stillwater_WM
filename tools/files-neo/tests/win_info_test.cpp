// win_info.cpp: Wine's own programs (PE headers, VERSIONINFO), a signed one when the machine has it, an .msi's
// summary information (a Compound File made here, its stream in the mini stream), Wine's log lines.
#include "win_info.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace files;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static std::string D;
static int sh(const std::string &cmd) { return std::system(("cd '" + D + "' && ( " + cmd + " ) >/dev/null 2>&1").c_str()); }
static void put(const std::string &rel, const std::string &bytes) { std::ofstream(D + "/" + rel, std::ios::binary) << bytes; }

static void programs() {
    bool any = false;
    for (const char *p : {"/usr/lib/x86_64-linux-gnu/wine/x86_64-windows/notepad.exe", "/usr/lib64/wine/x86_64-windows/notepad.exe",
                          "/usr/lib/wine/x86_64-windows/notepad.exe"}) {
        if (!fs::exists(p)) continue;
        any = true;
        const auto in = wininfo::read(p);
        CHECK(in.pe && in.error.empty());
        CHECK(in.machine == "x86-64" && !in.console && !in.dll && !in.dotnet);
        // Wine's builtins carry no VERSIONINFO: nothing to name, nothing made up
        CHECK(in.strings.empty() || !in.product().empty());
        break;
    }
    for (const char *p : {"/usr/lib/x86_64-linux-gnu/wine/i386-windows/winemine.exe", "/usr/lib64/wine/i386-windows/winemine.exe"}) {
        if (!fs::exists(p)) continue;
        const auto in = wininfo::read(p);
        CHECK(in.pe && in.machine == "x86 (32-bit)");
        break;
    }
    for (const char *p : {"/usr/lib/x86_64-linux-gnu/wine/i386-windows/find.exe"}) {
        if (!fs::exists(p)) continue;
        CHECK(wininfo::read(p).console);
    }
    if (fs::exists("/usr/lib/x86_64-linux-gnu/nvidia/wine/nvngx_update.exe")) {
        const auto in = wininfo::read("/usr/lib/x86_64-linux-gnu/nvidia/wine/nvngx_update.exe");
        CHECK(in.pe && in.signedPE && in.machine == "x86-64");
        CHECK(in.product() == "NGX Updater" && in.company() == "NVIDIA Corporation" && !in.version().empty());
        std::fprintf(stderr, "  nvngx_update: %s / %s\n", in.product().c_str(), in.company().c_str());
    }
    if (!any) std::fprintf(stderr, "skipped: no Wine programs here to read\n");

    // Not programs
    put("fake.exe", "MZ not really");
    CHECK(!wininfo::read(D + "/fake.exe").pe && !wininfo::read(D + "/fake.exe").error.empty());
    put("text.exe", "hello");
    CHECK(!wininfo::read(D + "/text.exe").error.empty());
    // A truncated header claims far more than it holds
    std::string mz(256, '\0');
    mz[0] = 'M'; mz[1] = 'Z'; mz[0x3C] = char(0x80);
    mz.replace(0x80, 4, std::string("PE\0\0", 4));
    put("trunc.exe", mz);
    (void)wininfo::read(D + "/trunc.exe");  // no crash, whatever it says
}

static void msi() {
    // A Compound File: header, FAT, directory, mini FAT, then the mini stream holding the property set
    put("make_msi.py", R"PY(
import struct, sys, time
def lpstr(s):
    b = s.encode('cp1252') + b'\0'
    return struct.pack('<II', 0x1E, len(b)) + b + b'\0' * ((4 - len(b) % 4) % 4)
ft = int((1764000000 + 11644473600) * 10**7)
props = [(1, struct.pack('<IhH', 2, 1252, 0)), (2, lpstr('Installation Database')), (3, lpstr('Tide 2.1')),
         (4, lpstr('Harbour Labs')), (6, lpstr('Tide tables for the coast')), (7, lpstr('x64;1033')),
         (12, struct.pack('<IQ', 0x40, ft)), (18, lpstr('Windows Installer XML Toolset (3.14)'))]
body = b''
offs = []
base = 8 + 8 * len(props)
for pid, data in props:
    offs.append((pid, base + len(body)))
    body += data
section = struct.pack('<II', base + len(body), len(props)) + b''.join(struct.pack('<II', p, o) for p, o in offs) + body
fmtid = bytes.fromhex('e0859ff2f94f6810ab9108002b27b3d9')
ps = struct.pack('<HHI', 0xFFFE, 0, 0x00020006) + b'\0' * 16 + struct.pack('<I', 1) + fmtid + struct.pack('<I', 48) + section
nmini = (len(ps) + 63) // 64
mini = ps + b'\0' * (nmini * 64 - len(ps))
nms = (len(mini) + 511) // 512
END, FREE, FATS = 0xFFFFFFFE, 0xFFFFFFFF, 0xFFFFFFFD
fat = [FATS, END, END] + [3 + i + 1 for i in range(nms - 1)] + [END]
fat += [FREE] * (128 - len(fat))
minifat = [i + 1 for i in range(nmini - 1)] + [END]
minifat += [FREE] * (128 - len(minifat))
def entry(name, typ, child, start, size):
    n = (name + '\0').encode('utf-16-le')
    return n + b'\0' * (64 - len(n)) + struct.pack('<HBBIII', len(n), typ, 1, FREE, FREE, child) + b'\0' * 16 + struct.pack('<IIIIIII', 0, 0, 0, 0, 0, start, size) + b'\0' * 4
dirs = entry('Root Entry', 5, 1, 3, len(mini)) + entry('\x05SummaryInformation', 2, FREE, 0, len(ps)) + b'\0' * 256
hdr = bytes.fromhex('d0cf11e0a1b11ae1') + b'\0' * 16 + struct.pack('<HHHHH', 0x3E, 3, 0xFFFE, 9, 6) + b'\0' * 6
hdr += struct.pack('<IIIIIIIII', 0, 1, 1, 0, 4096, 2, 1, END, 0) + struct.pack('<I', 0) + struct.pack('<I', FREE) * 108
out = hdr + struct.pack('<128I', *fat) + dirs + struct.pack('<128I', *minifat) + mini + b'\0' * (nms * 512 - len(mini))
open(sys.argv[1], 'wb').write(out)
)PY");
    if (sh("python3 -I make_msi.py Tide.msi") != 0) { std::fprintf(stderr, "skipped: no python3 to make an .msi\n"); return; }
    CHECK(!wininfo::cfbStream(D + "/Tide.msi", "\x05SummaryInformation").empty());
    CHECK(wininfo::cfbStream(D + "/Tide.msi", "Nope").empty());
    const auto in = wininfo::read(D + "/Tide.msi");
    CHECK(in.msi && in.error.empty() && in.installer == "Windows Installer");
    CHECK(in.title == "Installation Database" && in.subject == "Tide 2.1" && in.author == "Harbour Labs");
    CHECK(in.comments == "Tide tables for the coast" && in.platform == "x64" && in.languages == "English (US)");
    CHECK(in.created == 1764000000 && in.appName.find("Windows Installer XML") == 0);
    CHECK(in.product() == "Tide 2.1" && in.company() == "Harbour Labs");
    put("broken.msi", std::string("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) + std::string(600, '\xFF'));
    CHECK(!wininfo::read(D + "/broken.msi").msi);
}

static void logs() {
    wininfo::LogInfo log;
    wininfo::parseLog("0024:err:module:import_dll Library MSVCP140.dll (which is needed by L\"C:\\\\Games\\\\a.exe\") not found\n"
                      "0024:err:module:import_dll Library VCRUNTIME140.dll (which is needed by L\"C:\\\\Games\\\\a.exe\") not found\n"
                      "0024:err:module:import_dll Library d3dx9_43.dll (which is needed by L\"C:\\\\Games\\\\a.exe\") not found\n"
                      "0024:err:module:import_dll Library msvcp140.dll (which is needed by L\"C:\\\\Games\\\\b.dll\") not found\n"
                      "0024:err:module:LdrInitializeThunk Importing dlls for L\"C:\\\\Games\\\\a.exe\" failed, status c0000135\n"
                      "0130:err:mscoree:CLRRuntimeInfo_GetRuntimeHost Wine Mono is not installed\n"
                      "wine: Unhandled page fault on read access to 00000000 at address 0040123A (thread 0024)\n", log);
    CHECK(log.missingDlls.size() == 3);
    CHECK(log.fixes.size() == 2 && log.fixes[0].verb == "vcrun2022" && log.fixes[1].verb == "d3dx9");
    CHECK(log.needsMono && log.crashed && log.crashLine.find("Unhandled page fault") != std::string::npos);
    CHECK(wininfo::fixFor("msvcr100.dll").verb == "vcrun2010");
    CHECK(wininfo::fixFor("mscoree.dll").verb == "dotnet48");
    CHECK(wininfo::fixFor("foo.dll").verb.empty() && wininfo::fixFor("foo.dll").what == "foo.dll");
    put("run.log", "line one\nline two\n0024:err:module:import_dll Library XINPUT1_3.dll (which is needed by L\"x\") not found\n");
    const auto l = wininfo::readLog(D + "/run.log", 2);
    CHECK(l.exists && l.tail.size() == 2 && l.tail[0] == "line two" && l.fixes.size() == 1 && l.fixes[0].verb == "xinput");
    CHECK(!wininfo::readLog(D + "/none.log").exists);
    if (sh("command -v winetricks") == 0)
        CHECK(wininfo::winetricksCommand("/p/x y", false, "/usr/bin/wine", "vcrun2022").find("WINEPREFIX='/p/x y' WINE='/usr/bin/wine' ") == 0);
    CHECK(wininfo::winetricksCommand("/p", false, "", "").empty());
}

int main() {
    char tmpl[] = "/tmp/win-info-test-XXXXXX";
    D = mkdtemp(tmpl);
    programs();
    msi();
    logs();
    fs::remove_all(D);
    if (failures) { std::fprintf(stderr, "%d failed\n", failures); return 1; }
    std::puts("ok");
    return 0;
}
