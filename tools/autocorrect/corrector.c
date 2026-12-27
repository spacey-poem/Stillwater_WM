#include "corrector.h"
#include "dict.h"
#include "fixes.h"
#include "rules.h"
#include "utf8.h"

#include <string.h>
#include <stdint.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

// Words longer than this are left alone — anything this long typed as a
// single "word" is more likely a run-on/paste/URL fragment than a typo.
#define MAX_WORD_LEN 24
// ...but two words run together may be longer ("laparoscopicresection").
#define MAX_SPLIT_LEN 40
// Candidates can be at most this many letters longer/shorter than the
// typed word (each length change is at least one insert/delete).
#define MAX_LEN_DIFF 3
// The cheapest edit between two letters — the lower bound the histogram
// prefilter multiplies by.
#define MIN_LETTER_EDIT 0.5f

// Tuned with eval/tune.py (dev: spell-testset1 + wikipedia; testset2 held
// out). The score plateaus for margin 3-4; 3 keeps more fixes.
CorrectorParams g_correctorParams = {
    .channelWeight = 7.25f,
    .margin = 3.0f,
    .maxCostShort = 0.7f,
    .maxCostMedium = 1.3f,
    .maxCostLong = 2.0f,
    .firstLetterCost = 0.6f,
    // A neighbouring key in place of the first letter is a slip like any
    // other ("rhe", "qas"): 0.6 + 0.05 still fits 3-letter words under
    // maxCostShort. From eval/ac-eval: also ~6% fewer big.txt false
    // changes; misspelling-set fixes within ~1 point.
    .firstLetterSlipCost = 0.05f,
    .minLength = 3,
    .useFixes = 1,
    .scoreSentenceStartCapitals = 1,
    // From eval/sentence-eval: names opening a sentence ("Sami" -> "Same")
    // were most false changes; +3 cut them ~60% on the held-out split for
    // ~1 point fewer fixes.
    .sentenceStartMargin = 3.0f,
    .splitCost = 0.6f,
    .spaceSlipCost = 0.8f,
    .splitMinLogProb = -16.0f,
};

// --- edit costs -------------------------------------------------------

// Physical QWERTY key centres (row-staggered like a real keyboard); two
// keys are neighbours if their centres are within 1.3 key widths. A key's
// lower-left neighbour (W over A, E over S) sits exactly 1.25 away, so the
// limit must clear that — the eval's slip generator uses the same 1.3.
static bool g_adjacent[26][26];
static bool g_adjacentReady = false;
static char g_soundAlike[16][2];
static size_t g_soundAlikeCount = 0;
static bool g_soundAlikeCustom = false;
// The keys over the space bar, hit instead of it (see addSplits()).
#define ABOVE_SPACE "xcvbnm"
static char g_aboveSpace[16] = ABOVE_SPACE;

static void initAdjacencyFromRows(const char *const *rows, const float *offsets, int nrows) {
    float x[26] = {0}, y[26] = {0};
    bool have[26] = {false};
    for (int r = 0; r < nrows; ++r) {
        for (int c = 0; rows[r][c]; ++c) {
            unsigned char ch = (unsigned char)rows[r][c];
            if (ch >= 'a' && ch <= 'z') {
                int k = ch - 'a';
                x[k] = offsets[r] + (float)c;
                y[k] = (float)r;
                have[k] = true;
            }
        }
    }
    for (int a = 0; a < 26; ++a) {
        for (int b = 0; b < 26; ++b) {
            if (!have[a] || !have[b] || a == b) { g_adjacent[a][b] = false; continue; }
            float dx = x[a] - x[b], dy = y[a] - y[b];
            g_adjacent[a][b] = dx * dx + dy * dy < 1.3f * 1.3f;
        }
    }
    g_adjacentReady = true;
}

static void initAdjacency(void) {
    static const char *const rows[] = { "qwertyuiop", "asdfghjkl", "zxcvbnm" };
    static const float offsets[] = { 0.0f, 0.25f, 0.75f };
    initAdjacencyFromRows(rows, offsets, 3);
}

