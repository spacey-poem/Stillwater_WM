// emoji-test: drives emoji.c (and pairs.c together for quote/bracket
// interplay) the way the daemon sees a text field.
//
//   emoji-test     (exit status = number of failed checks)
#include "../emoji.h"

#include <stdio.h>
#include <string.h>

static char g_text[512];
static size_t g_cursor;
static int g_failed = 0;
static bool g_lastEcho = false;

static EmojiAction g_queued[8];
static int g_queuedCount = 0;
static bool g_deferring = false;

static void report(void);

static void appInsert(const char *s) {
    size_t n = strlen(s), len = strlen(g_text);
    memmove(g_text + g_cursor + n, g_text + g_cursor, len - g_cursor + 1);
    memcpy(g_text + g_cursor, s, n);
    g_cursor += n;
}

static void apply(EmojiAction a) {
    if (a.kind != EMOJI_REPLACE) return;
    size_t len = strlen(g_text);
    if (a.deleteBefore > g_cursor) return;
    memmove(g_text + g_cursor - a.deleteBefore, g_text + g_cursor, len - g_cursor + 1);
    g_cursor -= a.deleteBefore;
    appInsert(a.text);
    report();
}

static void report(void) {
    g_lastEcho = false;
    EmojiAction a = emojiUpdate(g_text, g_cursor, &g_lastEcho);
    if (a.kind == EMOJI_NONE) return;
    if (g_deferring) g_queued[g_queuedCount++] = a;
    else apply(a);
}

static void flush(void) {
    g_deferring = false;
    for (int i = 0; i < g_queuedCount; ++i) apply(g_queued[i]);
    g_queuedCount = 0;
}

static void typeUtf8(const char *s) {
    for (const char *p = s; *p; ++p) {
        char ch[2] = { *p, 0 };
        appInsert(ch);
        report();
    }
}

static void start(const char *text, size_t cursor) {
    emojiReset();
    g_queuedCount = 0;
    g_deferring = false;
    g_lastEcho = false;
    snprintf(g_text, sizeof(g_text), "%s", text);
    g_cursor = cursor;
    report();
}

static void expect(const char *want, const char *what) {
    char got[600];
    snprintf(got, sizeof(got), "%.*s|%s", (int)g_cursor, g_text, g_text + g_cursor);
    if (strcmp(got, want) != 0) {
        printf("FAIL %s: got \"%s\", want \"%s\"\n", what, got, want);
        ++g_failed;
    } else {
        printf("ok   %s\n", what);
    }
}

static void expectBool(bool got, bool want, const char *what) {
    if (got != want) {
        printf("FAIL %s: got %d, want %d\n", what, got, want);
        ++g_failed;
    } else {
        printf("ok   %s\n", what);
    }
}

int main(void) {
    // Lookup checks.
    expectBool(emojiLookup("smile") != NULL, true, "lookup smile exists");
    expectBool(emojiLookup("SMILE") != NULL, true, "lookup is case-insensitive");
    expectBool(emojiLookup("+1") != NULL, true, "lookup +1 exists");
    expectBool(emojiLookup("-1") != NULL, true, "lookup -1 exists");
    expectBool(emojiLookup("no_such_emoji_xyz") == NULL, true, "lookup unknown returns NULL");
    expectBool(emojiLookup("") == NULL, true, "lookup empty returns NULL");

    // Basic inline replacement & echo flag.
    start("", 0);
    typeUtf8(":smile:");
    expect("\xf0\x9f\x98\x84|", "basic :smile: replacement");
    expectBool(g_lastEcho, true, "replacement sets ownEcho");

    // Common aliases.
    start("", 0);
    typeUtf8(":+1: :-1: :thumbsup:");
    expect("\xf0\x9f\x91\x8d \xf0\x9f\x91\x8e \xf0\x9f\x91\x8d|", "aliases :+1:, :-1:, :thumbsup:");

    // Case-insensitive shortcode.
    start("hi ", 3);
    typeUtf8(":FIRE:");
    expect("hi \xf0\x9f\x94\xa5|", "case-insensitive :FIRE:");

    // Unknown shortcode left untouched.
    start("", 0);
    typeUtf8(":not_real:");
    expect(":not_real:|", "unknown shortcode untouched");

    // Consecutive emojis back-to-back.
    start("", 0);
    typeUtf8(":fire::rocket:");
    expect("\xf0\x9f\x94\xa5\xf0\x9f\x9a\x80|", "consecutive emojis back-to-back");

    // Inside brackets and quotes.
    start("()", 1);
    typeUtf8(":rocket:");
    expect("(\xf0\x9f\x9a\x80|)", "inside brackets preserves closer");

    start("\"\"", 1);
    typeUtf8(":heart:");
    expect("\"\xe2\x9d\xa4\xef\xb8\x8f|\"", "inside quotes preserves closer");

    // Multilingual contexts (with and without spaces).
    start("\xe3\x81\x93\xe3\x82\x93\xe3\x81\xab\xe3\x81\xa1\xe3\x81\xaf", 15); // こんにちは
    typeUtf8(":smile:");
    expect("\xe3\x81\x93\xe3\x82\x93\xe3\x81\xab\xe3\x81\xa1\xe3\x81\xaf\xf0\x9f\x98\x84|", "Japanese without space before shortcode");

    start("\xc3\x9c" "ber ", 6); // Über 
    typeUtf8(":star:");
    expect("\xc3\x9c" "ber \xe2\xad\x90|", "German text with umlaut");

    start("\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 ", 11); // مرحبا 
    typeUtf8(":wave:");
    expect("\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xf0\x9f\x91\x8b|", "Arabic text with space");

    // Rejected contexts (ratios, identifiers, namespaces, paths, spaces).
    start("", 0);
    typeUtf8("foo:heart:");
    expect("foo:heart:|", "rejected after ASCII letter");

    start("", 0);
    typeUtf8("12:x:");
    expect("12:x:|", "rejected after ASCII digit");

    start("", 0);
    typeUtf8("std::star:");
    expect("std::star:|", "rejected after double colon");

    start("", 0);
    typeUtf8("a/b:x:");
    expect("a/b:x:|", "rejected after slash");

    start("", 0);
    typeUtf8("key: heart:");
    expect("key: heart:|", "rejected with space inside");

    // Typing after a non-shortcode prefix where a ':' starts a real shortcode.
    start("", 0);
    typeUtf8("hi! :tada:");
    expect("hi! \xf0\x9f\x8e\x89|", "after punctuation and space");

    // Cursor in middle of existing text (pre-existing shortcode not triggered
    // until closing ':' is actually typed).
    start(":smile: end", 11);
    expect(":smile: end|", "pre-existing shortcode not replaced on focus");

    // Race: replacement applied late after user's next state.
    start("", 0);
    g_deferring = true;
    typeUtf8(":fire:");
    flush();
    expect("\xf0\x9f\x94\xa5|", "race: delayed replacement still applies cleanly");

    // ZWJ sequence check (heart_on_fire = U+2764 U+FE0F U+200D U+1F525).
    start("", 0);
    typeUtf8(":heart_on_fire:");
    expect("\xe2\x9d\xa4\xef\xb8\x8f\xe2\x80\x8d\xf0\x9f\x94\xa5|", "ZWJ sequence :heart_on_fire:");

    printf("%d failed\n", g_failed);
    return g_failed;
}
