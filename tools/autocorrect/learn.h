#pragma once

#include <stdbool.h>
#include <stdint.h>

// Learns the user's own vocabulary from what they type, by suggesting
// words for their personal dictionary (never adding them silently):
//
//  * Repetition: an unknown word autocorrect left alone, seen in 3
//    separate fields on at least 2 different days. Same-day repeats alone
//    never qualify, so a typo made over and over in one sitting isn't
//    "learned".
//  * Undo: the user reverted autocorrect's change to a word — suggested
//    straight away.
//
// Only all-lowercase words qualify: Capitalized ones (names — possibly
// patients') are never tracked, nor anything with digits or symbols.
//
// Privacy: counters are keyed by a salted SipHash of the word, so
// learning.tsv never holds a word in plain text. A word is written out
// only once it qualifies — to suggestions.tsv, which the shell shows
// (Settings > Keyboard & input, plus a notification for undos) — and is
// removed again once the user answers. This keeps casual readers (and
// backups) from seeing what rare words were typed; it is not protection
// from someone who can read the salt and guess candidate words.
//
// Files, all in the MyShell autocorrect data directory:
//   learning.tsv     this module's counters (private)
//   suggestions.tsv  "word<TAB>undo|repeat<TAB>unix-time", written only here
//   decisions.txt    "word<TAB>added|never|dismissed", appended by the
//                    shell, consumed here (renamed away, then applied)

void learnInit(const char *dataDir);
void learnFree(void);

// A text field became active — repetition counts each word once per field.
void learnBeginField(void);

// `word` (exactly as typed) completed, isn't a known word, and autocorrect
// left it alone.
void learnObserveUnknown(const char *word);

// The user undid autocorrect's change, restoring `word`.
void learnNoteUndo(const char *word);

// The user added `word` to the dictionary straight from the popout: stop
// counting it, and drop any pending suggestion for it.
void learnNoteAdded(const char *word);

// Applies any answers the shell has written to decisions.txt.
void learnProcessDecisions(void);

// Day number used for the "2 different days" rule; ac-eval's learning test
// swaps it for a fake clock.
extern int64_t (*learnToday)(void);
