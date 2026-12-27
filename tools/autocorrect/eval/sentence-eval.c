// sentence-eval: replays typed sentences through the daemon's own decision
// code (decide.c) one keystroke at a time, applying each correction as it
// would land, and scores the result word by word against the clean text.
//
//   sentence-eval [--test] [--data DIR] [--lexicon-dir DIR] [--user-dir DIR]
//                 [--show N] [--set param=value ...]
//
// Sets come from make-sentence-sets.py: everyday (Tatoeba) and clinical
// (PubMed) sentences, dev split by default, --test for the held-out one.
// Per typo: FIXED / WRONG (changed, but not to the intended word) / KEPT,
// by source — real misspellings, keyboard slips, and typos that are
// themselves real words (out of reach without context; shown apart).
// The run-on sets (make-sentence-sets.py --runon), when present, add
// missed spaces: two clean words typed as one token.
// Per untouched word: false changes per 10k words. Rates carry 95%
// bootstrap intervals over sentences, so small differences between runs
// can be told from noise.
#include "../decide.h"
#include "../corrector.h"
#include "../dict.h"
#include "../fixes.h"
#include "../rules.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_SENTENCE 2048
#define MAX_WORDS 128
#define BOOTSTRAP_ROUNDS 1000

enum { SRC_REAL, SRC_KEYBOARD, SRC_REALWORD, SRC_SPLIT, SRC_SPLITWORD, SRC_COUNT };
static const char *const kSourceNames[SRC_COUNT] = {
    "real misspellings", "keyboard slips", "real-word typos", "missed spaces", "joined to a word",
};

// Per-sentence tallies, kept for the bootstrap.
typedef struct {
    int typos[SRC_COUNT], fixed[SRC_COUNT], wrong[SRC_COUNT];
    int cleanWords, falseChanges;
    int offered[SRC_COUNT];   // typo not fixed, but the intended word was in the popout
    int popoutsOnClean;       // popout shown over a correctly typed word
    bool exact;      // whole sentence came out right
    bool hadTypo;
} Tally;

static int g_show = 0;

static double nowUs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

// [A-Za-z']+ runs, as the daemon and make-sentence-sets.py see words.
static int tokenizeAt(const char *s, char words[][64], size_t *starts) {
    int n = 0;
    for (const char *p = s; *p && n < MAX_WORDS;) {
        if (!(isalpha((unsigned char)*p) || *p == '\'')) { p++; continue; }
        const char *start = p;
        while (*p && (isalpha((unsigned char)*p) || *p == '\'')) p++;
        size_t len = (size_t)(p - start);
        if (len > 63) len = 63;
        memcpy(words[n], start, len);
        words[n][len] = '\0';
        if (starts) starts[n] = (size_t)(start - s);
        n++;
    }
    return n;
}

static int tokenize(const char *s, char words[][64]) { return tokenizeAt(s, words, NULL); }

// What the popout offered for the word starting at `start` in the replayed
// text (earlier words never move: corrections only touch the newest one).
typedef struct {
    size_t start;
    int count;
    char offers[DECIDE_MAX_OFFERS][DECIDE_MAX_WORD];
} Popout;
static Popout g_popouts[MAX_WORDS];
static int g_popoutCount = 0;

static double g_decideUs = 0;
static long g_decisions = 0;

// Types `typed` into an empty field keystroke by keystroke, the way the
// daemon sees it: after each character, if a word just finished, ask
// decide.c and apply its replacement.
static void replay(const char *typed, char *out, size_t outSize) {
    size_t len = 0;
    out[0] = '\0';
    g_popoutCount = 0;
    size_t n = strlen(typed);
    for (size_t i = 0; i <= n; ++i) {
        // A final space after the last character, as the user would type
        // before moving on (sentences mostly end in punctuation anyway).
        char c = i < n ? typed[i] : ' ';
        if (len + 1 >= outSize) break;
        out[len++] = c;
        out[len] = '\0';

        CompletedWord w;
        if (!findCompletedWord(out, len, &w)) continue;
        Decision d;
        double t0 = nowUs();
        decideWord(out, &w, TI3_CONTENT_PURPOSE_NORMAL, TI3_CONTENT_PURPOSE_NORMAL, &d);
        g_decideUs += nowUs() - t0;
        g_decisions++;
        if ((d.offerCount > 0 || d.offerAdd) && g_popoutCount < MAX_WORDS) {
            Popout *p = &g_popouts[g_popoutCount++];
            p->start = w.start;
            p->count = d.offerCount;
            memcpy(p->offers, d.offers, sizeof(p->offers));
        }
        if (!d.replace) continue;
        size_t rl = strlen(d.replacement);
        if (w.start + rl + 1 >= outSize) continue;
        memcpy(out + w.start, d.replacement, rl + 1);
        len = w.start + rl;
    }
    while (len > 0 && out[len - 1] == ' ') out[--len] = '\0';
}