void correctorSetKeyboard(const char *jsonPath) {
    g_adjacentReady = false;
    g_soundAlikeCustom = false;
    g_soundAlikeCount = 0;
    snprintf(g_aboveSpace, sizeof(g_aboveSpace), "%s", ABOVE_SPACE);
    if (!jsonPath || !*jsonPath) {
        initAdjacency();
        return;
    }
    FILE *f = fopen(jsonPath, "r");
    if (!f) {
        initAdjacency();
        return;
    }
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';

    char rowBuf[4][64] = {{0}};
    const char *rows[4] = {0};
    float offsets[4] = {0.0f, 0.25f, 0.75f, 0.0f};
    int nrows = 0;
    const char *rp = strstr(buf, "\"rows\"");
    if (rp) {
        const char *lb = strchr(rp, '[');
        const char *rb = lb ? strchr(lb, ']') : NULL;
        if (lb && rb) {
            const char *q = lb + 1;
            while (q < rb && nrows < 4) {
                const char *q1 = strchr(q, '"');
                if (!q1 || q1 >= rb) break;
                const char *q2 = strchr(q1 + 1, '"');
                if (!q2 || q2 >= rb) break;
                size_t len = (size_t)(q2 - (q1 + 1));
                if (len >= sizeof(rowBuf[0])) len = sizeof(rowBuf[0]) - 1;
                memcpy(rowBuf[nrows], q1 + 1, len);
                rowBuf[nrows][len] = '\0';
                rows[nrows] = rowBuf[nrows];
                nrows++;
                q = q2 + 1;
            }
        }
    }
    const char *op = strstr(buf, "\"offsets\"");
    if (op) {
        const char *lb = strchr(op, '[');
        const char *rb = lb ? strchr(lb, ']') : NULL;
        if (lb && rb) {
            const char *p = lb + 1;
            for (int i = 0; i < 4 && p < rb; ++i) {
                char *end = NULL;
                float v = strtof(p, &end);
                if (end == p) break;
                offsets[i] = v;
                p = end;
                while (p < rb && (*p == ',' || *p == ' ' || *p == '\t')) p++;
            }
        }
    }
    const char *sp = strstr(buf, "\"soundAlike\"");
    if (sp) {
        g_soundAlikeCustom = true;
        const char *lb = strchr(sp, '[');
        const char *rb = lb ? strchr(lb, ']') : NULL;
        if (lb && rb) {
            const char *q = lb + 1;
            while (q < rb && g_soundAlikeCount < 16) {
                const char *q1 = strchr(q, '"');
                if (!q1 || q1 >= rb) break;
                const char *q2 = strchr(q1 + 1, '"');
                if (!q2 || q2 >= rb) break;
                if (q2 - (q1 + 1) == 2) {
                    g_soundAlike[g_soundAlikeCount][0] = q1[1];
                    g_soundAlike[g_soundAlikeCount][1] = q1[2];
                    g_soundAlikeCount++;
                }
                q = q2 + 1;
            }
        }
    }
    const char *ap = strstr(buf, "\"aboveSpace\"");
    const char *a1 = ap ? strchr(ap + strlen("\"aboveSpace\""), '"') : NULL;
    const char *a2 = a1 ? strchr(a1 + 1, '"') : NULL;
    if (a2 && (size_t)(a2 - a1) <= sizeof(g_aboveSpace)) {
        snprintf(g_aboveSpace, sizeof(g_aboveSpace), "%.*s", (int)(a2 - a1 - 1), a1 + 1);
    }
    if (nrows > 0) initAdjacencyFromRows(rows, offsets, nrows);
    else initAdjacency();
}

static bool isVowel(char c) {
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u';
}

static bool areNeighbours(char a, char b) {
    if (a < 'a' || a > 'z' || b < 'a' || b > 'z') return false;
    return g_adjacent[a - 'a'][b - 'a'];
}

