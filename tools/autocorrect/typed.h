#pragma once

#include <stdbool.h>
#include <stddef.h>

// Was that typed? The daemon never sees keys, only the text around the
// cursor after each change, and a cursor that moved, a field that got the
// focus, a paste or an undo change that as well. Only text that just
// appeared in front of the cursor counts as typing.

#define TYPED_MAX_TEXT 4096
// More than this at once is a paste, not keys a slow app reported together.
#define TYPED_MAX_BYTES 8

typedef struct {
    bool have;
    char text[TYPED_MAX_TEXT];
    size_t cursor, anchor; // anchor != cursor: a selection
} TypedState;

void typedReset(TypedState *s);

// The new state of the field; returns how many bytes were typed right
// before the cursor to get here from the last one, 0 if that isn't what
// happened (or there's a selection now, or no last state).
size_t typedUpdate(TypedState *s, const char *text, size_t cursor, size_t anchor);
