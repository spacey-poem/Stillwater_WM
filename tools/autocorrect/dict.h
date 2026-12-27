#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

// The corrector's two views of a language (English's as the example):
//
//  * The lexicon: words it may correct *to*, each with a corpus log
//    probability, loaded from the pack's .freq (English's is made by
//    data/gen-freq.py).
//    Stored sorted by length so a candidate scan only touches words within
//    a couple of letters of the typed word's length.
//
//  * Validity: whether a typed word needs correcting at all. That's
//    the pack's hunspell dictionary, or the system's that its rules name
//    (rules.h; en_US, and en_GB so British spellings aren't "fixed") (dlopen'd, same as the shell's
//    spellcheck.cpp) — it applies the .aff affix rules properly, so every
//    real inflection is known and no invented one ("runing") is — with the
//    lexicon as a fallback when hunspell isn't installed.

// Loads hunspell and the lexicon from `freqPath`, plus the user's own
// vocabulary (any of which may be missing):
//
//   <userDir>/dicts/*.dic  extra hunspell word lists (e.g. medical), read
//                          with the dictionary's affix rules: valid, and
//                          low-frequency targets
//   wordLists              NULL-terminated paths of personal word lists
//                          (personal.h): one word per line,
//                          valid as typed, and correction targets
//
// False (with a message on stderr) if the lexicon couldn't be read.
// (With the system's dictionaries that the rules name.)
bool dictInit(const char *freqPath, const char *userDir, const char *const *wordLists);

typedef struct {
    const char *freqPath;              // NULL -> caller must pass fallback or empty
    const char *affPath;               // the pack's own hunspell dictionary...
    const char *dicPath;
    const char *const *dictionaries;   // ... or the system's, by name (rulesDictionaries()); NULL: none
    const char *userDir;               // extra dicts/ subdir
    const char *const *extraDics;      // NULL-terminated list of package .dic files
    const char *const *wordLists;      // NULL-terminated list of personal word lists
    bool wordListsOnly;                // a pack that keeps its words to itself: fine without any here
} DictConfig;

// The language's rules (rules.h) are loaded first: which letters a word may
// have is theirs.
bool dictInitWithConfig(const DictConfig *cfg);
// Whether there is a language's vocabulary here, not just personal words.
bool dictHasLexicon(void);
void dictFree(void);

// Makes `word` (as written) count as a real word right away — for one
// just added to the personal dictionary, until the next reload reads it.
void dictAddRuntimeWord(const char *word);

// Whether `word` is on a personal word list (or was just added), as
// written there or capitalized.
bool dictIsPersonal(const char *word);

// A key: the word in lowercase, one byte a letter. ASCII is itself; the
// language's other letters get the bytes from 0x80 on, so all
// that compares keys counts letters, not UTF-8 bytes. Returns its length,
// 0 if the word has something no key can hold (any non-ASCII where words
// are a-z only).
size_t dictEncode(const char *word, char *key, size_t size);

// The plain letter under a key's byte: 'e' for an e, and for an é's byte.
char dictBase(char c);

// Lexicon lookup by key. -1 if absent.
int dictFind(const char *key);

// Whether `word`, exactly as typed, is a real word: hunspell accepts it,
// or the lexicon holds it. Case matters to hunspell ("Tokyo" is a word,
// "tokyo" isn't; "the", "The" and "THE" all are).
bool dictIsWord(const char *word);

size_t dictSize(void);
// How the word is written ("the", "English")...
const char *dictWord(int index);
// ... and its key, which typed words' keys are matched against.
const char *dictKey(int index);
uint8_t dictWordLen(int index);
float dictLogProb(int index);

// Index range [*begin, *end) of the lexicon words exactly `len` letters long.
void dictLengthRange(size_t len, int *begin, int *end);

// Per-word letter histogram (a-z, then apostrophe; an é counts as an e) — lets the corrector
// reject far-off candidates before running the edit-distance DP.
#define DICT_HIST_SIZE 27
const uint8_t *dictHistogram(int index);