// Typed input -> what the field should hold afterwards: the word-boundary
// and punctuation handling the misspelling sets can't exercise.
static const char *const kReplayChecks[][2] = {
    { "a 'one-size-fits-all' approach", "a 'one-size-fits-all' approach" },
    { "the 'quick' fox", "the 'quick' fox" },
    { "the 'qiuck' fox", "the 'quick' fox" },
    { "H. pylori infection", "H. pylori infection" },
    { "J. Smith said so", "J. Smith said so" },
    { "e.g. this one", "e.g. this one" },
    { "steps (i) and (ii)", "steps (i) and (ii)" },
    { "i think teh cat is here.", "I think the cat is here." },
    { "I dont.", "I don't." },
    { "It ended. then it began", "It ended. Then it began" },
    { "the patients' notes", "the patients' notes" },
    { "i saw thedog today.", "I saw the dog today." },
    { "It ended. thebpatient left", "It ended. The patient left" },
};

static int runReplayChecks(void) {
    int failed = 0;
    size_t n = sizeof(kReplayChecks) / sizeof(kReplayChecks[0]);
    for (size_t i = 0; i < n; ++i) {
        char out[512];
        replay(kReplayChecks[i][0], out, sizeof(out));
        if (strcmp(out, kReplayChecks[i][1]) != 0) {
            failed++;
            printf("  CHECK FAILED  \"%s\" -> \"%s\" (expected \"%s\")\n",
                   kReplayChecks[i][0], out, kReplayChecks[i][1]);
        }
    }
    printf("replay checks: %zu/%zu passed\n", n - failed, n);
    return failed;
}

typedef struct {
    double rate, lo, hi;
} Estimate;

static int cmpDouble(const void *a, const void *b) {
    double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}

// ratio(sum of num over sentences, sum of den) * scale, with a percentile
// bootstrap interval resampling whole sentences.
static Estimate estimate(const Tally *t, int n, int (*num)(const Tally*), int (*den)(const Tally*), double scale) {
    Estimate e = {0, 0, 0};
    long sn = 0, sd = 0;
    for (int i = 0; i < n; ++i) { sn += num(&t[i]); sd += den(&t[i]); }
    if (sd == 0) return e;
    e.rate = scale * sn / sd;
    double *samples = malloc(sizeof(double) * BOOTSTRAP_ROUNDS);
    unsigned seed = 12345;
    for (int r = 0; r < BOOTSTRAP_ROUNDS; ++r) {
        long bn = 0, bd = 0;
        for (int i = 0; i < n; ++i) {
            seed = seed * 1103515245u + 12345u;
            const Tally *s = &t[(seed >> 8) % (unsigned)n];
            bn += num(s);
            bd += den(s);
        }
        samples[r] = bd ? scale * bn / bd : 0;
    }
    qsort(samples, BOOTSTRAP_ROUNDS, sizeof(double), cmpDouble);
    e.lo = samples[(int)(0.025 * BOOTSTRAP_ROUNDS)];
    e.hi = samples[(int)(0.975 * BOOTSTRAP_ROUNDS) - 1];
    free(samples);
    return e;
}

