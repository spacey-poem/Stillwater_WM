// files-fuzz: a pack's data files, broken at random, read by this engine
// (they may be a stranger's, and it runs where typing is seen). Built with
// the address and undefined-behaviour sanitizers, not by default:
//   cmake --build <dir> --target files-fuzz && <dir>/files-fuzz [seconds] [seed]
#include "../corrector.h"
#include "../dict.h"
#include "../fixes.h"
#include "../rules.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static unsigned g_rand;
static unsigned rnd(unsigned n) {
    g_rand = g_rand * 1664525u + 1013904223u;
    return (g_rand >> 8) % n;
}

typedef struct {
    const char *name;
    char *data;
    size_t size;
    char path[300];
} File;

// Its first part, with bytes, lines and lengths gone wrong.
static void spoil(const File *f) {
    static const char *const odd[] = {"\xff", "\xc3", "\xf0\x9f\x98\x80", "é", "İ", "ß", "''''", " ", "\n", "\n\n", "[", "]", "{", "\"", "\\", "\\ud800", "-1", "1e999", "nan", "0", "+", "/", "#"};
    const size_t from = f->size > 6000 ? rnd((unsigned)(f->size - 6000)) : 0;
    size_t n = f->size > 6000 ? 6000 : f->size;
    char *b = malloc(n + 60000);
    memcpy(b, f->data + from, n);
    for (unsigned k = rnd(12); k > 0 && n > 0; --k) {
        const size_t at = rnd((unsigned)n);
        const char *s = odd[rnd(sizeof(odd) / sizeof(*odd))];
        const size_t len = strlen(s);
        switch (rnd(5)) {
        case 0: b[at] = (char)rnd(256); break;
        case 1: memmove(b + at + len, b + at, n - at), memcpy(b + at, s, len), n += len; break;
        case 2: n = at; break;
        case 3: { // a very long word
            const size_t run = rnd(4000);
            memmove(b + at + run, b + at, n - at), memset(b + at, 'a' + (int)rnd(26), run), n += run;
            break;
        }
        default: { // a piece gone
            const size_t cut = rnd(200) < n - at ? rnd(200) % (n - at) : 0;
            memmove(b + at, b + at + cut, n - at - cut), n -= cut;
        }
        }
    }
    FILE *out = fopen(f->path, "wb");
    if (!out) abort();
    fwrite(b, 1, n, out);
    fclose(out);
    free(b);
}

int main(int argc, char **argv) {
    const int seconds = argc > 1 ? atoi(argv[1]) : 20;
    g_rand = argc > 2 ? (unsigned)atoi(argv[2]) : (unsigned)time(NULL);
    fprintf(stderr, "seed %u\n", g_rand);
    char dir[] = "/tmp/sw-files-fuzz-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    File files[] = {{.name = "en_US.freq"}, {.name = "fixes.txt"}, {.name = "keyboard.json"}, {.name = "rules.json"}, {.name = "dicts/biomedical.dic"}};
    enum { FILES = sizeof(files) / sizeof(*files) };
    for (int i = 0; i < FILES; ++i) {
        char path[600];
        snprintf(path, sizeof(path), "%s/%s", EVAL_LEXICON_DIR, files[i].name);
        FILE *f = fopen(path, "rb");
        if (!f) return fprintf(stderr, "no %s\n", path), 1;
        fseek(f, 0, SEEK_END);
        files[i].size = (size_t)ftell(f);
        rewind(f);
        files[i].data = malloc(files[i].size);
        if (fread(files[i].data, 1, files[i].size, f) != files[i].size) return 1;
        fclose(f);
        snprintf(files[i].path, sizeof(files[i].path), "%s/%d", dir, i);
    }
    static const char *const words[] = {"teh", "Teh", "thequick", "l'homme", "étè", "xx", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "i", "recieve", "don;t", "\xc3", "ßß"};
    if (!freopen("/dev/null", "w", stderr)) return 1; // the engine says what it can't read
    const time_t end = time(NULL) + seconds;
    long rounds = 0;
    for (; time(NULL) < end; ++rounds) {
        for (int i = 0; i < FILES; ++i) spoil(&files[i]);
        rulesLoad(files[3].path);
        const char *dics[] = {files[4].path, NULL}, *lists[] = {files[rnd(FILES)].path, NULL};
        const DictConfig cfg = {.freqPath = files[0].path, .extraDics = dics, .wordLists = lists, .wordListsOnly = true};
        dictInitWithConfig(&cfg);
        fixesFree();
        fixesInit(files[1].path);
        correctorSetKeyboard(files[2].path);
        for (size_t w = 0; w < sizeof(words) / sizeof(*words); ++w) {
            const CheckRequest req = {.before = "", .word = words[w], .after = " ", .sentenceStart = w % 2};
            Verdict v;
            correctorCheck(&req, &v);
            dictIsPersonal(words[w]);
        }
    }
    dictFree();
    for (int i = 0; i < FILES; ++i) unlink(files[i].path), free(files[i].data);
    rmdir(dir);
    printf("files-fuzz: %ld rounds, nothing wrong\n", rounds);
    return 0;
}
