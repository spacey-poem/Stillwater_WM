#include "speech/ssip.hpp"

#include <algorithm>
#include <cstdint>

namespace stillwater::speech::ssip {

bool take(std::string &in, Answer &out) {
    out = {};
    for (size_t at = 0;;) {
        const size_t end = in.find('\n', at);
        if (end == std::string::npos) return false;
        std::string l = in.substr(at, end - at);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        at = end + 1;
        const auto digit = [&](size_t i) { return l[i] >= '0' && l[i] <= '9'; };
        if (l.size() < 4 || !digit(0) || !digit(1) || !digit(2) || (l[3] != ' ' && l[3] != '-')) continue;
        out.code = (l[0] - '0') * 100 + (l[1] - '0') * 10 + (l[2] - '0');
        out.lines.push_back(l.substr(4));
        if (l[3] == '-') continue;
        in.erase(0, at);
        return true;
    }
}

namespace {
// The length of the UTF-8 character at `i`, 0 if it isn't one.
size_t letter(std::string_view s, size_t i) {
    const auto b = [&](size_t k) { return uint8_t(s[k]); };
    const size_t n = b(i) < 0x80 ? 1 : b(i) >= 0xc2 && b(i) < 0xe0 ? 2 : b(i) >= 0xe0 && b(i) < 0xf0 ? 3 : b(i) >= 0xf0 && b(i) < 0xf5 ? 4 : 0;
    if (!n || i + n > s.size()) return 0;
    for (size_t k = 1; k < n; ++k)
        if ((b(i + k) & 0xc0) != 0x80) return 0;
    if (n == 3 && ((b(i) == 0xe0 && b(i + 1) < 0xa0) || (b(i) == 0xed && b(i + 1) >= 0xa0))) return 0;
    if (n == 4 && ((b(i) == 0xf0 && b(i + 1) < 0x90) || (b(i) == 0xf4 && b(i + 1) >= 0x90))) return 0;
    return n;
}
}  // namespace

std::string body(std::string_view text, size_t most) {
    std::string clean;
    size_t space = 0;
    for (size_t i = 0; i < text.size();) {
        const size_t n = letter(text, i);
        if (clean.size() + (n ? n : 1) > most) {
            if (space > most / 2) clean.resize(space);
            break;
        }
        if (!n) clean += ' ', ++i;
        else if (n == 1 && (uint8_t(text[i]) < 0x20 || text[i] == 0x7f)) clean += text[i] == '\n' ? '\n' : ' ', ++i;
        else clean.append(text.substr(i, n)), i += n;
        if (clean.back() == ' ' || clean.back() == '\n') space = clean.size();
    }
    std::string out;
    for (size_t at = 0; at <= clean.size();) {
        const size_t end = std::min(clean.find('\n', at), clean.size());
        if (end > at) {
            if (clean[at] == '.') out += '.';  // a line that begins with a dot has it doubled
            out.append(clean, at, end - at).append("\r\n");
        }
        at = end + 1;
    }
    return out + ".\r\n";
}

std::string word(std::string_view s) {
    std::string o;
    for (const char c : s)
        if (uint8_t(c) >= 0x20 && c != 0x7f && c != '"' && c != '\\' && o.size() < 200) o += c;
    return o;
}

}  // namespace stillwater::speech::ssip
