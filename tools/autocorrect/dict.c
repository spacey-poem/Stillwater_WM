#include "dict.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <dlfcn.h>
#include <dirent.h>

#define MAX_DICT_WORD_LEN 32
#define TABLE_CAPACITY (1u << 19) // hash slots, well under 0.5 load with extra dictionaries

// Corpus-scale counts (en_US.freq's) given to words that come without one.
// A word the user added is treated as fairly common for them; a term from an
// extra dictionary (e.g. medical) as rare — reachable as a correction, but
// never preferred over an everyday word at the same distance.
#define USER_WORD_COUNT 10000.0
#define EXTRA_DIC_WORD_COUNT 30.0

typedef struct {
    char *word; // as it should be written: lowercase, or Capitalized for names
    char *key;  // lowercase — what the corrector matches typed words against
    uint8_t len;
    float logProb;
    uint8_t hist[DICT_HIST_SIZE];
} Word;

static Word *g_words = NULL;
static size_t g_count = 0;
static int g_lenStart[MAX_DICT_WORD_LEN + 2]; // g_words index where each length begins
static int32_t g_table[TABLE_CAPACITY];      // word index + 1; 0 = empty
static bool g_utf8Mode = false;

bool dictIsUtf8Mode(void) { return g_utf8Mode; }

// --- hunspell (optional) ------------------------------------------------

typedef void *(*HunCreateFn)(const char *aff, const char *dic);
typedef void (*HunDestroyFn)(void *handle);
typedef int (*HunSpellFn)(void *handle, const char *word);
typedef int (*HunAddDicFn)(void *handle, const char *dicPath);
typedef int (*HunAddFn)(void *handle, const char *word);

static void *g_hunLib = NULL;
static void *g_hun = NULL;   // en_US
static void *g_hunGB = NULL; // en_GB, if installed: "colour" isn't a typo either
static HunDestroyFn g_hunDestroy = NULL;
static HunSpellFn g_hunSpell = NULL;
static HunAddDicFn g_hunAddDic = NULL;
static HunAddFn g_hunAdd = NULL;

