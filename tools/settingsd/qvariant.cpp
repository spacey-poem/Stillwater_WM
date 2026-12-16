#include "qvariant.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace settingsd::qv {

namespace {

int hexVal(uint32_t c) {
    if (c >= '0' && c <= '9') return int(c - '0');
    if (c >= 'a' && c <= 'f') return int(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return int(c - 'A' + 10);
    return -1;
}

// UTF-8 → code points (a bad sequence passes its bytes through).
std::u32string decodeUtf8(const std::string &s) {
    std::u32string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = s[i];
        int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (n < 0 || (n > 0 && i + size_t(n) >= s.size())) {
            out.push_back(c);
            ++i;
            continue;
        }
        uint32_t cp = n == 0 ? c : c & (0x3F >> n);
        bool ok = true;
        for (int k = 1; k <= n; ++k) {
            const unsigned char cc = s[i + size_t(k)];
            if ((cc & 0xC0) != 0x80) ok = false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) {
            out.push_back(c);
            ++i;
            continue;
        }
        out.push_back(cp);
        i += size_t(n) + 1;
    }
    return out;
}

struct Reader {
    const std::string &b;
    size_t p = 0;
    bool ok = true;
    uint32_t u32() {
        if (p + 4 > b.size()) return ok = false, 0;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v = (v << 8) | uint8_t(b[p++]);
        return v;
    }
    uint8_t u8() {
        if (p + 1 > b.size()) return ok = false, 0;
        return uint8_t(b[p++]);
    }
    uint64_t u64() {
        const uint64_t hi = u32();
        return (hi << 32) | u32();
    }
    std::string qstring() {
        const uint32_t len = u32();
        if (!ok || len == 0xFFFFFFFFu) return {};
        if (len % 2 || p + len > b.size()) return ok = false, std::string();
        std::string out;
        for (uint32_t i = 0; i < len; i += 2) {
            const uint32_t cu = (uint32_t(uint8_t(b[p + i])) << 8) | uint8_t(b[p + i + 1]);
            if (cu < 0x80) out.push_back(char(cu));
            else if (cu < 0x800) out += {char(0xC0 | (cu >> 6)), char(0x80 | (cu & 0x3F))};
            else out += {char(0xE0 | (cu >> 12)), char(0x80 | ((cu >> 6) & 0x3F)), char(0x80 | (cu & 0x3F))};
        }
        p += len;
        return out;
    }
};

void put32(std::string &o, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) o.push_back(char((v >> s) & 0xFF));
}

}  // namespace

bool unescape(const std::string &raw, std::string &out) {
    const std::u32string s = decodeUtf8(raw);
    std::u32string cps;
    size_t i = 0, end = s.size();
    while (i < end && (s[i] == ' ' || s[i] == '\t')) ++i;
    while (end > i && (s[end - 1] == ' ' || s[end - 1] == '\t')) --end;
    bool quoted = false;
    while (i < end) {
        const uint32_t c = s[i++];
        if (c == '"') {
            quoted = !quoted;
            continue;
        }
        if (c != '\\' || i >= end) {
            cps.push_back(c);
            continue;
        }
        const uint32_t e = s[i++];
        switch (e) {
        case 'a': cps.push_back('\a'); break;
        case 'b': cps.push_back('\b'); break;
        case 'f': cps.push_back('\f'); break;
        case 'n': cps.push_back('\n'); break;
        case 'r': cps.push_back('\r'); break;
        case 't': cps.push_back('\t'); break;
        case 'v': cps.push_back('\v'); break;
        case 'x': {
            uint32_t v = 0;
            while (i < end && hexVal(s[i]) >= 0) v = v * 16 + uint32_t(hexVal(s[i++]));
            cps.push_back(v);
            break;
        }
        default:
            if (e >= '0' && e <= '7') {
                uint32_t v = e - '0';
                while (i < end && s[i] >= '0' && s[i] <= '7') v = v * 8 + (s[i++] - '0');
                cps.push_back(v);
            } else {
                cps.push_back(e);  // \" \\ \' \? and anything unknown: the character itself
            }
        }
    }
    out.clear();
    for (uint32_t c : cps) {
        if (c > 0xFF) return false;
        out.push_back(char(c));
    }
    return true;
}

std::string escape(const std::string &bytes) {
    static const char *kHex = "0123456789abcdef";
    auto hex = [&](std::string &o, uint8_t v) {
        o += "\\x";
        if (v >= 16) o.push_back(kHex[v >> 4]);
        o.push_back(kHex[v & 15]);
    };
    std::string o;
    bool quotes = false, escapeDigit = false;
    for (const char ch : bytes) {
        const uint8_t c = uint8_t(ch);
        if (c == ';' || c == ',' || c == '=') quotes = true;
        if (escapeDigit && hexVal(c) >= 0) {
            hex(o, c);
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
            if (c <= 0x1F || c >= 0x7F) {
                hex(o, c);
                escapeDigit = true;
            } else {
                o.push_back(char(c));
            }
        }
    }
    if (quotes || (!o.empty() && (o.front() == ' ' || o.back() == ' '))) o = "\"" + o + "\"";
    return o;
}

bool decodeIntMap(const std::string &raw, std::map<std::string, int> &out) {
    std::string s;
    if (!unescape(raw, s)) return false;
    static const std::string kPre = "@Variant(";
    if (s.size() < kPre.size() + 1 || s.compare(0, kPre.size(), kPre) != 0 || s.back() != ')') return false;
    const std::string blob = s.substr(kPre.size(), s.size() - kPre.size() - 1);
    Reader r{blob};
    if (r.u32() != 8) return false;  // QVariantMap
    const uint32_t n = r.u32();
    if (!r.ok || n > 4096) return false;
    out.clear();
    for (uint32_t k = 0; k < n && r.ok; ++k) {
        const std::string key = r.qstring();
        const uint32_t type = r.u32();
        switch (type) {
        case 1: out[key] = r.u8(); break;                                         // bool
        case 2: out[key] = int(int32_t(r.u32())); break;                          // int
        case 3: out[key] = int(r.u32()); break;                                   // uint
        case 4: case 5: out[key] = int(int64_t(r.u64())); break;                  // (u)longlong
        case 6: { uint64_t b = r.u64(); double d; std::memcpy(&d, &b, 8); out[key] = int(d); break; }
        case 10: { const std::string v = r.qstring(); out[key] = std::atoi(v.c_str()); break; }
        default: return false;  // a type whose size isn't known: can't step over it
        }
    }
    return r.ok;
}

std::string encodeIntMap(const std::map<std::string, int> &m) {
    std::string b;
    put32(b, 8);
    put32(b, uint32_t(m.size()));
    for (const auto &[k, v] : m) {
        put32(b, uint32_t(k.size() * 2));  // keys are ASCII here
        for (const char c : k) b += {char(0), c};
        put32(b, 2);
        put32(b, uint32_t(int32_t(v)));
    }
    return escape("@Variant(" + b + ")");
}

}  // namespace settingsd::qv
