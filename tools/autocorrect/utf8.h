#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Just enough UTF-8 for finding and comparing words. No locale and no ICU:
// the daemon runs in the C locale, where isalpha() and friends see ASCII only.

// The code point at `s` and its length in *len (1 for a broken sequence,
// which reads as U+FFFD). `s` must be NUL-terminated.
static inline uint32_t utf8At(const char *s, size_t *len) {
    const unsigned char *p = (const unsigned char *)s;
    *len = 1;
    if (p[0] < 0x80) return p[0];
    size_t n = p[0] >= 0xf0 && p[0] < 0xf8 ? 4 : p[0] >= 0xe0 && p[0] < 0xf0 ? 3 : p[0] >= 0xc2 && p[0] < 0xe0 ? 2 : 0;
    if (!n) return 0xfffd;
    uint32_t cp = p[0] & (0x7f >> n);
    for (size_t i = 1; i < n; ++i) {
        if ((p[i] & 0xc0) != 0x80) return 0xfffd;
        cp = (cp << 6) | (p[i] & 0x3f);
    }
    *len = n;
    return cp;
}

// The code point that ends at byte offset `end` (> 0) of `s`.
static inline uint32_t utf8Before(const char *s, size_t end, size_t *len) {
    size_t start = end - 1;
    while (start > 0 && end - start < 4 && ((unsigned char)s[start] & 0xc0) == 0x80) start--;
    uint32_t cp = utf8At(s + start, len);
    if (start + *len == end) return cp;
    *len = 1;
    return (unsigned char)s[end - 1] < 0x80 ? (unsigned char)s[end - 1] : 0xfffd;
}

// Writes `cp` at `out` (4 bytes of room) and returns its length.
static inline size_t utf8Put(uint32_t cp, char *out) {
    if (cp < 0x80) return out[0] = (char)cp, 1;
    if (cp < 0x800) return out[0] = (char)(0xc0 | cp >> 6), out[1] = (char)(0x80 | (cp & 0x3f)), 2;
    if (cp < 0x10000) {
        return out[0] = (char)(0xe0 | cp >> 12), out[1] = (char)(0x80 | (cp >> 6 & 0x3f)), out[2] = (char)(0x80 | (cp & 0x3f)), 3;
    }
    out[0] = (char)(0xf0 | cp >> 18), out[1] = (char)(0x80 | (cp >> 12 & 0x3f));
    return out[2] = (char)(0x80 | (cp >> 6 & 0x3f)), out[3] = (char)(0x80 | (cp & 0x3f)), 4;
}

#define UTF8_APOSTROPHE 0x2019u // the typographic one: "don’t", "l’homme"

// Whether `cp` belongs in a word: ASCII letters, and everything beyond
// ASCII but spaces, punctuation, symbols and emoji (so letters of any
// script, with their marks and joiners). Apostrophes are the caller's.
static inline bool utf8IsLetter(uint32_t cp) {
    if (cp < 0x80) return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
    if (cp < 0xc0) return cp == 0xaa || cp == 0xb5 || cp == 0xba;
    if (cp == 0xd7 || cp == 0xf7) return false;
    if (cp == 0x37e || cp == 0x387 || cp == 0x589 || cp == 0x58a || cp == 0x5be || cp == 0x5c0 || cp == 0x5c3) return false;
    if (cp == 0x60c || cp == 0x61b || cp == 0x61f || (cp >= 0x660 && cp <= 0x66d) || cp == 0x6d4) return false;
    if (cp == 0x964 || cp == 0x965) return false;
    if (cp >= 0x2000 && cp < 0x2070) return cp == 0x200c || cp == 0x200d;
    if (cp >= 0x2070 && cp < 0x2c00) return false;
    if (cp >= 0x3000 && cp < 0x3040) return cp >= 0x3005 && cp <= 0x3007;
    if (cp >= 0xe000 && cp < 0xf900) return false;
    if (cp >= 0xfe00 && cp < 0xfe70) return false;
    if (cp >= 0xff00 && cp < 0xff66) return (cp >= 0xff21 && cp <= 0xff3a) || (cp >= 0xff41 && cp <= 0xff5a);
    if (cp >= 0xfff0 && cp <= 0xffff) return false;
    return !(cp >= 0x1f000 && cp < 0x20000);
}

