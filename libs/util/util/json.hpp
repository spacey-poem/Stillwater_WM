// A small JSON reader and writer for the plugin's own files (the desktop's layout, the
// shelf): a value tree, no Qt. Numbers are doubles; a parse error gives a null value.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::json {

struct Value {
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Value> a;
    std::vector<std::pair<std::string, Value>> o;  // in file order

    bool isObject() const { return kind == Object; }
    bool isArray() const { return kind == Array; }
    const Value *get(std::string_view key) const {
        for (const auto &[k, v] : o)
            if (k == key) return &v;
        return nullptr;
    }
    std::string str(std::string_view key, std::string fallback = {}) const {
        const Value *v = get(key);
        return v && v->kind == String ? v->s : fallback;
    }
    double num(std::string_view key, double fallback = 0) const {
        const Value *v = get(key);
        return v && v->kind == Number ? v->n : fallback;
    }
};

namespace detail {
struct Parser {
    std::string_view s;
    size_t i = 0;
    bool ok = true;
    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\t' || s[i] == '\r')) ++i;
    }
    static void utf8(std::string &o, uint32_t cp) {
        if (cp < 0x80) o += char(cp);
        else if (cp < 0x800) o += char(0xc0 | cp >> 6), o += char(0x80 | (cp & 0x3f));
        else if (cp < 0x10000) o += char(0xe0 | cp >> 12), o += char(0x80 | ((cp >> 6) & 0x3f)), o += char(0x80 | (cp & 0x3f));
        else o += char(0xf0 | cp >> 18), o += char(0x80 | ((cp >> 12) & 0x3f)), o += char(0x80 | ((cp >> 6) & 0x3f)), o += char(0x80 | (cp & 0x3f));
    }
    uint32_t hex4() {
        if (i + 4 > s.size()) return ok = false, 0;
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') v |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= uint32_t(c - 'A' + 10);
            else ok = false;
        }
        return v;
    }
    std::string string() {
        std::string o;
        ++i;  // the opening quote
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (c != '\\') {
                o += c;
                continue;
            }
            if (i >= s.size()) break;
            c = s[i++];
            switch (c) {
            case 'n': o += '\n'; break;
            case 't': o += '\t'; break;
            case 'r': o += '\r'; break;
            case 'b': o += '\b'; break;
            case 'f': o += '\f'; break;
            case 'u': {
                uint32_t cp = hex4();
                if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                    i += 2;
                    const uint32_t lo = hex4();
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                }
                utf8(o, cp);
                break;
            }
            default: o += c;
            }
        }
        if (i < s.size()) ++i;
        else ok = false;
        return o;
    }
    Value value(int depth = 0) {
        Value v;
        ws();
        if (i >= s.size() || depth > 64) return ok = false, v;
        const char c = s[i];
        if (c == '{') {
            v.kind = Value::Object;
            ++i;
            ws();
            if (i < s.size() && s[i] == '}') return ++i, v;
            while (ok && i < s.size()) {
                ws();
                if (i >= s.size() || s[i] != '"') return ok = false, v;
                std::string k = string();
                ws();
                if (i >= s.size() || s[i] != ':') return ok = false, v;
                ++i;
                v.o.emplace_back(std::move(k), value(depth + 1));
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; break; }
                ok = false;
            }
        } else if (c == '[') {
            v.kind = Value::Array;
            ++i;
            ws();
            if (i < s.size() && s[i] == ']') return ++i, v;
            while (ok && i < s.size()) {
                v.a.push_back(value(depth + 1));
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; break; }
                ok = false;
            }
        } else if (c == '"') {
            v.kind = Value::String;
            v.s = string();
        } else if (s.substr(i, 4) == "true") {
            v.kind = Value::Bool, v.b = true, i += 4;
        } else if (s.substr(i, 5) == "false") {
            v.kind = Value::Bool, i += 5;
        } else if (s.substr(i, 4) == "null") {
            i += 4;
        } else {
            const size_t start = i;
            while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '-' || s[i] == '+' || s[i] == '.' || s[i] == 'e' || s[i] == 'E')) ++i;
            if (i == start) return ok = false, v;
            v.kind = Value::Number;
            v.n = std::strtod(std::string(s.substr(start, i - start)).c_str(), nullptr);
        }
        return v;
    }
};
}  // namespace detail

inline Value parse(std::string_view text) {
    detail::Parser p{text};
    Value v = p.value();
    return p.ok ? v : Value{};
}

inline std::string quote(std::string_view s) {
    std::string o = "\"";
    for (const char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\t': o += "\\t"; break;
        case '\r': o += "\\r"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                o += buf;
            } else {
                o += c;
            }
        }
    }
    return o + "\"";
}

inline std::string number(double d) {
    char buf[32];
    if (d == double(int64_t(d)) && d < 9e15 && d > -9e15) std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(d));
    else {
        // The shortest form that reads back as the same double: 0.85, not 0.84999999999999998.
        std::snprintf(buf, sizeof buf, "%.15g", d);
        if (std::strtod(buf, nullptr) != d) std::snprintf(buf, sizeof buf, "%.17g", d);
    }
    return buf;
}

// Back to text, objects one key a line (two spaces an indent), arrays on one
// line: the layout app_theme.json is written in (tools/settings, settingsd).
inline void dump(std::string &o, const Value &v, int indent = 0) {
    switch (v.kind) {
    case Value::Null: o += "null"; break;
    case Value::Bool: o += v.b ? "true" : "false"; break;
    case Value::Number: o += number(v.n); break;
    case Value::String: o += quote(v.s); break;
    case Value::Array:
        o += '[';
        for (size_t i = 0; i < v.a.size(); ++i) {
            if (i) o += ", ";
            dump(o, v.a[i], indent + 1);
        }
        o += ']';
        break;
    case Value::Object:
        if (v.o.empty()) {
            o += "{}";
            break;
        }
        o += "{\n";
        for (size_t i = 0; i < v.o.size(); ++i) {
            o.append(size_t(indent + 1) * 2, ' ');
            o += quote(v.o[i].first) + ": ";
            dump(o, v.o[i].second, indent + 1);
            if (i + 1 < v.o.size()) o += ',';
            o += '\n';
        }
        o.append(size_t(indent) * 2, ' ');
        o += '}';
        break;
    }
}
inline std::string dump(const Value &v) {
    std::string o;
    dump(o, v);
    return o;
}

}  // namespace stillwater::json
