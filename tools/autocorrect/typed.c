// See typed.h.
#include "typed.h"

#include <string.h>

// Apps send a window of a long text, which slides along: its ends may
// differ by what came in or fell out. That much must agree for sure.
#define WINDOW_OVERLAP 32

static size_t least(size_t a, size_t b) { return a < b ? a : b; }

void typedReset(TypedState *s) { s->have = false; }

static size_t typedLen(const TypedState *s, const char *text, size_t len, size_t cursor) {
    size_t prevLen = strlen(s->text);
    size_t lo = least(s->cursor, s->anchor), hi = s->cursor + s->anchor - lo; // typing replaces a selection
    const char *after = text + cursor, *prevAfter = s->text + hi;
    size_t afterLen = len - cursor, prevAfterLen = prevLen - hi;

    // The usual case: the whole text, longer by what was typed.
    if (cursor > lo && cursor - lo <= TYPED_MAX_BYTES && afterLen == prevAfterLen &&
        memcmp(after, prevAfter, afterLen) == 0 && memcmp(text, s->text, lo) == 0) {
        return cursor - lo;
    }
    // A window that slid.
    size_t tail = least(afterLen, prevAfterLen);
    if ((afterLen != prevAfterLen && tail < WINDOW_OVERLAP) || memcmp(after, prevAfter, tail) != 0) return 0;
    for (size_t k = 1; k <= TYPED_MAX_BYTES && k < cursor; ++k) {
        size_t head = least(cursor - k, lo);
        if (head < WINDOW_OVERLAP) return 0;
        if (memcmp(text + cursor - k - head, s->text + lo - head, head) == 0) return k;
    }
    return 0;
}

size_t typedUpdate(TypedState *s, const char *text, size_t cursor, size_t anchor) {
    size_t len = strlen(text);
    if (len >= TYPED_MAX_TEXT) {
        typedReset(s);
        return 0;
    }
    cursor = least(cursor, len);
    anchor = least(anchor, len);
    size_t typed = s->have && cursor == anchor ? typedLen(s, text, len, cursor) : 0;
    memcpy(s->text, text, len + 1);
    s->cursor = cursor;
    s->anchor = anchor;
    s->have = true;
    return typed;
}
