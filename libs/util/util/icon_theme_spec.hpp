#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::icons {

struct FileIconStyle {
    const char *name;
    const char *glyph;
    uint32_t topRgb;
    uint32_t bottomRgb;
    const char *const *aliases;  // null-terminated extra freedesktop MIME icon names
};

struct FolderIconStyle {
    const char *name;
    const char *glyph;
    const char *const *aliases;  // null-terminated extra icon names
};

const std::vector<FileIconStyle> &fileIconStyles();
const std::vector<FolderIconStyle> &folderIconStyles();

// Exact or prefix-fallback lookup for a file/mimetype icon name.
const FileIconStyle *findFileIconStyle(const std::string &name);

// Returns the Material Design glyph name to overlay on a base folder icon,
// or nullptr if `name` is not a special folder variant.
const char *findFolderOverlayGlyph(const std::string &name);

// The kit icon name for a folder called `dirName` (its last path part): "folder-documents"
// for Documents and the other XDG folders, else "folder". Files and the desktop both use it.
const char *folderIconFor(const std::string &dirName);

// The kit's trash glyph for a trash holding `items` entries: empty, two sheets (1-2),
// a few (3-15), full (more than 15).
const char *trashIconFor(size_t items);

// The kit's folder picture (an SVG document), with `over` (SVG elements on its 64 x 64 grid) on top.
std::string folderSvg(const std::string &over = {});

// The kit's built-in picture for an icon name as an SVG document: "folder", any "folder-…" (the
// plain folder; its symbol is drawn over it) and trashIconFor()'s names. "" for every other name.
std::string bundledSvg(const std::string &name);

// `svg` with every colour (#rgb, #rrggbb, rgb(r,g,b)) moved to a blue hue, its lightness
// kept: the Files app's icon is the kit's folder glyph recoloured this way.
std::string tintSvgBlue(const std::string &svg);

}  // namespace stillwater::icons
