#include "decide.h"
#include "corrector.h"
#include "dict.h"
#include "fixes.h"
#include "rules.h"
#include "utf8.h"

#include <ctype.h>
#include <string.h>
#include <stdio.h>

static bool isApostrophe(uint32_t cp) { return cp == '\'' || cp == UTF8_APOSTROPHE; }
static bool isWordChar(uint32_t cp) { return isApostrophe(cp) || utf8IsLetter(cp); }

static bool isBoundaryChar(uint32_t c) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') return true;
    if (isApostrophe(c)) return false; // apostrophes are word-internal, never a boundary
    if (c == '_') return false;  // underscores are identifier-internal, never a word boundary
    if (c >= 0x80) return c != 0xfffd && !utf8IsLetter(c); // "…", "»", a no-break space
    return ispunct((int)c) != 0;
}

bool contentIsEligible(uint32_t hint, uint32_t purpose) {
    if (purpose == TI3_CONTENT_PURPOSE_PASSWORD) return false;
    if (purpose == TI3_CONTENT_PURPOSE_PIN) return false;
    if (purpose == TI3_CONTENT_PURPOSE_TERMINAL) return false;
    if (hint & TI3_CONTENT_HINT_HIDDEN_TEXT) return false;
    if (hint & TI3_CONTENT_HINT_SENSITIVE_DATA) return false;
    return true;
}

bool contentIsProse(uint32_t hint, uint32_t purpose) {
    return contentIsEligible(hint, purpose) &&
           (purpose == TI3_CONTENT_PURPOSE_NORMAL || purpose == TI3_CONTENT_PURPOSE_ALPHA);
}

// Capitalizing the word after a period is narrower than correction: only
// prose fields, and not ones that asked for a case of their own (the
// app already applies uppercase/titlecase itself, and lowercase means
// "don't"). Not gated on the AUTO_CAPITALIZATION hint being set — Chromium
// sets it on plain textareas, but GTK/Qt fields generally don't.
static bool autoCapIsEligible(uint32_t hint, uint32_t purpose) {
    if (!contentIsProse(hint, purpose)) return false;
    if (hint & (TI3_CONTENT_HINT_LOWERCASE | TI3_CONTENT_HINT_UPPERCASE |
                TI3_CONTENT_HINT_TITLECASE)) return false;
    return true;
}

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

    // The token before the '.' may be an abbreviation.
    size_t end = i - 1, start = end;
    size_t letters = 0, n;
    for (uint32_t cp; start > 0 && (utf8IsLetter(cp = utf8Before(text, start, &n)) || cp == '.'); start -= n) letters++;
    if (letters == 0 || end - start > 24) return true;
    // A single letter is an initial ("H. pylori", "J. Smith"), not the end
    // of a sentence.
    if (letters == 1) return false;
    // "e.g. this" must leave "this" alone.
    char tok[32];
    size_t at = 0;
    for (size_t k = start; k < end; k += n) at += utf8Put(utf8Lower(utf8At(text + k, &n)), tok + at);
    tok[at] = '\0';
    return !rulesHas(RULE_ABBREVIATIONS, tok);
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
    // (Without a lexicon here, the pack that knows the words is asked.)
    if (boundary == '.' && wordLen <= 3 && dictHasLexicon()) {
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
    size_t boundaryLen, n;
    uint32_t boundary = utf8Before(text, cursor, &boundaryLen);
    if (!isBoundaryChar(boundary)) return false; // still mid-word — don't correct early

    // Walk back from just before the boundary to find the word it follows,
    // leaving quote apostrophes on either side out of it.
    size_t wordEnd = cursor - boundaryLen; // exclusive end
    while (wordEnd > 0 && isApostrophe(utf8Before(text, wordEnd, &n))) wordEnd -= n;
    size_t wordStart = wordEnd, letters = 0;
    while (wordStart > 0 && isWordChar(utf8Before(text, wordStart, &n))) wordStart -= n, letters++;
    while (wordStart < wordEnd && isApostrophe(utf8At(text + wordStart, &n))) wordStart += n, letters--;
    size_t wordLen = wordEnd - wordStart;
    size_t tailLen = cursor - wordEnd;
    if (wordLen < 1 || wordLen >= DECIDE_MAX_WORD || tailLen >= sizeof(out->tail)) return false;

    // A lone letter before '.' or ')' is an initial, abbreviation or list
    // marker ("i.e.", "J. Smith", "(i)"), not the pronoun the fixes table
    // would capitalize.
    if (letters == 1 && (boundary == '.' || boundary == ')')) return false;

    if (isCodeContext(text, wordStart, wordEnd, cursor, (unsigned char)text[cursor - boundaryLen])) return false;

    out->start = wordStart;
    out->len = wordLen;
    memcpy(out->word, text + wordStart, wordLen);
    out->word[wordLen] = '\0';
    memcpy(out->tail, text + wordEnd, tailLen);
    out->tail[tailLen] = '\0';
    return true;
}

// The dictionaries write "don't"; many apps and phones type "don’t".
// Copies `in` with every `from` as `to`; whether there was any.
static bool swapApostrophes(const char *in, const char *from, const char *to, char *out, size_t size) {
    size_t at = 0, fl = strlen(from), tl = strlen(to);
    bool any = false;
    while (*in && at + tl + 1 < size) {
        if (strncmp(in, from, fl) == 0) {
            memcpy(out + at, to, tl);
            at += tl;
            in += fl;
            any = true;
        } else {
            out[at++] = *in++;
        }
    }
    out[at] = '\0';
    return any;
}

