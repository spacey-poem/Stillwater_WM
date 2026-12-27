#include "dict.h"
#include "rules.h"
#include "utf8.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <dlfcn.h>
#include <dirent.h>
#include <iconv.h>

#define MAX_DICT_WORD_LEN 32   // letters
#define MAX_DICT_WORD_BYTES 63 // as the corrector's buffers hold
#define TABLE_CAPACITY (1u << 19) // hash slots, well under 0.5 load with extra dictionaries

// Corpus-scale counts (en_US.freq's) given to words that come without one.
// A word the user added is treated as fairly common for them; a term from an
// extra dictionary (e.g. medical) as rare — reachable as a correction, but
// never preferred over an everyday word at the same distance.
#define USER_WORD_COUNT 10000.0
#define EXTRA_DIC_WORD_COUNT 30.0
#define CORPUS_COUNT 7e8 // what they are out of, where no list of words says

typedef struct {
    char *word; // as it should be written: lowercase, or Capitalized for names
    char *key;  // dictEncode()'s — what the corrector matches typed words against
    uint8_t len;
    float logProb;
    uint8_t hist[DICT_HIST_SIZE];
} Word;

static Word *g_words = NULL;
static size_t g_count = 0;
static int g_lenStart[MAX_DICT_WORD_LEN + 2]; // g_words index where each length begins
static int32_t g_table[TABLE_CAPACITY];      // word index + 1; 0 = empty
static bool g_hasLexicon = false;

bool dictHasLexicon(void) { return g_hasLexicon; }

// --- keys (see dictEncode()) --------------------------------------------

static uint32_t g_letters[128]; // the letter each byte from 0x80 on stands for
static size_t g_letterCount = 0;

size_t dictEncode(const char *word, char *key, size_t size) {
    size_t n = 0;
    for (size_t i = 0, len; word[i]; i += len) {
        uint32_t cp = utf8Lower(utf8At(word + i, &len));
        if (n + 1 >= size) return 0;
        if (cp < 0x80) {
            key[n++] = (char)cp;
            continue;
        }
        if (rulesPlainLetters() || !utf8IsLetter(cp)) return 0;
        size_t at = 0;
        while (at < g_letterCount && g_letters[at] != cp) at++;
        if (at == g_letterCount) {
            if (g_letterCount == sizeof(g_letters) / sizeof(g_letters[0])) return 0;
            g_letters[g_letterCount++] = cp;
        }
        key[n++] = (char)(0x80 + at);
    }
    key[n] = '\0';
    return n;
}

char dictBase(char c) {
    unsigned char u = (unsigned char)c;
    if (u < 0x80) return c;
    char base = u - 0x80u < g_letterCount ? utf8Base(g_letters[u - 0x80]) : 0;
    return base ? base : c;
}

// --- hunspell (optional) ------------------------------------------------

typedef void *(*HunCreateFn)(const char *aff, const char *dic);
typedef void (*HunDestroyFn)(void *handle);
typedef int (*HunSpellFn)(void *handle, const char *word);
typedef int (*HunAddDicFn)(void *handle, const char *dicPath);
typedef int (*HunAddFn)(void *handle, const char *word);
typedef char *(*HunEncodingFn)(void *handle);

static void *g_hunLib = NULL;
static HunDestroyFn g_hunDestroy = NULL;
static HunSpellFn g_hunSpell = NULL;
static HunAddDicFn g_hunAddDic = NULL;
static HunAddFn g_hunAdd = NULL;

// The first is the language's; the others only say what is right too
// ("colour" isn't a typo in en_US either).
#define MAX_HUNS 4
static struct {
    void *h;
    iconv_t conv; // takes words in the dictionary's own encoding, for some languages still not UTF-8; else -1
} g_huns[MAX_HUNS];
static size_t g_hunCount = 0;

static const char *hunWord(size_t i, const char *word, char *buf, size_t size) {
    if (g_huns[i].conv == (iconv_t)-1) return word;
    char *in = (char *)word, *out = buf;
    size_t inLeft = strlen(word), outLeft = size - 1;
    iconv(g_huns[i].conv, NULL, NULL, NULL, NULL);
    if (iconv(g_huns[i].conv, &in, &inLeft, &out, &outLeft) == (size_t)-1) return NULL; // it has no such letters
    *out = '\0';
    return buf;
}
static bool hunSpellIn(size_t i, const char *word) {
    char buf[256];
    const char *w = i < g_hunCount ? hunWord(i, word, buf, sizeof(buf)) : NULL;
    return w && g_hunSpell(g_huns[i].h, w);
}
static bool hunSpell(const char *word) { return hunSpellIn(0, word); }
static void hunAdd(const char *word) {
    char buf[256];
    const char *w = g_hunCount && g_hunAdd ? hunWord(0, word, buf, sizeof(buf)) : NULL;
    if (w) g_hunAdd(g_huns[0].h, w);
}