// Letter pairs that stand in for each other by sound rather than by
// position ("definate", "reciept" are handled by vowels; these cover the
// consonants).
static bool soundAlike(char a, char b) {
    if (g_soundAlikeCustom) {
        for (size_t i = 0; i < g_soundAlikeCount; ++i) {
            if ((a == g_soundAlike[i][0] && b == g_soundAlike[i][1]) ||
                (a == g_soundAlike[i][1] && b == g_soundAlike[i][0])) return true;
        }
        return false;
    }
    static const char *const pairs[] = { "ck", "cs", "sz", "iy", "fv", "gj" };
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); ++i) {
        if ((a == pairs[i][0] && b == pairs[i][1]) || (a == pairs[i][1] && b == pairs[i][0])) return true;
    }
    return false;
}

// The same letter but for its mark: é typed as e.
#define ACCENT_COST 0.3f

// The intended letter `want` came out as `got`.
static float substituteCost(char want, char got) {
    if (want == got) return 0.0f;
    want = dictBase(want);
    got = dictBase(got);
    if (want == got) return ACCENT_COST;
    if (areNeighbours(want, got)) return 0.6f;
    if (isVowel(want) && isVowel(got)) return 0.7f;
    if (soundAlike(want, got)) return 0.8f;
    return 1.0f;
}

// typed[k] is an extra letter that isn't in the intended word.
static float insertCost(const char *typed, size_t n, size_t k) {
    char c = typed[k];
    if (c == '\'') return 0.5f;
    if ((k > 0 && typed[k - 1] == c) || (k + 1 < n && typed[k + 1] == c)) return 0.5f; // "untill"
    if ((k > 0 && areNeighbours(typed[k - 1], c)) || (k + 1 < n && areNeighbours(typed[k + 1], c))) {
        return 0.7f; // brushed the next key: "thje"
    }
    return 1.0f;
}

// want[k] from the intended word was left out.
static float deleteCost(const char *want, size_t m, size_t k) {
    char c = want[k];
    if (c == '\'') return 0.3f; // "dont"
    if ((k > 0 && want[k - 1] == c) || (k + 1 < m && want[k + 1] == c)) return 0.5f; // "ocasion"
    if (isVowel(dictBase(c))) return 0.8f;
    return 1.0f;
}

#define TRANSPOSE_COST 0.6f

// Weighted optimal-string-alignment distance from intended word `want`
// (length m) to `typed` (length n). Returns > cap as soon as every
// alignment is known to exceed `cap`.
static float editCost(const char *typed, size_t n, const float *insCosts,
                      const char *want, size_t m, float cap, float firstLetterCost,
                      float firstLetterSlipCost) {
    float d[MAX_WORD_LEN + 1][MAX_WORD_LEN + MAX_LEN_DIFF + 1];

    d[0][0] = 0.0f;
    for (size_t j = 1; j <= m; ++j) {
        d[0][j] = d[0][j - 1] + deleteCost(want, m, j - 1) + (j == 1 ? firstLetterCost : 0.0f);
    }
    for (size_t i = 1; i <= n; ++i) {
        float first = (i == 1) ? firstLetterCost : 0.0f;
        d[i][0] = d[i - 1][0] + insCosts[i - 1] + first;
        float rowMin = d[i][0];
        for (size_t j = 1; j <= m; ++j) {
            float edgeCost = (i == 1 || j == 1) ? firstLetterCost : 0.0f;
            float sub = substituteCost(want[j - 1], typed[i - 1]);
            if (sub > 0.0f && i == 1 && j == 1 && areNeighbours(want[0], typed[0])) {
                edgeCost = firstLetterSlipCost; // a slip, not a wrong first letter
            }
            if (sub == ACCENT_COST) edgeCost = 0.0f; // the right letter
            float best = d[i - 1][j - 1] + sub + (sub > 0.0f ? edgeCost : 0.0f);
            float ins = d[i - 1][j] + insCosts[i - 1] + first;
            if (ins < best) best = ins;
            float del = d[i][j - 1] + deleteCost(want, m, j - 1) + (j == 1 ? firstLetterCost : 0.0f);
            if (del < best) best = del;
            if (i > 1 && j > 1 && typed[i - 1] == want[j - 2] && typed[i - 2] == want[j - 1] &&
                typed[i - 1] != typed[i - 2]) {
                float tr = d[i - 2][j - 2] + TRANSPOSE_COST + (i == 2 ? firstLetterCost : 0.0f);
                if (tr < best) best = tr;
            }
            d[i][j] = best;
            if (best < rowMin) rowMin = best;
        }
        if (rowMin > cap) return cap + 1.0f;
    }
    return d[n][m];
}

