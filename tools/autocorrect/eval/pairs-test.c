// pairs-test: drives pairs.c the way the daemon sees a text field. A fake
// app holds the text and cursor and reports each change; actions come back
// and are applied as the app and compositor would (commit at the cursor,
// then step_back's Left taps; delete after the cursor). Race cases deliver
// the user's next keys before the daemon's answer.
//
//   pairs-test     (exit status = number of failed checks)
#include "../pairs.h"

#include <stdio.h>
#include <string.h>

static char g_text[256];
static size_t g_cursor;
static int g_failed = 0;

// What the daemon sent but the app hasn't applied yet (for races).
static PairAction g_queued[8];
static int g_queuedCount = 0;

static void appInsert(const char *s) {
    size_t n = strlen(s), len = strlen(g_text);
    memmove(g_text + g_cursor + n, g_text + g_cursor, len - g_cursor + 1);
    memcpy(g_text + g_cursor, s, n);
    g_cursor += n;
}

static void appDeleteAfter(void) {
    size_t len = strlen(g_text);
    if (g_cursor < len) memmove(g_text + g_cursor, g_text + g_cursor + 1, len - g_cursor);
}

static void report(void);

// The app applies one action from the daemon, reporting each state.
static void apply(PairAction a) {
    if (a.kind == PAIR_INSERT) {
        appInsert(a.text); // the commit: cursor after it
        report();
        g_cursor -= strlen(a.text); // step_back
        report();
    } else if (a.kind == PAIR_DELETE_AFTER) {
        appDeleteAfter();
        report();
    }
}

static bool g_deferring = false; // race: hold the daemon's answers

static void report(void) {
    bool echo;
    PairAction a = pairsUpdate(g_text, g_cursor, &echo);
    if (a.kind == PAIR_NONE) return;
    if (g_deferring) g_queued[g_queuedCount++] = a;
    else apply(a);
}

static void flush(void) {
    g_deferring = false;
    for (int i = 0; i < g_queuedCount; ++i) apply(g_queued[i]);
    g_queuedCount = 0;
}

static void type(const char *keys) {
    for (const char *k = keys; *k; ++k) {
        if (*k == '\b') {
            if (g_cursor == 0) continue;
            memmove(g_text + g_cursor - 1, g_text + g_cursor, strlen(g_text) - g_cursor + 1);
            --g_cursor;
        } else if (*k == '<') { // Left arrow
            if (g_cursor) --g_cursor;
        } else if (*k == '>') { // Right arrow
            if (g_cursor < strlen(g_text)) ++g_cursor;
        } else {
            char s[2] = { *k, 0 };
            appInsert(s);
        }
        report();
    }
}

static void start(const char *text, size_t cursor) {
    pairsReset();
    g_queuedCount = 0;
    g_deferring = false;
    snprintf(g_text, sizeof(g_text), "%s", text);
    g_cursor = cursor;
    report();
}

// `want` is the text with '|' where the cursor should be.
static void expect(const char *want, const char *what) {
    char got[300];
    snprintf(got, sizeof(got), "%.*s|%s", (int)g_cursor, g_text, g_text + g_cursor);
    if (strcmp(got, want) != 0) {
        printf("FAIL %s: got \"%s\", want \"%s\"\n", what, got, want);
        ++g_failed;
    } else {
        printf("ok   %s\n", what);
    }
}

int main(void) {
    start("", 0);
    type("(");
    expect("(|)", "opener gets its closer in front of the cursor");
    type("abc");
    expect("(abc|)", "typing goes between");
    type(")");
    expect("(abc)|", "typing the closer steps over it");
    type(")");
    expect("(abc))|", "a second closer is the user's own");

    start("", 0);
    type("([{");
    expect("([{|}])", "nested openers");
    type("}])");
    expect("([{}])|", "closers typed over in order");

    start("", 0);
    type("(\b");
    expect("|", "backspace on an empty pair takes both");

    start("", 0);
    type("(x\b\b");
    expect("|", "a pair emptied again, then its opener erased, takes both");

    start("", 0);
    type("(x<\b");
    expect("|x)", "erasing an opener with content after it leaves the closer");

    start("call word", 5);
    type("(");
    expect("call (|word", "no closer right before a word");

    start("f() + 1", 3);
    type(")");
    expect("f())| + 1", "a closer that wasn't ours isn't typed over");

    start("", 0);
    type("(ab>");
    type(")");
    expect("(ab))|", "after the cursor left the pair, the closer is the user's");

    start("", 0);
    type("(ab<");
    type(">");
    expect("(ab|)", "still owned after moving back inside");
    type(")");
    expect("(ab)|", "...and typed over");

    start("end.", 3);
    type("[");
    expect("end[|].", "closer before punctuation");

    start("", 0);
    type("(");
    type("a");
    type("(");
    expect("(a(|))", "an opener inside a pair, before its closer");
    type("))");
    expect("(a())|", "both typed over");

    // Races: the user's keys reach the app before the daemon's answer.
    start("", 0);
    g_deferring = true;
    type("(x");
    flush();
    expect("(x|)", "race: content typed before the closer lands");
    type(")");
    expect("(x)|", "race: closer still typed over once settled");

    start("", 0);
    g_deferring = true;
    type("((");
    flush();
    // The second opener came while the first's closer was in flight: it
    // gets none (pairing it against a stale state could misplace it).
    expect("((|)", "race: two openers before either answer");

    start("", 0);
    type("(");
    g_deferring = true;
    type("a)");
    flush();
    expect("(a)|", "race: type-over answered late");

    // Double quotes (symmetric opener/closer).
    start("", 0);
    type("\"");
    expect("\"|\"", "quote gets its closer in front of the cursor");
    type("hello");
    expect("\"hello|\"", "typing goes between quotes");
    type("\"");
    expect("\"hello\"|", "typing closing quote steps over it");

    start("", 0);
    type("\"\b");
    expect("|", "backspace on an empty quote pair takes both");

    start("", 0);
    type("\"x\b\b");
    expect("|", "quote pair emptied again, then opener erased, takes both");

    start("", 0);
    type("\"x<\b");
    expect("|x\"", "erasing opening quote with content after it leaves closer");

    start("", 0);
    type("(\"");
    expect("(\"|\")", "quote nested inside brackets");
    type("\")");
    expect("(\"\")|", "quote and bracket typed over in order");

    start("say ", 4);
    type("\"");
    expect("say \"|\"", "quote after space auto-closes");

    start("say word", 8);
    type("\"");
    expect("say word\"|", "no auto-close right after a word");

    start("5", 1);
    type("\"");
    expect("5\"|", "no auto-close right after a digit (inches)");

    start("x = \\", 5);
    type("\"");
    expect("x = \\\"|", "no auto-close after backslash (escaped quote)");

    start("\"\"", 2);
    type("\"");
    expect("\"\"\"|", "no auto-close after consecutive quotes");

    start("say word", 4);
    type("\"");
    expect("say \"|word", "no quote closer right before a word");

    start("key=", 4);
    type("\"");
    expect("key=\"|\"", "quote after '=' auto-closes");

    start("", 0);
    g_deferring = true;
    type("\"hi");
    flush();
    expect("\"hi|\"", "race: quote content typed before closer lands");
    type("\"");
    expect("\"hi\"|", "race: closing quote still typed over once settled");

    printf("%d failed\n", g_failed);
    return g_failed;
}