// Lower and upper case for Latin, Greek and Cyrillic; other scripts as they are.
static inline uint32_t utf8Lower(uint32_t cp) {
    if (cp < 0x80) return cp >= 'A' && cp <= 'Z' ? cp + 32 : cp;
    if (cp >= 0xc0 && cp <= 0xde) return cp == 0xd7 ? cp : cp + 32;
    if (cp == 0x130) return 'i';
    if (cp == 0x178) return 0xff;
    if ((cp >= 0x100 && cp <= 0x137) || (cp >= 0x14a && cp <= 0x177) || (cp >= 0x1e00 && cp <= 0x1e95) ||
        (cp >= 0x1ea0 && cp <= 0x1eff) || (cp >= 0x460 && cp <= 0x481) || (cp >= 0x48a && cp <= 0x4bf)) return cp == 0x131 ? cp : cp | 1;
    if ((cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17e)) return cp & 1 ? cp + 1 : cp;
    if (cp == 0x218 || cp == 0x21a) return cp + 1;
    if (cp == 0x386) return 0x3ac;
    if (cp >= 0x388 && cp <= 0x38a) return cp + 37;
    if (cp == 0x38c) return 0x3cc;
    if (cp == 0x38e || cp == 0x38f) return cp + 63;
    if (cp >= 0x391 && cp <= 0x3ab && cp != 0x3a2) return cp + 32;
    if (cp >= 0x410 && cp <= 0x42f) return cp + 32;
    if (cp >= 0x400 && cp <= 0x40f) return cp + 80;
    return cp;
}
static inline bool utf8IsUpper(uint32_t cp) { return utf8Lower(cp) != cp; }
static inline uint32_t utf8Upper(uint32_t cp) {
    if (cp < 0x80) return cp >= 'a' && cp <= 'z' ? cp - 32 : cp;
    // The one capital that lowers to it, among the offsets above.
    static const uint32_t steps[] = { 1, 32, 80, 37, 38, 63, 64 };
    if (cp == 0xff) return 0x178;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        uint32_t up = cp - steps[i];
        if (up >= 0xc0 && up != cp && utf8Lower(up) == cp) return up;
    }
    return cp;
}

// The plain letter under a Latin one with a mark (é -> e, ł -> l), else 0.
static inline char utf8Base(uint32_t cp) {
    static const char latin1[] = "aaaaaaaceeeeiiiidnooooo\0ouuuuytsaaaaaaaceeeeiiiidnooooo\0ouuuuyty";
    static const char extA[] = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkklllllll"
                               "lllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    if (cp < 0x80) return 0;
    if (cp >= 0xc0 && cp <= 0xff) return latin1[cp - 0xc0];
    if (cp >= 0x100 && cp <= 0x17f) return extA[cp - 0x100];
    if (cp == 0x218 || cp == 0x219) return 's';
    if (cp == 0x21a || cp == 0x21b) return 't';
    return 0;
}

// `in` with its first letter in lower (`upper`: upper) case. False if it doesn't fit.
static inline bool utf8CaseFirst(const char *in, bool upper, char *out, size_t size) {
    size_t n, len = strlen(in);
    if (!len) return size ? (out[0] = '\0', true) : false;
    uint32_t cp = utf8At(in, &n);
    char first[4];
    size_t m = cp == 0xfffd ? 0 : utf8Put(upper ? utf8Upper(cp) : utf8Lower(cp), first);
    if (!m) memcpy(first, in, m = n);
    if (m + (len - n) + 1 > size) return false;
    memmove(out + m, in + n, len - n + 1);
    memcpy(out, first, m);
    return true;
}