// --- search -----------------------------------------------------------

static float maxCostFor(size_t len) {
    const CorrectorParams *p = &g_correctorParams;
    if (len <= 3) return p->maxCostShort;
    if (len <= 5) return p->maxCostMedium;
    return p->maxCostLong;
}

// Scores every lexicon word near `typed` (lowercase) and keeps the best
// `max` as dictionary indices with their scores (and costs, if asked), best
// first (the word itself too). Returns how many were kept; 0 if `typed`
// isn't plain.
static int rankCandidates(const char *typed, int *idxOut, float *scoreOut, float *costOut, int max) {
    const CorrectorParams *p = &g_correctorParams;
    char word[MAX_WORD_LEN + 1]; // its key: a byte a letter
    size_t n = dictEncode(typed, word, sizeof(word));
    if (n < (size_t)p->minLength) return 0;
    if (!g_adjacentReady) initAdjacency();

    uint8_t hist[DICT_HIST_SIZE] = {0};
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)dictBase(word[i]);
        if (c == '\'') hist[26]++;
        else if (c >= 'a' && c <= 'z') hist[c - 'a']++;
        else if (c >= 0x80) hist[c % 26]++;
        else return 0; // not a plain lowercase word
    }
    float insCosts[MAX_WORD_LEN];
    for (size_t i = 0; i < n; ++i) insCosts[i] = insertCost(word, n, i);

    float cap = maxCostFor(n);
    int count = 0;

    size_t minLen = n > MAX_LEN_DIFF ? n - MAX_LEN_DIFF : 1;
    for (size_t len = minLen; len <= n + MAX_LEN_DIFF; ++len) {
        if ((float)(len > n ? len - n : n - len) * MIN_LETTER_EDIT > cap) continue;
        int begin, end;
        dictLengthRange(len, &begin, &end);
        for (int idx = begin; idx < end; ++idx) {
            // Histogram prefilter: letters one side has and the other
            // lacks each need at least one edit to account for.
            const uint8_t *h = dictHistogram(idx);
            int extra = 0, missing = 0;
            for (int k = 0; k < 26; ++k) {
                int diff = (int)hist[k] - (int)h[k];
                if (diff > 0) extra += diff; else missing -= diff;
            }
            if ((float)(extra > missing ? extra : missing) * MIN_LETTER_EDIT > cap) continue;

            float cost = editCost(word, n, insCosts, dictKey(idx), len, cap, p->firstLetterCost,
                                  p->firstLetterSlipCost);
            if (cost > cap) continue;
            float score = dictLogProb(idx) - p->channelWeight * cost;
            // Insert into the sorted top-`max`.
            if (count == max && score <= scoreOut[max - 1]) continue;
            int at = count < max ? count++ : max - 1;
            while (at > 0 && scoreOut[at - 1] < score) {
                scoreOut[at] = scoreOut[at - 1];
                idxOut[at] = idxOut[at - 1];
                if (costOut) costOut[at] = costOut[at - 1];
                at--;
            }
            scoreOut[at] = score;
            idxOut[at] = idx;
            if (costOut) costOut[at] = cost;
        }
    }
    return count;
}

// How sure `score` is against `other`, both in nats: near 1 far ahead of it,
// 1/2 level with it.
static double confidenceOver(float score, float other) {
    return 1.0 / (1.0 + exp((double)(other - score)));
}

bool correctorConfident(double confidence, bool capitalized) {
    float margin = g_correctorParams.margin;
    if (capitalized) margin += g_correctorParams.sentenceStartMargin;
    return confidence >= confidenceOver(margin, 0.0f);
}