static bool openHun(HunCreateFn create, HunEncodingFn encoding, const char *aff, const char *dic) {
    FILE *probe = fopen(dic, "r");
    if (!probe) return false;
    fclose(probe);
    void *h = create(aff, dic);
    if (!h) return false;
    const char *enc = encoding ? encoding(h) : NULL;
    g_huns[g_hunCount].h = h;
    g_huns[g_hunCount++].conv = enc && *enc && strcasecmp(enc, "UTF-8") != 0 ? iconv_open(enc, "UTF-8") : (iconv_t)-1;
    return true;
}

static void loadHunspell(const char *affPath, const char *dicPath, const char *const *names) {
    static const char *const libs[] = { "libhunspell-1.7.so.0", "libhunspell.so.0", "libhunspell.so" };
    static const char *const dirs[] = { "/usr/share/hunspell", "/usr/share/myspell", "/usr/share/myspell/dicts" };
    const bool own = affPath && *affPath && dicPath && *dicPath;
    if (!own && !names) return;
    for (size_t i = 0; i < sizeof(libs) / sizeof(libs[0]) && !g_hunLib; ++i) {
        g_hunLib = dlopen(libs[i], RTLD_NOW | RTLD_LOCAL);
    }
    if (!g_hunLib) {
        fprintf(stderr, "[autocorrect] hunspell not found — only lexicon words count as correct\n");
        return;
    }
    HunCreateFn create = (HunCreateFn)dlsym(g_hunLib, "Hunspell_create");
    HunEncodingFn encoding = (HunEncodingFn)dlsym(g_hunLib, "Hunspell_get_dic_encoding");
    g_hunDestroy = (HunDestroyFn)dlsym(g_hunLib, "Hunspell_destroy");
    g_hunSpell = (HunSpellFn)dlsym(g_hunLib, "Hunspell_spell");
    g_hunAddDic = (HunAddDicFn)dlsym(g_hunLib, "Hunspell_add_dic");
    g_hunAdd = (HunAddFn)dlsym(g_hunLib, "Hunspell_add");
    if (create && g_hunDestroy && g_hunSpell) {
        if (own) openHun(create, encoding, affPath, dicPath);
        for (size_t n = 0; !own && names[n] && g_hunCount < MAX_HUNS; ++n) {
            for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
                char aff[256], dic[256];
                snprintf(aff, sizeof(aff), "%s/%.64s.aff", dirs[i], names[n]);
                snprintf(dic, sizeof(dic), "%s/%.64s.dic", dirs[i], names[n]);
                if (openHun(create, encoding, aff, dic)) break;
            }
            if (g_hunCount == 0) break; // the others only add to the first
        }
    }
    if (g_hunCount == 0) {
        fprintf(stderr, "[autocorrect] no hunspell dictionary — only lexicon words count as correct\n");
        dlclose(g_hunLib);
        g_hunLib = NULL;
    }
}

// --- lexicon --------------------------------------------------------------

static uint32_t hashWord(const char *s) {
    // FNV-1a
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char*)s; *p; ++p) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

// Lowercase letters and apostrophes, optionally with a capital first
// letter ("English").
static bool isLexiconWord(const char *w) {
    size_t letters = 0;
    for (size_t i = 0, len; w[i]; i += len, ++letters) {
        uint32_t cp = utf8At(w + i, &len);
        if (cp == '\'') continue;
        if (!utf8IsLetter(cp) || (cp >= 0x80 && rulesPlainLetters()) || (i > 0 && utf8IsUpper(cp))) return false;
    }
    return letters >= 1 && letters <= MAX_DICT_WORD_LEN;
}

// Length, then key, then most frequent first — so duplicates (a word both
// in the lexicon and a user file) sit together with the entry to keep first.
static int cmpByLength(const void *a, const void *b) {
    const Word *x = a, *y = b;
    if (x->len != y->len) return (int)x->len - (int)y->len;
    int c = strcmp(x->key, y->key);
    if (c) return c;
    return (x->logProb < y->logProb) - (x->logProb > y->logProb);
}

