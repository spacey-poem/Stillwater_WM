// See pairs.h.
#define _POSIX_C_SOURCE 200809L // strnlen
#include "pairs.h"

#include <ctype.h>
#include <string.h>

#define PAIRS_MAX_TEXT 4096
#define PAIRS_MAX_OPEN 32

// The state before this one.
static char g_prev[PAIRS_MAX_TEXT];
static size_t g_prevCursor;
static bool g_havePrev;

// Closers this code inserted and still owns, innermost last. `tail` is the
// closer's distance from the end of the text (len - its offset).
static struct {
    size_t tail;
    char closer;
} g_open[PAIRS_MAX_OPEN];
static size_t g_openCount;

// An insertion sent but not yet seen through: its commit lands with the
// cursor after the closer (`echo`, the state to ignore), the step back
// brings the cursor in front of it. Meanwhile nothing new is paired or
// typed over: the app's states run behind what was sent.
static struct {
    bool active;
    char echo[PAIRS_MAX_TEXT];
    size_t echoCursor;
    int ttl; // states left to wait for the step back before giving up
} g_pending;

static char closerFor(char opener) {
    switch (opener) {
    case '(': return ')';
    case '[': return ']';
    case '{': return '}';
    case '"': return '"';
    default: return 0;
    }
}

// A quote only opens a new pair when it isn't closing a word/number,
// escaping, or continuing consecutive quotes (e.g. hello", 5", \", """).
static bool quoteCanOpen(const char *text, size_t cursor) {
    if (cursor < 2) return true;
    unsigned char before = (unsigned char)text[cursor - 2];
    if (before == '\\' || before == '"' || before >= 0x80) return false;
    return !isalnum(before);
}

// What may follow the cursor for an opener to get its closer: nothing, a
// space, another closer or punctuation (as editors' "autoCloseBefore").
// Before a word ("(|word") the user is wrapping it, so no closer.
static bool closesBefore(char next) {
    return next == '\0' || strchr(" \t\r\n)]};:.,=>", next) != NULL;
}

void pairsReset(void) {
    g_havePrev = false;
    g_openCount = 0;
    g_pending.active = false;
}

static void remember(const char *text, size_t len, size_t cursor) {
    memcpy(g_prev, text, len + 1);
    g_prevCursor = cursor;
    g_havePrev = true;
}

static void dropOpen(size_t i) {
    memmove(&g_open[i], &g_open[i + 1], (g_openCount - i - 1) * sizeof(g_open[0]));
    --g_openCount;
}

// The innermost owned closer `c` right at the cursor, or -1.
static long ownedAt(size_t len, size_t cursor, char c) {
    for (size_t i = g_openCount; i-- > 0;) {
        if (g_open[i].tail <= len && len - g_open[i].tail == cursor && g_open[i].closer == c) return (long)i;
    }
    return -1;
}

PairAction pairsUpdate(const char *text, size_t cursor, bool *ownEcho) {
    PairAction action = { PAIR_NONE, { 0 } };
    if (ownEcho) *ownEcho = false;
    size_t len = strnlen(text, PAIRS_MAX_TEXT - 1);
    if (len >= PAIRS_MAX_TEXT - 1) { // too long to keep a copy of: stay out of it
        pairsReset();
        return action;
    }
    if (cursor > len) cursor = len;

    if (g_pending.active) {
        if (cursor == g_pending.echoCursor && strcmp(text, g_pending.echo) == 0) {
            if (ownEcho) *ownEcho = true;
        } else if (g_openCount && g_open[g_openCount - 1].tail <= len &&
                   len - g_open[g_openCount - 1].tail == cursor &&
                   text[cursor] == g_open[g_openCount - 1].closer) {
            // Stepped back: the new closer is right at the cursor (with
            // whatever the user typed meanwhile in front of it).
            g_pending.active = false;
        } else if (--g_pending.ttl <= 0) {
            g_pending.active = false; // typing ran ahead; the owned closers settle below
        }
        remember(text, len, cursor);
        return action;
    }

    // Forget closers that aren't there any more or that the cursor left.
    for (size_t i = g_openCount; i-- > 0;) {
        size_t tail = g_open[i].tail;
        if (tail > len || len - tail < cursor || text[len - tail] != g_open[i].closer) dropOpen(i);
    }

    if (!g_havePrev) {
        remember(text, len, cursor);
        return action;
    }
    const char *prev = g_prev;
    size_t prevLen = strlen(prev), pc = g_prevCursor;

    bool typed = len == prevLen + 1 && cursor == pc + 1 && memcmp(text, prev, pc) == 0 &&
                 strcmp(text + cursor, prev + pc) == 0;
    bool erased = len + 1 == prevLen && cursor + 1 == pc && memcmp(text, prev, cursor) == 0 &&
                  strcmp(text + cursor, prev + pc) == 0;

    if (typed) {
        char c = text[cursor - 1];
        long at = ownedAt(len, cursor, c);
        if (at >= 0) {
            // Typed the closer we put there: keep theirs, drop ours.
            dropOpen((size_t)at);
            action.kind = PAIR_DELETE_AFTER;
        } else if (closerFor(c) && closesBefore(text[cursor]) && (c != '"' || quoteCanOpen(text, cursor)) &&
                   g_openCount < PAIRS_MAX_OPEN) {
            char closer = closerFor(c);
            g_open[g_openCount].tail = len - cursor + 1;
            g_open[g_openCount].closer = closer;
            ++g_openCount;
            action.kind = PAIR_INSERT;
            action.text[0] = closer;
            action.text[1] = '\0';
            g_pending.active = true;
            g_pending.ttl = 4;
            memcpy(g_pending.echo, text, cursor);
            g_pending.echo[cursor] = closer;
            memcpy(g_pending.echo + cursor + 1, text + cursor, len - cursor + 1);
            g_pending.echoCursor = cursor + 1;
        }
    } else if (erased) {
        char c = prev[cursor];
        long at = closerFor(c) ? ownedAt(len, cursor, closerFor(c)) : -1;
        if (at >= 0) {
            // Erased the opener of an empty pair: its closer goes too.
            dropOpen((size_t)at);
            action.kind = PAIR_DELETE_AFTER;
        }
    }
    remember(text, len, cursor);
    return action;
}
