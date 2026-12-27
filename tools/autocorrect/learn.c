#include "learn.h"
#include "utf8.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>

#define REPEAT_SIGHTINGS 3
#define REPEAT_DAYS 2
#define MAX_CANDIDATES 4096
#define MAX_FIELD_SEEN 128
#define MAX_LEARN_WORD 63

typedef enum { STATE_COUNTING = 'c', STATE_SUGGESTED = 's', STATE_NEVER = 'n' } State;

typedef struct {
    uint64_t hash;
    uint32_t sightings;
    uint32_t days;    // distinct days seen on
    int64_t lastDay;
    int64_t lastUse;  // day last touched, for evicting stale entries
    char state;
} Candidate;

static char g_dir[1024];
static uint8_t g_key[16];
static Candidate g_cands[MAX_CANDIDATES];
static size_t g_count = 0;
static uint64_t g_fieldSeen[MAX_FIELD_SEEN];
static size_t g_fieldSeenCount = 0;

static int64_t systemToday(void) {
    time_t now = time(NULL);
    struct tm local;
    localtime_r(&now, &local);
    // Local calendar day, so "2 different days" means what the user expects.
    return (int64_t)(now + local.tm_gmtoff) / 86400;
}
int64_t (*learnToday)(void) = systemToday;

// --- SipHash-2-4 (reference algorithm, 64-bit output) -----------------

#define ROTL(x, b) (uint64_t)(((x) << (b)) | ((x) >> (64 - (b))))
#define SIPROUND do { \
    v0 += v1; v1 = ROTL(v1, 13); v1 ^= v0; v0 = ROTL(v0, 32); \
    v2 += v3; v3 = ROTL(v3, 16); v3 ^= v2; \
    v0 += v3; v3 = ROTL(v3, 21); v3 ^= v0; \
    v2 += v1; v1 = ROTL(v1, 17); v1 ^= v2; v2 = ROTL(v2, 32); \
} while (0)

static uint64_t load64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

static uint64_t siphash(const uint8_t *in, size_t len, const uint8_t key[16]) {
    uint64_t k0 = load64(key), k1 = load64(key + 8);
    uint64_t v0 = 0x736f6d6570736575ULL ^ k0, v1 = 0x646f72616e646f6dULL ^ k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ k0, v3 = 0x7465646279746573ULL ^ k1;
    const uint8_t *end = in + (len - len % 8);
    for (; in != end; in += 8) {
        uint64_t m = load64(in);
        v3 ^= m; SIPROUND; SIPROUND; v0 ^= m;
    }
    uint64_t b = ((uint64_t)len) << 56;
    for (size_t i = 0; i < len % 8; ++i) b |= ((uint64_t)in[i]) << (8 * i);
    v3 ^= b; SIPROUND; SIPROUND; v0 ^= b;
    v2 ^= 0xff; SIPROUND; SIPROUND; SIPROUND; SIPROUND;
    return v0 ^ v1 ^ v2 ^ v3;
}

static uint64_t hashWord(const char *word) {
    return siphash((const uint8_t*)word, strlen(word), g_key);
}

// --- persistence --------------------------------------------------------

static void pathFor(char *out, size_t size, const char *name) {
    snprintf(out, size, "%.1000s/%s", g_dir, name);
}

static void save(void) {
    char path[1100], tmp[1110];
    pathFor(path, sizeof(path), "learning.tsv");
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "# myshell-autocorrect learning state v1 — salted word hashes, no plain text\nkey\t");
    for (int i = 0; i < 16; ++i) fprintf(f, "%02x", g_key[i]);
    fprintf(f, "\n");
    for (size_t i = 0; i < g_count; ++i) {
        const Candidate *c = &g_cands[i];
        fprintf(f, "%016llx\t%u\t%u\t%lld\t%lld\t%c\n", (unsigned long long)c->hash, c->sightings,
                c->days, (long long)c->lastDay, (long long)c->lastUse, c->state);
    }
    if (fclose(f) == 0) rename(tmp, path);
}

static bool load(void) {
    char path[1100];
    pathFor(path, sizeof(path), "learning.tsv");
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool haveKey = false;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#') continue;
        if (strncmp(line, "key\t", 4) == 0) {
            haveKey = true;
            for (int i = 0; i < 16; ++i) {
                unsigned v = 0;
                if (sscanf(line + 4 + 2 * i, "%2x", &v) != 1) haveKey = false;
                g_key[i] = (uint8_t)v;
            }
            continue;
        }
        if (g_count == MAX_CANDIDATES) break;
        Candidate c;
        unsigned long long hash;
        long long lastDay, lastUse;
        if (sscanf(line, "%llx\t%u\t%u\t%lld\t%lld\t%c", &hash, &c.sightings, &c.days,
                   &lastDay, &lastUse, &c.state) != 6) continue;
        c.hash = hash;
        c.lastDay = lastDay;
        c.lastUse = lastUse;
        g_cands[g_count++] = c;
    }
    fclose(f);
    if (!haveKey) g_count = 0; // counters are meaningless without their key
    return haveKey;
}

static void newKey(void) {
    FILE *r = fopen("/dev/urandom", "rb");
    if (!r || fread(g_key, 1, sizeof(g_key), r) != sizeof(g_key)) {
        // Shouldn't happen on Linux; a time-based key still beats none.
        uint64_t t = (uint64_t)time(NULL) ^ (uint64_t)(uintptr_t)&g_key;
        memcpy(g_key, &t, sizeof(t));
        memcpy(g_key + 8, &t, sizeof(t));
    }
    if (r) fclose(r);
}