int correctorNearest(const char *word, NearWord *out, int max) {
    int idx[CORRECTOR_MAX_NEAREST + 2];
    float score[CORRECTOR_MAX_NEAREST + 2], cost[CORRECTOR_MAX_NEAREST + 2];
    if (max > CORRECTOR_MAX_NEAREST) max = CORRECTOR_MAX_NEAREST;
    if (max < 1) return 0;
    // Two more than asked for: the word itself, and what the first is measured against.
    int found = rankCandidates(word, idx, score, cost, max + 2), count = 0;
    for (int i = 0; i < found; ++i) {
        if (strcmp(dictWord(idx[i]), word) == 0) continue;
        idx[count] = idx[i], score[count] = score[i], cost[count++] = cost[i];
    }
    for (int i = 0; i < count && i < max; ++i) {
        out[i].word = dictWord(idx[i]);
        out[i].logProb = dictLogProb(idx[i]);
        out[i].cost = cost[i];
        out[i].confidence = i ? confidenceOver(score[i], score[0]) : count > 1 ? confidenceOver(score[0], score[1]) : 1.0;
    }
    return count < max ? count : max;
}

bool correctWord(const char *word, char *out, size_t outSize) {
    int idx[2];
    float score[2];
    int count = dictIsWord(word) ? 0 : rankCandidates(word, idx, score, NULL, 2); // a real word: nothing to fix
    if (count == 0) return false;
    if (count == 2 && score[0] - score[1] < g_correctorParams.margin) return false; // too close to call
    const char *best = dictWord(idx[0]);
    size_t len = strlen(best);
    if (len + 1 > outSize) return false;
    memcpy(out, best, len + 1);
    return true;
}

// --- missed spaces -------------------------------------------------------

typedef struct {
    char text[SUGGESTION_MAX_WORD];
    float score;
} Candidate;

// Inserts into `list` (sorted, best first, at most `max`); returns the new count.
static int addCandidate(Candidate *list, int count, int max, const char *text, float score) {
    if (count == max && score <= list[max - 1].score) return count;
    int at = count < max ? count++ : max - 1;
    while (at > 0 && list[at - 1].score < score) {
        list[at] = list[at - 1];
        at--;
    }
    snprintf(list[at].text, sizeof(list[at].text), "%s", text);
    list[at].score = score;
    return count;
}

static size_t countLetters(const char *s, size_t len) {
    size_t letters = 0;
    for (size_t i = 0, n; i < len; i += n, ++letters) utf8At(s + i, &n);
    return letters;
}

// One half of a split: its log probability in *logProb and how it's
// written in `out`, or false if it can't stand as a word of its own.
// `nameOk`: the half may be a name ("Tomsaid" typed capitalized).
static bool splitHalf(const char *text, size_t len, bool first, bool nameOk, float *logProb, char *out, size_t outSize) {
    if (len == 0 || text[0] == '\'' || text[len - 1] == '\'') return false;
    char half[MAX_SPLIT_LEN + 1], key[MAX_SPLIT_LEN + 1];
    memcpy(half, text, len);
    half[len] = '\0';
    // A lexicon has many short "words" ("re", "ll", "s", "t": subtitle
    // tokenizers split "you're"), and a rare short half is a bad sign anyway
    // ("ac" + "cross" for "accross"). An unknown word that starts with a
    // prefix or ends in a suffix is far likelier a compound ("intranodal",
    // "imageless").
    const size_t letters = countLetters(half, len);
    if (letters <= 2 && !rulesHas(RULE_SPLIT_SHORT, half)) return false;
    if (rulesHas(first ? RULE_SPLIT_PREFIXES : RULE_SPLIT_SUFFIXES, half)) return false;
    int idx = dictEncode(half, key, sizeof(key)) ? dictFind(key) : -1;
    if (idx < 0) return false;
    *logProb = dictLogProb(idx);
    if (letters > 2 && *logProb < g_correctorParams.splitMinLogProb) return false;
    const char *fix = letters == 1 ? fixesLookup(half) : NULL; // "i"
    if (fix) {
        snprintf(out, outSize, "%s", fix);
        return true;
    }
    // A name typed in lowercase inside a run-on is far likelier part of a
    // compound ("downstaging" is not "Dow staging").
    if (!nameOk && strcmp(dictWord(idx), half) != 0) return false;
    snprintf(out, outSize, "%s", dictWord(idx));
    return true;
}

