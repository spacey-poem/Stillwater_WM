// doc_info.hpp: what a document's page shows about it, and writing its properties and tags.
#include "doc_info.hpp"

#include "archive_info.hpp"

#include "spawn.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <zlib.h>

namespace files::doc {
namespace fs = std::filesystem;

namespace {
constexpr char kTagsAttr[] = "user.xdg.tags";

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string ext(const std::string &path) {
    const std::string name = fs::path(path).filename().string();
    const size_t dot = name.rfind('.');
    return dot == std::string::npos || dot == 0 ? std::string() : lower(name.substr(dot + 1));
}

std::string trim(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool readFile(const std::string &path, std::string *out, size_t maxBytes, bool *truncated = nullptr) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out->assign(maxBytes + 1, '\0');
    in.read(out->data(), std::streamsize(out->size()));
    out->resize(size_t(std::max<std::streamsize>(0, in.gcount())));
    const bool more = out->size() > maxBytes;
    if (more) out->resize(maxBytes);
    if (truncated) *truncated = more;
    return true;
}

const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// "2026-10-03T16:40:00Z" (ISO, what OOXML, ODF and pdfinfo -isodates give) -> "3 Oct 2026"
std::string isoDay(const std::string &s) {
    int y = 0, m = 0, d = 0;
    if (std::sscanf(s.c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3 || m < 1 || m > 12 || d < 1 || d > 31 || y < 1900) return {};
    return std::to_string(d) + " " + kMonths[m - 1] + " " + std::to_string(y);
}

bool validUtf8(const std::string &s) {
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!len) return false;
        if (i + len > n) return i + len - n < 4 && n >= 4;  // cut off at the end of what was read: fine
        for (size_t k = 1; k < len; ++k)
            if ((static_cast<unsigned char>(s[i + k]) >> 6) != 2) return false;
        i += len;
    }
    return true;
}

std::string unescapeXml(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { out += s[i]; continue; }
        const size_t semi = s.find(';', i);
        if (semi == std::string::npos || semi - i > 10) { out += s[i]; continue; }
        const std::string ent = s.substr(i + 1, semi - i - 1);
        uint32_t cp = 0;
        if (ent == "amp") cp = '&';
        else if (ent == "lt") cp = '<';
        else if (ent == "gt") cp = '>';
        else if (ent == "quot") cp = '"';
        else if (ent == "apos") cp = '\'';
        else if (!ent.empty() && ent[0] == '#') cp = uint32_t(std::strtoul(ent.c_str() + 1 + (ent.size() > 1 && ent[1] == 'x'), nullptr,
                                                                       ent.size() > 1 && ent[1] == 'x' ? 16 : 10));
        if (!cp || cp > 0x10FFFF) { out += s[i]; continue; }
        if (cp < 0x80) out += char(cp);
        else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
        else { out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 63)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
        i = semi;
    }
    return out;
}

// Walks XML: onTag(name, attrs, closing, selfClosing) for each tag, onText(text) for the text between
// (unescaped). Comments, processing instructions and CDATA are skipped (CDATA's text is kept).
void scanXml(const std::string &x, const std::function<void(const std::string &, const std::string &, bool, bool)> &onTag,
             const std::function<void(const std::string &)> &onText) {
    size_t i = 0;
    const size_t n = x.size();
    while (i < n) {
        const size_t lt = x.find('<', i);
        if (lt > i) onText(unescapeXml(x.substr(i, (lt == std::string::npos ? n : lt) - i)));
        if (lt == std::string::npos) break;
        if (x.compare(lt, 4, "<!--") == 0) { const size_t e = x.find("-->", lt); i = e == std::string::npos ? n : e + 3; continue; }
        if (x.compare(lt, 9, "<![CDATA[") == 0) {
            const size_t e = x.find("]]>", lt);
            onText(x.substr(lt + 9, (e == std::string::npos ? n : e) - lt - 9));
            i = e == std::string::npos ? n : e + 3;
            continue;
        }
        const size_t gt = x.find('>', lt);
        if (gt == std::string::npos) break;
        if (x[lt + 1] == '?' || x[lt + 1] == '!') { i = gt + 1; continue; }
        const bool closing = x[lt + 1] == '/';
        const bool self = x[gt - 1] == '/';
        size_t a = lt + 1 + closing, b = a;
        while (b < gt && !std::isspace(static_cast<unsigned char>(x[b])) && x[b] != '/') ++b;
        onTag(x.substr(a, b - a), x.substr(b, gt - b), closing, self);
        i = gt + 1;
    }
}

// attr="value" in a tag's attribute text
std::string attr(const std::string &attrs, const std::string &name) {
    size_t at = 0;
    while ((at = attrs.find(name + "=", at)) != std::string::npos) {
        if (at == 0 || std::isspace(static_cast<unsigned char>(attrs[at - 1]))) {
            const size_t q = at + name.size() + 1;
            if (q < attrs.size() && (attrs[q] == '"' || attrs[q] == '\'')) {
                const size_t e = attrs.find(attrs[q], q + 1);
                if (e != std::string::npos) return unescapeXml(attrs.substr(q + 1, e - q - 1));
            }
        }
        at += name.size();
    }
    return {};
}

// The text of each element named one of `names` (first one wins), tags inside stripped
std::string elementText(const std::string &xml, const std::string &name) {
    std::string out;
    int depth = 0;
    bool done = false;
    scanXml(xml, [&](const std::string &n, const std::string &, bool closing, bool self) {
        if (done || n != name || self) return;
        if (!closing) ++depth;
        else if (depth > 0 && --depth == 0) done = true;
    }, [&](const std::string &t) { if (depth > 0 && !done) out += t; });
    return trim(out);
}

