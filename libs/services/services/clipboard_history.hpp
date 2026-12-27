#pragma once
// The clipboard history: what was copied, by whom, kept in
// ~/.local/share/MyShell/TelemetryService/clipboard/history.json (the Qt shell's
// ClipboardHistoryModel's file, so either side reads the other's).
//
// The plugin records (parts/clipboard_part.cpp): every new selection is read through
// data-control (wl-paste, time-boxed and size-capped), classified here and put first.
// The widgets popout's Clipboard tab shows it and copies entries back.
//
// Big payloads never sit in history.json: an image is a file beside it, and text or
// HTML over kInlineMax goes to <hash>.txt / <hash>.html with a short preview inline,
// so loading the history stays cheap on the compositor's thread.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::svc::clip {

constexpr size_t kMaxEntries = 100;      // the newest kept; every write drops the rest
constexpr size_t kInlineMax = 8 * 1024;      // text/html longer than this goes to a side file
constexpr size_t kPreviewBytes = 2 * 1024;   // what stays inline of such text

// What a reader takes of each kind at most (more is cut: text keeps its head, an image is dropped).
constexpr size_t kCapText = 2u << 20;
constexpr size_t kCapHtml = 4u << 20;
constexpr size_t kCapUris = 256u << 10;
constexpr size_t kCapImage = 48u << 20;
constexpr size_t kCapMarker = 256;

// A source may name itself with this MIME type (its bytes: an app id or a label such as
// "stillwater.screenshot"); it wins over the focused window's app id.
constexpr std::string_view kSourceMime = "application/x-stillwater-source";
// Password managers (KeePassXC, KDE) mark secrets with this type: never recorded.
constexpr std::string_view kSecretMime = "x-kde-passwordManagerHint";

struct Entry {
    std::string hash;
    std::string appId;       // who copied it ("" the desktop / unknown; "stillwater.*" our own tools)
    std::string kind;        // "text" | "image" | "files"
    std::string text;        // text (Markdown when it came as HTML), or its preview when textFile is set
    std::string html;        // the HTML it came as ("" none, or in htmlFile)
    std::string textFile;    // the whole text when it is long
    std::string htmlFile;    // the whole HTML when it is long
    std::string imageFile;
    std::string mime;
    int64_t bytes = 0;
    std::vector<std::string> urls;
    int64_t time = 0;        // ms since epoch

    // Not saved: an image's bytes or a file holding them, written/moved in by insert().
    std::string imageBytes;
    std::string imageSource;

    bool rich() const { return !html.empty() || !htmlFile.empty(); }
};

struct History {
    std::string active;      // the hash of what is on the clipboard now
    std::vector<Entry> entries;
};

std::string dir();
std::string historyPath();

// SHA-1 of kind + '\0' + content, lowercase hex (ClipboardHistoryModel's fingerprint).
std::string fingerprint(std::string_view kind, std::string_view content);

History load();
// Writes the newest kMaxEntries; older ones (and their files) are dropped.
bool save(const History &h);

// `e` first, as what is on the clipboard (its twin, by hash, comes forward instead, taking the
// new source). Spills long text/HTML, writes or moves the image in, trims to kMaxEntries
// (deleting what falls off). False if the entry couldn't be kept (an image that couldn't be written).
bool insert(History &h, Entry e, size_t max = kMaxEntries);
// Removes entries and their files.
void erase(History &h, size_t index);
void eraseIf(History &h, const std::function<bool(const Entry &)> &pred);

// The whole text / HTML of an entry (its side file when it has one).
std::string fullText(const Entry &e);
std::string fullHtml(const Entry &e);

// ---- reading a selection ----

struct Read {
    std::string mime;
    size_t cap = 0;
    bool image = false;      // goes to a file in dir(), not into memory
};
struct Plan {
    bool skip = false;       // nothing worth keeping (empty, a secret, only private types)
    std::vector<Read> reads;
};
// What to read of a selection offering `types` (wl-paste --list-types). Only MIME types that
// are safe to put in a shell word are ever chosen.
Plan plan(const std::vector<std::string> &types);

struct Payload {
    std::string mime;
    std::string data;        // the bytes read (text kinds)
    std::string file;        // or the file holding them (images)
    bool truncated = false;  // the reader hit its cap
};
// The history entry these payloads make (kind "" when there is nothing to keep).
Entry build(const std::vector<Payload> &payloads, std::string appId);

// ---- helpers (the popout's too) ----

std::string htmlToMarkdown(std::string_view html);
std::string validUtf8(std::string_view s);   // bad bytes become U+FFFD, NULs go
bool isLink(std::string_view s);              // one http(s)/ftp URL or www. address
bool isEmail(std::string_view s);             // one address, or a mailto: link
bool imageSize(std::string_view head, int &w, int &h);  // PNG, JPEG, GIF, WebP, BMP headers
std::string imageExt(std::string_view mime);
bool safeMime(std::string_view mime);

}  // namespace stillwater::svc::clip