// Adds every reading of lowercase `word` as two words to `list`: split
// between two letters (a missed space), or with one letter that sits
// above the space bar dropped (hit instead of it). `capitalized`: it was
// typed with a capital, so the first word may be a name.
static int addSplits(const char *word, size_t n, bool capitalized, Candidate *list, int count, int max) {
    const CorrectorParams *p = &g_correctorParams;
    if (!rulesSplit()) return count;
    for (size_t i = 0, len; i < n; i += len) {
        uint32_t cp = utf8At(word + i, &len);
        if (cp != '\'' && (!utf8IsLetter(cp) || (cp >= 0x80 && rulesPlainLetters()))) return count;
    }
    const size_t letters = countLetters(word, n);
    size_t k, before = 1, len; // the first word's bytes and letters
    for (utf8At(word, &k); k < n; utf8At(word + k, &len), k += len, ++before) {
        for (int slip = 0; slip < 2; ++slip) {
            size_t rest = k + (size_t)slip; // where the second word starts
            // A slip needs a word of 2+ letters on each side ("imageless"
            // is not "I ageless"), and the slipped letter mustn't finish a
            // prefix ("nonradiation" is not "no radiation").
            if (slip) {
                if (before < 2 || before + 3 > letters || !strchr(g_aboveSpace, word[k])) continue;
                char withSlip[SUGGESTION_MAX_WORD];
                snprintf(withSlip, sizeof(withSlip), "%.*s", (int)(k + 1), word);
                if (rulesHas(RULE_SPLIT_PREFIXES, withSlip)) continue;
            }
            float lpA, lpB;
            char a[SUGGESTION_MAX_WORD], b[SUGGESTION_MAX_WORD];
            if (!splitHalf(word, k, true, capitalized, &lpA, a, sizeof(a))) break; // the slip reading shares it
            if (!splitHalf(word + rest, n - rest, false, false, &lpB, b, sizeof(b))) continue;
            // Words that also make closed compounds ("overfitting",
            // "photoacoustic"): only before a function word ("overthe").
            char head[SUGGESTION_MAX_WORD];
            snprintf(head, sizeof(head), "%.*s", (int)k, word);
            if (rulesHas(RULE_SPLIT_HEADS, head) && !rulesHas(RULE_SPLIT_FUNCTION, word + rest)) continue;
            char both[SUGGESTION_MAX_WORD];
            if (snprintf(both, sizeof(both), "%s %s", a, b) >= (int)sizeof(both)) continue;
            float cost = slip ? p->spaceSlipCost : p->splitCost;
            count = addCandidate(list, count, max, both, lpA + lpB - p->channelWeight * cost);
        }
    }
    return count;
}

// --- case handling ------------------------------------------------------

typedef enum { CASE_LOWER, CASE_TITLE, CASE_UPPER } CasePattern;

static CasePattern detectCase(const char *w, size_t len) {
    bool firstUpper = isupper((unsigned char)w[0]) != 0;
    bool restLower = true, restUpperOrNonAlpha = true;
    for (size_t i = 1; i < len; ++i) {
        unsigned char c = (unsigned char)w[i];
        if (isalpha(c)) {
            if (islower(c)) restUpperOrNonAlpha = false;
            else restLower = false;
        }
    }
    if (firstUpper && restUpperOrNonAlpha && len > 1) {
        bool anyLowerAtAll = false;
        for (size_t i = 0; i < len; ++i) if (islower((unsigned char)w[i])) anyLowerAtAll = true;
        if (!anyLowerAtAll) return CASE_UPPER;
    }
    if (firstUpper && restLower) return CASE_TITLE;
    return CASE_LOWER;
}

static void applyCase(char *w, size_t len, CasePattern pat) {
    if (pat == CASE_UPPER) {
        for (size_t i = 0; i < len; ++i) w[i] = (char)toupper((unsigned char)w[i]);
    } else if (pat == CASE_TITLE) {
        utf8CaseFirst(w, true, w, SUGGESTION_MAX_WORD);
    }
}

