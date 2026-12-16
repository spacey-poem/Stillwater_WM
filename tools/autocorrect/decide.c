#include "decide.h"
#include "corrector.h"
#include "dict.h"
#include "fixes.h"

#include <ctype.h>
#include <string.h>
#include <stdio.h>

static bool isWordChar(unsigned char c) {
    if (dictIsUtf8Mode() && c >= 0x80) return true;
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '\'';
}

static bool isBoundaryChar(unsigned char c) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') return true;
    if (c == '\'') return false; // apostrophes are word-internal, never a boundary
    if (c == '_') return false;  // underscores are identifier-internal, never an English boundary
    return ispunct(c) != 0;
}

bool contentIsEligible(uint32_t hint, uint32_t purpose) {
    if (purpose == TI3_CONTENT_PURPOSE_PASSWORD) return false;
    if (purpose == TI3_CONTENT_PURPOSE_PIN) return false;
    if (purpose == TI3_CONTENT_PURPOSE_TERMINAL) return false;
    if (hint & TI3_CONTENT_HINT_HIDDEN_TEXT) return false;
    if (hint & TI3_CONTENT_HINT_SENSITIVE_DATA) return false;
    return true;
}

// Capitalizing the word after a period is narrower than correction: only
// prose-like fields, and not ones that asked for a case of their own (the
// app already applies uppercase/titlecase itself, and lowercase means
// "don't"). Not gated on the AUTO_CAPITALIZATION hint being set — Chromium
// sets it on plain textareas, but GTK/Qt fields generally don't.
static bool autoCapIsEligible(uint32_t hint, uint32_t purpose) {
    if (purpose != TI3_CONTENT_PURPOSE_NORMAL && purpose != TI3_CONTENT_PURPOSE_ALPHA &&
        purpose != TI3_CONTENT_PURPOSE_NAME) return false;
    if (hint & (TI3_CONTENT_HINT_LOWERCASE | TI3_CONTENT_HINT_UPPERCASE |
                TI3_CONTENT_HINT_TITLECASE)) return false;
    return true;
}

// Abbreviations whose trailing '.' doesn't end a sentence ("e.g. this" must
// leave "this" alone). Compared lowercase, without the final '.'.
static const char *const kAbbreviations[] = {
    "e.g", "i.e", "etc", "vs", "mr", "mrs", "ms", "dr", "st", "jr", "sr",
    "approx", "incl", "cf", "fig",
};

// Whether the word starting at `wordStart` directly follows a sentence-
// ending '.' plus whitespace (so "example.com" and "3.14" don't count).
static bool followsPeriod(const char *text, size_t wordStart) {
    size_t i = wordStart;
    while (i > 0 && (text[i - 1] == ' ' || text[i - 1] == '\t')) i--;
    if (i == wordStart || i == 0) return false; // no whitespace, or nothing before it
    // Let closing quotes/brackets sit between the period and the space:
    // 'He said "no." then' / '(see above.) then'.
    while (i > 0 && (text[i - 1] == '"' || text[i - 1] == '\'' || text[i - 1] == ')')) i--;
    if (i == 0 || text[i - 1] != '.') return false;
    if (i >= 2 && text[i - 2] == '.') return false; // an ellipsis trails off, not a sentence end

    // Pull out the token before the '.' and check it against the
    // abbreviation list.
    size_t end = i - 1, start = end;
    while (start > 0 && (isalpha((unsigned char)text[start - 1]) || text[start - 1] == '.')) start--;
    size_t len = end - start;
    if (len == 0 || len > 8) return true;
    // A single letter is an initial ("H. pylori", "J. Smith"), not the end
    // of a sentence.
    if (len == 1) return false;
    char tok[9];
    for (size_t k = 0; k < len; ++k) tok[k] = (char)tolower((unsigned char)text[start + k]);
    tok[len] = '\0';
    for (size_t k = 0; k < sizeof(kAbbreviations) / sizeof(kAbbreviations[0]); ++k) {
        if (strcmp(tok, kAbbreviations[k]) == 0) return false;
    }
    return true;
}

// Whether the word at `wordStart` opens a sentence: after a sentence-ending
// period, or with only whitespace between it and the start of the field or
// a line break. Mid-sentence, a Capitalized unknown word is left alone as a
// probable name (see correctTypedWord()).
static bool opensSentence(const char *text, size_t wordStart) {
    size_t i = wordStart;
    while (i > 0 && (text[i - 1] == ' ' || text[i - 1] == '\t')) i--;
    if (i == 0 || text[i - 1] == '\n' || text[i - 1] == '\r') return true;
    if (text[i - 1] == '!' || text[i - 1] == '?') return true;
    return followsPeriod(text, wordStart);
}

