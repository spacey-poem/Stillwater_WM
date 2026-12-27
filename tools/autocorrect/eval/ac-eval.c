// ac-eval: scores the corrector offline, through the same
// correctTypedWord() entry point the daemon calls per completed word.
//
//   ac-eval [--data DIR] [--lexicon-dir DIR] [--user-dir DIR] [--show N]
//           [--set param=value ...]
//
// --user-dir loads extra word lists the way the daemon does (dicts/*.dic,
// plus words.txt there as a personal word list); without it, only the
// stock data is scored.
//
// --set overrides a CorrectorParams field (see corrector.h) by name, for
// exploring thresholds without recompiling; --quick skips the clean-text
// pass.
//
// Two kinds of measurement, both needed — tuning for one alone is easy:
//
//  * Misspelling sets (typo -> intended word). Every pair lands in exactly
//    one bucket: FIXED (changed to the right word), WRONG (changed to some
//    other word — the worst outcome, it corrupts text the user then has to
//    notice), or KEPT (left alone; the user still sees their own typo).
//
//  * Clean prose: big.txt (general, 19th-century heavy) and
//    pubmed-surgery.txt (surgical abstracts — clinical vocabulary). Every
//    change made to either is a false positive. Reported per 10k words, since that's roughly how often a user would
//    see autocorrect mangle something they typed correctly.
//
// Data comes from fetch-data.sh. spell-testset1 is the dev set thresholds
// are tuned on; testset2 and wikipedia are held out.
#include "../dict.h"
#include "../corrector.h"
#include "../fixes.h"
#include "../rules.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>
#include <stdint.h>

#define MAX_TOKEN 64

static const char *g_dataDir = NULL;
static int g_show = 0;
static bool g_summary = false; // --summary: one machine-readable line, for tune.py
static double g_fpPer10k[2]; // big.txt, pubmed-surgery.txt

static double nowUs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static FILE *openData(const char *name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", g_dataDir, name);
    FILE *f = fopen(path, "r");
    if (!f) fprintf(stderr, "ac-eval: missing %s (run eval/fetch-data.sh)\n", path);
    return f;
}

// Only plain [A-Za-z'] words are what the daemon ever extracts from
// surrounding text, so pairs with spaces/hyphens/digits are skipped.
static bool isPlainToken(const char *w) {
    size_t len = strlen(w);
    if (len == 0 || len >= MAX_TOKEN) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)w[i];
        if (!isalpha(c) && c != '\'') return false;
    }
    return true;
}

typedef struct {
    const char *name;
    int pairs, fixed, wrong, kept, keptKnown;
    double totalUs, maxUs;
    int shownWrong, shownKept;
} SetStats;

static void scorePair(SetStats *st, const char *right, const char *typo) {
    if (!isPlainToken(right) || !isPlainToken(typo)) return;
    if (strcmp(right, typo) == 0) return;

    char out[MAX_TOKEN];
    double t0 = nowUs();
    // Isolated words: scored as mid-sentence, the common case (so a
    // Capitalized typo like "Britian" counts as a miss, not a fix).
    bool changed = correctTypedWord(typo, false, out, sizeof(out));
    double dt = nowUs() - t0;
    st->totalUs += dt;
    if (dt > st->maxUs) st->maxUs = dt;
    st->pairs++;

    // Case-insensitive: "febuary" -> "February" is a fix even where the
    // set lists the answer in lowercase.
    if (changed && strcasecmp(out, right) == 0) {
        st->fixed++;
    } else if (changed) {
        st->wrong++;
        if (st->shownWrong++ < g_show) printf("    WRONG  %-16s -> %-16s (wanted %s)\n", typo, out, right);
    } else {
        st->kept++;
        char lower[MAX_TOKEN];
        size_t n = strlen(typo);
        for (size_t i = 0; i <= n; ++i) lower[i] = (char)tolower((unsigned char)typo[i]);
        bool known = dictIsWord(typo) || dictIsWord(lower);
        if (known) st->keptKnown++;
        if (st->shownKept++ < g_show) printf("    KEPT   %-16s%s (wanted %s)\n", typo, known ? " [known word]" : "", right);
    }
}

static void printSet(const SetStats *st) {
    if (g_summary) return;
    double n = st->pairs ? st->pairs : 1;
    printf("  %-18s %5d pairs   fixed %5.1f%%   wrong %5.1f%%   kept %5.1f%% (%.1f%% known-word typos)"
           "   avg %6.0fus  max %7.0fus\n",
           st->name, st->pairs, 100 * st->fixed / n, 100 * st->wrong / n, 100 * st->kept / n,
           100 * st->keptKnown / n, st->totalUs / n, st->maxUs);
}

