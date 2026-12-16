#include "services/clipboard_history.hpp"

#include "util/account.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::svc::clip {

namespace {

std::string readAll(const std::string &path, size_t max = SIZE_MAX) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::string s;
    char buf[65536];
    while (s.size() < max && in.read(buf, std::streamsize(std::min(sizeof buf, max - s.size()))))
        s.append(buf, size_t(in.gcount()));
    if (s.size() < max) s.append(buf, size_t(in.gcount()));
    return s;
}

bool writeAtomic(const std::string &path, std::string_view data) {
    const std::string tmp = path + ".tmp-" + std::to_string(::getpid());
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(data.data(), std::streamsize(data.size()));
        if (!out) {
            ::unlink(tmp.c_str());
            return false;
        }
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool exists(const std::string &p) { return !p.empty() && ::access(p.c_str(), F_OK) == 0; }

std::string baseName(const std::string &p) {
    const size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

// A file name from the history: ours live in dir() (old entries may hold an absolute path).
std::string resolve(const std::string &name) {
    if (name.empty()) return {};
    return name[0] == '/' ? name : dir() + "/" + baseName(name);
}

// Only files in our own folder are ever deleted.
void unlinkOwn(const std::string &p) {
    const std::string d = dir() + "/";
    if (!p.empty() && p.compare(0, d.size(), d) == 0) ::unlink(p.c_str());
}

void removeFiles(const Entry &e) {
    unlinkOwn(e.imageFile);
    unlinkOwn(e.textFile);
    unlinkOwn(e.htmlFile);
}

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

std::string trim(std::string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && isSpace(s[b])) ++b;
    while (e > b && isSpace(s[e - 1])) --e;
    return std::string(s.substr(b, e - b));
}

// Cut to at most n bytes without splitting a UTF-8 sequence.
std::string utf8Head(const std::string &s, size_t n) {
    if (s.size() <= n) return s;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n);
}

