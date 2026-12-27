// engine-dump: every answer of this engine for a list of words, to compare
// with the one language packs carry (sdk/rust/stillwater-corrector, whose
// `dump` example prints the same):
//   engine-dump DIR LOCALE WORDS     DIR: words.freq, fixes.txt, keyboard.json, rules.json
#include "../corrector.h"
#include "../dict.h"
#include "../fixes.h"
#include "../rules.h"
#include "../utf8.h"

#include <stdio.h>
#include <string.h>

static void say(const char *word, bool start) {
    CheckRequest req = {.before = "", .word = word, .after = " ", .sentenceStart = start};
    Verdict v;
    correctorCheck(&req, &v);
    printf("%s %d", word, start);
    if (v.known) printf(" ok");
    for (int i = 0; !v.known && i < v.count; ++i) printf(" |%s %.3f", v.suggestions[i].text, v.suggestions[i].confidence);
    printf("\n");
}

int main(int argc, char **argv) {
    if (argc != 4) return fprintf(stderr, "usage: engine-dump DIR LOCALE WORDS\n"), 2;
    char freq[600], fixes[600], keyboard[600], rules[600], line[200], upper[200];
    snprintf(freq, sizeof(freq), "%s/words.freq", argv[1]);
    snprintf(fixes, sizeof(fixes), "%s/fixes.txt", argv[1]);
    snprintf(keyboard, sizeof(keyboard), "%s/keyboard.json", argv[1]);
    snprintf(rules, sizeof(rules), "%s/rules.json", argv[1]);
    rulesLoad(rules);
    DictConfig cfg = {.freqPath = freq, .dictionaries = *argv[2] ? rulesDictionaries(argv[2]) : NULL};
    if (!dictInitWithConfig(&cfg)) return 1;
    fixesInit(fixes);
    correctorSetKeyboard(keyboard);
    FILE *f = fopen(argv[3], "r");
    if (!f) return 1;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!*line) continue;
        utf8CaseFirst(line, true, upper, sizeof(upper));
        say(line, false);
        say(upper, false);
        say(upper, true);
    }
    fclose(f);
    return 0;
}
