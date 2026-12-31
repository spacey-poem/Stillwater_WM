// Bracket and quote pairs: as code editors do, typing an opening bracket
// or double quote puts its closing partner in front of the cursor, and
// typing that closing character yourself steps over it instead of doubling
// it ("type-over"). Backspace on an opener right before its auto-inserted
// partner removes both.
//
// The daemon never grabs the keyboard, so all of it is read off the
// surrounding text the app sends after each change: a state that differs
// from the last by one character typed (or erased) just before the cursor
// is a keystroke. What to do about it comes back as a PairAction for
// main.c to send:
//   PAIR_INSERT        commit `text` at the cursor, then step the cursor
//                      back over it (zmyshell_autocorrect_v1.step_back);
//   PAIR_DELETE_AFTER  delete one character after the cursor (the
//                      auto-inserted closer the user typed over or whose
//                      opener they erased).
//
// Only closers this code put in are ever typed over or removed: each is
// remembered by its distance from the end of the text, which typing in
// front of it doesn't change, and forgotten once the cursor moves past it
// or the character there isn't it any more.
//
// Pure logic (no Wayland), so eval/pairs-test.c can drive it.
#ifndef AUTOCORRECT_PAIRS_H
#define AUTOCORRECT_PAIRS_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    PAIR_NONE = 0,
    PAIR_INSERT,
    PAIR_DELETE_AFTER,
} PairActionKind;

typedef struct {
    PairActionKind kind;
    char text[2]; // PAIR_INSERT: the closer to commit
} PairAction;

// Forget everything (a new text field, or one pairs don't apply in).
void pairsReset(void);

// The field's new state (`text` up to a few KB, `cursor` a byte offset).
// *ownEcho is set when this state is only our own last insertion showing
// up before its step back: nothing else should react to it (autocorrect
// would see a ')' just "typed").
PairAction pairsUpdate(const char *text, size_t cursor, bool *ownEcho);

#endif