static bool isCodeContext(const char *text, size_t wordStart, size_t wordEnd, size_t cursor, unsigned char boundary) {
    size_t wordLen = wordEnd - wordStart;

    // 1. Boundary characters that indicate code rather than English prose:
    // - '_' is an identifier separator (snake_case).
    // - '(', '[', '{' directly attached to a word without whitespace are function calls,
    //   indexing, or code blocks (e.g. func(), arr[], struct{).
    // - Math, bitwise, assignment, and comparison operators:
    //   '=', '<', '>', '+', '*', '/', '\\', '%', '^', '|', '&', '~'
    if (boundary == '_' || boundary == '(' || boundary == '[' || boundary == '{' ||
        boundary == '=' || boundary == '<' || boundary == '>' ||
        boundary == '+' || boundary == '*' || boundary == '/' || boundary == '\\' ||
        boundary == '%' || boundary == '^' || boundary == '|' || boundary == '&' || boundary == '~') {
        return true;
    }

    // 2. Preceding character checks (immediately before wordStart):
    if (wordStart > 0) {
        unsigned char prev = (unsigned char)text[wordStart - 1];
        // Part of snake_case or private identifier: _foo, bar_foo
        if (prev == '_') return true;
        // Member access without whitespace: obj.prop, file.ext, site.com
        if (prev == '.') return true;
        // Paths or URLs: /path, C:\path
        if (prev == '/' || prev == '\\') return true;
        // Variables, sigils, decorators, directives: $var, @dec, #def
        if (prev == '$' || prev == '@' || prev == '#') return true;
        // Attached to numbers: 32bit, v2var
        if (isdigit(prev)) return true;
        // Scope resolution or C++ namespace: std::vector
        if (wordStart >= 2 && prev == ':' && text[wordStart - 2] == ':') return true;
        // Arrow operator: ptr->val
        if (wordStart >= 2 && prev == '>' && text[wordStart - 2] == '-') return true;
    }

    // 3. Short tokens before '.' (e.g. obj., fn., ctx., buf., len.):
    // An unknown 2-3 letter token directly followed by '.' is code or abbreviation.
    if (boundary == '.' && wordLen <= 3) {
        char temp[4];
        memcpy(temp, text + wordStart, wordLen);
        temp[wordLen] = '\0';
        if (!dictIsWord(temp) && !fixesLookup(temp)) return true;
    }

    // 4. Markdown backtick checks:
    // A. Inline code: check if cursor is inside `...` on the current line
    size_t lineStart = cursor;
    while (lineStart > 0 && text[lineStart - 1] != '\n' && text[lineStart - 1] != '\r') lineStart--;
    int backticksOnLine = 0;
    for (size_t i = lineStart; i < cursor; ++i) {
        if (text[i] == '`') backticksOnLine++;
    }
    if ((backticksOnLine % 2) != 0) return true;

    // B. Fenced code block: check if cursor is inside ``` ... ``` across the buffer
    int fences = 0;
    for (size_t i = 0; i + 2 < cursor; ++i) {
        if (text[i] == '`' && text[i + 1] == '`' && text[i + 2] == '`') {
            fences++;
            i += 2;
        }
    }
    if ((fences % 2) != 0) return true;

    // 5. Code line heuristics:
    // If the line starts with a tab or 4 spaces, or contains code operators/comments:
    if (lineStart < wordStart) {
        if (text[lineStart] == '\t') return true;
        if (lineStart + 4 <= wordStart &&
            text[lineStart] == ' ' && text[lineStart + 1] == ' ' &&
            text[lineStart + 2] == ' ' && text[lineStart + 3] == ' ') {
            return true;
        }
        for (size_t i = lineStart; i + 1 < wordStart; ++i) {
            if ((text[i] == '/' && text[i + 1] == '/') ||
                (text[i] == '/' && text[i + 1] == '*') ||
                (text[i] == '-' && text[i + 1] == '>') ||
                (text[i] == '=' && text[i + 1] == '>') ||
                (text[i] == ':' && text[i + 1] == ':') ||
                (text[i] == '=' && text[i + 1] == '=') ||
                (text[i] == '!' && text[i + 1] == '=') ||
                (text[i] == '<' && text[i + 1] == '=') ||
                (text[i] == '>' && text[i + 1] == '=') ||
                (text[i] == '+' && text[i + 1] == '=') ||
                (text[i] == '-' && text[i + 1] == '=') ||
                text[i] == '{' || text[i] == '}') {
                return true;
            }
        }
    }

    return false;
}