static void loadHunspell(const char *affPath, const char *dicPath) {
    static const char *const libs[] = { "libhunspell-1.7.so.0", "libhunspell.so.0", "libhunspell.so" };
    static const char *const bases[] = {
        "/usr/share/hunspell/en_US", "/usr/share/myspell/en_US", "/usr/share/myspell/dicts/en_US",
    };
    for (size_t i = 0; i < sizeof(libs) / sizeof(libs[0]) && !g_hunLib; ++i) {
        g_hunLib = dlopen(libs[i], RTLD_NOW | RTLD_LOCAL);
    }
    if (!g_hunLib) {
        fprintf(stderr, "[autocorrect] hunspell not found — only lexicon words count as correct\n");
        return;
    }
    HunCreateFn create = (HunCreateFn)dlsym(g_hunLib, "Hunspell_create");
    g_hunDestroy = (HunDestroyFn)dlsym(g_hunLib, "Hunspell_destroy");
    g_hunSpell = (HunSpellFn)dlsym(g_hunLib, "Hunspell_spell");
    g_hunAddDic = (HunAddDicFn)dlsym(g_hunLib, "Hunspell_add_dic");
    g_hunAdd = (HunAddFn)dlsym(g_hunLib, "Hunspell_add");
    if (create && g_hunDestroy && g_hunSpell) {
        if (affPath && *affPath && dicPath && *dicPath) {
            FILE *probe = fopen(dicPath, "r");
            if (probe) {
                fclose(probe);
                g_hun = create(affPath, dicPath);
            }
        } else {
            for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]) && !g_hun; ++i) {
                char aff[256], dic[256];
                snprintf(aff, sizeof(aff), "%s.aff", bases[i]);
                snprintf(dic, sizeof(dic), "%s.dic", bases[i]);
                FILE *probe = fopen(dic, "r");
                if (!probe) continue;
                fclose(probe);
                g_hun = create(aff, dic);
            }
        }
    }
    if (!g_hun) {
        fprintf(stderr, "[autocorrect] no hunspell dictionary — only lexicon words count as correct\n");
        dlclose(g_hunLib);
        g_hunLib = NULL;
        return;
    }
    if (!dicPath || !*dicPath) {
        FILE *probe = fopen("/usr/share/hunspell/en_GB.dic", "r");
        if (probe) {
            fclose(probe);
            g_hunGB = create("/usr/share/hunspell/en_GB.aff", "/usr/share/hunspell/en_GB.dic");
        }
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
// letter ("English"). In utf8Mode, non-ASCII UTF-8 letters are allowed too.
static bool isLexiconWord(const char *w, size_t len) {
    if (len < 1 || len > MAX_DICT_WORD_LEN) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)w[i];
        if (g_utf8Mode && c >= 0x80) continue;
        if (i == 0 && c >= 'A' && c <= 'Z') continue;
        if ((c < 'a' || c > 'z') && c != '\'') return false;
    }
    return true;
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
    if (count <= 0 || !isLexiconWord(word, len)) return;
    if (g_count == g_cap) {
        g_cap = g_cap ? g_cap * 2 : (1 << 16);
        g_words = realloc(g_words, g_cap * sizeof(Word));
    }
    Word *w = &g_words[g_count++];
    memset(w, 0, sizeof(*w));
    w->word = strndup(word, len);
    w->key = strndup(word, len);
    w->key[0] = (char)tolower((unsigned char)w->key[0]);
    if (!keepCapital) w->word[0] = w->key[0];
    w->len = (uint8_t)len;
    w->logProb = (float)count;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)w->key[i];
        if (c == '\'') w->hist[26]++;
        else if (c >= 'a' && c <= 'z') w->hist[c - 'a']++;
        else if (g_utf8Mode && c >= 0x80) w->hist[c % 26]++;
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

// A personal word list — Enchant's ~/.config/enchant/en_US.dic, which
// "Add to Dictionary" in GTK apps and Settings > Keyboard & input both
// write: one word per line ('#' comments tolerated). Each is valid as typed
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
        if (len == 0 || len > MAX_DICT_WORD_LEN) continue;
        if (g_hun && g_hunAdd) g_hunAdd(g_hun, w);
        addWord(w, len, USER_WORD_COUNT, true);
    }
    fclose(f);
}

// Adds whichever regular plural of `root` hunspell accepts (with the extra
// dictionaries already loaded, their affix flags included).
static void addPlural(const char *root, size_t len) {
    char form[MAX_DICT_WORD_LEN + 4];
    if (len + 3 > MAX_DICT_WORD_LEN) return;
    static const char *const suffixes[] = { "s", "es" };
    for (size_t i = 0; i < 2; ++i) {
        snprintf(form, sizeof(form), "%.*s%s", (int)len, root, suffixes[i]);
        if (g_hunSpell(g_hun, form)) addWord(form, strlen(form), EXTRA_DIC_WORD_COUNT, false);
    }
    if (len > 1 && root[len - 1] == 'y') {
        snprintf(form, sizeof(form), "%.*sies", (int)(len - 1), root);
        if (g_hunSpell(g_hun, form)) addWord(form, strlen(form), EXTRA_DIC_WORD_COUNT, false);
    }
}