std::string textFormat(const std::string &path) {
    const std::string name = lower(fs::path(path).filename().string());
    const std::string e = ext(path);
    if (name == "cmakelists.txt" || e == "cmake") return "CMake";
    if (name == "makefile" || name == "gnumakefile") return "Makefile";
    if (name == "dockerfile") return "Dockerfile";
    static const std::pair<const char *, const char *> k[] = {
        {"c", "C source"}, {"h", "C/C++ header"}, {"hpp", "C++ header"}, {"hh", "C++ header"}, {"cpp", "C++ source"}, {"cc", "C++ source"},
        {"cxx", "C++ source"}, {"py", "Python"}, {"rs", "Rust source"}, {"go", "Go source"}, {"java", "Java source"}, {"kt", "Kotlin source"},
        {"js", "JavaScript"}, {"mjs", "JavaScript"}, {"ts", "TypeScript"}, {"tsx", "TypeScript"}, {"jsx", "JavaScript"}, {"sh", "Shell script"},
        {"bash", "Shell script"}, {"zsh", "Shell script"}, {"fish", "Shell script"}, {"json", "JSON"}, {"yaml", "YAML"}, {"yml", "YAML"},
        {"toml", "TOML"}, {"xml", "XML"}, {"html", "HTML"}, {"htm", "HTML"}, {"css", "CSS"}, {"qml", "QML"}, {"lua", "Lua"}, {"rb", "Ruby"},
        {"php", "PHP"}, {"sql", "SQL"}, {"txt", "Plain text"}, {"log", "Log"}, {"csv", "CSV"}, {"tsv", "TSV"}, {"ini", "Settings file"},
        {"conf", "Settings file"}, {"cfg", "Settings file"}, {"desktop", "Desktop entry"}, {"service", "systemd unit"}, {"patch", "Patch"},
        {"diff", "Patch"}, {"tex", "LaTeX"}, {"srt", "Subtitles"}, {"vtt", "Subtitles"}, {"wit", "WIT"}, {"glsl", "Shader"}, {"svg", "SVG"}};
    for (const auto &[x, label] : k)
        if (e == x) return label;
    return "Text";
}

std::string officeFormat(const std::string &e, std::string *noun) {
    if (e == "pptx" || e == "ppt" || e == "odp") { *noun = "slides"; return e == "odp" ? "Presentation (ODF)" : "PowerPoint presentation"; }
    if (e == "xlsx" || e == "xls" || e == "ods") { *noun = "sheets"; return e == "ods" ? "Spreadsheet (ODF)" : "Excel spreadsheet"; }
    if (e == "odt") return "Text document (ODF)";
    if (e == "rtf") return "Rich text document";
    return "Word document";
}

// The Office file's properties and counts (OOXML docProps, ODF meta.xml), and its text
void readOffice(const std::string &path, Info &in) {
    const std::string e = ext(path);
    in.format = officeFormat(e, &in.pagesNoun);
    std::string xml;
    if (e == "docx" || e == "xlsx" || e == "pptx") {
        in.hasProps = true;
        if (zipEntry(path, "docProps/core.xml", &xml, 1u << 20)) {
            in.props.title = elementText(xml, "dc:title");
            in.props.author = elementText(xml, "dc:creator");
            in.props.subject = elementText(xml, "dc:subject");
            in.props.keywords = elementText(xml, "cp:keywords");
            in.lastSavedBy = elementText(xml, "cp:lastModifiedBy");
            in.created = isoDay(elementText(xml, "dcterms:created"));
        }
        if (zipEntry(path, "docProps/app.xml", &xml, 1u << 20)) {
            const std::string pages = elementText(xml, e == "pptx" ? "Slides" : "Pages");
            if (!pages.empty()) in.pages = std::atoi(pages.c_str());
            const std::string words = elementText(xml, "Words");
            if (!words.empty() && e == "docx") in.words = std::atoll(words.c_str());
            in.creator = elementText(xml, "Application");
        }
        if (e == "docx" && zipEntry(path, "word/document.xml", &xml)) {
            Para cur;
            bool inP = false, inT = false;
            scanXml(xml, [&](const std::string &n, const std::string &a, bool closing, bool self) {
                if (n == "w:p" && !self) {
                    if (!closing) { cur = {}; inP = true; }
                    else if (inP) {
                        inP = false;
                        cur.text = trim(cur.text);
                        if (!cur.text.empty() && in.paras.size() < 6000) in.paras.push_back(std::move(cur));
                    }
                } else if (!inP) {
                } else if (n == "w:t") {
                    inT = !closing && !self;
                } else if ((n == "w:tab" || n == "w:br" || n == "w:cr") && !closing) {
                    cur.text += ' ';
                } else if (n == "w:pStyle" && !closing) {
                    const std::string v = lower(attr(a, "w:val"));
                    if (v == "title") cur.level = 1;
                    else if (v == "subtitle") cur.level = 2;
                    else if (v.rfind("heading", 0) == 0 && v.size() > 7 && std::isdigit(static_cast<unsigned char>(v[7])))
                        cur.level = std::clamp(v[7] - '0', 1, 3);
                } else if (n == "w:numPr" && !closing && cur.level == 0) {
                    cur.level = -1;
                }
            }, [&](const std::string &t) { if (inP && inT) cur.text += t; });
            if (in.words < 0) {
                in.words = 0;
                for (const auto &p : in.paras) in.words += countWords(p.text);
            }
        }
    } else if (e == "odt" || e == "ods" || e == "odp") {
        in.hasProps = true;
        if (zipEntry(path, "meta.xml", &xml, 1u << 20)) {
            in.props.title = elementText(xml, "dc:title");
            in.props.author = elementText(xml, "meta:initial-creator");
            if (in.props.author.empty()) in.props.author = elementText(xml, "dc:creator");
            in.lastSavedBy = elementText(xml, "dc:creator");
            in.props.subject = elementText(xml, "dc:subject");
            std::string kw;
            int depth = 0;
            scanXml(xml, [&](const std::string &n, const std::string &a, bool closing, bool self) {
                if (n == "meta:keyword" && !self) {
                    if (!closing) { ++depth; if (!kw.empty()) kw += ", "; }
                    else depth = std::max(0, depth - 1);
                }
                if (n == "meta:document-statistic" && !closing) {
                    const std::string pc = attr(a, e == "ods" ? "meta:table-count" : "meta:page-count");
                    if (!pc.empty()) in.pages = std::atoi(pc.c_str());
                    const std::string wc = attr(a, "meta:word-count");
                    if (!wc.empty() && e == "odt") in.words = std::atoll(wc.c_str());
                }
            }, [&](const std::string &t) { if (depth > 0) kw += trim(t); });
            in.props.keywords = kw;
            in.created = isoDay(elementText(xml, "meta:creation-date"));
            in.creator = elementText(xml, "meta:generator");
            if (const size_t slash = in.creator.find('/'); slash != std::string::npos) in.creator.resize(slash);
        }
        if (e == "odt" && zipEntry(path, "content.xml", &xml)) {
            Para cur;
            int capture = 0, list = 0, skip = 0;
            scanXml(xml, [&](const std::string &n, const std::string &a, bool closing, bool self) {
                if (n == "text:list-item" && !self) { list += closing ? -1 : 1; return; }
                if (n == "text:note" || n == "office:annotation") { if (!self) skip += closing ? -1 : 1; return; }
                if ((n == "text:h" || n == "text:p") && !self) {
                    if (!closing) {
                        if (capture++ == 0) {
                            cur = {};
                            if (n == "text:h") cur.level = std::clamp(std::atoi(attr(a, "text:outline-level").c_str()), 1, 3);
                            else if (list > 0) cur.level = -1;
                        }
                    } else if (capture > 0 && --capture == 0) {
                        cur.text = trim(cur.text);
                        if (!cur.text.empty() && in.paras.size() < 6000) in.paras.push_back(std::move(cur));
                    }
                    return;
                }
                if (capture && !closing && (n == "text:s" || n == "text:tab" || n == "text:line-break")) cur.text += ' ';
            }, [&](const std::string &t) { if (capture && !skip) cur.text += t; });
            if (in.words < 0) {
                in.words = 0;
                for (const auto &p : in.paras) in.words += countWords(p.text);
            }
        }
    }
    if (in.hasProps) in.editWhy = "Change these in the document’s own app.";
}