std::string lower(std::string_view s) {
    std::string o(s);
    for (char &c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Images are keyed by size + their first and last 256 KiB: hashing tens of MB on the
// compositor's thread for a fingerprint isn't worth the hitch.
std::string imageHash(std::string_view head, std::string_view tail, uint64_t size) {
    std::string key = std::to_string(size);
    key += '\0';
    key.append(head.substr(0, 256u << 10));
    key += '\0';
    key.append(tail.size() > (256u << 10) ? tail.substr(tail.size() - (256u << 10)) : tail);
    return fingerprint("image", key);
}

std::string fileTail(const std::string &path, uint64_t size, size_t n) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    if (size > n) in.seekg(std::streamoff(size - n));
    std::string s(n, '\0');
    in.read(s.data(), std::streamsize(n));
    s.resize(size_t(in.gcount()));
    return s;
}

// ---------------------------------------------------------------- HTML -> Markdown

struct Md {
    std::string out;
    int pendNL = 0;          // newlines owed before the next text
    bool pendSpace = false;  // a collapsed space owed before the next text
    bool lineText = false;   // the current line has content (past its prefixes)
    std::string pendOpen;    // inline markers owed before the next text (** * ` ~~)
    std::string lineLead;    // owed at the next line start after the quote prefix ("- ", "1. ", "## ")
    int quote = 0;
    struct List {
        bool ordered;
        int n;
    };
    std::vector<List> lists;
    struct Link {
        std::string href;
        long start = -1;     // where its '[' went (-1: no text yet)
    };
    std::vector<Link> links;
    bool inPre = false;
    int cell = 0;            // inside a table cell: no line breaks
    int cells = 0, rows = 0;

    void block(int n) {
        if (cell) {
            pendSpace = true;
            return;
        }
        if (out.empty()) return;
        pendNL = std::max(pendNL, n);
    }

    void startLine() {
        for (int i = 0; i < quote; ++i) out += "> ";
        if (!lineLead.empty()) {
            out += std::string(lists.empty() ? 0 : 2 * (lists.size() - 1), ' ') + lineLead;
            lineLead.clear();
        } else if (!lists.empty()) {
            out += std::string(2 * lists.size(), ' ');
        }
    }

    void flush() {
        if (pendNL && !out.empty()) {
            int have = 0;
            for (auto it = out.rbegin(); it != out.rend() && *it == '\n'; ++it) ++have;
            for (int i = have; i < pendNL; ++i) {
                if (i > 0 && quote) out += ">";
                out += '\n';
            }
            lineText = false;
            pendSpace = false;
        }
        pendNL = 0;
        if (!lineText && (out.empty() || out.back() == '\n')) {
            startLine();
            pendSpace = false;
        }
    }

    // Content: a run of non-space bytes (or one forced space).
    void content(std::string_view s) {
        flush();
        if (pendSpace && lineText) out += ' ';
        pendSpace = false;
        if (!links.empty() && links.back().start < 0) {
            links.back().start = long(out.size());
            out += '[';
        }
        out += pendOpen;
        pendOpen.clear();
        out += s;
        lineText = true;
    }

    void text(std::string_view s) {
        if (inPre) {
            for (char c : s) {
                if (c == '\r') continue;
                if (c == '\n') {
                    out += '\n';
                    lineText = false;
                    continue;
                }
                if (!lineText) {
                    flush();
                    lineText = true;
                }
                out += c;
            }
            return;
        }
        size_t i = 0;
        while (i < s.size()) {
            if (isSpace(s[i])) {
                pendSpace = true;
                ++i;
                continue;
            }
            size_t j = i;
            while (j < s.size() && !isSpace(s[j])) ++j;
            content(s.substr(i, j - i));
            i = j;
        }
    }

    void openInline(const char *m) {
        if (inPre) return;
        pendOpen += m;
    }
    void closeInline(const std::string &m) {
        if (inPre) return;
        if (pendOpen.size() >= m.size() && pendOpen.compare(pendOpen.size() - m.size(), m.size(), m) == 0) {
            pendOpen.resize(pendOpen.size() - m.size());  // nothing inside: no markers
            return;
        }
        if (!lineText) return;
        size_t sp = 0;
        while (!out.empty() && out.back() == ' ') out.pop_back(), ++sp;
        out += m;
        if (sp) pendSpace = true;
    }

    void openLink(std::string href) { links.push_back({std::move(href), -1}); }
    void closeLink() {
        if (links.empty()) return;
        Link l = std::move(links.back());
        links.pop_back();
        if (l.start < 0 || size_t(l.start) >= out.size()) return;
        while (!out.empty() && out.back() == ' ') out.pop_back(), pendSpace = true;
        const std::string label = out.substr(size_t(l.start) + 1);
        const std::string h = trim(l.href);
        const bool usable = !h.empty() && h[0] != '#' && !startsWith(lower(h), "javascript:");
        if (!usable || label == h || "mailto:" + label == h) {
            out.erase(size_t(l.start), 1);  // the text alone (a bare URL autolinks)
            return;
        }
        out += "](" + h + ")";
    }

    std::string finish() {
        std::string r;
        r.reserve(out.size());
        // Trailing spaces off each line, at most one blank line in a row.
        size_t blank = 0;
        size_t i = 0;
        while (i <= out.size()) {
            size_t j = out.find('\n', i);
            if (j == std::string::npos) j = out.size();
            std::string line = out.substr(i, j - i);
            while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
            const bool empty = line.empty() || line == ">";
            if (empty) {
                if (++blank <= 1 && !r.empty()) r += line + "\n";
            } else {
                blank = 0;
                r += line + "\n";
            }
            i = j + 1;
        }
        return trim(r);
    }
};

void appendEntity(std::string &out, std::string_view name) {
    struct E {
        const char *n;
        char32_t c;
    };
    static const E named[] = {
        {"amp", '&'},      {"lt", '<'},        {"gt", '>'},        {"quot", '"'},     {"apos", '\''},
        {"nbsp", ' '},     {"ensp", ' '},      {"emsp", ' '},      {"thinsp", ' '},   {"mdash", 0x2014},
        {"ndash", 0x2013}, {"hellip", 0x2026}, {"copy", 0xA9},     {"reg", 0xAE},     {"trade", 0x2122},
        {"lsquo", 0x2018}, {"rsquo", 0x2019},  {"ldquo", 0x201C},  {"rdquo", 0x201D}, {"bull", 0x2022},
        {"middot", 0xB7},  {"times", 0xD7},    {"divide", 0xF7},   {"euro", 0x20AC},  {"pound", 0xA3},
        {"laquo", 0xAB},   {"raquo", 0xBB},    {"deg", 0xB0},      {"larr", 0x2190},  {"rarr", 0x2192},
        {"shy", 0},        {"zwj", 0},         {"zwnj", 0},
    };
    char32_t cp = 0xFFFD;
    bool found = false;
    if (!name.empty() && name[0] == '#') {
        const bool hex = name.size() > 1 && (name[1] == 'x' || name[1] == 'X');
        const std::string num(name.substr(hex ? 2 : 1));
        char *end = nullptr;
        const unsigned long v = std::strtoul(num.c_str(), &end, hex ? 16 : 10);
        if (!num.empty() && end && *end == 0 && v > 0 && v < 0x110000) cp = char32_t(v), found = true;
        if (cp == 0xA0) cp = ' ';
    } else {
        for (const E &e : named)
            if (name == e.n) cp = e.c, found = true;
    }
    if (!found) {
        out += '&';
        out += name;
        out += ';';
        return;
    }
    if (cp == 0) return;
    if (cp < 0x80) out += char(cp);
    else if (cp < 0x800) out += char(0xC0 | (cp >> 6)), out += char(0x80 | (cp & 0x3F));
    else if (cp < 0x10000) out += char(0xE0 | (cp >> 12)), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F));
    else out += char(0xF0 | (cp >> 18)), out += char(0x80 | ((cp >> 12) & 0x3F)), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F));
}

