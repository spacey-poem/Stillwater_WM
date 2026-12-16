#pragma once
// Programs that are files: a downloaded tool with no extension ("ripgrep", "install"), or a .run /
// .bin installer, run from Files itself. One counts when it is a regular file that is an ELF
// program or starts with "#!" (a script); AppImages have their own handling (app_installer.hpp).
//
//   Binary   runs on its own, detached, in its folder
//   Script   runs in a terminal (its output and questions need one), which stays open after
//
// Running one that isn't executable yet is asked first; yes makes it executable (u+x).
#include <string>

namespace files::programs {

enum class Kind { None, Binary, Script };

// By name first (no extension, .run or .bin), then the first bytes. Reads the file: cache it.
Kind kindOf(const std::string &path);
bool isExecutable(const std::string &path);
bool makeExecutable(const std::string &path);
// The script's interpreter line without "#!" ("/bin/bash"); "" for a binary
std::string interpreter(const std::string &path);

// Started detached (Binary) or in a terminal that waits for Enter at the end. false: it couldn't
// be started (no terminal for a script).
bool run(const std::string &path, Kind kind);
bool runInTerminal(const std::string &path);

}  // namespace files::programs