void readPdf(const std::string &path, Info &in) {
    in.format = "PDF document";
    in.hasProps = true;
    std::string out;
    if (runWait({"pdfinfo", "-isodates", path}, &out) == 0) {
        std::istringstream ls(out);
        std::string line;
        auto val = [&](const char *key) -> std::string {
            const size_t k = std::strlen(key);
            return line.compare(0, k, key) == 0 ? trim(line.substr(k)) : std::string("\x01");
        };
        while (std::getline(ls, line)) {
            std::string v;
            if ((v = val("Title:")) != "\x01") in.props.title = v;
            else if ((v = val("Author:")) != "\x01") in.props.author = v;
            else if ((v = val("Subject:")) != "\x01") in.props.subject = v;
            else if ((v = val("Keywords:")) != "\x01") in.props.keywords = v;
            else if ((v = val("Creator:")) != "\x01") in.creator = v;
            else if ((v = val("Producer:")) != "\x01") { if (in.creator.empty()) in.creator = v; }
            else if ((v = val("CreationDate:")) != "\x01") in.created = isoDay(v);
            else if ((v = val("Pages:")) != "\x01") in.pages = std::atoi(v.c_str());
            else if ((v = val("Page size:")) != "\x01") {
                float w = 0, h = 0;
                if (std::sscanf(v.c_str(), "%f x %f", &w, &h) == 2) {
                    in.pageSize = pageSizeName(w, h);
                    in.pageW = w;
                    in.pageH = h;
                }
            }
        }
    }
    // Words: the text of the first 500 pages (a bigger one: not counted)
    if (in.pages > 0 && in.pages <= 500) {
        std::string text;
        const std::string to = findExecutable("timeout");
        std::vector<std::string> argv = {"pdftotext", "-q", "-enc", "UTF-8", path, "-"};
        if (!to.empty()) argv.insert(argv.begin(), {to, "20"});
        if (runWait(argv, &text) == 0) in.words = countWords(text);
    }
    if (findExecutable("exiftool").empty()) in.editWhy = "Install exiftool to change them.";
    else in.canEdit = true;
}

void readText(const std::string &path, Info &in, bool markdown) {
    in.format = markdown ? "Markdown" : textFormat(path);
    std::string s;
    bool cut = false;
    if (!readFile(path, &s, 8u << 20, &cut)) return;
    int64_t lines = 0, crlf = 0, lf = 0;
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] == '\n') { ++lines; (i > 0 && s[i - 1] == '\r') ? ++crlf : ++lf; }
    if (!s.empty() && s.back() != '\n') ++lines;
    in.lines = cut ? -1 : lines;
    in.lineEnds = crlf && lf ? "Mixed" : crlf ? "CRLF" : lf ? "LF" : "";
    const bool bom = s.compare(0, 3, "\xEF\xBB\xBF") == 0;
    in.encoding = validUtf8(s) ? (bom ? "UTF-8 with BOM" : "UTF-8") : "Not UTF-8";
    size_t body = 0;
    if (markdown) {
        in.hasProps = true;
        body = frontMatter(s, &in.props);
        in.frontMatter = body > 0;
        in.canEdit = !cut;
        if (cut) in.editWhy = "It is too large to change here.";
    }
    in.words = cut ? -1 : countWords(body ? s.substr(body) : s);
}