// Accessors for estimate(): fixable typos = real misspellings + keyboard
// slips (real-word typos are reported separately).
static int fixable(const Tally *t) { return t->typos[SRC_REAL] + t->typos[SRC_KEYBOARD] + t->typos[SRC_SPLIT]; }
static int fixedFixable(const Tally *t) { return t->fixed[SRC_REAL] + t->fixed[SRC_KEYBOARD] + t->fixed[SRC_SPLIT]; }
static int wrongFixable(const Tally *t) { return t->wrong[SRC_REAL] + t->wrong[SRC_KEYBOARD] + t->wrong[SRC_SPLIT]; }
static int cleanWords(const Tally *t) { return t->cleanWords; }
static int falseChanges(const Tally *t) { return t->falseChanges; }
static int one(const Tally *t) { (void)t; return 1; }
static int fixedOrOffered(const Tally *t) {
    return fixedFixable(t) + t->offered[SRC_REAL] + t->offered[SRC_KEYBOARD] + t->offered[SRC_SPLIT];
}
static int popoutsOnClean(const Tally *t) { return t->popoutsOnClean; }
static int exact(const Tally *t) { return t->exact; }
static int typoSentence(const Tally *t) { return t->hadTypo; }
static int exactTypoSentence(const Tally *t) { return t->hadTypo && t->exact; }

// Longest-common-subsequence alignment of the replayed words to the clean
// ones, for sentences whose word count changed (a missed space put back,
// or a wrong split): matched[i] is the final word clean word i survived
// as, or -1.
static void alignWords(char clean[][64], int nc, char final[][64], int nf, int *matched) {
    static int dp[MAX_WORDS + 1][MAX_WORDS + 1];
    for (int i = nc; i >= 0; --i) {
        for (int j = nf; j >= 0; --j) {
            if (i == nc || j == nf) dp[i][j] = 0;
            else if (strcmp(clean[i], final[j]) == 0) dp[i][j] = dp[i + 1][j + 1] + 1;
            else dp[i][j] = dp[i + 1][j] > dp[i][j + 1] ? dp[i + 1][j] : dp[i][j + 1];
        }
    }
    int i = 0, j = 0;
    for (int k = 0; k < nc; ++k) matched[k] = -1;
    while (i < nc && j < nf) {
        if (strcmp(clean[i], final[j]) == 0) { matched[i++] = j++; }
        else if (dp[i + 1][j] >= dp[i][j + 1]) i++;
        else j++;
    }
}

static bool containsWord(char words[][64], int n, const char *w) {
    for (int k = 0; k < n; ++k) if (strcmp(words[k], w) == 0) return true;
    return false;
}

