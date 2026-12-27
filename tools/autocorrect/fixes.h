#pragma once

#include <stdbool.h>

// Known-fixes table: typos with exactly one right answer ("teh" -> "the",
// "dont" -> "don't", "i" -> "I"), loaded from the pack's (English's: see
// data/gen-fixes.py). correctTypedWord() consults it before anything else,
// including the "is this already a word?" check — so "i" becomes "I" even
// though hunspell accepts "i" — and it needs no confidence gate: every
// entry was vetted, and none of its typos is a real word.

// Loads the table; false (with a message on stderr) if it can't be read.
// The corrector works without it, just without these fixes.
bool fixesInit(const char *path);
void fixesFree(void);

// The replacement for lowercase `typo` (may contain spaces or capitals:
// "abouta" -> "about a", "im" -> "I'm"), or NULL.
const char *fixesLookup(const char *typo);