// "Report (1).pdf" and "report-v2.pdf" are the same document by name
std::string versionStem(std::string stem) {
    stem = lower(stem);
    for (bool again = true; again;) {
        again = false;
        while (!stem.empty() && (stem.back() == ' ' || stem.back() == '-' || stem.back() == '_')) stem.pop_back();
        // " (2)", "(2)"
        if (stem.size() > 2 && stem.back() == ')') {
            const size_t open = stem.rfind('(');
            if (open != std::string::npos && open + 2 < stem.size() &&
                std::all_of(stem.begin() + long(open) + 1, stem.end() - 1, [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) {
                stem.resize(open);
                again = true;
                continue;
            }
        }
        // a separator, then "copy", "final", "old", "draft", "new", "v2", "copy 2"
        for (const char *w : {"copy", "final", "old", "draft", "new", "backup", "edit", "edited"}) {
            const size_t n = std::strlen(w);
            if (stem.size() > n + 1 && stem.compare(stem.size() - n, n, w) == 0) {
                const char sep = stem[stem.size() - n - 1];
                if (sep == ' ' || sep == '-' || sep == '_') { stem.resize(stem.size() - n - 1); again = true; break; }
            }
        }
        if (again) continue;
        size_t d = stem.size();
        while (d > 0 && std::isdigit(static_cast<unsigned char>(stem[d - 1]))) --d;
        if (d < stem.size() && d >= 2 && (stem[d - 1] == 'v') && (stem[d - 2] == ' ' || stem[d - 2] == '-' || stem[d - 2] == '_')) {
            stem.resize(d - 2);
            again = true;
        } else if (d < stem.size() && d >= 6 && stem.compare(d - 5, 5, "copy ") == 0) {
            stem.resize(d - 5);
            again = true;
        }
    }
    return stem;
}

bool isRaw(const std::string &x) {
    for (const char *r : {"cr2", "cr3", "nef", "arw", "dng", "raf", "orf", "rw2", "pef", "srw"})
        if (x == r) return true;
    return false;
}

std::vector<Related> related(const std::string &path) {
    std::vector<Related> out;
    const fs::path p(path);
    const std::string name = p.filename().string();
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0) return out;
    const std::string stem = name.substr(0, dot), myExt = lower(name.substr(dot + 1));
    const std::string vstem = versionStem(stem);
    std::error_code ec;
    fs::directory_iterator it(p.parent_path(), fs::directory_options::skip_permission_denied, ec);
    std::vector<Related> same, versions;
    size_t seen = 0;
    for (; !ec && it != fs::directory_iterator() && seen < 5000; it.increment(ec), ++seen) {
        const std::string n = it->path().filename().string();
        if (n == name || n.empty() || n[0] == '.') continue;
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        const size_t d = n.rfind('.');
        if (d == std::string::npos || d == 0) continue;
        const std::string s = n.substr(0, d), x = lower(n.substr(d + 1));
        const bool subs = x == "srt" || x == "ass" || x == "ssa" || x == "vtt";
        if (x == "lrc" && s == stem) { same.push_back({it->path().string(), "Lyrics, beside it"}); continue; }
        if (x == "cue" && media::isAudioName(name)) { same.push_back({it->path().string(), "A cue sheet, beside it"}); continue; }
        if (subs && (s == stem || (s.size() > stem.size() + 1 && s.compare(0, stem.size(), stem) == 0 && s[stem.size()] == '.')))
            same.push_back({it->path().string(), "Subtitles, beside it"});
        else if (s == stem && x != myExt) same.push_back({it->path().string(), isRaw(x) && !isRaw(myExt) ? "The raw photo, beside it" : "Same name, beside it"});
        else if (x == myExt && versionStem(s) == vstem && !vstem.empty()) versions.push_back({it->path().string(), "Another version, by its name"});
    }
    auto byName = [](const Related &a, const Related &b) { return a.path < b.path; };
    std::sort(same.begin(), same.end(), byName);
    std::sort(versions.begin(), versions.end(), byName);
    for (auto &r : same) if (out.size() < 6) out.push_back(std::move(r));
    for (auto &r : versions) if (out.size() < 6) out.push_back(std::move(r));
    return out;
}

std::string getAttr(const std::string &path, const char *name) {
    char buf[4096];
    const ssize_t n = ::getxattr(path.c_str(), name, buf, sizeof buf);
    return n > 0 ? std::string(buf, size_t(n)) : std::string();
}

// Every user.* attribute of `from` onto `to` (tags, note, origin)
void copyUserAttrs(const std::string &from, const std::string &to) {
    char names[8192];
    const ssize_t len = ::listxattr(from.c_str(), names, sizeof names);
    for (ssize_t i = 0; i < len;) {
        const char *nm = names + i;
        i += ssize_t(std::strlen(nm)) + 1;
        if (std::strncmp(nm, "user.", 5) != 0) continue;
        std::string v(65536, '\0');
        const ssize_t vl = ::getxattr(from.c_str(), nm, v.data(), v.size());
        if (vl >= 0) ::setxattr(to.c_str(), nm, v.data(), size_t(vl), 0);
    }
}

std::string yamlValue(const std::string &v) {
    const bool quote = v.empty() || v.find(": ") != std::string::npos || v.find(" #") != std::string::npos ||
                       std::strchr("[]{}'\"#&*!|>%@`,-?:", v[0]) || v.front() == ' ' || v.back() == ' ' || v.back() == ':';
    if (!quote) return v;
    std::string out = "\"";
    for (char c : v) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string yamlUnquote(std::string v) {
    v = trim(v);
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
        std::string out;
        for (size_t i = 1; i + 1 < v.size(); ++i) {
            if (v[i] == '\\' && i + 2 < v.size()) ++i;
            out += v[i];
        }
        return out;
    }
    if (v.size() >= 2 && v.front() == '\'' && v.back() == '\'') {
        std::string out = v.substr(1, v.size() - 2);
        for (size_t at = 0; (at = out.find("''", at)) != std::string::npos; ++at) out.erase(at, 1);
        return out;
    }
    if (const size_t hash = v.find(" #"); hash != std::string::npos) v = trim(v.substr(0, hash));
    return v;
}

// The field a front matter key stands for: 0 title, 1 author, 2 subject, 3 keywords, -1 another
int fieldOf(const std::string &key) {
    const std::string k = lower(key);
    if (k == "title") return 0;
    if (k == "author" || k == "authors") return 1;
    if (k == "subject" || k == "description") return 2;
    if (k == "keywords" || k == "tags") return 3;
    return -1;
}

struct FmLine {
    std::string raw;
    std::string key;     // a top-level "key:" line, else ""
    std::string value;   // what follows the colon
    std::vector<std::string> items;  // a block list under it ("  - a")
    std::vector<std::string> itemRaw;
};

// The front matter's lines between the fences; false when there is none. *bodyAt: after the closing fence.
bool fmLines(const std::string &text, std::vector<FmLine> *out, size_t *open, size_t *bodyAt, std::string *eol) {
    size_t at = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    *open = at;
    if (text.compare(at, 3, "---") != 0) return false;
    size_t nl = text.find('\n', at);
    if (nl == std::string::npos || trim(text.substr(at, nl - at)) != "---") return false;
    *eol = nl > 0 && text[nl - 1] == '\r' ? "\r\n" : "\n";
    size_t pos = nl + 1;
    while (pos <= text.size()) {
        size_t e = text.find('\n', pos);
        const std::string line = text.substr(pos, (e == std::string::npos ? text.size() : e) - pos);
        const std::string t = trim(line);
        if (t == "---" || t == "...") {
            *bodyAt = e == std::string::npos ? text.size() : e + 1;
            return true;
        }
        FmLine fl;
        fl.raw = line;
        if (!line.empty() && line.back() == '\r') fl.raw.pop_back();
        const bool indented = !line.empty() && (line[0] == ' ' || line[0] == '\t');
        if (indented && !out->empty() && !out->back().key.empty() && t.rfind("- ", 0) == 0) {
            out->back().items.push_back(yamlUnquote(t.substr(2)));
            out->back().itemRaw.push_back(fl.raw);
        } else {
            const size_t colon = fl.raw.find(':');
            if (!indented && colon != std::string::npos && colon > 0 && fl.raw[0] != '#') {
                fl.key = trim(fl.raw.substr(0, colon));
                fl.value = trim(fl.raw.substr(colon + 1));
            }
            out->push_back(std::move(fl));
        }
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    return false;  // never closed: not a front matter
}

std::string fieldValue(const FmLine &l) {
    if (!l.items.empty()) {
        std::string s;
        for (const auto &i : l.items) s += (s.empty() ? "" : ", ") + i;
        return s;
    }
    std::string v = trim(l.value);
    if (v.size() >= 2 && v.front() == '[' && v.back() == ']') {
        std::string s;
        std::stringstream ss(v.substr(1, v.size() - 2));
        std::string item;
        while (std::getline(ss, item, ',')) {
            item = yamlUnquote(item);
            if (!item.empty()) s += (s.empty() ? "" : ", ") + item;
        }
        return s;
    }
    return yamlUnquote(v);
}

std::string makeTemp(const std::string &path, int *fd) {
    const fs::path p(path);
    std::string tmpl = (p.parent_path() / ("." + p.filename().string() + ".swtmp-XXXXXX")).string();
    *fd = ::mkstemp(tmpl.data());
    return *fd >= 0 ? tmpl : std::string();
}

// The original kept for an undo: a hard link (the write renames a new file over it), else a copy
std::string keepBackup(const std::string &path, std::string *err) {
    const std::string dir = undoDir();
    std::error_code ec;
    fs::create_directories(dir, ec);
    ::chmod(dir.c_str(), 0700);
    // Old ones go: a day after they were made (the name starts with that time; a link keeps the
    // document's own date, so not by that)
    const long long now = static_cast<long long>(std::time(nullptr));
    for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const long long made = std::atoll(it->path().filename().string().c_str());
        std::error_code e2;
        if (made > 0 && now - made > 24 * 3600) fs::remove(it->path(), e2);
    }
    char stamp[32];
    std::snprintf(stamp, sizeof stamp, "%lld-%d-", static_cast<long long>(std::time(nullptr)), int(::getpid()));
    static int seq = 0;
    const std::string backup = dir + "/" + stamp + std::to_string(++seq) + "-" + fs::path(path).filename().string();
    if (::link(path.c_str(), backup.c_str()) == 0) return backup;
    fs::copy_file(path, backup, fs::copy_options::overwrite_existing, ec);
    if (ec) { *err = "Couldn’t keep a copy to undo with: " + ec.message() + "."; return {}; }
    copyUserAttrs(path, backup);
    struct stat st{};
    if (::stat(path.c_str(), &st) == 0) {
        const struct timespec ts[2] = {st.st_atim, st.st_mtim};
        ::utimensat(AT_FDCWD, backup.c_str(), ts, 0);
    }
    return backup;
}
}  // namespace

