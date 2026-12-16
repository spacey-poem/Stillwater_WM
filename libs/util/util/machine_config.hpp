// Machine settings out of the user's home (docs/updates.md, phase 6).
//
// Settings that belong to the machine rather than to an account (the dock width, the workspace
// limits, input.conf, adaptive brightness) live in $STATE/machine (/var/lib/myshell/machine;
// MYSHELL_STATE_DIR overrides $STATE) once that folder exists. The session script moves each
// one there the first time and leaves a symlink at the old path in ~/.config/myshell, so
// whatever still reads the old path (the wlroots session, telemetry-service) reads the same
// file. Without the folder (an install from before phase 6) everything stays in the home.
//
// Header only: the plugin, myshell-settingsd and the Settings app share it.
//
//   machinePath("input.conf")   the machine file, or "" without the folder (use the home's)
//   writeTarget(path)           where a write-by-rename must go: a symlink's target, so the
//                               rename replaces the file and not the link
#pragma once

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater {

inline std::string machineDir() {
    const char *s = std::getenv("STILLWATER_STATE_DIR");
    if (!s || !*s) s = std::getenv("MYSHELL_STATE_DIR");
    return std::string(s && *s ? s : "/var/lib/stillwater") + "/machine";
}

// The settings that move there (the session script's list too: data/myshell-core-session).
inline bool isMachineSetting(const std::string &file) {
    return file == "dock_width.conf" || file == "workspace_limits.conf" || file == "input.conf" ||
           file == "adaptive_brightness.conf";
}

inline std::string machinePath(const std::string &file) {
    if (!isMachineSetting(file)) return {};
    const std::string dir = machineDir();
    struct stat st{};
    if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || ::access(dir.c_str(), W_OK) != 0) return {};
    return dir + "/" + file;
}

inline std::string writeTarget(const std::string &path) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISLNK(st.st_mode)) return path;
    char buf[PATH_MAX];
    const ssize_t n = ::readlink(path.c_str(), buf, sizeof buf - 1);
    if (n <= 0) return path;
    buf[n] = 0;
    std::string target(buf);
    if (target.empty() || target[0] != '/') {  // relative to the link's folder
        const size_t slash = path.find_last_of('/');
        target = (slash == std::string::npos ? std::string() : path.substr(0, slash + 1)) + target;
    }
    return target;
}

}  // namespace stillwater
