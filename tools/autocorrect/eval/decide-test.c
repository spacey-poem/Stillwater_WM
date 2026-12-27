// Which text counts as typed (typed.c), and finding and correcting words
// with letters beyond a-z, in English and in a small French lexicon.
#include "../corrector.h"
#include "../decide.h"
#include "../dict.h"
#include "../fixes.h"
#include "../rules.h"
#include "../typed.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failed;

// `want`: the text in front of the cursor after `text` was typed; NULL: left as it is.
static void is(const char *text, const char *want) {
    char got[512];
    CompletedWord w;
    Decision d = {0};
    snprintf(got, sizeof(got), "%s", text);
    if (findCompletedWord(text, strlen(text), &w)) {
        decideWord(text, &w, 0, TI3_CONTENT_PURPOSE_NORMAL, &d);
        if (d.replace) snprintf(got + w.start, sizeof(got) - w.start, "%s", d.replacement);
    }
    const bool ok = strcmp(got, want ? want : text) == 0;
    printf("%s [%s] -> [%s]%s%s\n", ok ? "ok  " : "FAIL", text, got, ok ? "" : " not ", ok ? "" : want ? want : text);
    failed += !ok;
}
static void check(const char *what, bool ok) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    failed += !ok;
}

// `|` is the cursor, `^` the selection's other end.
static size_t step(TypedState *s, const char *marked) {
    char text[TYPED_MAX_TEXT];
    size_t n = 0, cursor = 0, anchor = (size_t)-1;
    for (const char *p = marked; *p; ++p) {
        if (*p == '|') cursor = n;
        else if (*p == '^') anchor = n;
        else text[n++] = *p;
    }
    text[n] = '\0';
    return typedUpdate(s, text, cursor, anchor == (size_t)-1 ? cursor : anchor);
}
static void typed(const char *what, const char *from, const char *to, size_t want) {
    TypedState s = {0};
    size_t first = step(&s, from), got = step(&s, to);
    char line[256];
    snprintf(line, sizeof(line), "typed: %s (%zu, not %zu)", what, got, want);
    check(line, first == 0 && got == want);
}

int main(void) {
    typed("a space", "teh|", "teh |", 1);
    typed("in the middle", "a teh| b", "a teh | b", 1);
    typed("over a selection", "teh^cat| x", "teh | x", 1);
    typed("a letter of three bytes", "|", "’|", 3);
    typed("the cursor moved", "teh cat|", "teh |cat", 0);
    typed("... over spaces", "teh |  x", "teh  | x", 0);
    typed("erased", "teh  |", "teh |", 0);
    typed("a paste", "|", "I saw teh cat |", 0);
    typed("selected", "teh cat|", "teh |cat^", 0);
    typed("the same again", "teh |", "teh |", 0);
    {
        // A window of a long text that slides as one types, and as the cursor moves.
        char all[3000], win[1100];
        for (size_t i = 0; i < sizeof(all) - 1; ++i) all[i] = (char)('a' + (i * i / 7 + i) % 26);
        all[sizeof(all) - 1] = '\0';
        TypedState s = {0};
        snprintf(win, sizeof(win), "%.1000s", all + 500);
        typedUpdate(&s, win, 500, 500);
        char typedText[3001];
        snprintf(typedText, sizeof(typedText), "%.1000s %s", all, all + 1000);
        snprintf(win, sizeof(win), "%.1000s", typedText + 501);
        check("typed: in a window that slides", typedUpdate(&s, win, 500, 500) == 1);
        snprintf(win, sizeof(win), "%.1000s", typedText + 502);
        check("typed: not a cursor moving in one", typedUpdate(&s, win, 500, 500) == 0);
    }

    const char *none[] = {NULL};
    if (!rulesLoad(EVAL_LEXICON_DIR "/rules.json")) return 1;
    DictConfig en = {.freqPath = EVAL_LEXICON_DIR "/en_US.freq", .wordLists = none};
    if (!dictInitWithConfig(&en) || !fixesInit(EVAL_LEXICON_DIR "/fixes.txt")) return 1;
    puts("English:");
    is("I saw teh ", "I saw the ");
    is("“teh ", "“the ");
    is("I recieve… ", NULL);
    is("I recieve…", "I receive…");
    is("Herr Müller ", NULL);
    is("über ", NULL);
    is("Čapek ", NULL);
    is("don’t ", NULL);
    is("dont ", "don't ");
    is("Zoë’s ", NULL);
    is("outof ", "out of ");
    is("see e.g. teh ", "see e.g. the ");
    is("It ended. teh ", "It ended. The ");
    {
        const char *t = "It ended. Ask Dr. Who, e.g. now";
        char out[201], small[12];
        sentenceBefore(t, strlen(t) - 3, out, sizeof(out));
        check("the sentence so far", strcmp(out, "Ask Dr. Who, e.g. ") == 0);
        sentenceBefore(t, strlen(t) - 3, small, sizeof(small));
        check("... whole words of it", strcmp(small, "Who, e.g. ") == 0);
        check("... none at its start", sentenceBefore(t, 10, out, sizeof(out)) == 0 && !*out);
        check("... nor across a line", sentenceBefore("one\ntwo three", 8, out, sizeof(out)) == 4);
    }
    {
        NearWord near[3];
        const int n = correctorNearest("the", near, 3);
        check("nearest: not the word itself", n == 3 && strcmp(near[0].word, "the") && near[0].confidence > near[2].confidence);
        check("nearest: a typo", correctorNearest("recieve", near, 1) == 1 && !strcmp(near[0].word, "receive") && correctorConfident(near[0].confidence, false));
    }
    check("a URL field isn't prose", !contentIsProse(0, 5));
    check("a name field isn't prose", !contentIsProse(0, 7));
    check("a password field isn't eligible", !contentIsEligible(0, TI3_CONTENT_PURPOSE_PASSWORD));
    dictAddRuntimeWord("bonjuor");
    dictFree();
    fixesFree();

    char path[] = "/tmp/decide-test-XXXXXX";
    int fd = mkstemp(path);
    FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (!f) return 1;
    fputs("bonjour 9000\nécole 5000\nété 8000\ndéjà 7000\nfrançais 6000\nhomme 7000\nmaison 7000\n"
          "élève 3000\ngrand 8000\nParis 4000\n", f);
    fclose(f);
    DictConfig fr = {.freqPath = path, .wordLists = none};
    rulesLoad(NULL);
    if (!dictInitWithConfig(&fr)) return 1;
    puts("French:");
    is("bonjuor ", "bonjour ");
    is("ecole ", "école ");
    is("Ecole ", "École ");
    is("École ", NULL);
    is("ete ", "été ");
    is("élèev ", "élève ");
    is("«maisno»", "«maison»");
    is("«maison» ", NULL);
    is("l'homme ", NULL);
    is("l’homme ", NULL);
    is("grandmaison ", NULL);
    check("English words aren't French", !dictIsWord("the") && !dictIsWord("house"));
    dictFree();
    unlink(path);
    printf("%d failed\n", failed);
    return failed != 0;
}