std::string decodeEntities(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') {
            out += s[i];
            continue;
        }
        const size_t semi = s.find(';', i + 1);
        if (semi == std::string_view::npos || semi - i > 12) {
            out += '&';
            continue;
        }
        appendEntity(out, s.substr(i + 1, semi - i - 1));
        i = semi;
    }
    return out;
}

struct Tag {
    std::string name;   // lower case
    bool close = false;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::string attr(std::string_view n) const {
        for (const auto &[k, v] : attrs)
            if (k == n) return v;
        return {};
    }
};

Tag parseTag(std::string_view t) {
    Tag tag;
    size_t i = 0;
    if (i < t.size() && t[i] == '/') tag.close = true, ++i;
    size_t b = i;
    while (i < t.size() && !isSpace(t[i]) && t[i] != '/' && t[i] != '>') ++i;
    tag.name = lower(t.substr(b, i - b));
    while (i < t.size()) {
        while (i < t.size() && (isSpace(t[i]) || t[i] == '/')) ++i;
        b = i;
        while (i < t.size() && !isSpace(t[i]) && t[i] != '=' && t[i] != '/') ++i;
        std::string key = lower(t.substr(b, i - b));
        while (i < t.size() && isSpace(t[i])) ++i;
        std::string val;
        if (i < t.size() && t[i] == '=') {
            ++i;
            while (i < t.size() && isSpace(t[i])) ++i;
            if (i < t.size() && (t[i] == '"' || t[i] == '\'')) {
                const char q = t[i++];
                b = i;
                while (i < t.size() && t[i] != q) ++i;
                val = decodeEntities(t.substr(b, i - b));
                if (i < t.size()) ++i;
            } else {
                b = i;
                while (i < t.size() && !isSpace(t[i])) ++i;
                val = decodeEntities(t.substr(b, i - b));
            }
        }
        if (!key.empty()) tag.attrs.emplace_back(std::move(key), std::move(val));
        else if (i < t.size()) ++i;
    }
    return tag;
}

bool oneOf(const std::string &n, std::initializer_list<const char *> names) {
    for (const char *x : names)
        if (n == x) return true;
    return false;
}

}  // namespace

