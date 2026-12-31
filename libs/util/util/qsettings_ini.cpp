#include "util/qsettings_ini.hpp"
#include "util/account.hpp"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace stillwater::qs {

namespace {

bool isHex(unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

// QSettingsPrivate::iniEscapedString over code units 0..255 (`bytes`): control
// bytes escaped, a hex digit right after \0 or \xNN escaped too (the reader's
// runs are greedy), quotes round the whole when it holds ; , = or starts or
// ends with a space. `binary`: bytes >= 0x7F are escaped (a blob); otherwise
// they pass through (UTF-8 text, which QSettings reads back as UTF-8).
std::string iniEscape(const std::string &bytes, bool binary) {
    static const char *kHex = "0123456789abcdef";
    std::string o;
    bool quotes = false, escapeDigit = false;
    auto hex = [&](uint8_t v) {
        o += "\\x";
        if (v >= 16) o.push_back(kHex[v >> 4]);
        o.push_back(kHex[v & 15]);
        escapeDigit = true;
    };
    for (const char ch : bytes) {
        const uint8_t c = uint8_t(ch);
        if (c == ';' || c == ',' || c == '=') quotes = true;
        if (escapeDigit && isHex(c)) {
            hex(c);
            continue;
        }
        escapeDigit = false;
        switch (c) {
        case 0: o += "\\0"; escapeDigit = true; break;
        case '\a': o += "\\a"; break;
        case '\b': o += "\\b"; break;
        case '\f': o += "\\f"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        case '\v': o += "\\v"; break;
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        default:
            if (c <= 0x1F || (binary && c >= 0x7F)) hex(c);
            else o.push_back(char(c));
        }
    }
    if (quotes || (!o.empty() && (o.front() == ' ' || o.back() == ' '))) o = "\"" + o + "\"";
    return o;
}

// UTF-8 → UTF-16 code units (a bad byte passes as itself).
std::u16string utf16(const std::string &s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = s[i];
        const int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (n <= 0 || i + size_t(n) >= s.size()) {  // ASCII, a stray byte, or cut short
            out.push_back(c);
            ++i;
            continue;
        }
        uint32_t cp = c & (0x3F >> n);
        for (int k = 1; k <= n; ++k) cp = (cp << 6) | (uint8_t(s[i + size_t(k)]) & 0x3F);
        i += size_t(n) + 1;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out.push_back(char16_t(0xD800 | (cp >> 10)));
            out.push_back(char16_t(0xDC00 | (cp & 0x3FF)));
        } else {
            out.push_back(char16_t(cp));
        }
    }
    return out;
}

void put32(std::string &o, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) o.push_back(char((v >> s) & 0xFF));
}
void putQString(std::string &o, const std::string &s) {
    const std::u16string u = utf16(s);
    put32(o, uint32_t(u.size() * 2));
    for (char16_t cu : u) {
        o.push_back(char(cu >> 8));
        o.push_back(char(cu & 0xFF));
    }
}

std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

// One list item as QSettings reads it back: quotes dropped, \" and \\ undone.
std::string unquoteItem(const std::string &raw) {
    std::string out;
    const std::string t = trim(raw);
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i] == '"') continue;
        if (t[i] == '\\' && i + 1 < t.size()) {
            out.push_back(t[++i]);
            continue;
        }
        out.push_back(t[i]);
    }
    return out;
}

}  // namespace

std::string shellConfPath() {
    return stillwater::account::configHome() + "/MyShell/TelemetryService.conf";
}

std::string escapeString(const std::string &s) { return iniEscape(s, false); }

std::string escapeList(const std::vector<std::string> &items) {
    if (items.empty()) return "@Invalid()";
    std::string o;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) o += ", ";
        o += iniEscape(items[i], false);
    }
    return o;
}

std::string encodeStringMap(const std::map<std::string, std::string> &m) {
    std::string blob;
    put32(blob, 8);  // QVariantMap
    put32(blob, uint32_t(m.size()));
    for (const auto &[k, v] : m) {
        putQString(blob, k);
        put32(blob, 10);  // QString
        putQString(blob, v);
    }
    return iniEscape("@Variant(" + blob + ")", true);
}

