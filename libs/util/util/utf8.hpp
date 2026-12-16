#pragma once
// UTF-8 <-> code points, and the few character classes the command palette's
// matcher and calculator need (QChar's toLower, isLetterOrNumber, isLetter,
// isSpace), without Qt or the C locale. The letter classes are coarse past
// Latin, Greek and Cyrillic: any code point that isn't punctuation, a symbol
// or a space counts as a letter, which is what a fuzzy word-start bonus and a
// name scanner want.

#include <cstdint>
#include <string>
#include <string_view>

namespace utf8 {

// Decodes UTF-8; a malformed byte becomes U+FFFD.
inline std::u32string decode(std::string_view s) {
    std::u32string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        char32_t cp = 0xFFFD;
        size_t n = 1;
        if (c < 0x80) cp = c;
        else if ((c >> 5) == 0x6 && i + 1 < s.size()) cp = (char32_t(c & 0x1F) << 6) | (s[i + 1] & 0x3F), n = 2;
        else if ((c >> 4) == 0xE && i + 2 < s.size()) cp = (char32_t(c & 0x0F) << 12) | (char32_t(s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F), n = 3;
        else if ((c >> 3) == 0x1E && i + 3 < s.size())
            cp = (char32_t(c & 0x07) << 18) | (char32_t(s[i + 1] & 0x3F) << 12) | (char32_t(s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F), n = 4;
        out.push_back(cp);
        i += n;
    }
    return out;
}

inline void append(std::string &out, char32_t cp) {
    if (cp < 0x80) out += char(cp);
    else if (cp < 0x800) out += char(0xC0 | (cp >> 6)), out += char(0x80 | (cp & 0x3F));
    else if (cp < 0x10000) out += char(0xE0 | (cp >> 12)), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F));
    else out += char(0xF0 | (cp >> 18)), out += char(0x80 | ((cp >> 12) & 0x3F)), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F));
}

inline std::string encode(std::u32string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char32_t cp : s) append(out, cp);
    return out;
}

// How many bytes the code point takes in UTF-8.
inline size_t byteLength(char32_t cp) { return cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4; }

inline char32_t lower(char32_t c) {
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;               // Latin-1
    if (c == 0x130) return 'i';
    if (c == 0x131 || c == 0x138 || c == 0x149 || c == 0x17F) return c;   // already lower case
    if (c >= 0x100 && c <= 0x17F) {                                        // Latin Extended-A, mostly pairs
        if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return (c & 1) ? c + 1 : c;
        if (c == 0x178) return 0xFF;
        return (c & 1) ? c : c + 1;
    }
    if (c >= 0x391 && c <= 0x3A9 && c != 0x3A2) return c + 32;            // Greek
    if (c >= 0x410 && c <= 0x42F) return c + 32;                           // Cyrillic
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}

inline bool isSpace(char32_t c) {
    return c == ' ' || (c >= 0x09 && c <= 0x0D) || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A)
        || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

inline bool isDigit(char32_t c) { return c >= '0' && c <= '9'; }

// Not a letter or digit: ASCII punctuation, Latin-1's symbols, general
// punctuation, arrows, maths, box drawing, CJK punctuation, the emoji planes.
inline bool isPunctOrSymbol(char32_t c) {
    if (c < 0x80) return !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'));
    if (c <= 0xBF) return c != 0xAA && c != 0xB5 && c != 0xBA && c != 0xB2 && c != 0xB3 && c != 0xB9 && !(c >= 0xBC && c <= 0xBE);
    if (c == 0xD7 || c == 0xF7) return true;
    if (c >= 0x2000 && c <= 0x2BFF) return true;
    if (c >= 0x3000 && c <= 0x303F) return true;
    if (c >= 0xFE30 && c <= 0xFE4F) return true;
    if (c >= 0xFF00 && c <= 0xFF0F) return true;
    if (c >= 0x1F000 && c <= 0x1FAFF) return true;
    return isSpace(c) || c == 0xFFFD;
}

inline bool isLetterOrNumber(char32_t c) { return !isPunctOrSymbol(c) && !isSpace(c); }
inline bool isLetter(char32_t c) { return isLetterOrNumber(c) && !isDigit(c); }

inline std::u32string fold(std::string_view s) {
    std::u32string out = decode(s);
    for (char32_t &c : out) c = lower(c);
    return out;
}

}  // namespace utf8
