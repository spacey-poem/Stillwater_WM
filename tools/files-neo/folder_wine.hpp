#pragma once
// A Wine (or Proton) prefix's page card: what it is and what is installed in it.
//
//   Prefix     a folder with drive_c/ and system.reg (what Wine makes)
//   Runner     the one it was made with: the .stillwater-runner marker windows_apps writes, else
//              Proton's own files beside drive_c (windows_apps.hpp)
//   Windows    the version winecfg set (user.reg's [Software\\Wine] Version), else system.reg's
//              ProductName; 64- or 32-bit from system.reg's #arch line
//   Programs   its Start menu and desktop shortcuts (.lnk, read here: LinkInfo's local path, else
//              the relative path), else the .exe files in Program Files, two levels down, without
//              Wine's own stand-ins and uninstallers
//
// Only reads; never starts Wine. toolCommand() gives the shell line for a tool (winecfg,
// regedit, wineserver -k) that the page runs in its terminal.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace files::wineprefix {

struct Program {
    std::string name;   // the shortcut's name, else the .exe's
    std::string exe;    // its path here (Unix)
    std::string where;  // "C:\\Program Files\\Foo"
    int64_t mtime = 0, size = 0;  // the .exe's (its icon's cache key)
};

struct Info {
    bool prefix = false;
    bool proton = false;
    std::string runner;       // the marker's runner (a wine binary, a Proton build's folder); "" when none
    std::string runnerLabel;  // "Wine", "GE-Proton9-20"
    std::string arch;         // "64-bit", "32-bit"
    std::string windows;      // "Windows 10"
    std::vector<Program> programs;  // up to 24, by name
    bool fromMenu = false;    // the programs are its shortcuts (else Program Files' .exe)
};

bool isPrefix(const std::string &dir);
Info read(const std::string &dir);

// A .lnk's target: its Windows path (LinkInfo), and the path relative to the .lnk ("..\\..\\Foo\\a.exe").
struct Link {
    std::string windows, relative;
};
Link parseLink(const unsigned char *data, size_t n);
// A Windows path in the prefix as a Unix path, each part matched case-blind; "" when it isn't there.
std::string toUnix(const std::string &prefix, const std::string &windowsPath);

// The shell line that runs a Wine tool ("winecfg", "regedit", "wineserver -k") in the prefix with
// its runner; "" when none is installed.
std::string toolCommand(const std::string &dir, const Info &info, const std::string &tool);

}  // namespace files::wineprefix