bool findCompletedWord(const char *text, size_t cursor, CompletedWord *out) {
    if (cursor == 0) return false;
    unsigned char boundary = (unsigned char)text[cursor - 1];
    if (!isBoundaryChar(boundary)) return false; // still mid-word — don't correct early

    // Boundary char is 1 byte for every character isBoundaryChar() accepts
    // (space/tab/newline/CR, and ispunct()'s ASCII punctuation set) — walk
    // back from just before it to find the word it follows, leaving quote
    // apostrophes on either side out of it.
    size_t wordEnd = cursor - 1; // exclusive end
    while (wordEnd > 0 && text[wordEnd - 1] == '\'') wordEnd--;
    size_t wordStart = wordEnd;
    while (wordStart > 0 && isWordChar((unsigned char)text[wordStart - 1])) wordStart--;
    while (wordStart < wordEnd && text[wordStart] == '\'') wordStart++;
    size_t wordLen = wordEnd - wordStart;
    size_t tailLen = cursor - wordEnd;
    if (wordLen < 1 || wordLen >= DECIDE_MAX_WORD || tailLen >= sizeof(out->tail)) return false;

    // A lone letter before '.' or ')' is an initial, abbreviation or list
    // marker ("i.e.", "J. Smith", "(i)"), not the pronoun the fixes table
    // would capitalize.
    if (wordLen == 1 && (boundary == '.' || boundary == ')')) return false;

    if (isCodeContext(text, wordStart, wordEnd, cursor, boundary)) return false;

    out->start = wordStart;
    out->len = wordLen;
    memcpy(out->word, text + wordStart, wordLen);
    out->word[wordLen] = '\0';
    memcpy(out->tail, text + wordEnd, tailLen);
    out->tail[tailLen] = '\0';
    return true;
}

void decideWord(const char *text, const CompletedWord *w, uint32_t hint, uint32_t purpose, Decision *d) {
    memset(d, 0, sizeof(*d));
    // Spelling first, keeping the case the user typed (see
    // correctTypedWord()); then capitalize it if it opens a new sentence.
    Suggestions sug;
    bool analyzed = analyzeTypedWord(w->word, opensSentence(text, w->start), &sug);
    d->spellingFixed = analyzed && sug.changed;

    char corrected[DECIDE_MAX_WORD];
    if (d->spellingFixed) {
        snprintf(corrected, sizeof(corrected), "%s", sug.words[0]);
    } else {
        memcpy(corrected, w->word, w->len + 1);
    }
    size_t correctedLen = strlen(corrected);

    // Only capitalize an all-lowercase word — anything with a capital in it
    // already ("iPhone", "eBay", "NASA") was typed that way on purpose.
    bool allLower = true;
    for (size_t i = 0; i < correctedLen; ++i) {
        if (isupper((unsigned char)corrected[i])) { allLower = false; break; }
    }
    bool capitalize = allLower && autoCapIsEligible(hint, purpose) && followsPeriod(text, w->start);
    if (capitalize) corrected[0] = (char)toupper((unsigned char)corrected[0]);
    memcpy(d->shown, corrected, correctedLen + 1);

    // Offers, each capitalized the same way as what's shown.
    if (analyzed) {
        d->guessing = !d->spellingFixed;
        for (int i = d->spellingFixed ? 1 : 0; i < sug.count && d->offerCount < DECIDE_MAX_OFFERS; ++i) {
            if (d->spellingFixed && d->offerCount == DECIDE_MAX_OFFERS - 1) break; // room for the undo
            snprintf(d->offers[d->offerCount], DECIDE_MAX_WORD, "%s", sug.words[i]);
            if (capitalize) d->offers[d->offerCount][0] = (char)toupper((unsigned char)d->offers[d->offerCount][0]);
            d->offerCount++;
        }
        if (d->spellingFixed) {
            memcpy(d->offers[d->offerCount++], w->word, w->len + 1); // undo: back to what was typed
        }
        d->runOn = sug.runOn;
        d->offerAdd = !sug.runOn;
    } else if (w->len >= 3 && !dictIsWord(w->word)) {
        // Unknown, no guess: offer to add it — but only plain lowercase
        // words (a Capitalized one is likelier a name, never prompted for).
        bool plain = true;
        for (size_t i = 0; i < w->len; ++i) {
            char c = w->word[i];
            if (!((c >= 'a' && c <= 'z') || (c == '\'' && i > 0 && i + 1 < w->len))) plain = false;
        }
        d->offerAdd = plain;
    }

    if (correctedLen == w->len && memcmp(corrected, w->word, w->len) == 0) return;
    size_t tailLen = strlen(w->tail);
    if (correctedLen + tailLen + 1 > sizeof(d->replacement)) return;

    // "<corrected><tail>", to replace "<word><tail>".
    memcpy(d->replacement, corrected, correctedLen);
    memcpy(d->replacement + correctedLen, w->tail, tailLen + 1);
    d->replace = true;
}

bool decideCorrection(const char *text, const CompletedWord *w, uint32_t hint, uint32_t purpose,
                      char *replacement, size_t replacementSize, bool *spellingFixed) {
    Decision d;
    decideWord(text, w, hint, purpose, &d);
    *spellingFixed = d.spellingFixed;
    if (!d.replace || strlen(d.replacement) + 1 > replacementSize) return false;
    memcpy(replacement, d.replacement, strlen(d.replacement) + 1);
    return true;
}