std::string htmlToMarkdown(std::string_view html) {
    Md md;
    size_t i = 0;
    std::string skipUntil;  // inside <script>/<style>/...: ignore up to its close tag
    while (i < html.size()) {
        if (html[i] != '<') {
            size_t j = html.find('<', i);
            if (j == std::string_view::npos) j = html.size();
            if (skipUntil.empty()) md.text(decodeEntities(html.substr(i, j - i)));
            i = j;
            continue;
        }
        if (html.compare(i, 4, "<!--") == 0) {
            const size_t e = html.find("-->", i + 4);
            i = e == std::string_view::npos ? html.size() : e + 3;
            continue;
        }
        const size_t e = html.find('>', i + 1);
        if (e == std::string_view::npos) break;
        const std::string_view inner = html.substr(i + 1, e - i - 1);
        i = e + 1;
        if (inner.empty() || inner[0] == '!' || inner[0] == '?') continue;
        const Tag t = parseTag(inner);
        if (!skipUntil.empty()) {
            if (t.close && t.name == skipUntil) skipUntil.clear();
            continue;
        }
        const std::string &n = t.name;
        if (!t.close && oneOf(n, {"script", "style", "head", "title", "noscript", "template", "svg", "math", "button", "select"})) {
            skipUntil = n;
            continue;
        }
        if (md.inPre && n != "pre" && n != "br") continue;

        if (n.size() == 2 && n[0] == 'h' && n[1] >= '1' && n[1] <= '6') {
            md.block(2);
            if (!t.close && !md.cell) md.lineLead = std::string(size_t(n[1] - '0'), '#') + " ";
            if (t.close) md.lineLead.clear();
        } else if (n == "p") {
            md.block(2);
        } else if (oneOf(n, {"div", "section", "article", "header", "footer", "nav", "main", "aside", "figure", "figcaption",
                             "address", "center", "details", "summary", "dl", "dt", "dd", "caption", "form", "fieldset"})) {
            md.block(1);
        } else if (n == "br") {
            if (md.inPre) {
                md.out += '\n';
                md.lineText = false;
            } else if (md.cell) {
                md.pendSpace = true;
            } else {
                md.pendNL = std::max(md.pendNL, md.lineText ? 1 : 2);
                if (md.out.empty()) md.pendNL = 0;
                md.lineText = false;
            }
        } else if (n == "hr") {
            md.block(2);
            md.content("---");
            md.block(2);
        } else if (n == "ul" || n == "ol") {
            if (md.cell) continue;
            if (!t.close) {
                md.block(md.lists.empty() ? 2 : 1);
                int start = 1;
                if (n == "ol") {
                    const std::string s = t.attr("start");
                    if (!s.empty()) start = std::max(1, std::atoi(s.c_str()));
                }
                md.lists.push_back({n == "ol", start - 1});
            } else if (!md.lists.empty()) {
                md.lists.pop_back();
                md.lineLead.clear();
                md.block(md.lists.empty() ? 2 : 1);
            }
        } else if (n == "li") {
            if (md.cell) continue;
            md.block(1);
            if (!t.close) {
                if (md.lists.empty()) md.lists.push_back({false, 0});  // a stray <li>
                Md::List &l = md.lists.back();
                md.lineLead = l.ordered ? std::to_string(++l.n) + ". " : "- ";
            }
        } else if (n == "blockquote") {
            md.block(2);
            md.quote = std::max(0, md.quote + (t.close ? -1 : 1));
        } else if (n == "pre") {
            md.block(2);
            if (!t.close) {
                md.flush();
                md.out += "```\n";
                md.lineText = false;
                md.inPre = true;
            } else if (md.inPre) {
                if (!md.out.empty() && md.out.back() != '\n') md.out += '\n';
                md.out += "```";
                md.lineText = true;
                md.inPre = false;
                md.block(2);
            }
        } else if (n == "table") {
            md.block(2);
            md.rows = 0;
        } else if (n == "tr") {
            if (!t.close) {
                md.block(1);
                md.cells = 0;
            } else {
                if (md.cells > 0 && md.rows == 0) {
                    md.out += "\n|";
                    for (int c = 0; c < md.cells; ++c) md.out += " --- |";
                }
                if (md.cells > 0) ++md.rows;
                md.block(1);
            }
        } else if (n == "td" || n == "th") {
            if (!t.close) {
                md.flush();
                if (!md.lineText) md.out += "|", md.lineText = true;
                md.out += ' ';
                md.pendSpace = false;
                ++md.cell;
            } else if (md.cell) {
                while (!md.out.empty() && md.out.back() == ' ') md.out.pop_back();
                md.out += " |";
                --md.cell;
                ++md.cells;
            }
        } else if (n == "strong" || n == "b") {
            t.close ? md.closeInline("**") : md.openInline("**");
        } else if (n == "em" || n == "i" || n == "cite" || n == "dfn") {
            t.close ? md.closeInline("*") : md.openInline("*");
        } else if (n == "s" || n == "del" || n == "strike") {
            t.close ? md.closeInline("~~") : md.openInline("~~");
        } else if (n == "code" || n == "kbd" || n == "samp" || n == "tt") {
            t.close ? md.closeInline("`") : md.openInline("`");
        } else if (n == "a") {
            t.close ? md.closeLink() : md.openLink(t.attr("href"));
        } else if (n == "img" && !t.close) {
            const std::string alt = trim(t.attr("alt"));
            const std::string src = trim(t.attr("src"));
            if (!src.empty() && !startsWith(lower(src), "data:")) md.content("![" + alt + "](" + src + ")");
            else if (!alt.empty()) md.text(alt);
        }
    }
    return md.finish();
}

// ---------------------------------------------------------------- small helpers

std::string validUtf8(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == 0) {
            ++i;
            continue;
        }
        size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        bool ok = n > 0 && i + n <= s.size();
        for (size_t k = 1; ok && k < n; ++k) ok = (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
        if (ok && n == 2 && c < 0xC2) ok = false;  // overlong
        if (ok) {
            out.append(s.substr(i, n));
            i += n;
        } else {
            out += "\xEF\xBF\xBD";
            ++i;
        }
    }
    return out;
}

bool isLink(std::string_view raw) {
    const std::string s = trim(raw);
    if (s.size() < 8 || s.size() > 4096) return false;
    for (unsigned char c : s)
        if (c <= ' ') return false;
    const std::string l = lower(s);
    if (startsWith(l, "https://") || startsWith(l, "http://") || startsWith(l, "ftp://")) return s.size() > 10;
    return startsWith(l, "www.") && l.find('.', 4) != std::string::npos;
}

bool isEmail(std::string_view raw) {
    std::string s = trim(raw);
    if (startsWith(lower(s), "mailto:")) s = s.substr(7);
    if (const size_t q = s.find('?'); q != std::string::npos) s = s.substr(0, q);
    if (s.size() < 6 || s.size() > 254) return false;
    const size_t at = s.find('@');
    if (at == std::string::npos || at == 0 || s.find('@', at + 1) != std::string::npos) return false;
    const std::string dom = s.substr(at + 1);
    const size_t dot = dom.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 2 > dom.size()) return false;
    for (unsigned char c : s) {
        if (c <= ' ' || c == '<' || c == '>' || c == '(' || c == ')' || c == ',' || c == ';' || c == ':' || c == '"') return false;
    }
    return true;
}