// ── Kinds ──

bool isOffice(const std::string &path) {
    static const char *const k[] = {"docx", "doc", "odt", "rtf", "xlsx", "xls", "ods", "pptx", "ppt", "odp"};
    const std::string e = ext(path);
    for (const char *x : k)
        if (e == x) return true;
    return false;
}

bool officeHasText(const std::string &path) {
    const std::string e = ext(path);
    return e == "docx" || e == "odt";
}

Kind kindOf(const std::string &path, const std::string &viewerKind) {
    if (viewerKind == "pdf") return Kind::Pdf;
    if (viewerKind == "markdown") return Kind::Markdown;
    if (viewerKind == "text") return Kind::Text;
    if (viewerKind == "image" || viewerKind == "animated") return Kind::Picture;
    if (viewerKind == "video") return Kind::Video;
    if (viewerKind == "audio") return Kind::Audio;
    if (isOffice(path)) return Kind::Office;
    // A Windows program (win_info.hpp): .exe, .msi
    if (const std::string l = ext(path); l == "exe" || l == "msi") return Kind::Windows;
    // A software package (packages.hpp): .rpm, .deb, Flatpak's .flatpakref, .flatpakrepo and bundles
    for (const char *e : {".rpm", ".deb", ".flatpakref", ".flatpakrepo", ".flatpak"}) {
        const std::string l = ext(path);
        if (l == e + 1) return Kind::Package;
    }
    if (arch::isArchiveName(path)) return Kind::Archive;
    return Kind::None;
}

// ── Reading ──

int64_t countWords(const std::string &text) {
    int64_t n = 0;
    bool in = false, wordy = false;
    for (char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isspace(c)) {
            if (in && wordy) ++n;
            in = wordy = false;
        } else {
            in = true;
            if (std::isalnum(c) || c >= 0x80) wordy = true;
        }
    }
    if (in && wordy) ++n;
    return n;
}

std::string pageSizeName(float w, float h) {
    if (w <= 0 || h <= 0) return {};
    const float a = std::min(w, h), b = std::max(w, h);
    static const struct { const char *name; float a, b; } k[] = {
        {"A4", 595.3f, 841.9f}, {"Letter", 612.f, 792.f}, {"Legal", 612.f, 1008.f}, {"A3", 841.9f, 1190.6f}, {"A5", 419.5f, 595.3f}};
    const char *orient = w > h ? "landscape" : "portrait";
    for (const auto &s : k)
        if (std::abs(a - s.a) < 3.f && std::abs(b - s.b) < 3.f) return std::string(s.name) + ", " + orient;
    const int mw = int(std::lround(w / 72.f * 25.4f)), mh = int(std::lround(h / 72.f * 25.4f));
    return std::to_string(mw) + " × " + std::to_string(mh) + " mm";
}

Info read(const std::string &path, Kind kind) {
    Info in;
    in.kind = kind;
    switch (kind) {
    case Kind::Pdf: readPdf(path, in); break;
    case Kind::Markdown: readText(path, in, true); break;
    case Kind::Text: readText(path, in, false); break;
    case Kind::Office: readOffice(path, in); break;
    case Kind::Picture:
        in.picture = media::readPicture(path);
        in.format = in.picture.format;
        break;
    case Kind::Video: {
        in.video = media::readVideo(path);
        std::string e = ext(path);
        for (auto &c : e) c = char(std::toupper(static_cast<unsigned char>(c)));
        in.video.container = e;
        in.format = (e.empty() ? std::string("Video") : e + " video");
        break;
    }
    case Kind::Audio:
        in.audio = media::readAudio(path);
        in.format = in.audio.format;
        in.album = media::albumTracks(path, in.audio.tags);
        if (in.album.size() < 2) in.album.clear();
        break;
    case Kind::Archive: case Kind::Package: case Kind::Windows: break;
    case Kind::None: break;
    }
    in.tags = readTags(path);
    in.origin = getAttr(path, "user.xdg.origin.url");
    in.referrer = getAttr(path, "user.xdg.referrer.url");
    // Tags need a file system with user attributes, and a file we may change
    char probe;
    const bool attrs = ::getxattr(path.c_str(), "user.stillwater.probe", &probe, 0) >= 0 || errno == ENODATA || errno == ERANGE;
    in.canTag = attrs && ::access(path.c_str(), W_OK) == 0;
    in.related = related(path);
    if (kind == Kind::Audio) {
        if (!in.audio.coverFile.empty()) {
            std::erase_if(in.related, [&](const Related &r) { return r.path == in.audio.coverFile; });
            in.related.insert(in.related.begin(), {in.audio.coverFile, "Used as the cover"});
        }
        // A new file is renamed over it: the folder must take it too
        if (in.audio.canWrite && (::access(path.c_str(), W_OK) != 0 || ::access(fs::path(path).parent_path().c_str(), W_OK) != 0)) {
            in.audio.canWrite = false;
            in.audio.writeWhy = "You can’t change this file or its folder.";
        }
    }
    return in;
}