// "right: wrong1 wrong2 ..." (Norvig's spell-testset format).
static void runNorvigSet(const char *file, SetStats *st) {
    FILE *f = openData(file);
    if (!f) return;
    char line[8192];
    while (fgets(line, sizeof(line), f)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        char *right = line;
        for (char *tok = strtok(colon + 1, " \t\r\n"); tok; tok = strtok(NULL, " \t\r\n")) {
            scorePair(st, right, tok);
        }
    }
    fclose(f);
}

// "$right" line followed by one misspelling per line (Birkbeck format).
static void runBirkbeckSet(const char *file, SetStats *st) {
    FILE *f = openData(file);
    if (!f) return;
    char line[512], right[MAX_TOKEN] = "";
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '$') {
            snprintf(right, sizeof(right), "%s", line + 1);
        } else if (right[0]) {
            scorePair(st, right, line);
        }
    }
    fclose(f);
}

// --- false positives on clean prose -----------------------------------

typedef struct { char from[MAX_TOKEN], to[MAX_TOKEN]; int count; } FpEntry;

// big.txt is ~1.1M words but only ~80k distinct ones, and the corrector is
// deterministic — so each distinct token is corrected once and remembered.
#define MEMO_CAP (1u << 18)
typedef struct { char *word; char *out; } MemoEntry; // out NULL = unchanged
static MemoEntry g_memo[MEMO_CAP];

static uint32_t hashToken(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char*)s; *p; ++p) { h ^= *p; h *= 16777619u; }
    return h;
}

// Returns the memo slot for `w`, correcting (and timing) it on first sight.
// Capitalized tokens are memoized separately per sentence position, as
// that changes the answer; others are position-independent.
static MemoEntry *memoLookup(const char *token, bool sentenceStart, double *totalUs) {
    char w[MAX_TOKEN + 1];
    snprintf(w, sizeof(w), "%s%s", sentenceStart && isupper((unsigned char)token[0]) ? "^" : "", token);
    uint32_t idx = hashToken(w) & (MEMO_CAP - 1);
    while (g_memo[idx].word && strcmp(g_memo[idx].word, w) != 0) idx = (idx + 1) & (MEMO_CAP - 1);
    MemoEntry *e = &g_memo[idx];
    if (!e->word) {
        e->word = strdup(w);
        char out[MAX_TOKEN];
        double t0 = nowUs();
        bool changed = correctTypedWord(token, sentenceStart, out, sizeof(out));
        *totalUs += nowUs() - t0;
        e->out = (changed && strcmp(out, token) != 0) ? strdup(out) : NULL;
    }
    return e;
}

static int cmpFpDesc(const void *a, const void *b) {
    return ((const FpEntry*)b)->count - ((const FpEntry*)a)->count;
}

static void runCleanText(const char *file, double *fpPer10k) {
    FILE *f = openData(file);
    if (!f) return;

    size_t cap = 4096, nFp = 0;
    FpEntry *fps = calloc(cap, sizeof(FpEntry));
    long words = 0, changes = 0;
    double totalUs = 0;

    char tok[MAX_TOKEN];
    size_t tl = 0;
    bool overflow = false;
    // Sentence position the way main.c's opensSentence() sees it: start of
    // text, after a blank line, or after . ! ? (quotes/brackets between
    // are fine).
    bool sentenceStart = true;
    int newlines = 0;
    int c;
    // Tokenizes the way main.c's tryCorrect() does: a run of letters and
    // apostrophes, ended by anything else. Leading/trailing apostrophes
    // (quote marks in this text) are trimmed so "'tis" style quoting
    // doesn't count against the corrector.
    for (;;) {
        c = fgetc(f);
        if (c != EOF && (isalpha(c) || c == '\'')) {
            if (tl + 1 < sizeof(tok)) tok[tl++] = (char)c; else overflow = true;
            continue;
        }
        if (tl > 0 && !overflow) {
            tok[tl] = '\0';
            char *w = tok;
            while (*w == '\'') w++;
            size_t wl = strlen(w);
            while (wl > 0 && w[wl - 1] == '\'') w[--wl] = '\0';
            if (wl > 0) {
                words++;
                MemoEntry *m = memoLookup(w, sentenceStart, &totalUs);
                const char *out = m->out;
                if (out) {
                    changes++;
                    size_t i = 0;
                    for (; i < nFp; ++i) {
                        if (strcmp(fps[i].from, w) == 0 && strcmp(fps[i].to, out) == 0) break;
                    }
                    if (i == nFp) {
                        if (nFp == cap) { cap *= 2; fps = realloc(fps, cap * sizeof(FpEntry)); }
                        snprintf(fps[nFp].from, MAX_TOKEN, "%s", w);
                        snprintf(fps[nFp].to, MAX_TOKEN, "%s", out);
                        fps[nFp].count = 0;
                        nFp++;
                    }
                    fps[i].count++;
                }
            }
        }
        if (tl > 0) {
            sentenceStart = false;
            newlines = 0;
        }
        tl = 0;
        overflow = false;
        if (c == EOF) break;
        if (c == '.' || c == '!' || c == '?') sentenceStart = true;
        else if (c == '\n' && ++newlines >= 2) sentenceStart = true;
        else if (!isspace(c) && c != '"' && c != ')' && c != '(') sentenceStart = false;
    }
    fclose(f);

    size_t distinct = 0;
    for (size_t i = 0; i < MEMO_CAP; ++i) {
        if (!g_memo[i].word) continue;
        distinct++;
        free(g_memo[i].word);
        free(g_memo[i].out);
        g_memo[i].word = g_memo[i].out = NULL;
    }
    *fpPer10k = words ? 1e4 * changes / words : 0.0;
    if (g_summary) { free(fps); return; }
    printf("  %-18s %7ld words   changed %ld (%.1f per 10k words, %zu distinct)   avg %.0fus per distinct word\n",
           file, words, changes, words ? 1e4 * changes / words : 0.0, nFp, distinct ? totalUs / distinct : 0.0);
    qsort(fps, nFp, sizeof(FpEntry), cmpFpDesc);
    for (size_t i = 0; i < nFp && (int)i < g_show; ++i) {
        printf("    FP %5d  %-16s -> %s\n", fps[i].count, fps[i].from, fps[i].to);
    }
    free(fps);
}