static CheckFn g_check = NULL;

void decideSetCheck(CheckFn check) { g_check = check; }

size_t sentenceBefore(const char *text, size_t wordStart, char *out, size_t size) {
    size_t from = wordStart, n;
    for (size_t p = wordStart; wordStart - p < size; p -= n) {
        if (p == 0 || text[p - 1] == ' ' || text[p - 1] == '\t' || text[p - 1] == '\n' || text[p - 1] == '\r') {
            from = p;
            if (opensSentence(text, p)) break;
        }
        if (p == 0) break;
        utf8Before(text, p, &n);
    }
    memcpy(out, text + from, wordStart - from);
    out[wordStart - from] = '\0';
    return wordStart - from;
}

// The verdict on `typed`, by the pack's own code where it has some.
static void ask(const char *text, const CompletedWord *w, const char *typed, Verdict *v) {
    char before[CHECK_MAX_BEFORE + 1] = "";
    CheckRequest req = {.before = before, .word = typed, .after = w->tail, .sentenceStart = opensSentence(text, w->start)};
    // A word the person added is one, whatever the pack or its fixes know.
    v->known = true;
    v->count = 0;
    if (dictIsPersonal(typed)) return;
    if (!g_check) {
        correctorCheck(&req, v);
        return;
    }
    // A capital past the first letter was typed on purpose ("iPhone",
    // "NASA").
    size_t n;
    utf8At(typed, &n);
    for (size_t i = n; typed[i]; i += n) {
        if (utf8IsUpper(utf8At(typed + i, &n))) return;
    }
    sentenceBefore(text, w->start, before, sizeof(before));
    g_check(&req, v);
}

void decideWord(const char *text, const CompletedWord *w, uint32_t hint, uint32_t purpose, Decision *d) {
    memset(d, 0, sizeof(*d));
    char typed[DECIDE_MAX_WORD];
    const bool curly = swapApostrophes(w->word, "’", "'", typed, sizeof(typed));
    // Spelling first, keeping the case the user typed (see
    // analyzeTypedWord()); then capitalize it if it opens a new sentence.
    Verdict v;
    ask(text, w, typed, &v);
    size_t firstLen;
    const bool capital = utf8IsUpper(utf8At(typed, &firstLen));
    const bool guessed = !v.known && v.count > 0;
    d->spellingFixed = guessed && correctorConfident(v.suggestions[0].confidence, capital);
    for (int i = 0; guessed && i < v.count; ++i) {
        char *sug = v.suggestions[i].text, plain[SUGGESTION_MAX_WORD];
        if (strchr(sug, ' ')) d->runOn = true;
        if (!curly) continue;
        memcpy(plain, sug, sizeof(plain));
        swapApostrophes(plain, "'", "’", sug, SUGGESTION_MAX_WORD);
    }

    char corrected[DECIDE_MAX_WORD];
    snprintf(corrected, sizeof(corrected), "%s", d->spellingFixed ? v.suggestions[0].text : w->word);

    // Only capitalize an all-lowercase word — anything with a capital in it
    // already ("iPhone", "eBay", "NASA") was typed that way on purpose.
    bool allLower = true;
    for (size_t i = 0, n; corrected[i]; i += n) {
        if (utf8IsUpper(utf8At(corrected + i, &n))) { allLower = false; break; }
    }
    bool capitalize = allLower && autoCapIsEligible(hint, purpose) && followsPeriod(text, w->start);
    if (capitalize) utf8CaseFirst(corrected, true, corrected, sizeof(corrected));
    size_t correctedLen = strlen(corrected);
    memcpy(d->shown, corrected, correctedLen + 1);

    // Offers, each capitalized the same way as what's shown.
    if (guessed) {
        d->guessing = !d->spellingFixed;
        for (int i = d->spellingFixed ? 1 : 0; i < v.count && d->offerCount < DECIDE_MAX_OFFERS; ++i) {
            if (d->spellingFixed && d->offerCount == DECIDE_MAX_OFFERS - 1) break; // room for the undo
            char *offer = d->offers[d->offerCount++];
            snprintf(offer, DECIDE_MAX_WORD, "%s", v.suggestions[i].text);
            if (capitalize) utf8CaseFirst(offer, true, offer, DECIDE_MAX_WORD);
        }
        if (d->spellingFixed) {
            memcpy(d->offers[d->offerCount++], w->word, w->len + 1); // undo: back to what was typed
        }
        d->offerAdd = !d->runOn;
    } else if (w->len >= 3 && !v.known) {
        // Unknown, no guess: offer to add it — but only plain lowercase
        // words (a Capitalized one is likelier a name, never prompted for).
        // Where words are a-z only, "über" is another language's.
        bool plain = true;
        for (size_t i = 0, n; typed[i]; i += n) {
            uint32_t cp = utf8At(typed + i, &n);
            if (cp == '\'' ? i == 0 || !typed[i + 1] : utf8IsUpper(cp) || (cp >= 0x80 && rulesPlainLetters())) plain = false;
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
