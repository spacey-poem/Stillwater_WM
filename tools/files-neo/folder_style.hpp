#pragma once
// A folder's look, picked on its page: a Finder-style colour and a symbol on it (kit::folderColors,
// kit::folderSymbols). Kept with the folder as extended attributes, so it follows a rename or a
// move and a copy takes it along (transfers copy user.* attributes):
//
//   user.stillwater.folder.color    "red" | "orange" | ... (kit::FolderColor::id)
//   user.stillwater.folder.symbol   a Material Symbols glyph name ("star")
//
// Where a folder takes no attributes (FAT, a read-only or someone else's folder, some network
// mounts) the look goes to ~/.config/stillwater/folder-styles.tsv by path instead
// ("<path>\t<color>\t<symbol>" per line).
//
// read() is safe on any thread (FsModel::listDir runs on fsguard's): the file is read under a
// lock, again when its mtime changes.
#include <string>

namespace files::folder_style {

struct Style {
    std::string color, symbol;
    bool empty() const { return color.empty() && symbol.empty(); }
    bool operator==(const Style &) const = default;
};

Style read(const std::string &dir);
// An empty style clears it. false with *error set when it could be kept nowhere.
bool write(const std::string &dir, const Style &style, std::string *error = nullptr);

// The icon name that draws `baseIcon` in `style` (kit::folderIconName); baseIcon unchanged when empty.
std::string iconFor(const std::string &baseIcon, const Style &style);

}  // namespace files::folder_style
