#pragma once
// AppImages, read without running them.
//
// A type 2 AppImage is an ELF runtime with a SquashFS image appended: the image starts where the
// ELF's section header table ends. What an AppImage says about itself (its desktop entry and its
// icon) is read from that image with unsquashfs (squashfs-tools) at that offset, so nothing the
// download carries runs just to show its icon or to install it. Type 1 (ISO 9660) and DwarFS
// images aren't read: readMeta() fails and the caller goes by the file's name.
#include <cstdint>
#include <string>

namespace stillwater::appimage {

// By name: "*.AppImage" (any case).
bool hasAppImageName(const std::string &path);
// By content: an ELF with the AppImage magic ("AI" and the type at byte 8). Reads 16 bytes.
bool hasAppImageMagic(const std::string &path);
// Either: what a file manager treats as an AppImage.
inline bool looksLike(const std::string &path) { return hasAppImageName(path) || hasAppImageMagic(path); }

// Where the SquashFS image starts (the end of the ELF's section headers); -1 if not an ELF.
int64_t payloadOffset(const std::string &path);

struct Meta {
    std::string desktopFile;  // the embedded entry's file name ("org.example.App.desktop"), or ""
    std::string desktop;      // its text
    std::string name;         // its Name= (unlocalized)
    std::string iconName;     // its Icon=
    std::string embeddedVersion;  // its X-AppImage-Version= (often a git hash)
    std::string iconFile;     // the extracted icon (under workDir), or ""
    bool iconSvg = false;     // iconFile is an SVG (else a PNG)
};

// Reads the desktop entry and the best icon (an SVG first, then the largest PNG, .DirIcon among
// them) into workDir (made if needed; the caller removes it). False with *err when the image
// can't be read (no unsquashfs, not type 2, damaged).
bool readMeta(const std::string &path, const std::string &workDir, Meta *out, std::string *err = nullptr);

// The version in a file name: "Moonlight-6.2.0-x86_64.AppImage" -> "6.2.0" ("" if none).
std::string versionFromName(const std::string &fileName);
// The app's name in a file name: "Moonlight-6.2.0-x86_64.AppImage" -> "Moonlight".
std::string nameFromFileName(const std::string &fileName);
// Compares two versions part by part, numbers as numbers ("6.10" > "6.9"): <0, 0, >0.
int compareVersions(const std::string &a, const std::string &b);
// Looks like a version (a digit first, then digits and dots and the like), not a git hash.
bool isVersionLike(const std::string &v);

// [Desktop Entry]'s key (unlocalized) from a desktop file's text; "" if absent.
std::string desktopValue(const std::string &text, const std::string &key);

}  // namespace stillwater::appimage