std::string escapeKey(const std::string &key) {
    static const char *kHex = "0123456789ABCDEF";
    std::string o;
    for (const char ch : key) {
        const uint8_t c = uint8_t(ch);
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.') {
            o.push_back(char(c));
        } else if (c == '/') {
            o.push_back('\\');
        } else if (c < 0x80) {
            o.push_back('%');
            o.push_back(kHex[c >> 4]);
            o.push_back(kHex[c & 15]);
        } else {
            o.push_back(char(c));  // non-ASCII keys: rare (desktop ids are ASCII); left as UTF-8
        }
    }
    return o;
}

std::optional<std::string> rawValue(const std::string &path, const std::string &section, const std::string &key) {
    std::ifstream in(path);
    const std::string want = escapeKey(key);
    std::string line, group;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] == '[') {
            group = line.substr(1, line.find(']') - 1);
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos || group != section) continue;
        if (trim(line.substr(0, eq)) == want) return trim(line.substr(eq + 1));
    }
    return std::nullopt;
}

std::vector<std::string> parseList(const std::string &raw) {
    std::vector<std::string> out;
    if (raw.empty() || raw == "@Invalid()") return out;
    // Split on commas outside quotes.
    std::string cur;
    bool quoted = false;
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '\\' && i + 1 < raw.size()) {
            cur += c;
            cur += raw[++i];
            continue;
        }
        if (c == '"') quoted = !quoted;
        if (c == ',' && !quoted) {
            out.push_back(unquoteItem(cur));
            cur.clear();
            continue;
        }
        cur += c;
    }
    out.push_back(unquoteItem(cur));
    return out;
}

bool setRaw(const std::string &path, const std::string &section, const std::string &key, const std::string &raw) {
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
    }
    const std::string ekey = escapeKey(key);
    const std::string entry = ekey + "=" + raw;
    std::string group;
    long sectionAt = -1, lastInSection = -1;
    bool done = false;
    for (size_t i = 0; i < lines.size() && !done; ++i) {
        std::string l = lines[i];
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.empty() && l[0] == '[') {
            group = l.substr(1, l.find(']') - 1);
            if (group == section) sectionAt = lastInSection = long(i);
            continue;
        }
        if (group != section) continue;
        if (!trim(l).empty()) lastInSection = long(i);
        const size_t eq = l.find('=');
        if (eq != std::string::npos && trim(l.substr(0, eq)) == ekey) {
            lines[i] = entry;
            done = true;
        }
    }
    if (!done) {
        if (sectionAt >= 0) {
            lines.insert(lines.begin() + lastInSection + 1, entry);
        } else {
            if (!lines.empty() && !trim(lines.back()).empty()) lines.emplace_back();
            lines.push_back("[" + section + "]");
            lines.push_back(entry);
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);  // an account's first setting
    const std::string tmp = path + ".myshell-" + std::to_string(getpid()) + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        for (const std::string &l : lines) out << l << '\n';
        if (!out.flush()) {
            std::remove(tmp.c_str());
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

std::string textValue(const std::string &path, const std::string &section, const std::string &key) {
    std::string v = rawValue(path, section, key).value_or("");
    bool escaped = false;
    if (v.rfind("@ByteArray(", 0) == 0 && v.back() == ')') v = v.substr(11, v.size() - 12), escaped = true;
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2), escaped = true;
    if (!escaped) return v;
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] != '\\' || i + 1 >= v.size()) {
            out += v[i];
            continue;
        }
        const char n = v[++i];
        if (n == 'x') {  // \xNN: a byte QSettings escaped
            size_t j = i + 1;
            unsigned c = 0;
            while (j < v.size() && j < i + 3 && std::isxdigit(static_cast<unsigned char>(v[j]))) c = c * 16 + unsigned(std::stoi(std::string(1, v[j]), nullptr, 16)), ++j;
            out += char(c);
            i = j - 1;
        } else {
            out += n == 'n' ? '\n' : n == 't' ? '\t' : n;
        }
    }
    return out;
}

}  // namespace stillwater::qs
