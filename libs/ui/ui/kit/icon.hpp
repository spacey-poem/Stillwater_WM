#pragma once

#include "ui/kit/ui.hpp"

#include <include/core/SkColorFilter.h>
#include <include/core/SkImage.h>
#include <optional>
#include <string>
#include <vector>

namespace stillwater::ui::kit {

// A cached SkImage for an icon: the kit's built-in pictures (the folder, the trash:
// util/icon_theme_spec.hpp bundledSvg), an absolute path, or a name in the system's icon themes.
sk_sp<SkImage> iconImage(const std::string &name, int targetSize = 64);

// Read and nothing to see (an SVG with a part the reader doesn't know): as good as no picture.
bool blankIcon(const sk_sp<SkImage> &img);

// What stands for an app without an icon: the first letter of its name (or of its id's last part) on a rounded tile, its colour by the name.
sk_sp<SkImage> letterIcon(Gpu &gpu, const std::string &appId, int px);

// The file of an icon in the system's icon themes (an absolute path: itself), or "" if there is none.
std::string iconPath(const std::string &name);

// Returns the Material Design glyph name to overlay on a base folder icon
// for special folder icon names (e.g. "folder-documents" -> "description"),
// or empty string if the icon is not a special folder variant.
std::string folderOverlayGlyph(const std::string &name);

// Color used for Material Design glyphs overlaid on folder icons.
Rgba folderOverlayColor();

// ── Folder looks ── (Files' folder styles: a Finder-style colour and a symbol)
// A dressed folder's icon name carries its look after '#'s: "<base>#<color>#<symbol>", e.g.
// "folder#blue#star" or "folder-documents#red#" (the base's own symbol kept). Every drawing of
// the name (icon(), folderOverlayGlyph(), the folder-open animation through folderTint()) shows
// it, so a styled FileItem::icon needs nothing else.
struct FolderLook {
    std::string base;     // the icon name without the look ("folder")
    std::string color;    // an id from folderColors(), "" for the theme's own
    std::string symbol;   // a Material Symbols glyph, "" for the base's own
};
FolderLook folderLook(const std::string &name);
// "" color and symbol give back base.
std::string folderIconName(const std::string &base, const std::string &color, const std::string &symbol);

struct FolderColor {
    const char *id;       // stored in the folder's attribute: "red"
    const char *label;    // "Red"
    Rgba rgb;
};
const std::vector<FolderColor> &folderColors();
std::optional<Rgba> folderColor(const std::string &id);

struct FolderSymbol {
    const char *glyph;    // "star"
    const char *label;    // "Favourites"
};
// The ones the special folders use first, then a few more.
const std::vector<FolderSymbol> &folderSymbols();

// The colour filter that turns a folder icon `c`, keeping its shading.
sk_sp<SkColorFilter> folderTint(Rgba c);
// The symbol's colour on a folder of colour `c` (folderOverlayColor() when none).
Rgba folderSymbolColor(const std::optional<Rgba> &c);

// Styling for a procedural rounded-card + Material Design glyph file icon.
struct FileOverlaySpec {
    std::string glyph;
    Rgba topColor;
    Rgba bottomColor;
};

// Returns a FileOverlaySpec if `name` is a file/mimetype icon, or std::nullopt otherwise.
std::optional<FileOverlaySpec> fileOverlaySpec(const std::string &name);

// Centrally draws the icon inside Box `b`, preserving aspect ratio.
void icon(Ui &ui, const std::string &name, Box b, float opacity = 1.0f);

// Centrally draws the icon at (cx, cy) with size, preserving aspect ratio.
void icon(Ui &ui, const std::string &name, float cx, float cy, float size, float opacity = 1.0f);

}  // namespace stillwater::ui::kit