bool imageSize(std::string_view d, int &w, int &h) {
    auto u8 = [&](size_t i) -> uint32_t { return i < d.size() ? static_cast<unsigned char>(d[i]) : 0; };
    auto be16 = [&](size_t i) { return (u8(i) << 8) | u8(i + 1); };
    auto be32 = [&](size_t i) { return (u8(i) << 24) | (u8(i + 1) << 16) | (u8(i + 2) << 8) | u8(i + 3); };
    auto le16 = [&](size_t i) { return u8(i) | (u8(i + 1) << 8); };
    auto le32 = [&](size_t i) { return u8(i) | (u8(i + 1) << 8) | (u8(i + 2) << 16) | (u8(i + 3) << 24); };
    w = h = 0;
    if (d.size() >= 24 && d.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0) {
        w = int(be32(16)), h = int(be32(20));
    } else if (d.size() >= 10 && (d.compare(0, 6, "GIF87a") == 0 || d.compare(0, 6, "GIF89a") == 0)) {
        w = int(le16(6)), h = int(le16(8));
    } else if (d.size() >= 26 && d.compare(0, 2, "BM") == 0) {
        w = int(le32(18)), h = std::abs(int(le32(22)));
    } else if (d.size() >= 30 && d.compare(0, 4, "RIFF") == 0 && d.compare(8, 4, "WEBP") == 0) {
        if (d.compare(12, 4, "VP8 ") == 0) w = int(le16(26) & 0x3FFF), h = int(le16(28) & 0x3FFF);
        else if (d.compare(12, 4, "VP8L") == 0) {
            const uint32_t b = le32(21);
            w = int((b & 0x3FFF) + 1), h = int(((b >> 14) & 0x3FFF) + 1);
        } else if (d.compare(12, 4, "VP8X") == 0) {
            w = int((u8(24) | (u8(25) << 8) | (u8(26) << 16)) + 1);
            h = int((u8(27) | (u8(28) << 8) | (u8(29) << 16)) + 1);
        }
    } else if (d.size() >= 4 && u8(0) == 0xFF && u8(1) == 0xD8) {
        size_t i = 2;
        while (i + 9 < d.size()) {
            if (u8(i) != 0xFF) {
                ++i;
                continue;
            }
            const uint32_t m = u8(i + 1);
            if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7) || m == 0xFF) {
                ++i;
                continue;
            }
            if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
                h = int(be16(i + 5)), w = int(be16(i + 7));
                break;
            }
            i += 2 + be16(i + 2);
        }
    }
    return w > 0 && h > 0;
}

std::string imageExt(std::string_view mime) {
    const std::string m = lower(mime);
    if (m == "image/jpeg" || m == "image/jpg") return ".jpg";
    if (m == "image/gif") return ".gif";
    if (m == "image/webp") return ".webp";
    if (m == "image/bmp" || m == "image/x-bmp") return ".bmp";
    if (m == "image/avif") return ".avif";
    if (m == "image/tiff") return ".tiff";
    return ".png";
}

bool safeMime(std::string_view m) {
    if (m.empty() || m.size() > 127 || m[0] == '-') return false;
    for (char c : m) {
        const bool ok = std::isalnum(static_cast<unsigned char>(c)) || c == '/' || c == '.' || c == '+' || c == '-' ||
                        c == '_' || c == ';' || c == '=';
        if (!ok) return false;
    }
    return true;
}

// ---------------------------------------------------------------- the store

std::string dir() { return stillwater::account::dataHome() + "/MyShell/TelemetryService/clipboard"; }
std::string historyPath() { return dir() + "/history.json"; }

