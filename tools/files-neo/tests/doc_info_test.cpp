// doc_info.cpp on made-up documents: Office zips (OOXML and ODF), Markdown front matter read and
// written (with the file's date, tags and undo kept), tags, related names, words, a small PDF
// through poppler (when it is installed) and find in its words.
#include "doc_info.hpp"
#include "file_ops.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <zlib.h>

namespace fs = std::filesystem;
namespace d = files::doc;

static int failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

static void put(const std::string &path, const std::string &bytes) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}
static std::string get(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
static void le16(std::string &s, uint32_t v) { s += char(v & 255); s += char(v >> 8 & 255); }
static void le32(std::string &s, uint32_t v) { le16(s, v & 0xFFFF); le16(s, v >> 16); }

// A zip of {name, bytes}: the first entries stored, the rest deflated
static std::string zip(const std::vector<std::pair<std::string, std::string>> &files, size_t stored = 1) {
    std::string out, cd;
    for (size_t i = 0; i < files.size(); ++i) {
        const auto &[name, data] = files[i];
        const bool packed = i >= stored;
        std::string comp = data;
        if (packed) {
            z_stream zs{};
            deflateInit2(&zs, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
            comp.assign(deflateBound(&zs, uLong(data.size())), '\0');
            zs.next_in = (Bytef *)data.data();
            zs.avail_in = uInt(data.size());
            zs.next_out = (Bytef *)comp.data();
            zs.avail_out = uInt(comp.size());
            deflate(&zs, Z_FINISH);
            comp.resize(zs.total_out);
            deflateEnd(&zs);
        }
        const uint32_t crc = uint32_t(crc32(0, (const Bytef *)data.data(), uInt(data.size())));
        const uint32_t off = uint32_t(out.size());
        le32(out, 0x04034b50); le16(out, 20); le16(out, 0); le16(out, packed ? 8 : 0); le16(out, 0); le16(out, 0);
        le32(out, crc); le32(out, uint32_t(comp.size())); le32(out, uint32_t(data.size()));
        le16(out, uint32_t(name.size())); le16(out, 0);
        out += name + comp;
        le32(cd, 0x02014b50); le16(cd, 20); le16(cd, 20); le16(cd, 0); le16(cd, packed ? 8 : 0); le16(cd, 0); le16(cd, 0);
        le32(cd, crc); le32(cd, uint32_t(comp.size())); le32(cd, uint32_t(data.size()));
        le16(cd, uint32_t(name.size())); le16(cd, 0); le16(cd, 0); le16(cd, 0); le16(cd, 0); le32(cd, 0); le32(cd, off);
        cd += name;
    }
    const uint32_t cdOff = uint32_t(out.size());
    out += cd;
    le32(out, 0x06054b50); le16(out, 0); le16(out, 0); le16(out, uint32_t(files.size())); le16(out, uint32_t(files.size()));
    le32(out, uint32_t(cd.size())); le32(out, cdOff); le16(out, 0);
    return out;
}

static void office(const std::string &root) {
    const std::string docx = root + "/Lease.docx";
    put(docx, zip({{"[Content_Types].xml", "<Types/>"},
                   {"docProps/core.xml",
                    "<cp:coreProperties xmlns:dc=\"x\"><dc:title>Residential lease &amp; terms</dc:title><dc:creator>J. Okafor</dc:creator>"
                    "<dc:subject>Flat 4</dc:subject><cp:keywords>lease, 2027</cp:keywords><cp:lastModifiedBy>A. Bell</cp:lastModifiedBy>"
                    "<dcterms:created xsi:type=\"dcterms:W3CDTF\">2026-12-02T11:03:00Z</dcterms:created></cp:coreProperties>"},
                   {"docProps/app.xml", "<Properties><Pages>6</Pages><Words>2980</Words><Application>Microsoft Office Word</Application></Properties>"},
                   {"word/document.xml",
                    "<w:document><w:body>"
                    "<w:p><w:pPr><w:pStyle w:val=\"Title\"/></w:pPr><w:r><w:t>Residential lease</w:t></w:r></w:p>"
                    "<w:p><w:pPr><w:pStyle w:val=\"Heading2\"/></w:pPr><w:r><w:t xml:space=\"preserve\">1. </w:t></w:r><w:r><w:t>Term</w:t></w:r></w:p>"
                    "<w:p><w:r><w:t>Runs</w:t></w:r><w:r><w:tab/><w:t>twelve months &lt;from&gt; January.</w:t></w:r></w:p>"
                    "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/></w:numPr></w:pPr><w:r><w:t>One parking space</w:t></w:r></w:p>"
                    "<w:p><w:r><w:t></w:t></w:r></w:p>"
                    "<w:p/>"
                    "</w:body></w:document>"}}));
    std::string bytes;
    CHECK(d::zipEntry(docx, "docProps/app.xml", &bytes));
    CHECK(bytes.find("<Pages>6</Pages>") != std::string::npos);
    CHECK(!d::zipEntry(docx, "nope.xml", &bytes));
    CHECK(d::isOffice(docx) && d::officeHasText(docx));
    CHECK(d::kindOf(docx, "") == d::Kind::Office);
    const d::Info in = d::read(docx, d::Kind::Office);
    CHECK(in.format == "Word document");
    CHECK(in.props.title == "Residential lease & terms");
    CHECK(in.props.author == "J. Okafor" && in.props.subject == "Flat 4" && in.props.keywords == "lease, 2027");
    CHECK(in.lastSavedBy == "A. Bell" && in.created == "2 Dec 2026" && in.creator == "Microsoft Office Word");
    CHECK(in.pages == 6 && in.words == 2980);
    CHECK(in.hasProps && !in.canEdit && !in.editWhy.empty());
    CHECK(in.paras.size() == 4);
    if (in.paras.size() == 4) {
        CHECK(in.paras[0].level == 1 && in.paras[0].text == "Residential lease");
        CHECK(in.paras[1].level == 2 && in.paras[1].text == "1. Term");
        CHECK(in.paras[2].level == 0 && in.paras[2].text == "Runs twelve months <from> January.");
        CHECK(in.paras[3].level == -1 && in.paras[3].text == "One parking space");
    }

    const std::string odt = root + "/Notes.odt";
    put(odt, zip({{"mimetype", "application/vnd.oasis.opendocument.text"},
                  {"meta.xml",
                   "<office:document-meta><office:meta><meta:generator>LibreOffice/24.2$Linux</meta:generator><dc:title>Trip notes</dc:title>"
                   "<meta:initial-creator>Sam</meta:initial-creator><dc:creator>Kim</dc:creator><meta:keyword>travel</meta:keyword>"
                   "<meta:keyword>2026</meta:keyword><meta:creation-date>2026-03-14T09:00:00</meta:creation-date>"
                   "<meta:document-statistic meta:page-count=\"2\" meta:word-count=\"412\"/></office:meta></office:document-meta>"},
                  {"content.xml",
                   "<office:document-content><office:body><office:text>"
                   "<text:h text:outline-level=\"1\">Day one</text:h>"
                   "<text:p>We left<text:s/>early.<text:note><text:note-body><text:p>A footnote</text:p></text:note-body></text:note></text:p>"
                   "<text:list><text:list-item><text:p>Passport</text:p></text:list-item></text:list>"
                   "<text:p text:style-name=\"P1\"><text:span>Then <text:tab/>home</text:span></text:p>"
                   "</office:text></office:body></office:document-content>"}}));
    const d::Info oi = d::read(odt, d::Kind::Office);
    CHECK(oi.format == "Text document (ODF)");
    CHECK(oi.props.title == "Trip notes" && oi.props.author == "Sam" && oi.lastSavedBy == "Kim");
    CHECK(oi.props.keywords == "travel, 2026");
    CHECK(oi.created == "14 Mar 2026" && oi.creator == "LibreOffice" && oi.pages == 2 && oi.words == 412);
    CHECK(oi.paras.size() == 4);
    if (oi.paras.size() == 4) {
        CHECK(oi.paras[0].level == 1 && oi.paras[0].text == "Day one");
        CHECK(oi.paras[1].text == "We left early.");
        CHECK(oi.paras[2].level == -1 && oi.paras[2].text == "Passport");
        CHECK(oi.paras[3].text == "Then  home");
    }

    // A presentation counts slides; a broken zip reads as nothing, without a crash
    put(root + "/Deck.pptx", zip({{"docProps/app.xml", "<Properties><Slides>12</Slides></Properties>"}}, 0));
    const d::Info pi = d::read(root + "/Deck.pptx", d::Kind::Office);
    CHECK(pi.pages == 12 && pi.pagesNoun == "slides");
    put(root + "/Broken.docx", "PK\x03\x04 not really a zip");
    const d::Info bi = d::read(root + "/Broken.docx", d::Kind::Office);
    CHECK(bi.paras.empty() && bi.props.title.empty());
    std::string half = get(docx);
    put(root + "/Cut.docx", half.substr(0, half.size() / 2));
    (void)d::read(root + "/Cut.docx", d::Kind::Office);
}

static void frontMatter(const std::string &root) {
    d::Props p;
    const std::string text = "---\ntitle: \"Stillwater: notes\"\nauthors: Kim\ndescription: Setup\ntags:\n  - notes\n  - setup\ndraft: true\n---\n# Body\n";
    const size_t body = d::frontMatter(text, &p);
    CHECK(text.substr(body) == "# Body\n");
    CHECK(p.title == "Stillwater: notes" && p.author == "Kim" && p.subject == "Setup" && p.keywords == "notes, setup");
    // Changed: kept keys keep their names and forms, other keys and the body stay, empties go
    d::Props q = p;
    q.title = "New title";
    q.subject = "";
    q.keywords = "notes, setup, linux";
    const std::string w = d::withFrontMatter(text, q);
    d::Props r;
    d::frontMatter(w, &r);
    CHECK(r.title == "New title" && r.author == "Kim" && r.subject.empty() && r.keywords == "notes, setup, linux");
    CHECK(w.find("authors: Kim") != std::string::npos && w.find("draft: true") != std::string::npos);
    CHECK(w.find("description") == std::string::npos);
    CHECK(w.find("  - linux") != std::string::npos);
    CHECK(w.substr(w.size() - 7) == "# Body\n");
    // None yet: a block is made; all emptied: it goes, with its blank line
    const std::string plain = "Just text.\n";
    d::Props n;
    n.title = "A";
    n.keywords = "x, y";
    const std::string made = d::withFrontMatter(plain, n);
    CHECK(made == "---\ntitle: A\nkeywords: [x, y]\n---\n\nJust text.\n");
    CHECK(d::withFrontMatter(made, d::Props{}) == plain);
    CHECK(d::withFrontMatter(plain, d::Props{}) == plain);
    d::Props un;
    CHECK(d::frontMatter("---\ntitle: never closed\n# x\n", &un) == 0 && un.title.empty());
    // CRLF files get CRLF lines; a value with a colon is quoted
    d::Props cr;
    cr.title = "say \"hi\"";
    const std::string crw = d::withFrontMatter("Body\r\n", cr);
    CHECK(crw == "---\r\ntitle: say \"hi\"\r\n---\r\n\r\nBody\r\n");
    d::Props back;
    d::frontMatter(crw, &back);
    CHECK(back.title == "say \"hi\"");

    // Written to a file: its date, its tags and its note stay; undo puts the old one back
    const std::string md = root + "/notes.md";
    put(md, text);
    const bool attrs = ::setxattr(md.c_str(), "user.xdg.tags", "work", 4, 0) == 0;
    if (attrs) ::setxattr(md.c_str(), "user.xdg.comment", "hi", 2, 0);
    const struct timespec old[2] = {{1700000000, 0}, {1700000000, 0}};
    ::utimensat(AT_FDCWD, md.c_str(), old, 0);
    std::string backup;
    CHECK(d::writeProps(md, d::Kind::Markdown, q, &backup).empty());
    CHECK(get(md) == w);
    struct stat st{};
    ::stat(md.c_str(), &st);
    CHECK(st.st_mtim.tv_sec == 1700000000);
    if (attrs) {
        CHECK(d::readTags(md) == std::vector<std::string>{"work"});
        char c[8] = {};
        CHECK(::getxattr(md.c_str(), "user.xdg.comment", c, sizeof c) == 2);
    }
    CHECK(!backup.empty() && get(backup) == text);
    files::ops::UndoStep step{files::ops::UndoStep::Replace, {{backup, md}}, {}};
    CHECK(files::ops::undo(step).empty());
    CHECK(get(md) == text && !fs::exists(backup));
    // Nothing changed: nothing written, nothing kept
    CHECK(d::writeProps(md, d::Kind::Markdown, p, &backup).empty() && backup.empty());
    const d::Info mi = d::read(md, d::Kind::Markdown);
    CHECK(mi.frontMatter && mi.canEdit && mi.props.title == "Stillwater: notes");
    CHECK(mi.words == 1 && mi.lines == 10 && mi.lineEnds == "LF" && mi.encoding == "UTF-8");
}

static void tagsAndNames(const std::string &root) {
    CHECK(d::parseTags(" Work, to read ,work,, ") == (std::vector<std::string>{"Work", "to read"}));
    const std::string f = root + "/Report.pdf";
    put(f, "x");
    put(root + "/Report.docx", "x");
    put(root + "/Report (1).pdf", "x");
    put(root + "/report-v2.pdf", "x");
    put(root + "/Report final.pdf", "x");
    put(root + "/Other.pdf", "x");
    put(root + "/Report.pdf.part", "x");
    char probe;
    const bool attrs = ::getxattr(f.c_str(), "user.x", &probe, 0) >= 0 || errno == ENODATA;
    if (attrs) {
        CHECK(d::writeTags(f, {"Work", "To read", "work"}).empty());
        char buf[64] = {};
        CHECK(::getxattr(f.c_str(), "user.xdg.tags", buf, sizeof buf) > 0 && std::string(buf) == "Work,To read");
        CHECK(d::readTags(f) == (std::vector<std::string>{"Work", "To read"}));
        CHECK(d::writeTags(f, {}).empty());
        CHECK(::getxattr(f.c_str(), "user.xdg.tags", buf, sizeof buf) < 0);
        ::setxattr(f.c_str(), "user.xdg.origin.url", "https://example.com/r.pdf", 25, 0);
    } else {
        std::fprintf(stderr, "no user attributes here: tags not tested\n");
    }
    const d::Info in = d::read(f, d::Kind::Text);
    if (attrs) CHECK(in.origin == "https://example.com/r.pdf" && in.canTag);
    std::vector<std::string> rel;
    for (const auto &r : in.related) rel.push_back(fs::path(r.path).filename().string() + "|" + r.why);
    CHECK(rel.size() == 4);
    if (rel.size() == 4) {
        CHECK(rel[0] == "Report.docx|Same name, beside it");
        CHECK(rel[1] == "Report (1).pdf|Another version, by its name");
        CHECK(rel[2] == "Report final.pdf|Another version, by its name");
        CHECK(rel[3] == "report-v2.pdf|Another version, by its name");
    }
}

static void words() {
    CHECK(d::countWords("") == 0);
    CHECK(d::countWords("  Hello,  world - it's 2026!\n# -- \n") == 4);
    CHECK(d::countWords("naïve café") == 2);
    CHECK(d::pageSizeName(595.276f, 841.89f) == "A4, portrait");
    CHECK(d::pageSizeName(792.f, 612.f) == "Letter, landscape");
    CHECK(d::pageSizeName(283.46f, 425.2f) == "100 × 150 mm");
    std::vector<std::vector<d::Word>> pages = {
        {{0, 0, 10, 10, "Quarterly"}, {12, 0, 30, 10, "report,"}, {0, 20, 10, 30, "third"}},
        {{0, 0, 10, 10, "The"}, {0, 0, 10, 10, "REPORT"}, {0, 0, 10, 10, "ends"}}};
    auto h = d::findWords(pages, "report");
    CHECK(h.size() == 2 && h[0].page == 0 && h[0].words == std::vector<int>{1} && h[1].page == 1);
    h = d::findWords(pages, "  report,   third ");
    CHECK(h.size() == 1 && h[0].words == (std::vector<int>{1, 2}));
    CHECK(d::findWords(pages, "rt, th").size() == 1);
    CHECK(d::findWords(pages, "   ").empty());
}

// A one-page PDF with an Info dictionary, by hand
static std::string tinyPdf() {
    std::vector<std::string> objs = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595.28 841.89] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>",
        "",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        "<< /Title (Quarterly report) /Author (Finance team) /Creator (Writer) /CreationDate (D:20261003164000Z) >>"};
    const std::string stream = "BT /F1 24 Tf 72 700 Td (Hello quarterly world) Tj ET";
    objs[3] = "<< /Length " + std::to_string(stream.size()) + " >>\nstream\n" + stream + "\nendstream";
    std::string out = "%PDF-1.4\n";
    std::vector<size_t> offs;
    for (size_t i = 0; i < objs.size(); ++i) {
        offs.push_back(out.size());
        out += std::to_string(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
    }
    const size_t xref = out.size();
    out += "xref\n0 " + std::to_string(objs.size() + 1) + "\n0000000000 65535 f \n";
    for (size_t o : offs) {
        char line[32];
        std::snprintf(line, sizeof line, "%010zu 00000 n \n", o);
        out += line;
    }
    out += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R /Info 6 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
    return out;
}

static void pdf(const std::string &root) {
    if (::access("/usr/bin/pdfinfo", X_OK) != 0) { std::fprintf(stderr, "no poppler: PDF not tested\n"); return; }
    const std::string p = root + "/q.pdf";
    put(p, tinyPdf());
    const d::Info in = d::read(p, d::Kind::Pdf);
    CHECK(in.pages == 1);
    CHECK(in.props.title == "Quarterly report" && in.props.author == "Finance team");
    CHECK(in.creator == "Writer" && in.created == "3 Oct 2026");
    CHECK(in.pageSize == "A4, portrait" && in.pageW > 595.f && in.pageW < 596.f);
    CHECK(in.words == 3);
    const auto w = d::pdfWords(p);
    CHECK(w.size() == 1 && w[0].size() == 3);
    const auto h = d::findWords(w, "QUARTERLY");
    CHECK(h.size() == 1 && h[0].words == std::vector<int>{1});
    if (w.size() == 1 && w[0].size() == 3) CHECK(w[0][1].x0 > 72.f && w[0][1].y0 > 100.f && w[0][1].y0 < 150.f);
}

// Tags and covers written by ffmpeg into each format, read back; undo's copy; the album's tracks
static int sh(const std::vector<std::string> &argv) {
    std::string cmd;
    for (const auto &a : argv) cmd += "'" + a + "' ";
    return std::system((cmd + ">/dev/null 2>&1").c_str());
}
static void audio(const std::string &root) {
    if (::access("/usr/bin/ffmpeg", X_OK) != 0 || ::access("/usr/bin/ffprobe", X_OK) != 0) { std::fprintf(stderr, "no ffmpeg: audio not tested\n"); return; }
    fs::create_directories(root);
    const std::string cover = root + "/cover-src.jpg";
    CHECK(sh({"ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=64x64", "-frames:v", "1", "-y", cover}) == 0);
    for (const std::string e : {"mp3", "flac", "ogg", "opus", "m4a"}) {
        const std::string f = root + "/song." + e;
        CHECK(sh({"ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=f=440:d=2", "-metadata", "title=Old", "-metadata", "artist=A",
                  "-metadata", "album=Al", "-y", f}) == 0);
        ::setxattr(f.c_str(), "user.xdg.tags", "Keep", 4, 0);
        d::Info in = d::read(f, d::Kind::Audio);
        CHECK(in.audio.probed && in.audio.canWrite);
        CHECK(in.audio.tags.title == "Old" && in.audio.tags.album == "Al");
        files::media::AudioTags to = in.audio.tags;
        to.title = "New title";
        to.artist.clear();
        to.track = "3";
        to.trackTotal = "11";
        to.year = "2024";
        std::string backup;
        std::string err = d::writeAudio(f, in.audio.tags, to, {d::CoverEdit::Set, cover}, &backup);
        CHECK(err.empty());
        if (!err.empty()) std::fprintf(stderr, "%s: %s\n", e.c_str(), err.c_str());
        CHECK(!backup.empty() && fs::exists(backup));
        in = d::read(f, d::Kind::Audio);
        CHECK(in.audio.tags.title == "New title");
        CHECK(in.audio.tags.artist.empty());
        CHECK(in.audio.tags.track == "3" && in.audio.tags.trackTotal == "11" && in.audio.tags.year == "2024");
        CHECK(in.audio.coverInFile);
        CHECK(in.tags == std::vector<std::string>{"Keep"});
        if (in.audio.tags.title != "New title" || !in.audio.coverInFile) std::fprintf(stderr, "  in %s\n", e.c_str());
        // Another change keeps the cover; then it goes
        to = in.audio.tags;
        to.genre = "Folk";
        CHECK(d::writeAudio(f, in.audio.tags, to, {}, &backup).empty());
        in = d::read(f, d::Kind::Audio);
        CHECK(in.audio.tags.genre == "Folk" && in.audio.coverInFile && in.audio.tags.title == "New title");
        if (!in.audio.coverInFile) std::fprintf(stderr, "  cover lost in %s\n", e.c_str());
        CHECK(d::writeAudio(f, in.audio.tags, in.audio.tags, {d::CoverEdit::Remove, ""}, &backup).empty());
        in = d::read(f, d::Kind::Audio);
        CHECK(!in.audio.coverInFile && in.audio.tags.genre == "Folk");
        // Saved beside it
        if (e == "mp3") {
            CHECK(d::writeAudio(f, in.audio.tags, in.audio.tags, {d::CoverEdit::Set, cover}, &backup).empty());
            std::string why;
            const std::string out = d::saveCoverBeside(f, &why);
            CHECK(out == root + "/cover.jpg" && fs::file_size(out) > 100);
            CHECK(d::saveCoverBeside(f, &why) == root + "/cover (2).jpg");
        }
    }
    // A WAV: read-only
    const std::string wav = root + "/memo.wav";
    CHECK(sh({"ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=d=1", "-y", wav}) == 0);
    const d::Info w = d::read(wav, d::Kind::Audio);
    CHECK(w.audio.probed && !w.audio.canWrite && w.format == "WAV audio");
    // The album: three tracks with its name, one without
    const std::string al = root + "/album";
    fs::create_directories(al);
    for (int k = 1; k <= 3; ++k)
        CHECK(sh({"ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=d=1", "-metadata", "album=Harbour", "-metadata",
                  "track=" + std::to_string(4 - k), "-y", al + "/t" + std::to_string(k) + ".mp3"}) == 0);
    CHECK(sh({"ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=d=1", "-metadata", "album=Other", "-y", al + "/x.mp3"}) == 0);
    const d::Info a = d::read(al + "/t1.mp3", d::Kind::Audio);
    CHECK(a.album.size() == 3);
    if (a.album.size() == 3) CHECK(a.album[0].path == al + "/t3.mp3" && a.album[2].path == al + "/t1.mp3" && a.album[0].tags.track == "1");
}

int main() {
    char tmpl[] = "/tmp/doc_info_test.XXXXXX";
    const std::string root = ::mkdtemp(tmpl);
    ::setenv("XDG_CACHE_HOME", (root + "/cache").c_str(), 1);
    office(root + "/office");
    frontMatter(root + "/md");
    tagsAndNames(root + "/names");
    words();
    pdf(root + "/pdf");
    audio(root + "/audio");
    std::error_code ec;
    fs::remove_all(root, ec);
    if (failures) std::fprintf(stderr, "%d failed\n", failures);
    else std::printf("doc_info_test: all passed\n");
    return failures ? 1 : 0;
}
