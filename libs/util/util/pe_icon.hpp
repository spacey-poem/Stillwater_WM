// A Windows program's own icon (util/pe_icon.cpp): read from the resources of a PE file (.exe,
// .dll), the first icon group (the one Explorer shows) at its largest size. A size stored as PNG is
// kept as it is; a bitmap one (32-bit with alpha, or 24/8/4/1-bit with its mask) is decoded.
// Bounded: a malformed or hostile file gives no icon, never a read past the file.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::pe {

struct Icon {
    int size = 0;               // the edge in px (256 for a "0" entry)
    std::vector<uint8_t> png;   // the size's own PNG, when it is one
    std::vector<uint8_t> rgba;  // else size x size straight RGBA8
};

// The largest icon of the first group; false if the file has none or isn't a PE file.
bool readIcon(const std::string &path, Icon *out);

// As a PNG file's bytes (the stored PNG, or the bitmap encoded); empty if none.
std::vector<uint8_t> iconPng(const std::string &path);

// A small PNG encoder (zlib): size x size straight RGBA8. Also used for windows' own icons.
std::vector<uint8_t> encodePng(const uint8_t *rgba, int width, int height);
bool writeFile(const std::string &path, const std::vector<uint8_t> &data);  // through a temporary + rename

// The icon as a PNG in $XDG_CACHE_HOME/stillwater/exe-icons, named by the file's path, size and
// mtime (made once, reused after); "" if it has none.
std::string cachedIconPng(const std::string &path);

}  // namespace stillwater::pe
