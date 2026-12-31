// Inline emoji colon shortcodes: typing `:smile:` replaces it with the
// matching UTF-8 emoji sequence.
//
// Like pairs.h, this never grabs the keyboard and needs no dictionary or
// autocorrect engine: it reads only the surrounding text the app sends
// after each change, so it works in any language and any non-secret,
// non-terminal field. What to do comes back as an EmojiAction for main.c
// to apply via zwp_input_method_v2.
//
// Pure logic (no Wayland), so eval/emoji-test.c can drive it.
#ifndef AUTOCORRECT_EMOJI_H
#define AUTOCORRECT_EMOJI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EMOJI_MAX_OUT 32 // fits multi-codepoint ZWJ emoji sequences + NUL

typedef enum {
    EMOJI_NONE = 0,
    EMOJI_REPLACE,
} EmojiActionKind;

typedef struct {
    EmojiActionKind kind;
    uint32_t deleteBefore;    // UTF-8 bytes of ":shortcode:" to remove
    char text[EMOJI_MAX_OUT]; // UTF-8 emoji sequence to commit
} EmojiAction;

// Forget everything (a new text field, or one shortcodes don't apply in).
void emojiReset(void);

// Case-insensitive ASCII lookup of `shortcode` (without surrounding colons).
// Returns the UTF-8 emoji sequence, or NULL if unknown.
const char *emojiLookup(const char *shortcode);

// The field's new state (`text` up to a few KB, `cursor` a byte offset).
// *ownEcho is set when this state is only our own replacement landing:
// nothing else should react to it.
EmojiAction emojiUpdate(const char *text, size_t cursor, bool *ownEcho);

#endif