// <userDir>/dicts/*.dic: extra hunspell word lists (e.g. medical terms,
// see data/install-medical-dict.sh), read with en_US's affix rules. Every
// root — and its plural, where its flags give it one — becomes a
// low-frequency, lowercase correction target (and so, via the lexicon
// fallback in dictIsWord(), valid in lowercase too).
static void loadOneDicFile(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (g_hun && g_hunAddDic) g_hunAddDic(g_hun, path);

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
        if (hasFlags && g_hun && !g_utf8Mode) addPlural(line, len);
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
    qsort(g_words, g_count, sizeof(Word), cmpByLength);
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
    g_words = NULL;
    g_count = g_cap = 0;
    g_total = 0;
    g_utf8Mode = cfg && cfg->utf8Mode;
    loadHunspell(cfg ? cfg->affPath : NULL, cfg ? cfg->dicPath : NULL);
    if (cfg && cfg->freqPath && *cfg->freqPath) {
        if (!loadFrequencyList(cfg->freqPath)) {
            dictFree();
            return false;
        }
    }
    if (cfg && cfg->extraDics) {
        for (size_t i = 0; cfg->extraDics[i]; ++i) loadOneDicFile(cfg->extraDics[i]);
    }
    if (cfg && cfg->userDir) loadExtraDics(cfg->userDir);
    if (cfg && cfg->wordLists) {
        for (size_t i = 0; cfg->wordLists[i]; ++i) loadWordList(cfg->wordLists[i]);
    }
    if (g_count == 0 && !g_hun) {
        fprintf(stderr, "[autocorrect] lexicon is empty and no hunspell dictionary loaded\n");
        dictFree();
        return false;
    }
    if (g_count > 0) finalizeLexicon();
    else {
        for (size_t len = 0; len <= MAX_DICT_WORD_LEN + 1; ++len) g_lenStart[len] = 0;
        memset(g_table, 0, sizeof(g_table));
    }
    return true;
}

bool dictInit(const char *freqPath, const char *userDir, const char *const *wordLists) {
    DictConfig cfg = {
        .freqPath = freqPath,
        .affPath = NULL,
        .dicPath = NULL,
        .userDir = userDir,
        .extraDics = NULL,
        .wordLists = wordLists,
        .utf8Mode = false,
    };
    return dictInitWithConfig(&cfg);
}

void dictFree(void) {
    for (size_t i = 0; i < g_count; ++i) {
        free(g_words[i].word);
        free(g_words[i].key);
    }
    free(g_words);
    g_words = NULL;
    g_count = g_cap = 0;
    if (g_hun) g_hunDestroy(g_hun);
    if (g_hunGB) g_hunDestroy(g_hunGB);
    if (g_hunLib) dlclose(g_hunLib);
    g_hun = g_hunGB = g_hunLib = NULL;
    g_utf8Mode = false;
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

// Words added this session (dictAddRuntimeWord()), checked when there's no
// hunspell to register them with.
#define MAX_RUNTIME_WORDS 64
static char g_runtimeWords[MAX_RUNTIME_WORDS][MAX_DICT_WORD_LEN + 1];
static size_t g_runtimeCount = 0;

void dictAddRuntimeWord(const char *word) {
    if (g_hun && g_hunAdd) g_hunAdd(g_hun, word);
    if (g_runtimeCount < MAX_RUNTIME_WORDS && strlen(word) <= MAX_DICT_WORD_LEN) {
        snprintf(g_runtimeWords[g_runtimeCount++], MAX_DICT_WORD_LEN + 1, "%s", word);
    }
}

bool dictIsWord(const char *word) {
    for (size_t i = 0; i < g_runtimeCount; ++i) {
        if (strcmp(g_runtimeWords[i], word) == 0) return true;
    }
    if (g_hun && g_hunSpell(g_hun, word)) return true;
    if (g_hunGB && g_hunSpell(g_hunGB, word)) return true;
    // Otherwise the lexicon (which also holds words hunspell lacks, like
    // "lol"): an entry as written, or a lowercase entry capitalized at the
    // start of a sentence — but not a name typed in lowercase.
    char key[MAX_DICT_WORD_LEN + 1];
    size_t len = strlen(word);
    if (len == 0 || len > MAX_DICT_WORD_LEN) return false;
    memcpy(key, word, len + 1);
    key[0] = (char)tolower((unsigned char)key[0]);
    int i = dictFind(key);
    if (i < 0) return false;
    return strcmp(g_words[i].word, word) == 0 || strcmp(g_words[i].word, key) == 0;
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