static size_t g_cap = 0;
static double g_total = 0; // sum of counts, for turning them into probabilities

// Appends a word with a raw count (logProb holds the count until
// finalizeLexicon() converts it). Silently skips anything the lexicon can't
// represent — such words can still be valid via hunspell, just not targets.
// Without keepCapital a capitalized word is stored lowercase: extra
// dictionaries capitalize trade names and the odd arbitrary entry
// ("Scleral"), which shouldn't turn "scleral" into a "correction".
static void addWord(const char *word, size_t len, double count, bool keepCapital) {
    char text[MAX_DICT_WORD_BYTES + 1], key[MAX_DICT_WORD_LEN + 1];
    if (count <= 0 || len > MAX_DICT_WORD_BYTES) return;
    memcpy(text, word, len);
    text[len] = '\0';
    if (!isLexiconWord(text) || !(len = dictEncode(text, key, sizeof(key)))) return;
    if (!keepCapital && !utf8CaseFirst(text, false, text, sizeof(text))) return;
    if (g_count == g_cap) {
        g_cap = g_cap ? g_cap * 2 : (1 << 16);
        g_words = realloc(g_words, g_cap * sizeof(Word));
    }
    Word *w = &g_words[g_count++];
    memset(w, 0, sizeof(*w));
    w->word = strdup(text);
    w->key = strdup(key);
    w->len = (uint8_t)len;
    w->logProb = (float)count;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)dictBase(w->key[i]);
        if (c == '\'') w->hist[26]++;
        else if (c >= 'a' && c <= 'z') w->hist[c - 'a']++;
        else w->hist[c % 26]++;
    }
    g_total += count;
}

static bool loadFrequencyList(const char *freqPath) {
    FILE *f = fopen(freqPath, "r");
    if (!f) {
        fprintf(stderr, "[autocorrect] can't read lexicon %s\n", freqPath);
        return false;
    }
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#') continue;
        char *space = strchr(line, ' ');
        if (!space) continue;
        addWord(line, (size_t)(space - line), strtod(space + 1, NULL), true);
    }
    fclose(f);
    return true;
}

// The personal words, sorted once loaded (see dictIsPersonal()).
static char **g_personal = NULL;
static size_t g_personalCount = 0, g_personalCap = 0;

static void addPersonal(const char *word) {
    if (g_personalCount == g_personalCap) {
        g_personalCap = g_personalCap ? g_personalCap * 2 : 64;
        g_personal = realloc(g_personal, g_personalCap * sizeof(*g_personal));
    }
    g_personal[g_personalCount++] = strdup(word);
}
static int cmpWords(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// A personal word list (personal.h: the person's own, and while they share
// them the ones GTK apps keep): one word per line ('#' comments tolerated). Each is valid as typed
// (registered with hunspell too, so "COVID-19" or "McBurney" work) and,
// where the lexicon can hold it, a correction target.
static void loadWordList(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *w = line;
        while (isspace((unsigned char)*w)) w++;
        size_t len = strlen(w);
        while (len > 0 && isspace((unsigned char)w[len - 1])) w[--len] = '\0';
        if (len == 0 || len > MAX_DICT_WORD_BYTES) continue;
        hunAdd(w);
        addPersonal(w);
        addWord(w, len, USER_WORD_COUNT, true);
    }
    fclose(f);
}

// Adds whichever of the rules' plurals ("+s", "y+ies": what goes, what
// comes) of `root` hunspell accepts (with the extra dictionaries already
// loaded, their affix flags included).
static void addPlurals(const char *root, size_t len) {
    char form[MAX_DICT_WORD_BYTES + 1];
    for (const char *const *p = rulesPlurals(); *p; ++p) {
        const char *plus = strchr(*p, '+');
        size_t cut = plus ? (size_t)(plus - *p) : 0;
        if (!plus || len <= cut || memcmp(root + len - cut, *p, cut) != 0) continue;
        if (snprintf(form, sizeof(form), "%.*s%s", (int)(len - cut), root, plus + 1) >= (int)sizeof(form)) continue;
        if (hunSpell(form)) addWord(form, strlen(form), EXTRA_DIC_WORD_COUNT, false);
    }
}

