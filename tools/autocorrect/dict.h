#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

// The corrector's two views of "English":
//
//  * The lexicon: words it may correct *to*, each with a corpus log
//    probability, loaded from data/en_US.freq (see data/gen-freq.py).
//    Stored sorted by length so a candidate scan only touches words within
//    a couple of letters of the typed word's length.
//
//  * Validity: whether a typed word needs correcting at all. That's
//    hunspell's en_US dictionary (plus en_GB when installed, so British
//    spellings aren't "fixed") (dlopen'd, same as the shell's
//    spellcheck.cpp) — it applies the .aff affix rules properly, so every
//    real inflection is known and no invented one ("runing") is — with the
//    lexicon as a fallback when hunspell isn't installed.

// Loads hunspell and the lexicon from `freqPath`, plus the user's own
// vocabulary (any of which may be missing):
//
//   <userDir>/dicts/*.dic  extra hunspell word lists (e.g. medical), read
//                          with en_US's affix rules: valid, and
//                          low-frequency targets
//   wordLists              NULL-terminated paths of personal word lists
//                          (Enchant's, see main.c): one word per line,
//                          valid as typed, and correction targets
//
// False (with a message on stderr) if the lexicon couldn't be read.
bool dictInit(const char *freqPath, const char *userDir, const char *const *wordLists);

typedef struct {
    const char *freqPath;              // NULL -> caller must pass fallback or empty
    const char *affPath;               // NULL -> system en_US
    const char *dicPath;               // NULL -> system en_US
    const char *userDir;               // extra dicts/ subdir
    const char *const *extraDics;      // NULL-terminated list of package .dic files
    const char *const *wordLists;      // NULL-terminated list of personal word lists
    bool utf8Mode;                     // allow non-ASCII UTF-8 letters
} DictConfig;

bool dictInitWithConfig(const DictConfig *cfg);
bool dictIsUtf8Mode(void);
void dictFree(void);

// Makes `word` (as written) count as a real word right away — for one
// just added to the personal dictionary, until the next reload reads it.
void dictAddRuntimeWord(const char *word);

// Lexicon lookup by lowercase key. -1 if absent.
int dictFind(const char *key);

// Whether `word`, exactly as typed, is a real word: hunspell accepts it,
// or the lexicon holds it. Case matters to hunspell ("Tokyo" is a word,
// "tokyo" isn't; "the", "The" and "THE" all are).
bool dictIsWord(const char *word);

size_t dictSize(void);
// How the word is written ("the", "English")...
const char *dictWord(int index);
// ... and its lowercase form, which typed words are matched against.
const char *dictKey(int index);
uint8_t dictWordLen(int index);
float dictLogProb(int index);

// Index range [*begin, *end) of the lexicon words exactly `len` bytes long.
void dictLengthRange(size_t len, int *begin, int *end);

// Per-word letter histogram (a-z, then apostrophe) — lets the corrector
// reject far-off candidates before running the edit-distance DP.
#define DICT_HIST_SIZE 27
const uint8_t *dictHistogram(int index);
