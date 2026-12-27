#pragma once

#include <stdbool.h>
#include <stddef.h>

// Noisy-channel spelling corrector over the lexicon in dict.c.
//
// Every lexicon word within a couple of letters of the typed word's length
// is scored as
//
//     log P(word) - channelWeight * cost(typed | word)
//
// where cost() is a weighted Damerau-Levenshtein (OSA) distance: typing a
// neighbouring key, doubling or dropping a doubled letter, swapping two
// letters or mixing up vowels are cheap; arbitrary substitutions and
// first-letter mistakes are expensive. Unlike plain edit-distance tiers,
// one- and two-edit candidates compete on the same scale, so a common word
// two cheap edits away can beat an obscure one a single wild edit away.
//
// A word that only reads as two ("thedog", or "thebdog" with a key under
// the space bar hit instead of it) competes too, scored
//
//     log P(first) + log P(second) - channelWeight * splitCost
//
// with one- and two-letter halves limited to real short words ("re", "s",
// "t" are corpus fragments of "you're", "it's"...) and no first half that
// is mostly a prefix ("intra" + "nodal").
//
// Then a confidence gate: the winner must be clearly ahead of the
// runner-up, and cheap enough for the word's length. Leaving a typo alone
// is a much better failure than replacing it with the wrong word.

typedef struct {
    float channelWeight;   // nats per unit of edit cost
    float margin;          // required score lead of best over runner-up
    float maxCostShort;    // cost ceiling for 3-letter words
    float maxCostMedium;   // ... for 4-5 letters
    float maxCostLong;     // ... for 6+ letters
    float firstLetterCost; // extra cost for any edit touching the first letter
    float firstLetterSlipCost; // ...instead, when the first letter was swapped
                           // for a neighbouring key ("rhe" -> "the")
    int minLength;         // words shorter than this are never corrected
    int useFixes;          // consult the known-fixes table (fixes.h) first
    int scoreSentenceStartCapitals; // a Capitalized unknown word opening a
                           // sentence may be scored ("Teh"); 0 = fixes table only
    float sentenceStartMargin; // extra margin for those — it may be a name
    float splitCost;       // edit cost of a missed space ("thedog")
    float spaceSlipCost;   // ... of a key under the space bar hit instead ("thebdog")
    float splitMinLogProb; // each half of 3+ letters at least this common
} CorrectorParams;

// The tuned defaults (see eval/ac-eval.c). ac-eval overrides fields to
// explore; the daemon never touches this.
extern CorrectorParams g_correctorParams;

// `word` must be lowercase. Returns true and writes the correction to
// `out` if `word` isn't a real word and one lexicon word is a confident
// best guess; false — leave the user's text alone — otherwise. Names come
// back capitalized ("febuary" -> "February").
bool correctWord(const char *word, char *out, size_t outSize);

// Everything the daemon needs about one completed word: whether to
// autocorrect it, and ranked guesses for the popout.
#define MAX_SUGGESTIONS 4
#define SUGGESTION_MAX_WORD 64
typedef struct {
    bool changed;  // confident: replace the word with words[0]
    int count;     // ranked candidates, best first, case matched to the
                   // typed word — guesses to offer when !changed
    char words[MAX_SUGGESTIONS][SUGGESTION_MAX_WORD];
    double confidence[MAX_SUGGESTIONS]; // the first's over the second, the others' over the first
    bool runOn;    // some candidate is two words: a missed space, not a
                   // word of the user's own
} Suggestions;

// Analyzes `original` exactly as typed, under the same rules as
// correctTypedWord() below (which is just "analyze, and take words[0] if
// changed"). False — nothing to offer — for real words, deliberate forms
// and words with no plausible candidate.
bool analyzeTypedWord(const char *original, bool sentenceStart, Suggestions *s);

// What the daemon calls per completed word: `original` exactly as typed.
// A known fix (fixes.h) wins outright. Otherwise leaves alone real words (checked case-sensitively, so a capitalized name
// hunspell knows is kept), words with a capital past the first letter
// ("iPhone", "NASA", "McDonald" were typed that way on purpose), and — unless
// it opens a sentence — a Capitalized word, which mid-sentence is far more
// likely a name the dictionary doesn't know ("Akhil", "Denisov") than a
// typo. Otherwise corrects the lowercased word and re-applies the typed
// case pattern (lower, Title or UPPER). Same return contract as
// correctWord().
// Configures the physical key rows (for neighbour-key slip cost) and
// optional sound-alike pairs from a language pack's keyboard JSON, or resets
// to the built-in English QWERTY defaults when `jsonPath` is NULL.
void correctorSetKeyboard(const char *jsonPath);

bool correctTypedWord(const char *original, bool sentenceStart, char *out, size_t outSize);

// --- a question and its answer ---------------------------------------------
//
// What decide.c asks about a finished word: of this engine, or of the
// pack's own (sdk/wit/corrector.wit, im_bridge.cpp). It says whether the
// word is one and what it may have been; whether to change the text, and
// how, is decide.c's.

typedef struct {
    const char *before; // the sentence so far, at most CHECK_MAX_BEFORE bytes of it
    const char *word;   // as typed, with straight apostrophes
    const char *after;  // what ended it: a space, punctuation
    bool sentenceStart;
} CheckRequest;
#define CHECK_MAX_BEFORE 200

typedef struct {
    bool known; // a real word, or nothing to be said about it
    int count;  // else what it may have been, best first; may be none
    struct {
        char text[SUGGESTION_MAX_WORD]; // as it should be written
        double confidence;              // 0 to 1, see correctorConfident()
    } suggestions[MAX_SUGGESTIONS];
} Verdict;

// This engine's answer.
void correctorCheck(const CheckRequest *req, Verdict *v);

// Whether the first suggestion is sure enough to change the text by itself.
// A Capitalized word may be a name, so it takes more.
bool correctorConfident(double confidence, bool capitalized);

// The lexicon's words nearest to lowercase `word`, best first, itself left out.
typedef struct {
    const char *word;
    float logProb, cost;
    double confidence;
} NearWord;
#define CORRECTOR_MAX_NEAREST 16
int correctorNearest(const char *word, NearWord *out, int max);
