#pragma once
// What a folder's page says about it beyond its own facts: one walk on a worker thread.
//
//   What's in it  the bytes under it by kind (archives, installers, videos, ...), every level
//   Largest       its own entries by size, a folder by everything under it
//   Recent        its own entries, newest first
//   Clean up      for a downloads folder (its name, or what's in it): its own files that are
//                 there for nothing: installers already installed, archives already extracted
//                 beside them, unfinished downloads, duplicates, files unused for 90 days. Each
//                 file is in one group at most.
//   Photos        for a folder of pictures and videos (its name, or what's in it, every level):
//                 when each was taken (EXIF, else a date in its name, else its file time), the
//                 newest, a count per month, the cameras; its clean-up: duplicates anywhere under
//                 it, screenshots 90 days old.
//   Very large    (10 GB or 20,000 files and up) where the space goes: its entries and, inside its
//                 folders, theirs (a size map); the largest files at any level; its clean-up:
//                 what projects rebuild (node_modules, CACHEDIR.TAG folders, CMake builds,
//                 __pycache__, venvs ...) and big files unused for a year.
//   Unsorted      (30+ loose files of 3+ kinds, or a Desktop of 15+) a tidy-up plan: its loose
//                 files into a folder per kind, or per month (per year over a longer span).
//
// Qt-free and UI-free: the page asks run() from a thread and draws what it posts (progress()).
// Only reads: nothing here moves or deletes anything.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace files::survey {

enum Kind : int { Archives, Installers, Videos, Images, Audio, Documents, Code, Other, kKinds };
const char *kindName(int k);
Kind kindOf(const std::string &fileName);

struct Entry {
    std::string path, name;
    uint64_t bytes = 0;
    int64_t mtime = 0, atime = 0;   // seconds
    bool isDir = false;
    int kind = Other;               // a file's; a folder's is Other
    std::string note;               // why it's in a clean-up group ("installed 1.96.2", "= report.pdf")
    int64_t taken = 0;              // a photo's or video's: when it was taken (seconds, local wall clock as time_t)
};

struct Group {
    std::string id;                 // inst, arch, part, dup, old; photos: dup, shots; very large: build, oldbig
    std::string title, why;
    std::vector<Entry> items;
    uint64_t bytes = 0;
};

// A folder of pictures and videos
struct Media {
    bool like = false;              // it is one: the page shows it as photos
    bool dated = false;             // the dates are read (EXIF), not just counted
    uint64_t photos = 0, videos = 0, photoBytes = 0, videoBytes = 0, screenshots = 0;
    int64_t first = 0, last = 0;    // taken, the oldest and newest
    std::vector<Entry> latest;      // up to 24, newest taken first
    std::vector<std::pair<int, uint32_t>> months;            // yyyy*100+mm -> how many, oldest first
    std::vector<std::pair<std::string, uint32_t>> cameras;   // most first, up to 4
};

// A very large folder: where its space goes
struct Big {
    bool like = false;
    std::vector<Entry> top;         // its entries, largest first, up to 16
    // inside each folder among top (its path): its own largest entries, up to 8
    std::vector<std::pair<std::string, std::vector<Entry>>> inside;
    std::vector<Entry> files;       // the largest files at any level, up to 10 (note: the path from the folder)
};

// An unsorted folder: where its loose files would go
struct Tidy {
    struct Move {
        std::string folder;         // "Images", "2026-03"
        bool exists = false;        // a folder of that name is there already (its own spelling)
        std::vector<std::string> names;  // its loose files that go in it
        uint64_t bytes = 0;
    };
    bool like = false;
    size_t loose = 0, stay = 0;     // its loose files; the ones no folder takes (by kind: Other)
    std::vector<Move> byKind, byDate;
};

struct Result {
    bool done = false;
    bool truncated = false;         // the walk stopped at maxEntries: the numbers are a floor
    bool shallow = false;           // its top level only (a slow mount)
    uint64_t total = 0, files = 0, folders = 0;
    uint64_t byKind[kKinds] = {};
    size_t topLevel = 0;            // its own entries (hidden ones only when shown)
    std::vector<Entry> largest;     // up to 5
    std::vector<Entry> recent;      // up to 5
    bool downloadsLike = false;
    std::vector<Group> cleanup;     // non-empty groups only, in the order above
    uint64_t cleanupBytes = 0;
    Media media;
    Big big;
    Tidy tidy;
};

struct Options {
    bool hidden = false;            // count/list dot files
    bool shallow = false;           // don't go below the top level
    int64_t now = 0;                // seconds; 0: the clock
    uint64_t maxEntries = 300000;
    int oldDays = 90;
    std::string downloadsDir;       // XDG_DOWNLOAD_DIR: that folder is a downloads folder by name
    std::string picturesDir, videosDir;  // XDG_PICTURES_DIR, XDG_VIDEOS_DIR: photo folders by name
    uint64_t bigBytes = uint64_t(10) << 30, bigFiles = 20000;  // a very large folder from here
    // An installer (.rpm / .deb) whose package is on this computer at this version or newer:
    // a note to show ("installed 1.2-3"); "" when it isn't (or can't tell). Runs on the walk's thread.
    std::function<std::string(const std::string &path)> installed;
    std::function<bool()> cancelled;                 // polled; true: stop, nothing posted
    std::function<void(const Result &)> progress;    // partial results, now and then (the walk's thread)
};

Result run(const std::string &dir, const Options &opt);

// "3 days ago", "4 months ago": for notes
std::string ago(int64_t then, int64_t now);

// A picture's EXIF (JPEG, or a TIFF-based raw: DNG, NEF, ARW, CR2): when it was taken, by what.
// Reads its first 64 KiB only. false: none found.
struct Exif {
    int64_t taken = 0;              // DateTimeOriginal (else DateTime), local wall clock as time_t
    std::string camera;             // "Pixel 8 Pro", "Canon EOS R6"
    // The rest, for a picture's own page (media_info.hpp); 0 / empty: not in it
    std::string lens, software;
    double focal = 0, focal35 = 0;  // mm
    double fnumber = 0;             // 1.8
    double exposure = 0;            // seconds
    int iso = 0;
    int flash = -1;                 // the Flash tag: bit 0 fired; -1 none
    int orientation = 0;            // 1..8 (5..8: turned a quarter)
    int width = 0, height = 0;      // PixelX/YDimension
    bool gps = false;
    double lat = 0, lon = 0;        // degrees, south and west negative
};
bool readExif(const std::string &path, Exif *out, size_t bytes = 64 * 1024);
bool parseExif(const unsigned char *data, size_t n, Exif *out);   // the same, on bytes
// A date in a file's name: IMG_20240512_143000, PXL_20240512…, Screenshot 2024-05-12 14-30-00,
// IMG-20240512-WA0001. 0: none.
int64_t dateFromName(const std::string &name);
bool isScreenshot(const std::string &name);

}  // namespace files::survey
