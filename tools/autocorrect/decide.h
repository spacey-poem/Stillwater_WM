#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "corrector.h"

// The daemon's per-keystroke decision, free of Wayland and of state: given
// the text before the cursor, is a word just finished, and what (if
// anything) should replace it? main.c wraps it with the stateful parts
// (undo tracking, learning); eval/sentence-eval.c replays typed sentences
// through exactly the same code.

// content_type's hint/purpose values are defined by zwp_text_input_v3, not
// zwp_input_method_v2 itself (input-method-v2.xml only references them by
// name) — this daemon never creates a text-input-v3 object, so rather than
// generate a whole second protocol binding just for these enum values, they
// stay wired-in constants here (values are stable/frozen protocol ABI, see
// protocols/input-method-unstable-v2.xml's content_type event doc and
// text-input-unstable-v3.xml's content_hint/content_purpose enums).
#define TI3_CONTENT_HINT_LOWERCASE     0x8
#define TI3_CONTENT_HINT_UPPERCASE     0x10
#define TI3_CONTENT_HINT_TITLECASE     0x20
#define TI3_CONTENT_HINT_HIDDEN_TEXT   0x40
#define TI3_CONTENT_HINT_SENSITIVE_DATA 0x80
#define TI3_CONTENT_PURPOSE_NORMAL 0
#define TI3_CONTENT_PURPOSE_ALPHA 1
#define TI3_CONTENT_PURPOSE_PASSWORD 8
#define TI3_CONTENT_PURPOSE_PIN 9
#define TI3_CONTENT_PURPOSE_TERMINAL 13

#define DECIDE_MAX_WORD 64

typedef struct {
    size_t start;                   // byte offset of the word in the text
    size_t len;
    char word[DECIDE_MAX_WORD];     // as typed, without surrounding quotes
    char tail[12];                  // what follows it up to the cursor: any
                                    // closing apostrophes, then the boundary
} CompletedWord;

// Safety gate: never touch fields that hold secrets, nor terminals.
bool contentIsEligible(uint32_t hint, uint32_t purpose);

// Whether words may be corrected: only where prose goes, not in addresses
// (URL, e-mail), names, numbers or dates.
bool contentIsProse(uint32_t hint, uint32_t purpose);

// Whether the character before the cursor (a space, punctuation) finished
// a word, and which: whole, whatever letters it has ("Müller"). False mid-word, after a non-word, or for a lone letter before '.'
// or ')' (an initial or list marker: "i.e.", "J. Smith", "(i)").
// Apostrophes at either end are quote marks, not part of the word: they
// stay in the text untouched ('one-size-fits-all').
bool findCompletedWord(const char *text, size_t cursor, CompletedWord *out);

// Who is asked about a word: the pack's own corrector, or NULL for ours
// (corrector.h). One that can't answer says the word is known.
typedef void (*CheckFn)(const CheckRequest *req, Verdict *v);
void decideSetCheck(CheckFn check);

// The sentence in front of the word at `wordStart`: at most size - 1 bytes
// of it, whole words, in `out`. Returns its length.
size_t sentenceBefore(const char *text, size_t wordStart, char *out, size_t size);

#define DECIDE_MAX_OFFERS 3

typedef struct {
    bool replace;          // the text should change now...
    char replacement[DECIDE_MAX_WORD + 12]; // ...to "<new word><tail>"
    bool spellingFixed;    // the spelling changed (not just capitalization)
    // For the popout: the word as it now reads, and up to three others to
    // offer (Alt+1..3). After a correction: the other candidates, then the
    // word as typed (to undo). For an unknown word left alone: guesses.
    char shown[DECIDE_MAX_WORD];
    bool guessing;         // offers are guesses; nothing was changed
    int offerCount;
    char offers[DECIDE_MAX_OFFERS][DECIDE_MAX_WORD];
    // Offer "+ Add" for the word as typed: after a correction or with
    // guesses, and on its own for a plain lowercase word the dictionary
    // doesn't know and has no guess for (likely the user's own term).
    // Never for a missed space.
    bool offerAdd;
    // The word reads as two run together ("thedog"): not a candidate for
    // the personal dictionary, and not one to learn.
    bool runOn;
} Decision;

// Everything about a completed word: decideCorrection() below, plus what
// the popout should offer. Nothing to show when offerCount == 0 and
// !offerAdd.
void decideWord(const char *text, const CompletedWord *w, uint32_t hint, uint32_t purpose, Decision *d);

// What to replace "<word><tail>" (the text from w->start to the cursor)
// with: spelling correction (see
// correctTypedWord()), then capitalization if the word opens a sentence.
// Returns false when the text should stay as typed. *spellingFixed says
// whether the spelling itself changed (as opposed to capitalization only).
bool decideCorrection(const char *text, const CompletedWord *w, uint32_t hint, uint32_t purpose,
                      char *replacement, size_t replacementSize, bool *spellingFixed);