// <userDir>/dicts/*.dic: extra hunspell word lists (e.g. medical terms,
// see data/install-medical-dict.sh), read with the dictionary's affix rules. Every
// root — and its plural, where its flags give it one — becomes a
// low-frequency, lowercase correction target (and so, via the lexicon
// fallback in dictIsWord(), valid in lowercase too).
static void loadOneDicFile(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (g_hunCount && g_hunAddDic) g_hunAddDic(g_huns[0].h, path);

    size_t before = g_count;
    char line[256];
    bool firstLine = true;
    while (fgets(line, sizeof(line), f)) {
        if (firstLine) { firstLine = false; continue; } // entry count
        char *cut = line;
        while (*cut && *cut != '/' && !isspace((unsigned char)*cut)) cut++;
        bool hasFlags = *cut == '/';
        size_t len = (size_t)(cut - line);
        if (len == 0) continue;
        addWord(line, len, EXTRA_DIC_WORD_COUNT, false);
        if (hasFlags && g_hunCount) addPlurals(line, len);
    }
    fclose(f);
    fprintf(stderr, "[autocorrect] loaded %zu words from %s\n", g_count - before, path);
}

static void loadExtraDics(const char *userDir) {
    char dirPath[1024];
    snprintf(dirPath, sizeof(dirPath), "%s/dicts", userDir);
    DIR *dir = opendir(dirPath);
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir))) {
        size_t nameLen = strlen(e->d_name);
        if (nameLen < 5 || strcmp(e->d_name + nameLen - 4, ".dic") != 0) continue;
        char path[1280];
        snprintf(path, sizeof(path), "%s/%s", dirPath, e->d_name);
        loadOneDicFile(path);
    }
    closedir(dir);
}

// Sorts, drops duplicate keys (keeping the most frequent), converts counts
// to log probabilities and builds the length index and hash table.
static void finalizeLexicon(void) {
    if (g_count) qsort(g_words, g_count, sizeof(Word), cmpByLength);
    size_t kept = 0;
    for (size_t i = 0; i < g_count; ++i) {
        if (kept > 0 && strcmp(g_words[kept - 1].key, g_words[i].key) == 0) {
            g_total -= g_words[i].logProb;
            free(g_words[i].word);
            free(g_words[i].key);
            continue;
        }
        g_words[kept++] = g_words[i];
    }
    g_count = kept;

    for (size_t i = 0; i < g_count; ++i) {
        g_words[i].logProb = (float)log(g_words[i].logProb / g_total);
    }
    for (size_t len = 0, i = 0; len <= MAX_DICT_WORD_LEN + 1; ++len) {
        while (i < g_count && g_words[i].len < len) i++;
        g_lenStart[len] = (int)i;
    }
    memset(g_table, 0, sizeof(g_table));
    for (size_t i = 0; i < g_count; ++i) {
        uint32_t idx = hashWord(g_words[i].key) & (TABLE_CAPACITY - 1);
        while (g_table[idx]) idx = (idx + 1) & (TABLE_CAPACITY - 1);
        g_table[idx] = (int32_t)i + 1;
    }
}

bool dictInitWithConfig(const DictConfig *cfg) {
    dictFree();
    g_total = 0;
    g_letterCount = 0;
    loadHunspell(cfg->affPath, cfg->dicPath, cfg->dictionaries);
    if (cfg->freqPath && *cfg->freqPath) {
        if (!loadFrequencyList(cfg->freqPath)) {
            dictFree();
            return false;
        }
    }
    if (g_total <= 0) g_total = CORPUS_COUNT;
    g_hasLexicon = g_count > 0 || g_hunCount > 0;
    for (size_t i = 0; cfg->extraDics && cfg->extraDics[i]; ++i) loadOneDicFile(cfg->extraDics[i]);
    if (cfg->userDir) loadExtraDics(cfg->userDir);
    for (size_t i = 0; cfg->wordLists && cfg->wordLists[i]; ++i) loadWordList(cfg->wordLists[i]);
    if (g_personalCount) qsort(g_personal, g_personalCount, sizeof(*g_personal), cmpWords);
    if (!g_hasLexicon && g_count == 0 && !cfg->wordListsOnly) {
        fprintf(stderr, "[autocorrect] lexicon is empty and no hunspell dictionary loaded\n");
        dictFree();
        return false;
    }
    finalizeLexicon();
    return true;
}

bool dictInit(const char *freqPath, const char *userDir, const char *const *wordLists) {
    DictConfig cfg = {
        .freqPath = freqPath,
        .dictionaries = rulesDictionaries("en_US"),
        .userDir = userDir,
        .wordLists = wordLists,
    };
    return dictInitWithConfig(&cfg);
}

