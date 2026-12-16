// The encrypted vault's format, v2: a Qt-free port of the MyShell repo's files/vault/vaultformat.*
// and core/thumbrecord.* (what the Qt myshell-vault wrote opens here, and the other way round).
//
//   <source>/                (a folder in Google Drive, on a network drive, or any folder)
//     vault.enc             the master: a plain header, then the folder table
//     i/idx_<32 hex>        one page of one folder's entries (immutable)
//     t/tpk_<32 hex>        a pack of thumbnails: posters, or storyboards
//     f/<2 hex>/file_<32 hex>  one per file: its bytes in AES-256-CTR (the same size, readable
//                           and writable at any offset), spread over 256 folders by name
//
// Keys. A random 256-bit vault key, kept in the header wrapped (AES-256-GCM) by a key from the
// password (Argon2id): a new password rewraps the header and nothing else. HKDF-SHA256 of the vault
// key gives one key each for the index (master body, pages), the thumbnails and the files' contents.
//
// vault.enc   header: "MSV2" u8 version u8 kdf(1 = Argon2id) u32 memKiB u32 iterations u32 lanes
//                     salt[16] nonce[12] wrappedKey[32 + 16]                (all big-endian)
//             body:   nonce[12] GCM(index key, zlib(CBOR master)), the header as associated data
// idx_<hex>   "MSP2" nonce[12] GCM(index key, zlib(CBOR page)), "MSP2" and the page's name as
//             associated data (a page can't be swapped for another)
// tpk_<hex>   "MST2" prefix[8], then items, each GCM(thumbs key, nonce = prefix ‖ its offset (u32),
//             "MST2" and the pack's name as associated data): read one by its range.
//
// zlib(...) is Qt's qCompress: the plain size (u32, big-endian), then a zlib stream.
//
// A save writes the changed pages (and any new packs) under fresh names, then vault.enc, renamed
// over: the source's vault.enc only ever names pages and packs that are already there.
// Unreferenced ones are deleted a day later (another device may still be reading an older one).
//
// In memory the index is one map of every entry by path (Index): pages are only how it is stored.
// A folder's page boundaries are chosen by its children's names (content-defined), so adding a
// file to a folder of 20,000 rewrites one page, not all of them.
//
// Strings are UTF-8 (paths, names) or bytes (keys, ivs, file contents). Paths sort as Qt's QString
// does (UTF-16 code units, Utf16Less): a page's entries come out in the order the Qt version wrote
// them, so an unchanged page is the same bytes and keeps its name.
#pragma once

#include "cbor.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vault {

int64_t nowMs();

struct Utf16Less {
    bool operator()(const std::string &a, const std::string &b) const;
};

// Qt's qCompress / qUncompress (level 6). "" for bytes that aren't one.
std::string qCompress(const std::string &plain, int level = 6);
std::string qUncompress(const std::string &z);

std::string toHex(const std::string &bytes);
std::string fromHex(const std::string &hex);

// ── Thumbnails (core/thumbrecord.h) ──

namespace thumb {

inline constexpr int kVersion = 2;

enum class Kind { Unknown = 0, Image = 1, Video = 2, Pdf = 3, Audio = 4 };

struct Story {
    int cols = 0, rows = 0, frameW = 0, frameH = 0;
    std::vector<int64_t> timesMs;
    std::string image;  // the sprite (WebP); empty when only the layout is known
    bool valid() const { return cols > 0 && rows > 0 && frameW > 0 && frameH > 0 && !timesMs.empty(); }
    // "cols,rows,frameW,frameH;t0,t1,..."
    std::string layoutString() const;
};

struct Record {
    Kind kind = Kind::Unknown;
    int srcW = 0, srcH = 0;
    int64_t durationMs = 0;
    int pages = 0;
    std::string hash;    // ThumbHash
    std::string poster;  // WebP
    int posterW = 0, posterH = 0;
    Story story;

    bool valid() const { return !poster.empty() || !hash.empty(); }
    cbor::Value toCbor(bool withBytes = true) const;
    static Record fromCbor(const cbor::Value &m);
};

}  // namespace thumb

