// See emoji.h.
#define _POSIX_C_SOURCE 200809L // strnlen
#include "emoji.h"

#include <stdlib.h>
#include <string.h>

#define EMOJI_MAX_TEXT 4096
#define EMOJI_MAX_CODE 48

typedef struct {
    const char *code;
    const char *emoji;
} EmojiEntry;

// Strictly sorted by `code` (ASCII strcmp) for binary search.
static const EmojiEntry g_emojis[] = {
#include "emoji_table.inc"
};

static const size_t g_emojiCount = sizeof(g_emojis) / sizeof(g_emojis[0]);

// The state before this one.
static char g_prev[EMOJI_MAX_TEXT];
static size_t g_prevCursor;
static bool g_havePrev;

// A replacement sent but not yet seen back from the app: ignore its echo
// so tryCorrect() doesn't inspect the inserted emoji as freshly typed text.
static struct {
    bool active;
    char echo[EMOJI_MAX_TEXT];
    size_t echoCursor;
    int ttl; // states left to wait before giving up
} g_pending;

static int cmpEntry(const void *key, const void *elem) {
    return strcmp((const char *)key, ((const EmojiEntry *)elem)->code);
}

static bool isCodeChar(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '+';
}

// ASCII characters that make a preceding ':' part of an identifier, ratio,
// URL, path, or double colon rather than an emoji shortcode opener.
// Non-ASCII characters (CJK, accented letters, other emojis) are allowed so
// multilingual typing without spaces (e.g. 日本語:smile:) works naturally.
static bool isDisallowedBefore(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == ':' || c == '/' || c == '\\' || c == '.' || c == '-';
}

static char lowerAscii(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c;
}

const char *emojiLookup(const char *shortcode) {
    if (!shortcode || !shortcode[0]) return NULL;
    char key[EMOJI_MAX_CODE + 1];
    size_t len = 0;
    for (; shortcode[len]; ++len) {
        if (len >= EMOJI_MAX_CODE) return NULL;
        unsigned char c = (unsigned char)shortcode[len];
        if (!isCodeChar(c)) return NULL;
        key[len] = lowerAscii(c);
    }
    key[len] = '\0';
    const EmojiEntry *hit = bsearch(key, g_emojis, g_emojiCount, sizeof(g_emojis[0]), cmpEntry);
    return hit ? hit->emoji : NULL;
}

void emojiReset(void) {
    g_havePrev = false;
    g_pending.active = false;
}

static void remember(const char *text, size_t len, size_t cursor) {
    memcpy(g_prev, text, len + 1);
    g_prevCursor = cursor;
    g_havePrev = true;
}

EmojiAction emojiUpdate(const char *text, size_t cursor, bool *ownEcho) {
    EmojiAction action = { EMOJI_NONE, 0, { 0 } };
    if (ownEcho) *ownEcho = false;
    size_t len = strnlen(text, EMOJI_MAX_TEXT - 1);
    if (len >= EMOJI_MAX_TEXT - 1) { // too long to keep a copy of: stay out of it
        emojiReset();
        return action;
    }
    if (cursor > len) cursor = len;

    if (g_pending.active) {
        if (cursor == g_pending.echoCursor && strcmp(text, g_pending.echo) == 0) {
            g_pending.active = false;
            if (ownEcho) *ownEcho = true;
        } else if (--g_pending.ttl <= 0) {
            g_pending.active = false;
        }
        remember(text, len, cursor);
        return action;
    }

    if (!g_havePrev) {
        remember(text, len, cursor);
        return action;
    }

    const char *prev = g_prev;
    size_t prevLen = strlen(prev), pc = g_prevCursor;

    bool typedColon = len == prevLen + 1 && cursor == pc + 1 && text[cursor - 1] == ':' &&
                      memcmp(text, prev, pc) == 0 && strcmp(text + cursor, prev + pc) == 0;
    if (typedColon && cursor >= 3) {
        size_t pos = cursor - 1; // index of the closing ':'
        size_t bodyLen = 0;
        while (pos > 0 && bodyLen < EMOJI_MAX_CODE && isCodeChar((unsigned char)text[pos - 1])) {
            --pos;
            ++bodyLen;
        }
        if (bodyLen > 0 && pos > 0 && text[pos - 1] == ':') {
            size_t openPos = pos - 1;
            if (openPos == 0 || !isDisallowedBefore((unsigned char)text[openPos - 1])) {
                char code[EMOJI_MAX_CODE + 1];
                for (size_t i = 0; i < bodyLen; ++i) {
                    code[i] = lowerAscii((unsigned char)text[openPos + 1 + i]);
                }
                code[bodyLen] = '\0';
                const char *emoji = emojiLookup(code);
                if (emoji) {
                    size_t emojiLen = strlen(emoji);
                    size_t tailLen = len - cursor;
                    if (emojiLen < EMOJI_MAX_OUT && openPos + emojiLen + tailLen < EMOJI_MAX_TEXT) {
                        action.kind = EMOJI_REPLACE;
                        action.deleteBefore = (uint32_t)(cursor - openPos);
                        memcpy(action.text, emoji, emojiLen + 1);
                        g_pending.active = true;
                        g_pending.ttl = 4;
                        memcpy(g_pending.echo, text, openPos);
                        memcpy(g_pending.echo + openPos, emoji, emojiLen);
                        memcpy(g_pending.echo + openPos + emojiLen, text + cursor, tailLen + 1);
                        g_pending.echoCursor = openPos + emojiLen;
                    }
                }
            }
        }
    }

    remember(text, len, cursor);
    return action;
}