// ── Tags ──

std::vector<std::string> parseTags(const std::string &value) {
    std::vector<std::string> out;
    std::stringstream ss(value);
    std::string t;
    while (std::getline(ss, t, ',')) {
        t = trim(t);
        if (t.empty()) continue;
        bool dup = false;
        for (const auto &o : out) dup = dup || lower(o) == lower(t);
        if (!dup) out.push_back(t);
    }
    return out;
}

std::vector<std::string> readTags(const std::string &path) { return parseTags(getAttr(path, kTagsAttr)); }

std::string writeTags(const std::string &path, const std::vector<std::string> &tags) {
    std::string v;
    for (const auto &t : parseTags([&] { std::string s; for (const auto &x : tags) s += x + ","; return s; }()))
        v += (v.empty() ? "" : ",") + t;
    if (v.empty()) {
        if (::removexattr(path.c_str(), kTagsAttr) == 0 || errno == ENODATA) return {};
    } else if (::setxattr(path.c_str(), kTagsAttr, v.data(), v.size(), 0) == 0) {
        return {};
    }
    if (errno == ENOTSUP) return "This drive can’t hold tags.";
    if (errno == EACCES || errno == EPERM || errno == EROFS) return "You can’t change this file.";
    return std::string("Couldn’t keep the tags: ") + std::strerror(errno) + ".";
}

// ── Front matter ──

size_t frontMatter(const std::string &text, Props *p) {
    std::vector<FmLine> lines;
    size_t open = 0, body = 0;
    std::string eol;
    if (!fmLines(text, &lines, &open, &body, &eol)) return 0;
    for (const auto &l : lines) {
        const int f = fieldOf(l.key);
        if (f < 0) continue;
        std::string *dst = f == 0 ? &p->title : f == 1 ? &p->author : f == 2 ? &p->subject : &p->keywords;
        if (dst->empty()) *dst = fieldValue(l);
    }
    return body;
}

std::string withFrontMatter(const std::string &text, const Props &p) {
    const std::string *vals[4] = {&p.title, &p.author, &p.subject, &p.keywords};
    static const char *const kNew[4] = {"title", "author", "subject", "keywords"};
    std::vector<FmLine> lines;
    size_t open = 0, body = 0;
    std::string eol = "\n";
    const bool had = fmLines(text, &lines, &open, &body, &eol);
    if (!had) {
        lines.clear();
        open = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
        body = open;
        if (const size_t nl = text.find('\n'); nl != std::string::npos && nl > 0 && text[nl - 1] == '\r') eol = "\r\n";
    }
    bool done[4] = {};
    std::string block;
    bool any = false;
    auto valueFor = [&](int f, const FmLine *old) {
        const std::string &v = *vals[f];
        if (f == 3) {
            const auto items = parseTags(v);
            const bool asList = !old || !old->items.empty() || (!old->value.empty() && old->value.front() == '[');
            if (asList && !(old && !old->items.empty())) {
                std::string s = "[";
                for (size_t i = 0; i < items.size(); ++i) s += (i ? ", " : "") + yamlValue(items[i]);
                return s + "]";
            }
            if (old && !old->items.empty()) {
                std::string s;
                for (const auto &i : items) s += eol + "  - " + yamlValue(i);
                return s;
            }
        }
        return yamlValue(v);
    };
    for (const auto &l : lines) {
        const int f = fieldOf(l.key);
        if (f < 0 || done[f]) {
            if (f >= 0) continue;  // a second key for the same field: dropped with the first's new value
            block += l.raw + eol;
            for (const auto &r : l.itemRaw) block += r + eol;
            any = any || !trim(l.raw).empty();
            continue;
        }
        done[f] = true;
        if (vals[f]->empty() || (f == 3 && parseTags(*vals[f]).empty())) continue;
        const std::string v = valueFor(f, &l);
        block += l.key + ":" + (v.rfind(eol, 0) == 0 ? "" : " ") + v + eol;
        any = true;
    }
    for (int f = 0; f < 4; ++f) {
        if (done[f] || vals[f]->empty() || (f == 3 && parseTags(*vals[f]).empty())) continue;
        block += std::string(kNew[f]) + ": " + valueFor(f, nullptr) + eol;
        any = true;
    }
    std::string rest = text.substr(body);
    if (!any) {
        // Nothing left in it: no block (and not the blank line that followed it)
        if (had && rest.compare(0, eol.size(), eol) == 0) rest.erase(0, eol.size());
        return text.substr(0, open) + rest;
    }
    if (!had && !rest.empty() && rest.compare(0, eol.size(), eol) != 0) rest = eol + rest;
    return text.substr(0, open) + "---" + eol + block + "---" + eol + rest;
}

// ── Writing ──

std::string undoDir() {
    const char *c = std::getenv("XDG_CACHE_HOME");
    const char *h = std::getenv("HOME");
    const std::string base = c && *c == '/' ? std::string(c) : std::string(h ? h : "/tmp") + "/.cache";
    return base + "/stillwater/doc-undo";
}

