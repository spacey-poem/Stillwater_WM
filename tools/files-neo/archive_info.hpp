#pragma once
// What an archive's page shows about it (archive_page.cpp), read off the window's thread without
// unpacking it. Qt-free and Skia-free, so tests run it on made-up archives.
//
//   The list     7-Zip's listing (`7z l -slt`, tools/archive/sevenzip.*); a compressed tarball is
//                one file to 7-Zip, so GNU tar lists it (`tar -tv`); the passwords Files knows are
//                tried when the names are encrypted
//   Notices      already extracted beside it (names and sizes), loose files at the top, names that
//                would land outside the folder, split parts present or missing
//   Checksum     a .sha256/.sha512/.sha1/.md5 file or SHA256SUMS beside it, checked (checksum())
//   Comic books  the pages in reading order and ComicInfo.xml
//   Peek         one small file's bytes (peek()); Test runs `7z t` (test())
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace files::arch {

struct Item {
    std::string path;      // inside, "a/b.txt" (no leading slash, no "./")
    std::string arch;      // as the archive names it (what 7z and tar are given)
    bool isDir = false;
    bool implied = false;  // a folder only its files name
    int64_t size = -1, packed = -1, mtime = 0;  // mtime: seconds
    bool encrypted = false;
};

struct Checksum {
    enum State { None, Checking, Match, Mismatch, NotListed, Failed } state = None;
    std::string file;      // the checksum file beside it
    std::string algo;      // "SHA-256"
    std::string want, got; // hex
};

struct ComicInfo {
    std::string series, number, title, writer, artist, published, summary;
    std::vector<int> pages;  // items, in reading order
};

struct Info {
    bool probed = false;
    std::string error;            // couldn't read it (the page says this)
    bool needsPassword = false;   // its names are encrypted and no password known opened it
    bool wrongPassword = false;   // the one typed wasn't it
    std::string password;         // the one that opened it ("" none needed): for peeks and the test
    int passwordUsed = -1;        // which of the given passwords
    bool namesEncrypted = false, contentEncrypted = false;

    std::string type;             // 7-Zip's: "zip", "7z", "Rar5", "tar", "gzip", "Iso"...
    std::string format;           // "ZIP archive", "tar, gzip", "Comic book (ZIP)"
    std::string method;           // "Deflate", "LZMA2:24"
    std::string comment;
    bool solid = false;
    bool compressedTar = false;   // listed by tar; peeks go through it too
    bool writable = false;        // Browse takes changes (zip, 7z, plain tar, on a disk we may write)

    int64_t fileSize = 0;         // the archive's own bytes (all parts)
    int64_t files = 0, folders = 0, unpacked = 0;
    int64_t newest = 0;           // seconds
    std::vector<Item> items;
    bool truncated = false;       // more than kMaxItems: the rest aren't listed
    std::unordered_map<std::string, std::vector<int>> children;  // folder ("" the top) -> items, folders first, by name

    std::string oneFolder;        // everything is in this one folder at the top
    int topCount = 0;             // items at the top
    std::vector<std::string> unsafe;  // names that would climb out (the first few)
    int unsafeCount = 0;
    int64_t kindBytes[8] = {};    // by folder_survey's kinds
    std::vector<int> largest;     // the 5 largest files

    std::string stem;             // the archive's name without its suffix
    std::string extractInto;      // loose: the new folder's name (stem, made unique); "" Extract here
    std::string extracted;        // a folder beside it that has its files
    int64_t extractedHave = 0, extractedOf = 0;

    Checksum checksum;            // found by read(), checked by checksum()

    // Split archives (.7z.001, .zip.001, .partN.rar, .zip + .z01)
    std::vector<std::string> parts;   // every part present, in order (this one among them)
    std::vector<std::string> missing; // part names that should be there and aren't
    std::string volumeError;          // 7-Zip's word on a missing last part

    bool comic = false;
    ComicInfo comicInfo;
};

constexpr size_t kMaxItems = 100000;

// An archive Files gives a page (by name: Archives::isArchive, plus split first parts)
bool isArchiveName(const std::string &path);
bool isComicName(const std::string &path);
std::string stemOf(const std::string &path);

// Everything above but the checksum's result. passwords: tried in order when the names are
// encrypted (and on the smallest encrypted file when only the contents are); typed: they were
// typed (a miss is "wrong", not "needs").
Info read(const std::string &path, const std::vector<std::string> &passwords, bool typed = false);
// The checksum file's line for the archive, hashed (sha256sum & co): may take a while.
Checksum checksum(const std::string &path, const Checksum &found);

// One file's bytes (at most maxBytes; false when it's bigger, or couldn't be read)
bool peek(const std::string &path, const Info &info, const Item &item, size_t maxBytes, std::string *out, std::string *err);

struct TestResult {
    bool ok = false;
    std::vector<std::string> bad;  // damaged entries, by name
    std::string message;           // ready to show
};
TestResult test(const std::string &path, const std::string &password);

// For tests
std::string formatName(const std::string &type, const std::string &innerType, bool comic);
std::vector<std::string> volumeParts(const std::string &path, std::vector<std::string> *missing);
bool parseChecksumLine(const std::string &line, const std::string &name, std::string *hex, std::string *algo);
bool parseTarLine(const std::string &line, Item *out);
void parseComicInfo(const std::string &xml, ComicInfo *out);
bool naturalLess(const std::string &a, const std::string &b);

}  // namespace files::arch
