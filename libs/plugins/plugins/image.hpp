// Package images (docs/plugins.md "Package images"): a whole package in one file that a person keeps
// in their home, available to them alone, next to the folders the system's packages live in.
//
//   Name.swapp       an application package (it has an app part): kept in ~/Applications
//   Name.swplugin    any other package (shell, settings-ui parts): kept in ~/Plugins
//   Name.swlang      a language package (UI translations, keyboard layout, IME, autocorrect): kept in ~/Languages
//
// The file is a ZIP archive with every member stored, never compressed: the central directory says
// where each file's bytes are, so the manifest is read in place, and the package's folder view is a
// copy of byte ranges (copy_file_range: on btrfs or XFS, with the packer's 4 KiB alignment, the
// blocks are shared, not copied). `zip -0 -r` makes a valid one; pack() makes an aligned one.
//
// The hosts read a package by path (its wasm, its assets): an image's view is unpacked once into
// <cache home>/stillwater/packages/<id>-<key>/, the key from the image's device, inode, size and
// time, so every process (the interface layer, stillwater-app, Settings) shares it and a changed
// image gets a new one. Views no image has any more are removed after a day.
//
// Refused: a compressed or encrypted member, a symlink, a name that leaves the package (absolute,
// "..", backslashes), two members of one name, ZIP64, a member whose bytes run past the archive,
// more than 4096 members, an image over 512 MiB. Each member's CRC-32 is checked when it is read.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::plugins {
struct Manifest;
}

namespace stillwater::plugins::image {

enum class Kind { None, App, Plugin, Lang };

// By the file's extension (any case): ".swapp" App, ".swplugin" Plugin, ".swlang" Lang, else None.
Kind kindOf(const std::string &path);
// The package id an image says it is ("" if it can't be read).
std::string idOf(const std::string &path);
const char *extension(Kind k);  // ".swapp", ".swplugin", ".swlang" ("" for None)
// Where a person keeps them: ~/Applications (App), ~/Plugins (Plugin), ~/Languages (Lang).
std::string folderFor(Kind k);
std::vector<std::string> folders();  // Applications, Plugins, Languages

struct Entry {
    std::string name;     // "manifest.json", "assets/icon.svg"
    uint64_t offset = 0;  // where its bytes start in the image
    uint64_t size = 0;
    uint32_t crc = 0;
};

struct Index {
    std::vector<Entry> entries;  // in the archive's order, directories left out
    uint64_t fileSize = 0;
    const Entry *find(const std::string &name) const;
};

// The archive's table of contents, checked (the refusals above). False with why.
bool readIndex(const std::string &path, Index &out, std::string &err);
// One member's bytes (at most maxBytes), its CRC checked.
bool readMember(const std::string &path, const Index &idx, const std::string &name, std::string &out, size_t maxBytes,
                std::string &err);

// The image as a folder (made once; see above); "" with why.
std::string unpacked(const std::string &path, const Index &idx, const std::string &id, std::string &err);
// Removes the views under <cache home>/stillwater/packages that aren't in `keep` and are older than
// `minAgeSec` (a running app may still read the view of the image it started from).
void prune(const std::vector<std::string> &keep, int64_t minAgeSec = 24 * 3600);

// Packs a package folder (manifest.json and every other regular file below it; dot files left out)
// into an image at `out` (written through a temporary file). Each member's bytes start on a 4 KiB
// boundary. An ".swapp" must have an app part; an ".swlang" must contribute languages. False with why.
// Signed with `secret` (plugins/signature.hpp) when there is one.
bool pack(const std::string &dir, const std::string &out, std::string &err, const std::string &secret = {});

// Who signed an image: `key` ("" when it isn't signed). False with why when it is signed and what is
// in it isn't what was signed. Every byte is read, once for an image as it is (device, inode, size,
// times): asking again is free.
bool signer(const std::string &path, const Index &idx, std::string &key, std::string &err);
// The same for a package's folder: its SIGNATURE beside the files pack() would take.
bool folderSigner(const std::string &dir, std::string &key, std::string &err);
// Signs a package's folder in place.
bool signFolder(const std::string &dir, const std::string &secret, std::string &err);

// Whether an image of package `m`, signed by `key`, may take the id's place here.
enum class Claim {
    New,          // no package of this id, or the key is the one its id belongs to
    Unconfirmed,  // one is installed, and nothing says this comes from the same author: ask the person
    Refused,      // the id belongs to another publisher, or to a package that came with the system
};
Claim claim(const Manifest &m, const std::string &key, std::string &why);

// Installs an image for this person: into its folder (folderFor) as "<package name>.<ext>",
// copied, or moved with `move`. An image of the same package id in either folder is replaced (its
// path into *replaced). The installed path, or "" with why. An image already in its folder stays.
// Refused: a broken signature, and what claim() refuses. A signed one's key is kept for its id
// (EnabledList's publishers). Unconfirmed goes ahead: asking is the caller's.
std::string install(const std::string &src, bool move, std::string &err, std::string *replaced = nullptr);

}  // namespace stillwater::plugins::image