std::string fingerprint(std::string_view kind, std::string_view content) {
    auto rol = [](uint32_t v, int bits) -> uint32_t { return (v << bits) | (v >> (32 - bits)); };
    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu, h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
    const uint64_t total = uint64_t(kind.size()) + 1 + content.size();
    auto byteAt = [&](uint64_t i) -> uint8_t {
        if (i < kind.size()) return uint8_t(kind[i]);
        if (i == kind.size()) return 0;
        return uint8_t(content[i - kind.size() - 1]);
    };
    // Message, 0x80, zeros, 64-bit length: streamed a block at a time (no copy of the content).
    const uint64_t padded = ((total + 8) / 64 + 1) * 64;
    const uint64_t bitLen = total * 8;
    uint8_t blk[64];
    for (uint64_t off = 0; off < padded; off += 64) {
        for (int k = 0; k < 64; ++k) {
            const uint64_t i = off + uint64_t(k);
            if (i < total) blk[k] = byteAt(i);
            else if (i == total) blk[k] = 0x80;
            else if (i >= padded - 8) blk[k] = uint8_t(bitLen >> ((padded - 1 - i) * 8));
            else blk[k] = 0;
        }
        uint32_t w[80];
        for (int k = 0; k < 16; ++k)
            w[k] = (uint32_t(blk[k * 4]) << 24) | (uint32_t(blk[k * 4 + 1]) << 16) | (uint32_t(blk[k * 4 + 2]) << 8) | uint32_t(blk[k * 4 + 3]);
        for (int k = 16; k < 80; ++k) w[k] = rol(w[k - 3] ^ w[k - 8] ^ w[k - 14] ^ w[k - 16], 1);
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int k = 0; k < 80; ++k) {
            uint32_t f, kk;
            if (k < 20) f = (b & c) | ((~b) & d), kk = 0x5A827999u;
            else if (k < 40) f = b ^ c ^ d, kk = 0x6ED9EBA1u;
            else if (k < 60) f = (b & c) | (b & d) | (c & d), kk = 0x8F1BBCDCu;
            else f = b ^ c ^ d, kk = 0xCA62C1D6u;
            const uint32_t temp = rol(a, 5) + f + e + kk + w[k];
            e = d, d = c, c = rol(b, 30), b = a, a = temp;
        }
        h0 += a, h1 += b, h2 += c, h3 += d, h4 += e;
    }
    char hex[41];
    std::snprintf(hex, sizeof hex, "%08x%08x%08x%08x%08x", h0, h1, h2, h3, h4);
    return std::string(hex, 40);
}

History load() {
    History h;
    const std::string text = readAll(historyPath());
    if (text.empty()) return h;
    const json::Value v = json::parse(text);
    h.active = v.str("active");
    const json::Value *arr = v.get("entries");
    if (!arr || !arr->isArray()) return h;
    for (const auto &item : arr->a) {
        if (!item.isObject()) continue;
        Entry c;
        c.hash = item.str("hash");
        c.appId = item.str("app_id");
        c.kind = item.str("kind");
        c.text = item.str("text");
        c.html = item.str("html");
        c.mime = item.str("mime");
        c.bytes = int64_t(item.num("bytes"));
        c.time = int64_t(item.num("time"));
        if (const json::Value *u = item.get("urls"); u && u->isArray())
            for (const auto &uv : u->a)
                if (uv.kind == json::Value::String) c.urls.push_back(uv.s);
        c.imageFile = resolve(item.str("image"));
        c.textFile = resolve(item.str("text_file"));
        c.htmlFile = resolve(item.str("html_file"));
        if (!exists(c.textFile)) c.textFile.clear();
        if (!exists(c.htmlFile)) c.htmlFile.clear();
        if (c.kind == "image" && !exists(c.imageFile)) continue;
        if (c.kind != "text" && c.kind != "image" && c.kind != "files") continue;
        if (c.hash.empty()) continue;
        h.entries.push_back(std::move(c));
    }
    return h;
}

bool save(const History &h) {
    std::string o = "{\n";
    if (!h.active.empty()) o += "    \"active\": " + json::quote(h.active) + ",\n";
    o += "    \"entries\": [\n";
    const size_t n = std::min(h.entries.size(), kMaxEntries);
    for (size_t i = n; i < h.entries.size(); ++i) removeFiles(h.entries[i]);
    for (size_t i = 0; i < n; ++i) {
        const Entry &c = h.entries[i];
        o += "        {\n";
        o += "            \"app_id\": " + json::quote(c.appId) + ",\n";
        if (c.bytes > 0) o += "            \"bytes\": " + json::number(double(c.bytes)) + ",\n";
        o += "            \"hash\": " + json::quote(c.hash) + ",\n";
        if (!c.html.empty()) o += "            \"html\": " + json::quote(c.html) + ",\n";
        if (!c.htmlFile.empty()) o += "            \"html_file\": " + json::quote(baseName(c.htmlFile)) + ",\n";
        if (!c.imageFile.empty()) o += "            \"image\": " + json::quote(baseName(c.imageFile)) + ",\n";
        o += "            \"kind\": " + json::quote(c.kind) + ",\n";
        if (!c.mime.empty()) o += "            \"mime\": " + json::quote(c.mime) + ",\n";
        o += "            \"text\": " + json::quote(c.text) + ",\n";
        if (!c.textFile.empty()) o += "            \"text_file\": " + json::quote(baseName(c.textFile)) + ",\n";
        if (!c.urls.empty()) {
            o += "            \"urls\": [";
            for (size_t u = 0; u < c.urls.size(); ++u) o += json::quote(c.urls[u]) + (u + 1 < c.urls.size() ? ", " : "");
            o += "],\n";
        }
        o += "            \"time\": " + json::number(double(c.time)) + "\n";
        o += i + 1 < n ? "        },\n" : "        }\n";
    }
    o += "    ]\n}\n";
    std::error_code ec;
    std::filesystem::create_directories(dir(), ec);
    return writeAtomic(historyPath(), o);
}