static void copyWord(char *dst, const char *src) {
    size_t len = strlen(src);
    if (len >= SUGGESTION_MAX_WORD) len = SUGGESTION_MAX_WORD - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

bool analyzeTypedWord(const char *original, bool sentenceStart, Suggestions *s) {
    s->changed = false;
    s->count = 0;
    s->runOn = false;
    size_t len = strlen(original);
    if (len < 1 || len > MAX_SPLIT_LEN) return false;
    size_t firstLen;
    const bool capital = utf8IsUpper(utf8At(original, &firstLen));
    for (size_t i = firstLen, n; i < len; i += n) {
        if (utf8IsUpper(utf8At(original + i, &n))) return false;
    }
    CasePattern casePattern = capital && firstLen > 1 ? CASE_TITLE : detectCase(original, len);

    char lower[MAX_SPLIT_LEN + 1]; // only the first letter can be a capital
    if (!utf8CaseFirst(original, false, lower, sizeof(lower))) return false;

    // Known fixes first: unambiguous, so no sentence-position or
    // real-word check ("i" is a word to hunspell; "Dont" mid-sentence is
    // still "Don't"), and nothing else to offer.
    const char *fix = g_correctorParams.useFixes ? fixesLookup(lower) : NULL;
    if (fix) {
        copyWord(s->words[0], fix);
        applyCase(s->words[0], strlen(s->words[0]), casePattern);
        if (strcmp(s->words[0], original) == 0) return false;
        s->changed = true;
        s->count = 1;
        s->confidence[0] = 1.0;
        s->runOn = strchr(fix, ' ') != NULL; // "alot" -> "a lot"
        return true;
    }

    if (len < 2) return false;
    if (capital && !rulesCorrectCapitalized() &&
        (!sentenceStart || !g_correctorParams.scoreSentenceStartCapitals)) return false;
    if (dictIsWord(original)) return false;

    // Single words and two-word readings, ranked together.
    int idx[MAX_SUGGESTIONS];
    float score[MAX_SUGGESTIONS];
    int found = rankCandidates(lower, idx, score, NULL, MAX_SUGGESTIONS);
    Candidate cands[MAX_SUGGESTIONS];
    int count = 0;
    for (int i = 0; i < found; ++i) count = addCandidate(cands, count, MAX_SUGGESTIONS, dictWord(idx[i]), score[i]);
    count = addSplits(lower, len, capital, cands, count, MAX_SUGGESTIONS);
    if (count == 0) return false;

    // Correct only on a clear win. A Capitalized word opening a sentence
    // may well be a name the dictionary doesn't know ("Sami"), so it needs
    // a clearer one.
    for (int i = 0; i < count; ++i) {
        s->confidence[i] = i ? confidenceOver(cands[i].score, cands[0].score)
                         : count > 1 ? confidenceOver(cands[0].score, cands[1].score) : 1.0;
        copyWord(s->words[i], cands[i].text);
        applyCase(s->words[i], strlen(s->words[i]), casePattern);
        if (strchr(s->words[i], ' ')) s->runOn = true;
    }
    s->count = count;
    s->changed = correctorConfident(s->confidence[0], capital);
    return true;
}

void correctorCheck(const CheckRequest *req, Verdict *v) {
    Suggestions s;
    v->count = 0;
    v->known = !analyzeTypedWord(req->word, req->sentenceStart, &s);
    if (v->known) {
        v->known = dictIsWord(req->word);
        return;
    }
    for (; v->count < s.count; ++v->count) {
        copyWord(v->suggestions[v->count].text, s.words[v->count]);
        v->suggestions[v->count].confidence = s.confidence[v->count];
    }
}

bool correctTypedWord(const char *original, bool sentenceStart, char *out, size_t outSize) {
    Suggestions s;
    if (!analyzeTypedWord(original, sentenceStart, &s) || !s.changed) return false;
    size_t len = strlen(s.words[0]);
    if (len + 1 > outSize) return false;
    memcpy(out, s.words[0], len + 1);
    return true;
}