// --- behaviour checks ---------------------------------------------------

// Specific cases the misspelling sets don't cover — mostly the fixes
// table and the "leave it alone" rules. Expected NULL = must not change.
typedef struct { const char *typed; bool sentenceStart; const char *expected; } Check;

static const Check kChecks[] = {
    { "i", false, "I" },
    { "im", false, "I'm" },
    { "Im", true, "I'm" },
    { "dont", false, "don't" },
    { "Dont", true, "Don't" },
    { "youre", false, "you're" },
    { "teh", false, "the" },
    { "Teh", true, "The" },
    { "andteh", false, "and the" },
    { "alot", false, "a lot" },
    { "recieve", false, "receive" },
    { "i'm", false, "I'm" },
    { "febuary", false, "February" },
    // real words / deliberate forms stay as typed
    { "I", false, NULL },
    { "cant", false, NULL },
    { "wont", false, NULL },
    { "its", false, NULL },
    { "lets", false, NULL },
    { "hows", false, NULL },
    { "were", false, NULL },
    { "colour", false, NULL },
    { "iPhone", false, NULL },
    { "NASA", false, NULL },
    { "DONT", false, NULL },
    { "Denisov", false, NULL },
    { "lol", false, NULL },
    // Missed spaces, and compounds that only look like them.
    { "thedog", false, "the dog" },
    { "thebpatient", false, "the patient" },
    { "overthe", false, "over the" },
    { "Thedog", true, "The dog" },
    { "nonradiation", false, NULL },
    { "imageless", false, NULL },
    { "downstaging", false, NULL },
};

// Returns the number of failed checks.
static int runChecks(void) {
    int failed = 0;
    for (size_t i = 0; i < sizeof(kChecks) / sizeof(kChecks[0]); ++i) {
        const Check *c = &kChecks[i];
        char out[MAX_TOKEN];
        bool changed = correctTypedWord(c->typed, c->sentenceStart, out, sizeof(out));
        const char *got = changed ? out : NULL;
        bool ok = (got == NULL && c->expected == NULL) ||
                  (got && c->expected && strcmp(got, c->expected) == 0);
        if (!ok) {
            failed++;
            if (!g_summary) {
                printf("  CHECK FAILED  %-10s -> %-10s (expected %s)\n", c->typed,
                       got ? got : "(unchanged)", c->expected ? c->expected : "(unchanged)");
            }
        }
    }
    if (!g_summary) {
        printf("behaviour checks: %d/%zu passed\n\n", (int)(sizeof(kChecks) / sizeof(kChecks[0])) - failed,
               sizeof(kChecks) / sizeof(kChecks[0]));
    }
    return failed;
}