std::string writeProps(const std::string &path, Kind kind, const Props &p, std::string *backup) {
    backup->clear();
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return "The file isn’t there any more.";
    if (::access(path.c_str(), W_OK) != 0) return "You can’t change this file.";
    std::string err;
    if (kind == Kind::Pdf) {
        const std::string tool = findExecutable("exiftool");
        if (tool.empty()) return "Changing a PDF’s properties needs exiftool.";
        *backup = keepBackup(path, &err);
        if (backup->empty()) return err;
        std::vector<std::string> argv = {tool, "-q", "-m", "-P", "-overwrite_original",
                                         "-PDF:Title=" + p.title, "-PDF:Author=" + p.author, "-PDF:Subject=" + p.subject,
                                         "-PDF:Keywords=" + p.keywords, "-XMP-dc:Title=" + p.title, "-XMP-dc:Creator=" + p.author,
                                         "-XMP-dc:Description=" + p.subject, "-XMP-pdf:Keywords=" + p.keywords, "--", path};
        std::string out, errOut;
        if (runWait(argv, &out, nullptr, &errOut) != 0) {
            std::error_code ec;
            // exiftool renames only when it succeeded: the file is as it was; the link goes
            fs::remove(*backup, ec);
            backup->clear();
            const std::string why = trim(errOut.substr(0, errOut.find('\n')));
            return "exiftool couldn’t write it" + (why.empty() ? std::string(".") : ": " + why);
        }
        copyUserAttrs(*backup, path);
        ::chmod(path.c_str(), st.st_mode & 07777);
        return {};
    }
    if (kind != Kind::Markdown) return "These properties can’t be changed here.";
    std::string text;
    bool cut = false;
    if (!readFile(path, &text, 16u << 20, &cut) || cut) return "It is too large to change here.";
    const std::string next = withFrontMatter(text, p);
    if (next == text) return {};
    *backup = keepBackup(path, &err);
    if (backup->empty()) return err;
    int fd = -1;
    const std::string tmp = makeTemp(path, &fd);
    if (tmp.empty()) { std::error_code ec; fs::remove(*backup, ec); backup->clear(); return "Couldn’t write beside it."; }
    ::fchmod(fd, st.st_mode & 07777);
    size_t done = 0;
    while (done < next.size()) {
        const ssize_t w = ::write(fd, next.data() + done, next.size() - done);
        if (w <= 0) break;
        done += size_t(w);
    }
    const bool ok = done == next.size() && ::fsync(fd) == 0;
    ::close(fd);
    if (ok) {
        copyUserAttrs(path, tmp);
        const struct timespec ts[2] = {st.st_atim, st.st_mtim};
        ::utimensat(AT_FDCWD, tmp.c_str(), ts, 0);
    }
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        std::error_code ec;
        fs::remove(*backup, ec);
        backup->clear();
        return "Couldn’t write it.";
    }
    return {};
}

std::string writeAudio(const std::string &path, const media::AudioTags &from, const media::AudioTags &to, const CoverEdit &cover,
                       std::string *backup) {
    backup->clear();
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return "The file isn’t there any more.";
    if (::access(path.c_str(), W_OK) != 0) return "You can’t change this file.";
    const std::string mux = media::audioMuxer(path);
    if (mux.empty()) return "Tags in this format can’t be changed here.";
    const std::string ffmpeg = findExecutable("ffmpeg");
    if (ffmpeg.empty()) return "Changing tags needs ffmpeg.";
    const bool ogg = mux == "ogg" || mux == "opus";
    std::string picture;  // Ogg: the cover's bytes, put back as a comment (ffmpeg drops it otherwise)
    if (cover.mode == CoverEdit::Set) {
        std::ifstream in(cover.picture, std::ios::binary);
        picture.assign(std::istreambuf_iterator<char>(in), {});
        if (picture.empty() || picture.size() > (16u << 20)) return "That picture can’t be used.";
        int w = 0, h = 0;
        std::string fmt;
        if (!media::imageHeader(reinterpret_cast<const unsigned char *>(picture.data()), picture.size(), &w, &h, &fmt) ||
            (fmt.find("JPEG") == std::string::npos && fmt.find("PNG") == std::string::npos))
            return "A cover must be a JPEG or PNG picture.";
    } else if (cover.mode == CoverEdit::Keep && ogg) {
        picture = media::coverBytes(path);
    }
    std::string err;
    *backup = keepBackup(path, &err);
    if (backup->empty()) return err;
    int fd = -1;
    const std::string tmp = makeTemp(path, &fd);
    if (tmp.empty()) { std::error_code ec; fs::remove(*backup, ec); backup->clear(); return "Couldn’t write beside it."; }
    ::close(fd);
    std::vector<std::string> argv = {ffmpeg, "-nostdin", "-hide_banner", "-v", "error", "-y", "-i", path};
    if (cover.mode == CoverEdit::Set && !ogg) argv.insert(argv.end(), {"-i", cover.picture});
    argv.insert(argv.end(), {"-map", "0:a"});
    if (!ogg) {
        if (cover.mode == CoverEdit::Keep) argv.insert(argv.end(), {"-map", "0:v?"});
        else if (cover.mode == CoverEdit::Set) argv.insert(argv.end(), {"-map", "1:v:0"});
    }
    argv.insert(argv.end(), {"-c", "copy", "-map_metadata", "0"});
    if (cover.mode == CoverEdit::Set && !ogg)
        argv.insert(argv.end(), {"-disposition:v:0", "attached_pic", "-metadata:s:v:0", "comment=Cover (front)", "-metadata:s:v:0", "title=Album cover"});
    for (auto &a : media::tagArgs(from, to, mux)) argv.push_back(std::move(a));
    if (ogg) {
        argv.insert(argv.end(), {"-metadata:s:a:0", "METADATA_BLOCK_PICTURE=" + (picture.empty() ? std::string() : media::pictureBlock(picture))});
    }
    if (mux == "mp3") argv.insert(argv.end(), {"-id3v2_version", "3"});
    argv.insert(argv.end(), {"-f", mux, tmp});
    if (const std::string to2 = findExecutable("timeout"); !to2.empty()) argv.insert(argv.begin(), {to2, "300"});
    std::string out, errOut;
    const int rc = runWait(argv, &out, nullptr, &errOut);
    struct stat nt{};
    if (rc != 0 || ::stat(tmp.c_str(), &nt) != 0 || nt.st_size <= 0) {
        ::unlink(tmp.c_str());
        std::error_code ec;
        fs::remove(*backup, ec);
        backup->clear();
        const std::string why = trim(errOut.substr(0, errOut.find('\n')));
        return "ffmpeg couldn’t write it" + (why.empty() ? std::string(".") : ": " + why);
    }
    ::chmod(tmp.c_str(), st.st_mode & 07777);
    copyUserAttrs(path, tmp);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        std::error_code ec;
        fs::remove(*backup, ec);
        backup->clear();
        return "Couldn’t write it.";
    }
    return {};
}

std::string saveCoverBeside(const std::string &path, std::string *err) {
    const std::string bytes = media::coverBytes(path);
    if (bytes.empty()) { *err = "There is no picture in the file."; return {}; }
    int w = 0, h = 0;
    std::string fmt;
    media::imageHeader(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size(), &w, &h, &fmt);
    const std::string ext = fmt.find("PNG") != std::string::npos ? ".png" : ".jpg";
    const fs::path dir = fs::path(path).parent_path();
    std::string out = (dir / ("cover" + ext)).string();
    for (int n = 2; ::access(out.c_str(), F_OK) == 0 && n < 100; ++n) out = (dir / ("cover (" + std::to_string(n) + ")" + ext)).string();
    const int fd = ::open(out.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) { *err = "Couldn’t write beside it."; return {}; }
    size_t done = 0;
    while (done < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.data() + done, bytes.size() - done);
        if (n <= 0) break;
        done += size_t(n);
    }
    ::close(fd);
    if (done != bytes.size()) { ::unlink(out.c_str()); *err = "Couldn’t write it."; return {}; }
    return out;
}

