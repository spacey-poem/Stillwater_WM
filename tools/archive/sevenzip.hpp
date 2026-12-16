#pragma once
// 7-Zip, run and read (Qt-free): what myshell-archive (main.cpp) and Files' archive page
// (tools/files-neo/archive_info.*) share.
//
// Passwords go to 7z on its stdin, never on a command line (visible in /proc). 7z runs with
// LC_ALL=C.UTF-8: names in UTF-8 whatever the session's locale, and its messages in English
// (it has no others on Linux), which isPasswordError() and reason() rely on.
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace sevenzip {

// 7z, 7zz or 7za on PATH; "" when none is
std::string find();

// One run: the password on stdin (once for each time 7z might ask), stdout to outFd (or
// nowhere), stderr into *err (64 KiB at most). The exit code; -1 when it didn't start.
// 0 is fine and 1 a warning (a file skipped, data after the end): succeeded().
int run(const std::string &sevenZip, const std::vector<std::string> &args, const std::string &password,
        int outFd = -1, std::string *err = nullptr, const std::string &cwd = {});
inline bool succeeded(int code) { return code == 0 || code == 1; }
bool isPasswordError(const std::string &err);
// 7-Zip's own words, trimmed to the line that says what went wrong
std::string reason(const std::string &err);

struct Entry {
    std::string path;      // as the archive has it
    std::string method;
    bool isDir = false;
    bool encrypted = false;
    int64_t size = -1;     // -1: the archive doesn't say
    int64_t packed = -1;
    int64_t mtime = 0;     // ms since the epoch; 0 unknown
    int block = -1;        // solid block; -1 on its own
    uint32_t crc = 0;
    bool hasCrc = false;
};

struct Listing {
    int code = -1;
    std::string err;
    std::map<std::string, std::string> props;  // the archive's own: Type, Solid, Method, Volumes, Comment, ...
    std::vector<Entry> entries;
};

// `7z l -slt` of archive (stdout through a memfd: listings run to megabytes)
Listing list(const std::string &sevenZip, const std::string &archive, const std::string &password);
// Its text, parsed (the archive's properties after "--", one block per entry after "----------")
Listing parse(const std::string &text);

// An archive name as a path: "./a//b/" -> "/a/b"; "" for a name that would climb out ("..") or
// is absolute after all (a leading "/" is dropped by 7z itself, so it isn't unsafe here)
std::string pathFor(const std::string &name);
// A name that would land outside the folder it's extracted to ("../x", "a/../../x")
bool unsafeName(const std::string &name);

// A tar in gzip, bzip2, xz, zstd ...: 7-Zip sees one file, the tar
bool isCompressedTar(const Listing &l);

}  // namespace sevenzip