// Words added since the dictionary was loaded (dictAddRuntimeWord()),
// checked when there's no hunspell to register them with.
#define MAX_RUNTIME_WORDS 64
static char g_runtimeWords[MAX_RUNTIME_WORDS][MAX_DICT_WORD_BYTES + 1];
static size_t g_runtimeCount = 0;

void dictFree(void) {
    for (size_t i = 0; i < g_count; ++i) {
        free(g_words[i].word);
        free(g_words[i].key);
    }
    free(g_words);
    g_words = NULL;
    g_count = g_cap = 0;
    memset(g_lenStart, 0, sizeof(g_lenStart));
    memset(g_table, 0, sizeof(g_table));
    for (size_t i = 0; i < g_personalCount; ++i) free(g_personal[i]);
    free(g_personal);
    g_personal = NULL;
    g_personalCount = g_personalCap = 0;
    for (size_t i = 0; i < g_hunCount; ++i) {
        g_hunDestroy(g_huns[i].h);
        if (g_huns[i].conv != (iconv_t)-1) iconv_close(g_huns[i].conv);
    }
    g_hunCount = 0;
    g_runtimeCount = 0; // their word list has them; another language's hasn't
    if (g_hunLib) dlclose(g_hunLib);
    g_hunLib = NULL;
    g_hasLexicon = false;
}

int dictFind(const char *word) {
    uint32_t idx = hashWord(word) & (TABLE_CAPACITY - 1);
    while (g_table[idx]) {
        int i = g_table[idx] - 1;
        if (strcmp(g_words[i].key, word) == 0) return i;
        idx = (idx + 1) & (TABLE_CAPACITY - 1);
    }
    return -1;
}

void dictAddRuntimeWord(const char *word) {
    hunAdd(word);
    if (g_runtimeCount < MAX_RUNTIME_WORDS && strlen(word) <= MAX_DICT_WORD_BYTES) {
        snprintf(g_runtimeWords[g_runtimeCount++], MAX_DICT_WORD_BYTES + 1, "%s", word);
    }
}

static bool isRuntimeWord(const char *word) {
    for (size_t i = 0; i < g_runtimeCount; ++i) {
        if (strcmp(g_runtimeWords[i], word) == 0) return true;
    }
    return false;
}

bool dictIsPersonal(const char *word) {
    char uncapped[256];
    const char *w = word;
    for (int i = 0; i < 2; ++i) {
        if (isRuntimeWord(w)) return true;
        if (g_personalCount && bsearch(&w, g_personal, g_personalCount, sizeof(*g_personal), cmpWords)) return true;
        if (!utf8CaseFirst(word, false, uncapped, sizeof(uncapped))) return false;
        w = uncapped;
    }
    return false;
}

bool dictIsWord(const char *word) {
    if (isRuntimeWord(word)) return true;
    for (size_t i = 0; i < g_hunCount; ++i) {
        if (hunSpellIn(i, word)) return true;
    }
    // Otherwise the lexicon (which also holds words hunspell lacks, like
    // "lol"): an entry as written, or a lowercase entry capitalized at the
    // start of a sentence — but not a name typed in lowercase.
    char key[MAX_DICT_WORD_LEN + 1], uncapped[MAX_DICT_WORD_BYTES + 1];
    if (strlen(word) > MAX_DICT_WORD_BYTES || !dictEncode(word, key, sizeof(key))) return false;
    int i = dictFind(key);
    if (i >= 0) {
        if (strcmp(g_words[i].word, word) == 0) return true;
        return utf8CaseFirst(word, false, uncapped, sizeof(uncapped)) && strcmp(g_words[i].word, uncapped) == 0;
    }
    // Where words elide ("l'homme", "dell'arte") a lexicon holds the parts.
    const char *elided = rulesElisions() && !g_hunCount ? strrchr(word, '\'') : NULL;
    return elided && elided > word && elided[1] && dictIsWord(elided + 1);
}

size_t dictSize(void) { return g_count; }
const char *dictWord(int index) { return g_words[index].word; }
const char *dictKey(int index) { return g_words[index].key; }
uint8_t dictWordLen(int index) { return g_words[index].len; }
float dictLogProb(int index) { return g_words[index].logProb; }
const uint8_t *dictHistogram(int index) { return g_words[index].hist; }

void dictLengthRange(size_t len, int *begin, int *end) {
    if (len < 1 || len > MAX_DICT_WORD_LEN) {
        *begin = *end = 0;
        return;
    }
    *begin = g_lenStart[len];
    *end = g_lenStart[len + 1];
}