namespace format {

inline constexpr int kKeySize = 32;
inline constexpr int kIvSize = 16;
inline constexpr int kSaltSize = 16;
inline constexpr int kNonceSize = 12;
inline constexpr int kTagSize = 16;
inline constexpr int kPackPrefixSize = 8;
inline constexpr int kHeaderSize = 4 + 1 + 1 + 4 + 4 + 4 + kSaltSize + kNonceSize + kKeySize + kTagSize;
inline const char kMasterName[] = "vault.enc";
inline const char kOldMetadataName[] = "metadata.enc";  // v1: not opened, only recognised

struct Keys {
    std::string vault, index, thumbs, files;
    bool valid() const { return vault.size() == kKeySize; }
    bool derive();  // index/thumbs/files from vault
    void wipe();
};

// ~0.3 s on a 2020 laptop with 4 threads; 128 MiB a guess costs too.
struct KdfParams {
    uint32_t memKiB = 128 * 1024;
    uint32_t iterations = 4;
    uint32_t lanes = 4;
};

// A new vault's header (and *keys, its new vault key). Empty on failure.
std::string newHeader(const std::string &password, Keys *keys, const KdfParams &params = {});
// The header's vault key, unwrapped with password: false for a wrong password or a file that
// isn't a v2 vault (*why: a reason that isn't the password, such as no Argon2id).
bool openHeader(const std::string &header, const std::string &password, Keys *keys, std::string *why = nullptr);
// The same vault key under a new password (new salt). Empty on failure.
std::string rewrapHeader(const Keys &keys, const std::string &newPassword, const KdfParams &params = {});
bool isV2(const std::string &file);
// The header's KDF cost, for --info.
bool headerParams(const std::string &file, KdfParams *p);

// ── The master ──

struct PackInfo {
    std::string folderId;
    int64_t size = 0;
    std::string prefix;  // its items' nonce prefix
    bool story = false;
};

struct Master {
    uint64_t generation = 0;
    std::string rootId;
    int64_t rootMtime = 0;
    std::map<std::string, std::vector<std::string>> folders;  // folder id -> its page names, in order
    std::map<std::string, PackInfo> packs;                    // pack name -> what it is
};

std::string sealMaster(const Master &m, const std::string &header, const Keys &keys);
bool openMaster(const std::string &file, const Keys &keys, Master *m);

// ── Pages and packs ──

std::string sealPage(const std::string &name, const std::string &plain, const Keys &keys);
// The page's plain CBOR; empty when it doesn't decrypt (damaged, or not it).
std::string openPage(const std::string &name, const std::string &file, const Keys &keys);

// Builds one pack in memory: add() each item, then bytes().
class PackWriter {
public:
    PackWriter(std::string name, const Keys &keys);
    // Where the item went (offset, length of its sealed bytes).
    std::pair<uint32_t, uint32_t> add(const std::string &plain);
    const std::string &bytes() const { return bytes_; }
    const std::string &prefix() const { return prefix_; }
    const std::string &name() const { return name_; }

private:
    std::string name_;
    const Keys &keys_;
    std::string prefix_, bytes_;
};

std::string openPackItem(const std::string &packName, const std::string &prefix, uint32_t offset,
                         const std::string &sealed, const Keys &keys);

// AES-256-CTR at byte offset of a file whose start counter is iv: XORs in place, so encrypting
// and decrypting are the same.
void ctrXor(const std::string &key, const std::string &iv, uint64_t offset, char *data, size_t length);

// "file_" / "idx_" / "tpk_" + 32 random hex digits; a folder id is 16.
std::string newPhysicalName(const char *prefix);
std::string newFolderId();
// Where an object lives under the vault's folder: "f/ab/file_ab...", "i/idx_...", "t/tpk_...".
std::string objectPath(const std::string &name);

// ── The index ──

struct ThumbRef {
    std::string pack;
    uint32_t offset = 0, length = 0;
    bool valid() const { return !pack.empty() && length > kTagSize; }
    int64_t plainSize() const { return valid() ? int64_t(length) - kTagSize : 0; }
    bool operator==(const ThumbRef &o) const { return pack == o.pack && offset == o.offset && length == o.length; }
};

struct Entry {
    std::string path;  // "/a/b.txt"; "/" is the root
    bool isDir = false;
    int64_t size = 0;
    int64_t mtime = 0;          // ms since epoch, UTC
    std::string folderId;       // folders
    std::string physicalName;   // files: "file_<hex>"
    std::string iv;
    thumb::Record thumb;        // what's known of its thumbnail, bytes aside
    ThumbRef poster, story;
    bool noThumb = false;       // tried: there's no thumbnail to be had
    cbor::Value extra = cbor::Value::map();  // keys this code doesn't know, kept
    // When (ms, wall clock) each part last changed, on whichever device: where it is, what it
    // holds, its thumbnail. A merge takes each part from the side that changed it last.
    int64_t placedAt = 0, contentAt = 0, thumbAt = 0;
    std::string id() const { return isDir ? "dir:" + folderId : physicalName; }
    bool hasThumb() const { return poster.valid(); }
    int64_t changedAt() const { return std::max(placedAt, std::max(contentAt, thumbAt)); }
};

struct Tombstone {
    int64_t at = 0;
    std::string folderId;  // where it was
};

using EntryMap = std::map<std::string, Entry, Utf16Less>;

class Index {
public:
    enum Part { Placement = 1, Content = 2, Thumbnail = 4, All = 7 };

    void initEmpty();
    // From the folders' page contents (plain CBOR, in page order), walking down from the root.
    bool fromPages(const std::string &rootId, int64_t rootMtime,
                   const std::unordered_map<std::string, std::vector<std::string>> &pages);
    // Every folder's pages (plain CBOR), split at content-defined points; a folder's tombstones
    // in a page of their own, last.
    std::unordered_map<std::string, std::vector<std::string>> toPages() const;
    std::string rootId() const;
    int64_t rootMtime() const;

    const Entry *find(const std::string &path) const;
    Entry *find(const std::string &path);
    Entry *findPhysical(const std::string &physicalName);
    bool exists(const std::string &path) const { return entries_.count(path) > 0; }
    bool isDir(const std::string &path) const;
    std::vector<std::string> children(const std::string &dir) const;
    bool hasChildren(const std::string &dir) const;
    std::vector<const Entry *> descendants(const std::string &dir) const;
    const EntryMap &entries() const { return entries_; }
    const std::unordered_map<std::string, Tombstone> &tombstones() const { return tombs_; }

    void insert(const Entry &e);
    void remove(const std::string &path);
    void drop(const std::string &path);
    void rename(const std::string &from, const std::string &to);
    void touch(const std::string &path, int parts);
    void merge(const Index &remote);

    static std::string normalize(const std::string &path);
    static std::string parentOf(const std::string &path);
    static std::string nameOf(const std::string &path);

private:
    void ensureAncestors(const std::string &path, int64_t at);
    EntryMap entries_;
    std::unordered_map<std::string, Tombstone> tombs_;  // by entry id
    mutable std::unordered_map<std::string, std::string> byPhysical_;
    mutable bool byPhysicalStale_ = true;
};

}  // namespace format
}  // namespace vault
