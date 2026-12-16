#include "wire.hpp"

namespace settingsd::wire {

namespace {
std::string escape(std::string_view s, bool spaces) {
    std::string o;
    o.reserve(s.size());
    for (const char c : s) {
        switch (c) {
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case ' ':
            if (spaces) o += "\\s";
            else o += ' ';
            break;
        default: o += c;
        }
    }
    return o;
}
}  // namespace

std::string word(std::string_view s) { return s.empty() ? std::string("\\0") : escape(s, true); }
std::string tail(std::string_view s) { return escape(s, false); }

std::string unescape(std::string_view s) {
    if (s == "\\0") return {};
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 == s.size()) {
            o += s[i];
            continue;
        }
        switch (s[++i]) {
        case 'n': o += '\n'; break;
        case 'r': o += '\r'; break;
        case 's': o += ' '; break;
        case '\\': o += '\\'; break;
        default: o += '\\', o += s[i];
        }
    }
    return o;
}

std::vector<std::string> split(std::string_view line, size_t words, bool withTail) {
    std::vector<std::string> out;
    size_t i = 0;
    while (out.size() < words) {
        while (i < line.size() && line[i] == ' ') ++i;
        if (i >= line.size()) break;
        size_t j = line.find(' ', i);
        if (j == std::string_view::npos) j = line.size();
        out.push_back(unescape(line.substr(i, j - i)));
        i = j;
    }
    if (withTail) {
        if (i < line.size() && line[i] == ' ') ++i;
        out.push_back(i < line.size() ? unescape(line.substr(i)) : std::string());
    }
    return out;
}

}  // namespace settingsd::wire
