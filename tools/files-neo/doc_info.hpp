#pragma once
// What a document's page shows about it (doc_page.cpp), read off the window's thread. Qt-free and
// Skia-free, so tests run it on made-up files.
//
//   PDF        pdfinfo (pages, page size, title/author/subject/keywords, creator, created),
//              pdftotext for the words; properties written by exiftool when it is installed
//   Markdown   lines, words, the front matter (--- title: … ---) as its properties, written by us
//   Text/code  lines, words, encoding, line ends
//   Office     the zip's docProps/core.xml + app.xml (OOXML) or meta.xml (ODF); a .docx/.odt's text
//              as paragraphs (the page's text-only preview when LibreOffice isn't there to make pages)
//   Picture    media_info.hpp: its size, EXIF (camera, exposure, where it was taken)
//   Video      media_info.hpp: ffprobe (length, size, tracks, chapters), subtitle files beside it
//   Archive    nothing here: archive_info.hpp is read by the page itself (a password may be needed)
//
// And for every kind: tags (user.xdg.tags, comma-separated, Dolphin's), where it came from
// (user.xdg.origin.url / referrer.url, browsers'), and the files related to it by name.
#include "media_info.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace files::doc {

enum class Kind { None, Pdf, Markdown, Text, Office, Picture, Video, Audio, Archive, Package, Windows };

// From the media viewer's kind ("pdf", "markdown", "text", "image", "animated", "video", "audio") and the name
// (Office formats).
Kind kindOf(const std::string &path, const std::string &viewerKind);
// An Office format whose text we read ourselves (.docx, .odt).
bool officeHasText(const std::string &path);
// An Office format at all, by extension (docx doc odt rtf xlsx xls ods pptx ppt odp).
bool isOffice(const std::string &path);

struct Props {
    std::string title, author, subject, keywords;
    bool operator==(const Props &) const = default;
};

struct Para {
    int level = 0;  // 0 body, 1..3 a heading, -1 a list item
    std::string text;
};

struct Related {
    std::string path, why;
};

struct Info {
    Kind kind = Kind::None;
    std::string format;              // "PDF document", "Markdown", "C++ source", "Word document"…
    int pages = 0;
    std::string pagesNoun = "pages";  // "slides" for a presentation
    int64_t words = -1, lines = -1;
    std::string encoding, lineEnds;  // text: "UTF-8" / "Not UTF-8", "LF" / "CRLF" / "Mixed"
    std::string pageSize;            // "A4, portrait", "Letter", "210 × 297 mm"
    float pageW = 0.f, pageH = 0.f;  // PDF: the first page, in points
    std::string creator;             // the program that made it
    std::string created;             // as the document says ("3 Oct 2026")
    std::string lastSavedBy;
    Props props;
    bool hasProps = false;           // the format has the four (PDF, Markdown, Office)
    bool canEdit = false;            // and we can write them here
    std::string editWhy;             // why not, when it has them
    bool frontMatter = false;        // Markdown: it has a front matter block already
    std::vector<Para> paras;         // .docx / .odt text
    std::string origin, referrer;
    std::vector<std::string> tags;
    bool canTag = false;             // the file system holds user attributes and we may write
    std::vector<Related> related;
    media::Picture picture;          // Kind::Picture
    media::Video video;              // Kind::Video
    media::Audio audio;              // Kind::Audio
    std::vector<media::AlbumTrack> album;  // Kind::Audio: the album's tracks in its folder (it among them)
};

// Everything above; may take a second for a big PDF (pdftotext).
Info read(const std::string &path, Kind kind);

// ── Tags ──
std::vector<std::string> readTags(const std::string &path);
// Empty removes the attribute. "" on success, else why.
std::string writeTags(const std::string &path, const std::vector<std::string> &tags);
// "Work, to read ,work" -> {"Work", "to read"}: trimmed, no empties, the first spelling of a repeat.
std::vector<std::string> parseTags(const std::string &value);

// ── Markdown front matter ──
// The block's fields into *p; the byte where the body starts (0: no front matter).
size_t frontMatter(const std::string &text, Props *p);
// text with its front matter's four fields set to p (lines for empty fields go; a block is made
// when there was none and p has something; other keys and the body stay as they are).
std::string withFrontMatter(const std::string &text, const Props &p);

// ── Writing the properties ──
// Writes p into path (exiftool for a PDF, our own for Markdown), as a new file renamed over the
// old one, which stays (hard-linked, else copied) at *backup for an undo. The file keeps its
// date, mode and user attributes (tags, note, origin). "" on success, else why.
std::string writeProps(const std::string &path, Kind kind, const Props &p, std::string *backup);
// An audio file's tags from `from` to `to`, and its cover: kept, set to a picture file's bytes, or
// removed. ffmpeg copies the sound as it is (-c copy) into a new file renamed over the old one,
// which stays at *backup for an undo; its user attributes and mode are kept, its date is now (a
// music library notices the change). "" on success, else why.
struct CoverEdit {
    enum Mode { Keep, Set, Remove } mode = Keep;
    std::string picture;             // Set: the picture file
};
std::string writeAudio(const std::string &path, const media::AudioTags &from, const media::AudioTags &to, const CoverEdit &cover,
                       std::string *backup);
// The picture in the file, saved beside it as cover.jpg (or .png): its path, or "" and *err
std::string saveCoverBeside(const std::string &path, std::string *err);
// Where undo copies go ($XDG_CACHE_HOME/stillwater/doc-undo); ones a day old are removed.
std::string undoDir();

// ── Zip (Office files) ──
// The entry's bytes (at most maxBytes, inflated), false when it isn't there or can't be read.
bool zipEntry(const std::string &zipPath, const std::string &name, std::string *out, size_t maxBytes = 32u << 20);

// ── Find in a PDF ──
struct Word {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // points, from the page's top left
    std::string text;
};
// Each page's words with their boxes (pdftotext -bbox), the first maxPages.
std::vector<std::vector<Word>> pdfWords(const std::string &pdf, int maxPages = 300);
// Where query (case-blind, spaces between words as any space) is: per hit its page and the words it covers.
struct Hit {
    int page = 0;
    std::vector<int> words;
};
std::vector<Hit> findWords(const std::vector<std::vector<Word>> &pages, const std::string &query, size_t maxHits = 2000);

// ── Words, for tests ──
int64_t countWords(const std::string &text);
std::string pageSizeName(float wPt, float hPt);

}  // namespace files::doc