static void runSet(const char *dataDir, const char *name) {
    char path[1100];
    snprintf(path, sizeof(path), "%s/sentences-%s.tsv", dataDir, name);
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "sentence-eval: missing %s (run eval/fetch-data.sh)\n", path);
        return;
    }
    size_t cap = 4096, n = 0;
    Tally *tallies = calloc(cap, sizeof(Tally));
    int realigned = 0, shown = 0;
    long totals[SRC_COUNT][3] = {{0}}; // typos, fixed, wrong

    static char line[3 * MAX_SENTENCE];
    static char clean[MAX_WORDS][64], typedW[MAX_WORDS][64], finalW[MAX_WORDS][64];
    static size_t finalStart[MAX_WORDS];
    long offeredTotals[SRC_COUNT] = {0};
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *typed = strchr(line, '\t');
        if (!typed) continue;
        *typed++ = '\0';
        char *labels = strchr(typed, '\t');
        if (!labels) continue;
        *labels++ = '\0';

        char final[MAX_SENTENCE * 2];
        replay(typed, final, sizeof(final));
        int nc = tokenize(line, clean), nt = tokenize(typed, typedW), nf = tokenizeAt(final, finalW, finalStart);

        // Labels, and the typed word behind each clean one (the second word
        // of a missed space has none of its own).
        char label[MAX_WORDS];
        int typedOf[MAX_WORDS];
        char *lab = labels;
        int ti = 0;
        for (int i = 0; i < nc; ++i) {
            label[i] = *lab;
            lab = strchr(lab, ',');
            lab = lab ? lab + 1 : (char*)"";
            typedOf[i] = (label[i] == 'S' || label[i] == 'J') ? ti - 1 : ti++;
            if (typedOf[i] >= nt) typedOf[i] = nt - 1;
        }
        // Word for word when the count held (the usual case); aligned
        // otherwise.
        int matched[MAX_WORDS];
        bool positional = nc == nf && nc == nt;
        if (positional) {
            for (int i = 0; i < nc; ++i) matched[i] = strcmp(finalW[i], clean[i]) == 0 ? i : -1;
        } else {
            alignWords(clean, nc, finalW, nf, matched);
            realigned++;
        }

        if (n == cap) { cap *= 2; tallies = realloc(tallies, cap * sizeof(Tally)); }
        Tally *t = &tallies[n++];
        memset(t, 0, sizeof(*t));
        t->exact = strcmp(final, line) == 0;
        for (int i = 0; i < nc; ++i) {
            char l = label[i];
            if (l == 'S' || l == 'J') continue; // scored with the first word of the pair
            int src = l == 'r' ? SRC_REAL : l == 'k' ? SRC_KEYBOARD : l == 'w' ? SRC_REALWORD
                    : l == 's' ? SRC_SPLIT : l == 'j' ? SRC_SPLITWORD : -1;
            bool isSplit = src == SRC_SPLIT || src == SRC_SPLITWORD;
            bool right = matched[i] >= 0 && (!isSplit || (i + 1 < nc && matched[i + 1] >= 0));
            // The popout shown for this word, if any (popouts and tokens
            // share start offsets; a leading quote shifts by one). Word
            // for word only; a missed space checks every popout instead.
            const Popout *pop = NULL;
            for (int k = 0; positional && k < g_popoutCount; ++k) {
                size_t ps = g_popouts[k].start;
                if (ps == finalStart[i] || ps == finalStart[i] + 1) pop = &g_popouts[k];
            }
            if (src < 0) {
                t->cleanWords++;
                if (pop) t->popoutsOnClean++;
                if (!right) {
                    t->falseChanges++;
                    if (shown++ < g_show) printf("    FALSE  %-14s -> %-14s | %s\n", clean[i], positional ? finalW[i] : "?", line);
                }
                continue;
            }
            t->hadTypo = true;
            t->typos[src]++;
            totals[src][0]++;
            if (right) {
                t->fixed[src]++;
                totals[src][1]++;
            } else {
                bool offered = false;
                for (int k = 0; pop && k < pop->count; ++k) {
                    if (strcmp(pop->offers[k], clean[i]) == 0) offered = true;
                }
                if (isSplit && i + 1 < nc) {
                    char pair[2 * 64 + 1];
                    snprintf(pair, sizeof(pair), "%s %s", clean[i], clean[i + 1]);
                    for (int p = 0; p < g_popoutCount; ++p) {
                        for (int k = 0; k < g_popouts[p].count; ++k) {
                            if (strcmp(g_popouts[p].offers[k], pair) == 0) offered = true;
                        }
                    }
                }
                if (offered) {
                    t->offered[src]++;
                    offeredTotals[src]++;
                }
            }
            // Wrong: changed, but not to the intended word(s); kept: the
            // typed word is still there.
            const char *typedWord = typedOf[i] >= 0 ? typedW[typedOf[i]] : "";
            bool kept = positional ? strcmp(finalW[i], typedWord) == 0 : containsWord(finalW, nf, typedWord);
            if (!right && !kept) {
                t->wrong[src]++;
                totals[src][2]++;
                if (src != SRC_REALWORD && src != SRC_SPLITWORD && shown++ < g_show) {
                    printf("    WRONG  %-14s -> %-14s (wanted %s%s%s) | %s\n", typedWord,
                           positional ? finalW[i] : "?", clean[i], isSplit ? " " : "", isSplit ? clean[i + 1] : "", final);
                }
            } else if (!right && isSplit && shown++ < g_show) {
                printf("    KEPT   %-14s (wanted %s %s) | %s\n", typedWord, clean[i], clean[i + 1], line);
            }
        }
    }
    fclose(f);

    Estimate fx = estimate(tallies, (int)n, fixedFixable, fixable, 100);
    Estimate wr = estimate(tallies, (int)n, wrongFixable, fixable, 100);
    Estimate fp = estimate(tallies, (int)n, falseChanges, cleanWords, 1e4);
    Estimate ex = estimate(tallies, (int)n, exactTypoSentence, typoSentence, 100);
    Estimate all = estimate(tallies, (int)n, exact, one, 100);
    Estimate reach = estimate(tallies, (int)n, fixedOrOffered, fixable, 100);
    Estimate pops = estimate(tallies, (int)n, popoutsOnClean, cleanWords, 100);

    printf("  %s: %zu sentences\n", name, n);
    if (realigned) printf("    (%d aligned: the word count changed)\n", realigned);
    printf("    typos fixed     %5.1f%%  [%4.1f-%4.1f]\n", fx.rate, fx.lo, fx.hi);
    printf("    typos wrong     %5.1f%%  [%4.1f-%4.1f]\n", wr.rate, wr.lo, wr.hi);
    printf("    false changes   %5.1f per 10k clean words  [%4.1f-%4.1f]\n", fp.rate, fp.lo, fp.hi);
    printf("    fixed, or right word in the popout  %5.1f%%  [%4.1f-%4.1f]\n", reach.rate, reach.lo, reach.hi);
    printf("    popouts over correct words   %4.2f per 100 words  [%4.2f-%4.2f]\n", pops.rate, pops.lo, pops.hi);
    printf("    sentences with typos left fully correct  %5.1f%%  [%4.1f-%4.1f]\n", ex.rate, ex.lo, ex.hi);
    printf("    all sentences fully correct              %5.1f%%  [%4.1f-%4.1f]\n", all.rate, all.lo, all.hi);
    for (int s = 0; s < SRC_COUNT; ++s) {
        if (totals[s][0] == 0) continue;
        double d = totals[s][0] ? totals[s][0] : 1;
        printf("      %-18s %4ld   fixed %5.1f%%  wrong %5.1f%%  kept %5.1f%%  | in popout %5.1f%%\n",
               kSourceNames[s], totals[s][0], 100 * totals[s][1] / d, 100 * totals[s][2] / d,
               100 * (totals[s][0] - totals[s][1] - totals[s][2]) / d, 100 * offeredTotals[s] / d);
    }
    free(tallies);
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
    const char *dataDir = EVAL_DATA_DIR, *lexiconDir = EVAL_LEXICON_DIR, *userDir = NULL;
    const char *split = "dev";
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--data") == 0 && i + 1 < argc) dataDir = argv[++i];
        else if (strcmp(argv[i], "--lexicon-dir") == 0 && i + 1 < argc) lexiconDir = argv[++i];
        else if (strcmp(argv[i], "--user-dir") == 0 && i + 1 < argc) userDir = argv[++i];
        else if (strcmp(argv[i], "--show") == 0 && i + 1 < argc) g_show = atoi(argv[++i]);
        else if (strcmp(argv[i], "--set") == 0 && i + 1 < argc && setParam(argv[i + 1])) i++;
        else if (strcmp(argv[i], "--test") == 0) split = "test";
        else {
            fprintf(stderr, "usage: %s [--test] [--data DIR] [--lexicon-dir DIR] [--user-dir DIR] "
                            "[--show N] [--set param=value]\n", argv[0]);
            return 2;
        }
    }

    char path[1100], wordList[1100];
    snprintf(path, sizeof(path), "%s/rules.json", lexiconDir);
    rulesLoad(path);
    snprintf(path, sizeof(path), "%s/en_US.freq", lexiconDir);
    const char *wordLists[2] = { NULL, NULL };
    if (userDir) {
        snprintf(wordList, sizeof(wordList), "%s/words.txt", userDir);
        wordLists[0] = wordList;
    }
    if (!dictInit(path, userDir, wordLists)) return 1;
    snprintf(path, sizeof(path), "%s/fixes.txt", lexiconDir);
    fixesInit(path);

    int failedChecks = runReplayChecks();
    printf("sentence-level (%s split%s):\n", split, userDir ? ", with user dictionary" : "");
    char name[64];
    snprintf(name, sizeof(name), "everyday-%s", split);
    runSet(dataDir, name);
    snprintf(name, sizeof(name), "clinical-%s", split);
    runSet(dataDir, name);
    snprintf(name, sizeof(name), "runon-everyday-%s", split);
    runSet(dataDir, name);
    snprintf(name, sizeof(name), "runon-clinical-%s", split);
    runSet(dataDir, name);
    printf("  decision time: avg %.0fus over %ld word completions\n",
           g_decisions ? g_decideUs / g_decisions : 0.0, g_decisions);

    fixesFree();
    dictFree();
    return failedChecks ? 1 : 0;
}
