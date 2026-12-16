// A .desktop file shown as what it launches (the desktop's and Files' shared rule, after the
// shell's DesktopFolderModel): it counts as a launcher (Type=Application) or a link
// (Type=Link) only when it is executable and the user's own, the trusted-launcher rule;
// otherwise it is a plain file. Its label is Name=, its icon Icon= looked up in the shell's
// themes (Applications, then Places, then MimeTypes), else a generic one.
#pragma once

#include <optional>
#include <string>
#include <sys/stat.h>

namespace stillwater::launcher {

struct Launcher {
    std::string kind;    // "launcher" | "link"
    std::string name;    // Name= ("" when it has none: show the file name)
    std::string icon;    // an icon file (SVG/PNG), "" if none was found
    std::string target;  // a link's URL=
};

// `st` is the file's stat(). nullopt for anything but a trusted .desktop launcher or link.
std::optional<Launcher> resolve(const std::string &path, const struct stat &st);

}  // namespace stillwater::launcher