static void mkdirs(const char *dir) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", dir);
    for (char *p = buf + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(buf, 0700);
        *p = '/';
    }
    mkdir(buf, 0700);
}

void learnInit(const char *dataDir) {
    snprintf(g_dir, sizeof(g_dir), "%s", dataDir);
    g_count = 0;
    g_fieldSeenCount = 0;
    mkdirs(g_dir);
    if (!load()) {
        newKey();
        save();
    }
}

void learnFree(void) {
    g_count = 0;
}

// --- counting -------------------------------------------------------------

// Lowercase letters with internal apostrophes, 3+ long: no names, numbers,
// codes or fragments of URLs.
static bool eligible(const char *word) {
    size_t len = strlen(word);
    if (len < 3 || len > MAX_LEARN_WORD) return false;
    for (size_t i = 0, n; i < len; i += n) {
        uint32_t c = utf8At(word + i, &n);
        if (utf8IsLetter(c) && !utf8IsUpper(c)) continue;
        if ((c == '\'' || c == UTF8_APOSTROPHE) && i > 0 && i + n < len) continue;
        return false;
    }
    return true;
}

static Candidate *findOrAdd(uint64_t hash) {
    for (size_t i = 0; i < g_count; ++i) {
        if (g_cands[i].hash == hash) return &g_cands[i];
    }
    if (g_count == MAX_CANDIDATES) {
        // Evict the longest-untouched counting entry; decisions are kept.
        size_t victim = MAX_CANDIDATES;
        for (size_t i = 0; i < g_count; ++i) {
            if (g_cands[i].state != STATE_COUNTING) continue;
            if (victim == MAX_CANDIDATES || g_cands[i].lastUse < g_cands[victim].lastUse) victim = i;
        }
        if (victim == MAX_CANDIDATES) return NULL;
        g_cands[victim] = g_cands[--g_count];
    }
    Candidate *c = &g_cands[g_count++];
    memset(c, 0, sizeof(*c));
    c->hash = hash;
    c->state = STATE_COUNTING;
    c->lastDay = -1;
    return c;
}

static void suggest(Candidate *c, const char *word, const char *source) {
    char path[1100];
    pathFor(path, sizeof(path), "suggestions.tsv");
    FILE *f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "%s\t%s\t%lld\n", word, source, (long long)time(NULL));
    fclose(f);
    c->state = STATE_SUGGESTED;
}

void learnBeginField(void) {
    g_fieldSeenCount = 0;
}

void learnObserveUnknown(const char *word) {
    if (!eligible(word)) return;
    uint64_t h = hashWord(word);
    for (size_t i = 0; i < g_fieldSeenCount; ++i) {
        if (g_fieldSeen[i] == h) return; // already counted in this field
    }
    if (g_fieldSeenCount < MAX_FIELD_SEEN) g_fieldSeen[g_fieldSeenCount++] = h;

    Candidate *c = findOrAdd(h);
    if (!c || c->state != STATE_COUNTING) return;
    int64_t today = learnToday();
    c->sightings++;
    if (c->lastDay != today) {
        c->days++;
        c->lastDay = today;
    }
    c->lastUse = today;
    if (c->sightings >= REPEAT_SIGHTINGS && c->days >= REPEAT_DAYS) suggest(c, word, "repeat");
    save();
}

void learnNoteUndo(const char *word) {
    if (!eligible(word)) return;
    Candidate *c = findOrAdd(hashWord(word));
    if (!c || c->state != STATE_COUNTING) return;
    c->lastUse = learnToday();
    suggest(c, word, "undo");
    save();
}

// --- decisions ------------------------------------------------------------

// Rewrites suggestions.tsv without `word`.
static void dropSuggestion(const char *word) {
    char path[1100], tmp[1110];
    pathFor(path, sizeof(path), "suggestions.tsv");
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *in = fopen(path, "r");
    if (!in) return;
    FILE *out = fopen(tmp, "w");
    if (!out) { fclose(in); return; }
    char line[256];
    size_t wl = strlen(word);
    while (fgets(line, sizeof(line), in)) {
        if (strncmp(line, word, wl) == 0 && line[wl] == '\t') continue;
        fputs(line, out);
    }
    fclose(in);
    if (fclose(out) == 0) rename(tmp, path);
}

void learnNoteAdded(const char *word) {
    dropSuggestion(word);
    if (!eligible(word)) return;
    Candidate *c = findOrAdd(hashWord(word));
    if (!c) return;
    c->state = STATE_COUNTING;
    c->sightings = c->days = 0;
    c->lastDay = -1;
    c->lastUse = learnToday();
    save();
}

void learnProcessDecisions(void) {
    char path[1100], taken[1120];
    pathFor(path, sizeof(path), "decisions.txt");
    snprintf(taken, sizeof(taken), "%s.processing", path);
    // Renaming first means anything the shell appends meanwhile lands in a
    // fresh decisions.txt and is picked up next time, never lost.
    if (rename(path, taken) != 0) return;
    FILE *f = fopen(taken, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        const char *word = line, *action = tab + 1;
        dropSuggestion(word);
        if (!eligible(word)) continue;
        Candidate *c = findOrAdd(hashWord(word));
        if (!c) continue;
        c->lastUse = learnToday();
        if (strcmp(action, "never") == 0) {
            c->state = STATE_NEVER;
        } else {
            // added: the dictionary has it now, nothing left to count;
            // dismissed ("not now"): start counting afresh.
            c->state = STATE_COUNTING;
            c->sightings = c->days = 0;
            c->lastDay = -1;
        }
    }
    fclose(f);
    remove(taken);
    save();
}