static bool setParam(const char *assignment) {
    char name[64];
    const char *eq = strchr(assignment, '=');
    if (!eq || (size_t)(eq - assignment) >= sizeof(name)) return false;
    memcpy(name, assignment, (size_t)(eq - assignment));
    name[eq - assignment] = '\0';
    float v = strtof(eq + 1, NULL);
    CorrectorParams *p = &g_correctorParams;
    if (strcmp(name, "channelWeight") == 0) p->channelWeight = v;
    else if (strcmp(name, "margin") == 0) p->margin = v;
    else if (strcmp(name, "maxCostShort") == 0) p->maxCostShort = v;
    else if (strcmp(name, "maxCostMedium") == 0) p->maxCostMedium = v;
    else if (strcmp(name, "maxCostLong") == 0) p->maxCostLong = v;
    else if (strcmp(name, "firstLetterCost") == 0) p->firstLetterCost = v;
    else if (strcmp(name, "firstLetterSlipCost") == 0) p->firstLetterSlipCost = v;
    else if (strcmp(name, "splitCost") == 0) p->splitCost = v;
    else if (strcmp(name, "spaceSlipCost") == 0) p->spaceSlipCost = v;
    else if (strcmp(name, "splitMinLogProb") == 0) p->splitMinLogProb = v;
    else if (strcmp(name, "minLength") == 0) p->minLength = (int)v;
    else if (strcmp(name, "useFixes") == 0) p->useFixes = (int)v;
    else if (strcmp(name, "scoreSentenceStartCapitals") == 0) p->scoreSentenceStartCapitals = (int)v;
    else if (strcmp(name, "sentenceStartMargin") == 0) p->sentenceStartMargin = v;
    else return false;
    return true;
}

int main(int argc, char **argv) {
    g_dataDir = EVAL_DATA_DIR;
    const char *lexiconDir = EVAL_LEXICON_DIR;
    const char *userDir = NULL;
    bool quick = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--data") == 0 && i + 1 < argc) g_dataDir = argv[++i];
        else if (strcmp(argv[i], "--lexicon-dir") == 0 && i + 1 < argc) lexiconDir = argv[++i];
        else if (strcmp(argv[i], "--user-dir") == 0 && i + 1 < argc) userDir = argv[++i];
        else if (strcmp(argv[i], "--show") == 0 && i + 1 < argc) g_show = atoi(argv[++i]);
        else if (strcmp(argv[i], "--set") == 0 && i + 1 < argc && setParam(argv[i + 1])) i++;
        else if (strcmp(argv[i], "--quick") == 0) quick = true;
        else if (strcmp(argv[i], "--summary") == 0) g_summary = true;
        else {
            fprintf(stderr, "usage: %s [--data DIR] [--lexicon-dir DIR] [--user-dir DIR] [--show N] [--set param=value] [--quick]\n", argv[0]);
            return 2;
        }
    }

    double t0 = nowUs();
    char path[1024];
    snprintf(path, sizeof(path), "%s/rules.json", lexiconDir);
    rulesLoad(path);
    snprintf(path, sizeof(path), "%s/en_US.freq", lexiconDir);
    char wordList[1100];
    const char *wordLists[2] = { NULL, NULL };
    if (userDir) {
        snprintf(wordList, sizeof(wordList), "%s/words.txt", userDir);
        wordLists[0] = wordList;
    }
    if (!dictInit(path, userDir, wordLists)) return 1;
    snprintf(path, sizeof(path), "%s/fixes.txt", lexiconDir);
    fixesInit(path);
    if (!g_summary) printf("dictionary: %zu words, loaded in %.0f ms\n\n", dictSize(), (nowUs() - t0) / 1e3);

    int failedChecks = g_correctorParams.useFixes ? runChecks() : 0;

    if (!g_summary) printf("misspellings (fixed = good, wrong = worst, kept = missed):\n");
    SetStats sets[] = {
        { .name = "testset1 (dev)" },
        { .name = "testset2" },
        { .name = "wikipedia" },
    };
    runNorvigSet("spell-testset1.txt", &sets[0]);
    printSet(&sets[0]);
    runNorvigSet("spell-testset2.txt", &sets[1]);
    printSet(&sets[1]);
    runBirkbeckSet("wikipedia.dat", &sets[2]);
    printSet(&sets[2]);

    if (!quick) {
        if (!g_summary) printf("\nfalse positives on clean text:\n");
        runCleanText("big.txt", &g_fpPer10k[0]);
        runCleanText("pubmed-surgery.txt", &g_fpPer10k[1]);
    }

    if (g_summary) {
        // name fixed% wrong% per set, then false positives per 10k words
        for (size_t i = 0; i < sizeof(sets) / sizeof(sets[0]); ++i) {
            double n = sets[i].pairs ? sets[i].pairs : 1;
            printf("%s%.2f %.2f", i ? " " : "", 100 * sets[i].fixed / n, 100 * sets[i].wrong / n);
        }
        printf(" %.2f %.2f\n", g_fpPer10k[0], g_fpPer10k[1]);
    }

    fixesFree();
    dictFree();
    return failedChecks ? 1 : 0;
}
