#pragma once

#include <stdbool.h>

// What is particular to a language beyond its words: the pack's rules.json
// (docs/plugins.md "Autocorrect in a language pack"). Nothing here is any one language's;
// English's are in data/rules.json.
//
//   "letters": "ascii"          its words are a-z only: one with another letter is another
//                               language's and left alone. Default: any letters
//   "elisions": true            "l'homme" is right when "homme" is a word. Default: unless "ascii"
//   "capitalized": "any"        a Capitalized word is corrected anywhere, as where nouns are written
//                               so. Default "names": only one that opens a sentence
//   "abbreviations": ["etc"]    their '.' ends no sentence; lowercase, without the last '.'
//   "dictionaries": ["en_US"]   the system's hunspell dictionaries to go by when the pack has none
//                               (the first adds affix rules; the others count as right too), and
//                               the personal word lists. Default: the pack's locale
//   "plurals": ["+s", "y+ies"]  tried on an extra word list's words, for those the dictionary accepts
//   "split": {...}              two words run together are told apart; without it they never are
//      "short"                  the only words of one and two letters it may give
//      "prefixes", "suffixes"   never a first, never a second half: more likely a compound
//      "heads"                  a first half only in front of one of "function"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RULE_ABBREVIATIONS,
    RULE_SPLIT_SHORT,
    RULE_SPLIT_PREFIXES,
    RULE_SPLIT_SUFFIXES,
    RULE_SPLIT_HEADS,
    RULE_SPLIT_FUNCTION,
    RULE_LISTS
} RuleList;

// In place of what was loaded. NULL, or a file that can't be read or isn't
// JSON (false, with a message on stderr): the defaults.
bool rulesLoad(const char *path);

bool rulesPlainLetters(void);
bool rulesElisions(void);
bool rulesCorrectCapitalized(void);
bool rulesSplit(void);
bool rulesHas(RuleList list, const char *word);

// NULL-terminated; good until the next rulesLoad() or, for the dictionaries, the next call.
const char *const *rulesDictionaries(const char *locale);
const char *const *rulesPlurals(void);

#ifdef __cplusplus
}
#endif
