#pragma once
// What a Windows program is, read from the file without running it (the item page, win_page.cpp):
//
//   .exe   the PE headers: machine (x86-64, 32-bit x86, ARM64), GUI or console, .NET (a CLR header), the build
//          date; its VERSIONINFO strings (product, company, description, versions, copyright, original name);
//          an Authenticode signature's presence (not checked here); what made it if it's an installer (Inno
//          Setup, NSIS, InstallShield, WiX's Burn, a 7-Zip self-extractor, Squirrel) from its version strings,
//          section names and the data appended after the image.
//   .msi   its summary information (a Compound File stream, read here): product, maker, platform and
//          languages, comments, created.
//   log    what the last run printed (windows_apps' log): Wine's "Library X.dll not found" mapped to the
//          winetricks verb that brings it (vcrun2022, d3dx9, dotnet48…), Wine Mono missing, a crash.
//
// Bounded reads: a malformed or hostile file gives less information, never a read past what it holds.
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace files::wininfo {

struct Info {
    bool pe = false, msi = false;
    std::string error;                  // why nothing could be read
    std::string machine;                // "x86-64", "x86 (32-bit)", "ARM64"
    bool console = false, dotnet = false, dll = false, signedPE = false;
    int64_t built = 0;                  // the link date (seconds), when it's believable
    std::map<std::string, std::string> strings;  // VERSIONINFO: ProductName, CompanyName, FileDescription, …
    std::string fixedVersion;           // VS_FIXEDFILEINFO's file version "1.2.3.4"
    std::string installer;              // "Inno Setup", "NSIS", "InstallShield", "WiX (Burn)", "7-Zip", "Squirrel", "Windows Installer"
    // .msi summary information
    std::string title, subject, author, comments, keywords, platform, languages, appName;
    int64_t created = 0;

    std::string product() const;        // a name for it: ProductName / Subject / FileDescription
    std::string company() const;
    std::string version() const;
    std::string description() const;
};

Info read(const std::string &path);

struct Fix {
    std::string what;   // "the Visual C++ 2015–2022 runtime"
    std::string verb;   // winetricks' verb: "vcrun2022"; "" when none brings it
};
struct LogInfo {
    bool exists = false;
    int64_t mtime = 0, size = 0;
    std::vector<std::string> tail;         // its last lines
    std::vector<std::string> missingDlls;  // "MSVCP140.dll"
    std::vector<Fix> fixes;                // for those, one per verb
    bool needsMono = false;                // Wine Mono isn't installed and it wanted it
    bool crashed = false;                  // an unhandled exception / page fault
    std::string crashLine;
};
LogInfo readLog(const std::string &logPath, size_t maxLines = 400);

// The shell line that runs winetricks verb in the prefix: Wine's winetricks, or umu-run's for Proton; "" when
// winetricks isn't there
std::string winetricksCommand(const std::string &prefix, bool proton, const std::string &runnerPath, const std::string &verb);

// ── For tests ──
bool parseVersionInfo(const uint8_t *p, size_t n, Info &info);
bool parseSummaryInfo(const std::string &stream, Info &info);
std::string cfbStream(const std::string &path, const std::string &name);  // a Compound File's stream, by name ("\x05SummaryInformation")
void parseLog(const std::string &text, LogInfo &log);
Fix fixFor(const std::string &dll);

}  // namespace files::wininfo