// ── Find in a PDF ──

std::vector<std::vector<Word>> pdfWords(const std::string &pdf, int maxPages) {
    std::vector<std::vector<Word>> pages;
    std::string out;
    const std::string to = findExecutable("timeout");
    std::vector<std::string> argv = {"pdftotext", "-q", "-bbox", "-enc", "UTF-8", "-l", std::to_string(maxPages), pdf, "-"};
    if (!to.empty()) argv.insert(argv.begin(), {to, "60"});
    if (runWait(argv, &out) != 0 && out.empty()) return pages;
    Word w;
    bool inWord = false;
    scanXml(out, [&](const std::string &n, const std::string &a, bool closing, bool self) {
        if (n == "page" && !closing && !self) pages.emplace_back();
        else if (n == "word" && !self) {
            if (!closing) {
                w = {};
                w.x0 = std::strtof(attr(a, "xMin").c_str(), nullptr);
                w.y0 = std::strtof(attr(a, "yMin").c_str(), nullptr);
                w.x1 = std::strtof(attr(a, "xMax").c_str(), nullptr);
                w.y1 = std::strtof(attr(a, "yMax").c_str(), nullptr);
                inWord = true;
            } else if (inWord) {
                inWord = false;
                if (!pages.empty() && !w.text.empty()) pages.back().push_back(std::move(w));
            }
        }
    }, [&](const std::string &t) { if (inWord) w.text += t; });
    return pages;
}

std::vector<Hit> findWords(const std::vector<std::vector<Word>> &pages, const std::string &query, size_t maxHits) {
    std::vector<Hit> hits;
    // The query's words; the page's words joined by single spaces, with where each starts
    std::string q;
    for (char c : lower(query)) {
        if (std::isspace(static_cast<unsigned char>(c))) { if (!q.empty() && q.back() != ' ') q += ' '; }
        else q += c;
    }
    while (!q.empty() && q.back() == ' ') q.pop_back();
    if (q.empty()) return hits;
    for (size_t p = 0; p < pages.size() && hits.size() < maxHits; ++p) {
        std::string joined;
        std::vector<size_t> starts;
        for (const auto &w : pages[p]) {
            if (!joined.empty()) joined += ' ';
            starts.push_back(joined.size());
            joined += lower(w.text);
        }
        for (size_t at = joined.find(q); at != std::string::npos && hits.size() < maxHits; at = joined.find(q, at + 1)) {
            Hit h;
            h.page = int(p);
            const size_t end = at + q.size();
            for (size_t k = 0; k < starts.size(); ++k) {
                const size_t ws = starts[k], we = ws + pages[p][k].text.size();
                if (we > at && ws < end) h.words.push_back(int(k));
            }
            if (!h.words.empty()) hits.push_back(std::move(h));
        }
    }
    return hits;
}

// ── Zip ──

bool zipEntry(const std::string &zipPath, const std::string &name, std::string *out, size_t maxBytes) {
    std::ifstream in(zipPath, std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    const int64_t size = int64_t(in.tellg());
    if (size < 22) return false;
    const int64_t tail = std::min<int64_t>(size, 65557);
    std::string buf(size_t(tail), '\0');
    in.seekg(size - tail);
    in.read(buf.data(), tail);
    auto u16 = [](const std::string &b, size_t o) { return uint32_t(uint8_t(b[o])) | uint32_t(uint8_t(b[o + 1])) << 8; };
    auto u32 = [&](const std::string &b, size_t o) { return u16(b, o) | u16(b, o + 2) << 16; };
    size_t eocd = std::string::npos;
    for (size_t i = buf.size() - 22 + 1; i-- > 0;)
        if (u32(buf, i) == 0x06054b50) { eocd = i; break; }
    if (eocd == std::string::npos) return false;
    const uint32_t cdSize = u32(buf, eocd + 12), cdOff = u32(buf, eocd + 16);
    if (int64_t(cdOff) + cdSize > size || cdSize > (64u << 20)) return false;
    std::string cd(cdSize, '\0');
    in.seekg(cdOff);
    in.read(cd.data(), cdSize);
    for (size_t o = 0; o + 46 <= cd.size() && u32(cd, o) == 0x02014b50;) {
        const uint32_t method = u16(cd, o + 10), csize = u32(cd, o + 20), usize = u32(cd, o + 24);
        const uint32_t nlen = u16(cd, o + 28), elen = u16(cd, o + 30), clen = u16(cd, o + 32), loff = u32(cd, o + 42);
        if (o + 46 + nlen > cd.size()) return false;
        if (cd.compare(o + 46, nlen, name) == 0 && nlen == name.size()) {
            std::string lh(30, '\0');
            in.seekg(loff);
            in.read(lh.data(), 30);
            if (!in || u32(lh, 0) != 0x04034b50) return false;
            const int64_t data = int64_t(loff) + 30 + u16(lh, 26) + u16(lh, 28);
            if (data + csize > size) return false;
            std::string comp(csize, '\0');
            in.seekg(data);
            in.read(comp.data(), csize);
            if (method == 0) {
                *out = comp.substr(0, maxBytes);
                return true;
            }
            if (method != 8) return false;
            z_stream zs{};
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
            out->assign(std::min<size_t>(usize ? usize : csize * 4, maxBytes), '\0');
            zs.next_in = reinterpret_cast<Bytef *>(comp.data());
            zs.avail_in = uInt(comp.size());
            size_t have = 0;
            int r = Z_OK;
            while (r == Z_OK && have < maxBytes) {
                if (have == out->size()) out->resize(std::min(maxBytes, out->size() * 2 + 4096));
                zs.next_out = reinterpret_cast<Bytef *>(out->data() + have);
                zs.avail_out = uInt(out->size() - have);
                r = inflate(&zs, Z_NO_FLUSH);
                have = out->size() - zs.avail_out;
            }
            inflateEnd(&zs);
            out->resize(have);
            return r == Z_STREAM_END || have == maxBytes;
        }
        o += 46 + nlen + elen + clen;
    }
    return false;
}

}  // namespace files::doc