bool insert(History &h, Entry e, size_t max) {
    if (e.kind.empty() || e.hash.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(dir(), ec);
    if (e.time <= 0) e.time = nowMs();

    if (e.kind == "image") {
        const std::string target = dir() + "/" + e.hash.substr(0, 16) + imageExt(e.mime);
        if (exists(target)) {
            if (!e.imageSource.empty() && e.imageSource != target) ::unlink(e.imageSource.c_str());
        } else if (!e.imageSource.empty()) {
            if (::rename(e.imageSource.c_str(), target.c_str()) != 0) {
                std::filesystem::copy_file(e.imageSource, target, ec);
                ::unlink(e.imageSource.c_str());
                if (ec) return false;
            }
        } else if (e.imageBytes.empty() || !writeAtomic(target, e.imageBytes)) {
            return false;
        }
        e.imageFile = target;
        e.imageBytes.clear();
        e.imageSource.clear();
    }
    if (e.text.size() > kInlineMax) {
        const std::string p = dir() + "/" + e.hash.substr(0, 16) + ".txt";
        if (exists(p) || writeAtomic(p, e.text)) {
            e.textFile = p;
            e.text = utf8Head(e.text, kPreviewBytes);
        }
    }
    if (e.html.size() > kInlineMax) {
        const std::string p = dir() + "/" + e.hash.substr(0, 16) + ".html";
        if (exists(p) || writeAtomic(p, e.html)) {
            e.htmlFile = p;
            e.html.clear();
        }
    }

    for (size_t i = 0; i < h.entries.size(); ++i) {
        if (h.entries[i].hash != e.hash) continue;
        Entry old = std::move(h.entries[i]);
        h.entries.erase(h.entries.begin() + long(i));
        old.time = e.time;
        if (!e.appId.empty() || old.appId.empty()) old.appId = e.appId;
        if (!old.rich() && e.rich()) old.html = e.html, old.htmlFile = e.htmlFile;
        h.entries.insert(h.entries.begin(), std::move(old));
        h.active = e.hash;
        return true;
    }
    h.entries.insert(h.entries.begin(), std::move(e));
    h.active = h.entries.front().hash;
    while (h.entries.size() > max) {
        removeFiles(h.entries.back());
        h.entries.pop_back();
    }
    return true;
}

void erase(History &h, size_t index) {
    if (index >= h.entries.size()) return;
    if (h.entries[index].hash == h.active) h.active.clear();
    removeFiles(h.entries[index]);
    h.entries.erase(h.entries.begin() + long(index));
}

void eraseIf(History &h, const std::function<bool(const Entry &)> &pred) {
    for (size_t i = h.entries.size(); i-- > 0;)
        if (pred(h.entries[i])) erase(h, i);
}

std::string fullText(const Entry &e) {
    if (!e.textFile.empty())
        if (std::string s = readAll(e.textFile); !s.empty()) return s;
    return e.text;
}

std::string fullHtml(const Entry &e) {
    if (!e.htmlFile.empty())
        if (std::string s = readAll(e.htmlFile); !s.empty()) return s;
    return e.html;
}

// ---------------------------------------------------------------- reading a selection

Plan plan(const std::vector<std::string> &types) {
    Plan p;
    auto has = [&](std::string_view t) { return std::find(types.begin(), types.end(), t) != types.end(); };
    auto add = [&](const std::string &m, size_t cap, bool image = false) {
        if (safeMime(m)) p.reads.push_back({m, cap, image});
    };
    if (types.empty() || has(kSecretMime)) {
        p.skip = true;
        return p;
    }
    std::string plain;
    for (const char *t : {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "STRING", "TEXT"})
        if (has(t)) {
            plain = t;
            break;
        }
    if (has(kSourceMime)) add(std::string(kSourceMime), kCapMarker);
    const size_t base = p.reads.size();

    if (has("text/uri-list")) add("text/uri-list", kCapUris);
    else if (has("x-special/gnome-copied-files")) add("x-special/gnome-copied-files", kCapUris);
    if (p.reads.size() > base) {
        if (!plain.empty()) add(plain, kCapText);  // for links that aren't files
        return p;
    }
    // An image copied with no plain text beside it (a browser's "Copy image" also offers
    // <img> HTML): the image. Text beside an image (office suites) wins.
    if (plain.empty()) {
        std::string img;
        for (const char *t : {"image/png", "image/jpeg", "image/webp", "image/gif", "image/bmp"})
            if (has(t)) {
                img = t;
                break;
            }
        if (img.empty())
            for (const auto &t : types)
                if (startsWith(t, "image/") && t.find("svg") == std::string::npos) {
                    img = t;
                    break;
                }
        if (!img.empty()) {
            add(img, kCapImage, true);
            return p;
        }
    }
    if (has("text/html")) add("text/html", kCapHtml);
    if (!plain.empty()) add(plain, kCapText);
    if (p.reads.size() == base) p.skip = true;
    return p;
}

Entry build(const std::vector<Payload> &payloads, std::string appId) {
    Entry e;
    auto find = [&](std::string_view m) -> const Payload * {
        for (const auto &p : payloads)
            if (p.mime == m) return &p;
        return nullptr;
    };
    if (const Payload *src = find(kSourceMime)) {
        std::string label;
        for (char c : src->data)
            if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f) label += c;
        label = trim(validUtf8(label));
        if (!label.empty()) appId = utf8Head(label, 128);
    }
    e.appId = std::move(appId);

    const Payload *uris = find("text/uri-list");
    const Payload *gnome = find("x-special/gnome-copied-files");
    if (uris || gnome) {
        std::vector<std::string> lines;
        const std::string &d = uris ? uris->data : gnome->data;
        size_t i = 0;
        bool first = true;
        while (i <= d.size()) {
            size_t j = d.find('\n', i);
            if (j == std::string::npos) j = d.size();
            std::string l = trim(d.substr(i, j - i));
            i = j + 1;
            if (gnome && !uris && first) {  // "copy" / "cut" first
                first = false;
                if (l == "copy" || l == "cut") continue;
            }
            first = false;
            if (!l.empty() && l[0] != '#') lines.push_back(validUtf8(l));
        }
        if (!lines.empty()) {
            const bool files = std::all_of(lines.begin(), lines.end(), [](const std::string &l) { return startsWith(l, "file://"); });
            std::string joined;
            for (size_t k = 0; k < lines.size(); ++k) joined += (k ? "\n" : "") + lines[k];
            if (files) {
                e.kind = "files";
                e.urls = std::move(lines);
                e.hash = fingerprint("files", joined);
            } else {
                e.kind = "text";
                e.text = joined;
                e.hash = fingerprint("text", joined);
            }
            return e;
        }
    }

    for (const auto &p : payloads) {
        if (!startsWith(p.mime, "image/") || p.truncated) continue;
        std::string head, tail;
        uint64_t size = 0;
        if (!p.file.empty()) {
            struct stat st {};
            if (::stat(p.file.c_str(), &st) != 0 || st.st_size <= 0) continue;
            size = uint64_t(st.st_size);
            head = readAll(p.file, 256u << 10);
            tail = fileTail(p.file, size, 256u << 10);
            e.imageSource = p.file;
        } else if (!p.data.empty()) {
            size = p.data.size();
            head = p.data.substr(0, 256u << 10);
            tail = p.data.size() > (256u << 10) ? p.data.substr(p.data.size() - (256u << 10)) : p.data;
            e.imageBytes = p.data;
        } else {
            continue;
        }
        int w = 0, h = 0;
        if (!imageSize(head, w, h)) {  // not an image we can show: don't keep it
            e.imageSource.clear();
            e.imageBytes.clear();
            continue;
        }
        e.kind = "image";
        e.mime = p.mime;
        e.bytes = int64_t(size);
        e.text = std::to_string(w) + " × " + std::to_string(h);
        e.hash = imageHash(head, tail, size);
        return e;
    }

    std::string html, plain;
    for (const auto &p : payloads) {
        if (p.mime == "text/html") html = validUtf8(p.data);
        else if (p.mime == "text/plain;charset=utf-8" || p.mime == "UTF8_STRING" || p.mime == "text/plain" || p.mime == "STRING" ||
                 p.mime == "TEXT")
            plain = validUtf8(p.data);
    }
    std::string text = plain;
    if (!html.empty()) {
        const std::string md = htmlToMarkdown(html);
        // HTML that adds no structure (an editor's coloured spans): its own plain text keeps
        // the indentation that collapsing HTML whitespace would lose.
        auto squash = [](const std::string &s) {
            std::string o;
            for (char c : s)
                if (!isSpace(c)) o += c;
            return o;
        };
        // Such an entry is its plain text (a link stays a link), not "Markdown".
        if (!md.empty() && (plain.empty() || squash(md) != squash(plain))) {
            text = md;
            e.html = html;
        }
    }
    if (trim(text).empty()) return Entry{};
    e.kind = "text";
    e.text = std::move(text);
    e.hash = fingerprint("text", e.text);
    return e;
}

}  // namespace stillwater::svc::clip
