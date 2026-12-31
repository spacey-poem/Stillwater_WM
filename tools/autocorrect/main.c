// myshell-autocorrect: a standalone zwp_input_method_v2 client that watches
// surrounding text as the user types and, when a completed word isn't a
// known English word but a known word is one or two edits away, silently
// swaps it in — the same trigger point (space/punctuation just typed) as
// desktop autocorrect elsewhere.
//
// Deliberately does NOT request a keyboard grab (grab_keyboard): grabbing
// would suppress normal key delivery to the focused app entirely, forcing
// this daemon to reimplement the whole xkb keysym/dead-key/autorepeat
// pipeline just to echo characters back via commit_string. Instead this
// rides purely on the text-input-v3 <-> input-method-v2 relay's existing
// surrounding-text sync (see InputMethodRelay::sendTextInputState() in the
// compositor): every app that already hands the compositor its live cursor
// context for candidate-window positioning hands this daemon the same
// feed, for free, with zero effect on typing latency for anything it
// doesn't end up correcting.
//
// Only works for apps that create+enable a text-input-v3 object at all —
// see the "scope of text-input-v3" discussion this was scoped from: broad
// (GTK, Qt, recent Chromium/Electron) but not universal, and apps with
// their own built-in spellchecker (Chromium's Hunspell integration,
// LibreOffice) never route corrections through this channel even when they
// do create one, since they're not the ones asking for correction — we are.
#define _GNU_SOURCE
#include <wayland-client.h>
#include "input-method-unstable-v2-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"

#include "dict.h"
#include "corrector.h"
#include "fixes.h"
#include "learn.h"
#include "personal.h"
#include "decide.h"
#include "popout.h"
#include "pairs.h"
#include "emoji.h"
#include "rules.h"
#include "typed.h"
#include "utf8.h"
#include "im_bridge.h"
#include "myshell-autocorrect-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"

#include <xkbcommon/xkbcommon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <poll.h>
#include <errno.h>
#include <unistd.h>

#define MAX_TEXT 4096
#define MAX_WORD DECIDE_MAX_WORD

typedef struct {
    bool active;
    char text[MAX_TEXT];
    uint32_t cursor;
    uint32_t anchor; // the selection's other end; the cursor's place without one
    uint32_t hint;
    uint32_t purpose;
} ImState;

static struct wl_seat *g_seat;
static struct wl_compositor *g_compositor;
static struct wl_shm *g_shm;
static struct wp_viewporter *g_viewporter;
static struct wp_fractional_scale_manager_v1 *g_fractional;
static struct wp_cursor_shape_manager_v1 *g_cursorShape;
static struct zmyshell_autocorrect_v1 *g_picks;
static struct zwp_input_method_manager_v2 *g_im_manager;
static struct zwp_input_method_v2 *g_im;
static struct zwp_input_method_keyboard_grab_v2 *g_grab;
static struct zwp_virtual_keyboard_manager_v1 *g_vk_manager;
static struct zwp_virtual_keyboard_v1 *g_vk;
static struct xkb_context *g_xkbCtx;
static struct xkb_keymap *g_xkbKeymap;
static struct xkb_state *g_xkbState;
static bool g_vkHasKeymap = false;
static uint32_t g_modsDepressed, g_modsLatched, g_modsLocked, g_modsGroup;
static bool g_running = true;
static ImBridgeSource g_activeSource;
static bool g_autocorrectDictReady = false;
static bool g_wasmPopoutActive = false;
static bool g_composing = false; // a WASM input method's composition is in the field
static bool g_prevFieldActive = false;

static ImState g_pending;
static ImState g_current;
static uint32_t g_done_count = 0;

// The last (text, cursor) pair actually evaluated, so a `done` that repeats
// state we've already looked at (e.g. a content_type-only update) doesn't
// redo the same word-boundary check.
static char g_lastText[MAX_TEXT] = {0};
static uint32_t g_lastCursor = 0;
static bool g_haveLast = false;

// What was typed to get to g_current (see typed.h): bytes before its cursor.
static TypedState g_typedState;
static size_t g_typed = 0;

static bool hasSelection(const ImState *s) { return s->anchor != s->cursor; }

// Settings > Input's switches, from input.conf (see readInputConf()).
static bool g_correctOn = true;
static bool g_autocloseOn = true;

// --- user dictionary -------------------------------------------------

// Where the user's vocabulary lives:
//  * personal.h: their own words and what is being learned, in a folder for
//    each language that Settings > IME reads and writes too.
//  * g_userDir: extra word lists (dicts/*.dic), beside those folders.
static char g_userDir[1024];
static struct timespec g_userStamp;
static time_t g_lastStampCheck = 0;

static void resolveUserPaths(void) {
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg) snprintf(g_userDir, sizeof(g_userDir), "%s/MyShell/autocorrect", xdg);
    else snprintf(g_userDir, sizeof(g_userDir), "%s/.local/share/MyShell/autocorrect", home ? home : "");
}

// The words and the learning of the language now typed. Learning only starts
// afresh with another language: it remembers what this field has had.
static void openPersonal(void) {
    static char learning[1024];
    static bool started = false;
    personalOpen(g_activeSource.locale);
    if (started && strcmp(learning, personalDir()) == 0) return;
    started = true;
    snprintf(learning, sizeof(learning), "%s", personalDir());
    learnInit(learning);
    learnProcessDecisions();
}

static void newerStamp(struct timespec *latest, const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return;
    if (st.st_mtim.tv_sec > latest->tv_sec ||
        (st.st_mtim.tv_sec == latest->tv_sec && st.st_mtim.tv_nsec > latest->tv_nsec)) {
        *latest = st.st_mtim;
    }
}

// The dicts/ directory (adding or removing a .dic file changes its mtime).
static struct timespec userDirStamp(void) {
    struct timespec latest = {0, 0};
    char path[1100];
    snprintf(path, sizeof(path), "%s/dicts", g_userDir);
    newerStamp(&latest, path);
    return latest;
}

// Who answers for a word: the pack's own corrector (true), or ours, which
// needs words to go by.
static bool g_ownCheck = false;
static void setCheck(bool own) {
    g_ownCheck = own;
    decideSetCheck(own ? imBridgeCheck : NULL);
    g_autocorrectDictReady = own || dictHasLexicon();
}

static bool loadDictionary(void) {
    const bool corrector = imBridgeCorrectorLive();
    imBridgeActiveSource(&g_activeSource);
    rulesLoad(g_activeSource.rulesPath);
    const char *const *dictionaries = rulesDictionaries(g_activeSource.locale);
    openPersonal();
    g_userStamp = userDirStamp();

    const char *extraPtrs[IM_BRIDGE_MAX_EXTRA_DICS + 1] = {0};
    for (int i = 0; i < g_activeSource.extraDicCount && i < IM_BRIDGE_MAX_EXTRA_DICS; ++i) {
        extraPtrs[i] = g_activeSource.extraDics[i];
    }
    // (A pack that keeps its words to itself still asks for these: the system's dictionary, the person's lists.)
    const bool words = g_activeSource.freqPath[0] || g_activeSource.dicPath[0] || g_activeSource.hasCorrector;
    // The lists in dicts/ (the medical vocabulary) are English ones.
    const bool isEnglish = strncmp(g_activeSource.locale, "en", 2) == 0 && !isalpha((unsigned char)g_activeSource.locale[2]);
    DictConfig cfg = {
        .freqPath = g_activeSource.freqPath,
        .affPath = g_activeSource.affPath,
        .dicPath = g_activeSource.dicPath,
        .dictionaries = words ? dictionaries : NULL,
        .userDir = isEnglish && words ? g_userDir : NULL,
        .extraDics = extraPtrs,
        .wordLists = personalLists(),
        .wordListsOnly = g_activeSource.hasCorrector,
    };
    dictFree();
    const bool loaded = g_correctOn && words && dictInitWithConfig(&cfg);
    fixesFree();
    if (g_activeSource.fixesPath[0]) fixesInit(g_activeSource.fixesPath);
    correctorSetKeyboard(g_activeSource.keyboardPath[0] ? g_activeSource.keyboardPath : NULL);
    setCheck(imBridgeCorrector(loaded));
    if (corrector && !imBridgeCorrectorLive()) return loadDictionary(); // it doesn't start: ours, with ours to go by

    if (g_correctOn && !g_autocorrectDictReady && !g_activeSource.hasWasm) {
        fprintf(stderr, "[autocorrect] active source '%s' has no dictionary — autocorrect disabled, bracket pairs active\n",
                g_activeSource.id);
    }
    return true;
}

// Picks up edits to the user dictionary without a restart. Checked at most
// every few seconds, from the typing path, so a stat() per word is avoided.
static void reloadUserDictionaryIfChanged(void) {
    if (!g_autocorrectDictReady) return;
    time_t now = time(NULL);
    if (now - g_lastStampCheck < 5) return;
    g_lastStampCheck = now;
    learnProcessDecisions(); // answers to suggestions, from the shell
    struct timespec stamp = userDirStamp();
    if (stamp.tv_sec == g_userStamp.tv_sec && stamp.tv_nsec == g_userStamp.tv_nsec && !personalChanged()) return;
    fprintf(stderr, "[autocorrect] user dictionary changed — reloading\n");
    dictFree();
    if (!loadDictionary()) g_running = false;
}

// --- learning (see learn.h) --------------------------------------------

// The last correction this daemon made, so an undo of it can be noticed:
// the compositor reverts on Backspace (InputMethodRelay::forwardKey()), or
// on compositors with picks v3 asks us to (undoLastFix()); either way it
// shows up here as the original word back at the same position.
static struct {
    bool active;
    size_t start;
    char original[MAX_WORD];
    char corrected[MAX_WORD];
} g_lastFix;

// What Backspace would undo with picks v3 (see the protocol's set_undo):
// the last correction that landed, any kind (a case fix too), while the
// cursor hasn't moved on to another word.
static struct {
    bool armed;
    size_t start;
    char original[MAX_WORD];
    char corrected[MAX_WORD];
} g_undo;

static void setUndo(bool armed) {
    if (g_undo.armed == armed) return;
    g_undo.armed = armed;
    if (g_picks && zmyshell_autocorrect_v1_get_version(g_picks) >= ZMYSHELL_AUTOCORRECT_V1_SET_UNDO_SINCE_VERSION) {
        zmyshell_autocorrect_v1_set_undo(g_picks, armed ? 1 : 0);
    }
}

// Words the user undid this session — never corrected again until restart.
#define MAX_UNDONE 64
static char g_undone[MAX_UNDONE][MAX_WORD];
static size_t g_undoneCount = 0;
static size_t g_undoneNext = 0; // the oldest makes room

static void noteUndone(const char *word) {
    snprintf(g_undone[g_undoneNext], MAX_WORD, "%s", word);
    g_undoneNext = (g_undoneNext + 1) % MAX_UNDONE;
    if (g_undoneCount < MAX_UNDONE) ++g_undoneCount;
}

static bool wasUndone(const char *word) {
    for (size_t i = 0; i < g_undoneCount; ++i) {
        if (strcmp(g_undone[i], word) == 0) return true;
    }
    return false;
}

// A word counts towards learning only standing on its own — after the
// start of the text, whitespace or an opening bracket/quote — so pieces of
// URLs, e-mail addresses, paths and hyphenated codes never do.
static bool standsAlone(const char *text, size_t wordStart) {
    if (wordStart == 0) return true;
    return strchr(" \t\r\n([{\"", text[wordStart - 1]) != NULL;
}

// --- popout (see popout.h) ---------------------------------------------

// The word the popout is about. Its text offset can't be trusted later —
// apps send a window of surrounding text that slides as you type — so it's
// found again by content: the bytes just before it plus the word itself.
#define ANCHOR_CONTEXT 24
static struct {
    size_t start;                  // where it was when shown (to skip re-evaluations)
    char context[ANCHOR_CONTEXT + 1];
    char word[MAX_WORD];           // as it reads in the text now
    char typed[MAX_WORD];          // as originally typed
    PopoutContent content;
    int wordsSince;                // other words completed since it appeared
} g_target;

// Points the popout at the word starting at `start` that reads `shown`
// (typed as `typed`), anchored on the text just before it.
static void setTarget(const char *text, size_t start, const char *shown, const char *typed) {
    size_t ctx = start < ANCHOR_CONTEXT ? start : ANCHOR_CONTEXT;
    memcpy(g_target.context, text + start - ctx, ctx);
    g_target.context[ctx] = '\0';
    g_target.start = start;
    snprintf(g_target.word, sizeof(g_target.word), "%s", shown);
    snprintf(g_target.typed, sizeof(g_target.typed), "%s", typed);
    g_target.wordsSince = 0;
    memset(&g_target.content, 0, sizeof(g_target.content));
}

// Fills g_target for `w` and decision `d` without showing it yet.
static void preparePopout(const char *text, const CompletedWord *w, const Decision *d) {
    setTarget(text, w->start, d->shown, w->word);
    PopoutContent *c = &g_target.content;
    c->guessing = d->guessing;
    snprintf(c->shown, sizeof(c->shown), "%s", d->shown);
    c->offerCount = d->offerCount;
    for (int i = 0; i < d->offerCount; ++i) snprintf(c->offers[i], sizeof(c->offers[i]), "%s", d->offers[i]);
    c->lastIsUndo = d->spellingFixed; // after a correction the last offer is the typed word
    c->offerAdd = d->offerAdd;
}

// --- corrections in flight ------------------------------------------------

static long locateAnchored(const char *text, size_t textLen, size_t cursor, const char *context, const char *word);

// A correction sent but not yet seen in the text. The compositor refuses
// one computed against text that has changed since (typing ran ahead of
// us — InputMethodRelay::handleImCommit()), so nothing about it is shown
// or remembered until the app's next state shows it landed.
static struct {
    bool active;
    bool learnable;                 // the spelling changed, not just case
    bool showPopout;                // g_target holds its popout
    size_t start;
    char context[ANCHOR_CONTEXT + 1];
    char original[MAX_WORD];
    char corrected[MAX_WORD];
} g_sent;

// Settles g_sent against the app's new state: landed — remember it and
// show its popout; refused — offer it in the popout instead.
static void settleSent(const char *text, size_t textLen, size_t cursor) {
    if (!g_sent.active) return;
    g_sent.active = false;
    long at = locateAnchored(text, textLen, cursor, g_sent.context, g_sent.corrected);
    if (at >= 0) {
        g_undo.start = (size_t)at;
        snprintf(g_undo.original, sizeof(g_undo.original), "%s", g_sent.original);
        snprintf(g_undo.corrected, sizeof(g_undo.corrected), "%s", g_sent.corrected);
        setUndo(true);
        g_lastFix.active = g_sent.learnable;
        g_lastFix.start = (size_t)at;
        snprintf(g_lastFix.original, sizeof(g_lastFix.original), "%s", g_sent.original);
        snprintf(g_lastFix.corrected, sizeof(g_lastFix.corrected), "%s", g_sent.corrected);
        if (g_sent.showPopout) {
            g_target.start = (size_t)at;
            popoutShow(&g_target.content);
        }
        return;
    }
    at = locateAnchored(text, textLen, cursor, g_sent.context, g_sent.original);
    if (at < 0 || !g_sent.learnable || !g_sent.showPopout) return; // the text moved on
    fprintf(stderr, "[autocorrect] \"%s\" -> \"%s\" was refused (typing ran ahead); offering it\n",
            g_sent.original, g_sent.corrected);
    PopoutContent was = g_target.content;
    setTarget(text, (size_t)at, g_sent.original, g_sent.original);
    PopoutContent *c = &g_target.content;
    c->guessing = true;
    snprintf(c->shown, sizeof(c->shown), "%s", g_sent.original);
    snprintf(c->offers[c->offerCount++], sizeof(c->offers[0]), "%s", g_sent.corrected);
    int others = was.offerCount - (was.lastIsUndo ? 1 : 0); // not the undo: nothing changed
    for (int i = 0; i < others && c->offerCount < POPOUT_MAX_OFFERS; ++i) {
        snprintf(c->offers[c->offerCount++], sizeof(c->offers[0]), "%s", was.offers[i]);
    }
    c->offerAdd = was.offerAdd;
    popoutShow(c);
}

static void showPopout(const char *text, const CompletedWord *w, const Decision *d) {
    preparePopout(text, w, d);
    popoutShow(&g_target.content);
}

// After an undo: the word as typed is back, so offer the correction again
// and "+ Add" — the quiet way to keep it for good.
static void showRestoredPopout(const char *text, size_t start, const char *typed, const char *corrected) {
    setTarget(text, start, typed, typed);
    PopoutContent *c = &g_target.content;
    c->restored = true;
    snprintf(c->shown, sizeof(c->shown), "%s", typed);
    c->offerCount = 1;
    snprintf(c->offers[0], sizeof(c->offers[0]), "%s", corrected);
    c->offerAdd = true;
    popoutShow(c);
}

static bool addToPersonalDictionary(const char *word) {
    if (!personalAdd(word)) return false;
    dictAddRuntimeWord(word);
    // Valid already; no need to reload everything for our own change.
    personalTake();
    return true;
}

// Finds the popout's word again near the cursor: the occurrence of
// context+word (ending at a word boundary) that the cursor is inside or
// at the end of, else the last one before it. Returns the word's start,
// or -1 if the text around it has changed.
static long locateAnchored(const char *text, size_t textLen, size_t cursor, const char *context, const char *word) {
    size_t cl = strlen(context), wl = strlen(word);
    size_t need = cl + wl;
    if (wl == 0 || need > textLen) return -1;
    long best = -1;
    for (size_t at = 0; at + need <= textLen; ++at) {
        size_t start = at + cl, end = at + need;
        if (start > cursor) break;
        if (memcmp(text + at, context, cl) != 0 || memcmp(text + start, word, wl) != 0) continue;
        size_t nextLen;
        uint32_t next = utf8At(text + end, &nextLen);
        if (utf8IsLetter(next) || next == '\'') continue; // only part of a longer word
        best = (long)start;
        if (end >= cursor) break; // the cursor is on this one
    }
    return best;
}

static long locateTarget(const char *text, size_t textLen, size_t cursor) {
    return locateAnchored(text, textLen, cursor, g_target.context, g_target.word);
}

// Replaces the popout's word, wherever it is now, with `replacement`.
// With the cursor after it, everything typed since is kept (re-committed);
// with the cursor inside it, the word is swapped around the cursor.
// False if it can't be found.
static bool replaceTarget(const char *replacement, long *startOut) {
    const ImState *s = &g_current;
    size_t textLen = strlen(s->text);
    size_t cursor = s->cursor > textLen ? textLen : s->cursor;
    long start = s->active && !hasSelection(s) ? locateTarget(s->text, textLen, cursor) : -1;
    if (start < 0) {
        fprintf(stderr, "[autocorrect] popout pick skipped: the word has moved or changed\n");
        return false;
    }
    if (startOut) *startOut = start;
    if (strcmp(replacement, g_target.word) == 0) return true;

    size_t wordEnd = (size_t)start + strlen(g_target.word);
    if (cursor < wordEnd) {
        // Cursor inside the word: delete it on both sides and put in the
        // replacement (the cursor lands after it).
        zwp_input_method_v2_delete_surrounding_text(g_im, (uint32_t)(cursor - (size_t)start), (uint32_t)(wordEnd - cursor));
        zwp_input_method_v2_commit_string(g_im, replacement);
    } else {
        // Replace "<word><everything typed since>" with "<replacement><same>".
        char text[MAX_TEXT];
        int n = snprintf(text, sizeof(text), "%s%.*s", replacement, (int)(cursor - wordEnd), s->text + wordEnd);
        if (n < 0 || (size_t)n >= sizeof(text)) return false;
        zwp_input_method_v2_delete_surrounding_text(g_im, (uint32_t)(cursor - (size_t)start), 0);
        zwp_input_method_v2_commit_string(g_im, text);
    }
    zwp_input_method_v2_commit(g_im, g_done_count);
    g_lastFix.active = false;
    setUndo(false);
    return true;
}

// What the Backspace the compositor gave us was for, when there's nothing
// to undo after all: the app never saw the key.
static void plainBackspace(void) {
    const ImState *s = &g_current;
    size_t len = 0, textLen = strlen(s->text), cursor = s->cursor > textLen ? textLen : s->cursor;
    if (!s->active) return;
    if (hasSelection(s)) zwp_input_method_v2_commit_string(g_im, ""); // it takes the selection's place
    else if (cursor == 0) return;
    else {
        utf8Before(s->text, cursor, &len);
        zwp_input_method_v2_delete_surrounding_text(g_im, (uint32_t)len, 0);
    }
    zwp_input_method_v2_commit(g_im, g_done_count);
}

// Backspace right after a correction (picks v3): the corrected word,
// still just behind the cursor, goes back to what was typed, keeping
// whatever followed it (the space that ended it). The text watch in
// tryCorrect() then sees the original back and treats it as an undo.
static void undoLastFix(void) {
    if (!g_undo.armed) { // the cursor moved on just as the key was pressed
        plainBackspace();
        return;
    }
    setUndo(false);
    const ImState *s = &g_current;
    size_t textLen = strlen(s->text);
    size_t cursor = s->cursor > textLen ? textLen : s->cursor;
    size_t start = g_undo.start, wordEnd = start + strlen(g_undo.corrected);
    if (!s->active || hasSelection(s) || wordEnd > cursor || memcmp(s->text + start, g_undo.corrected, wordEnd - start) != 0) {
        fprintf(stderr, "[autocorrect] undo skipped: the correction has moved or changed\n");
        plainBackspace();
        return;
    }
    char text[MAX_TEXT];
    int n = snprintf(text, sizeof(text), "%s%.*s", g_undo.original, (int)(cursor - wordEnd), s->text + wordEnd);
    if (n < 0 || (size_t)n >= sizeof(text)) return;
    popoutHide();
    zwp_input_method_v2_delete_surrounding_text(g_im, (uint32_t)(cursor - start), 0);
    zwp_input_method_v2_commit_string(g_im, text);
    zwp_input_method_v2_commit(g_im, g_done_count);
    // A case fix isn't watched by g_lastFix: keep it from coming back.
    if (!g_lastFix.active && !wasUndone(g_undo.original)) noteUndone(g_undo.original);
}

// UTF-8 text sent by the shell (picks v5, e.g. emoji picker or OSK): commit
// directly into the focused text-input-v3 field without touching the clipboard.
static void commitExternalText(const char *text) {
    if (!g_im || !g_current.active || !text || !text[0]) return;
    zwp_input_method_v2_commit_string(g_im, text);
    zwp_input_method_v2_commit(g_im, g_done_count);
    g_lastFix.active = false;
    setUndo(false);
}

// As much of `text` as fits, cut between letters.
static void copyWhole(char *out, size_t size, const char *text) {
    size_t at = 0, n;
    while (text[at] && (utf8At(text + at, &n), at + n < size)) at += n;
    memcpy(out, text, at);
    out[at] = '\0';
}

static void applyWasmOutcome(const ImBridgeOutcome *out) {
    if (!out || !g_im) return;
    bool commitNeeded = false;
    if (out->deleteBefore || out->deleteAfter) {
        zwp_input_method_v2_delete_surrounding_text(g_im, out->deleteBefore, out->deleteAfter);
        commitNeeded = true;
    }
    if (out->hasCommit) {
        zwp_input_method_v2_commit_string(g_im, out->commit);
        commitNeeded = true;
    }
    // No composition any more is news too: what was there goes.
    if (out->hasPreedit) {
        zwp_input_method_v2_set_preedit_string(g_im, out->preedit, (int32_t)out->preeditCursorBegin, (int32_t)out->preeditCursorEnd);
        commitNeeded = true;
    } else if (commitNeeded || g_composing) {
        zwp_input_method_v2_set_preedit_string(g_im, "", 0, 0);
        commitNeeded = true;
    }
    g_composing = out->hasPreedit && out->preedit[0];
    if (commitNeeded) {
        zwp_input_method_v2_commit(g_im, g_done_count);
    }
    if (out->candidateCount > 0) {
        PopoutContent pc;
        memset(&pc, 0, sizeof(pc));
        pc.ime = true;
        pc.selected = (int)out->selected;
        copyWhole(pc.shown, sizeof(pc.shown), out->hasPreedit && out->preedit[0] ? out->preedit : "IME");
        int n = out->candidateCount < POPOUT_MAX_OFFERS ? out->candidateCount : POPOUT_MAX_OFFERS;
        pc.offerCount = n;
        for (int i = 0; i < n; ++i) {
            copyWhole(pc.offers[i], sizeof(pc.offers[i]), out->candidates[i].text);
        }
        g_wasmPopoutActive = true;
        popoutShow(&pc);
    } else if (g_wasmPopoutActive) {
        g_wasmPopoutActive = false;
        popoutHide();
    }
}

// The input method went (another source, a crash): what it was composing goes with it.
static void dropComposition(void) {
    if (g_composing && g_im && g_current.active) {
        zwp_input_method_v2_set_preedit_string(g_im, "", 0, 0);
        zwp_input_method_v2_commit(g_im, g_done_count);
    }
    g_composing = false;
}

static void applyPick(int pick) {
    if (g_activeSource.hasWasm && g_wasmPopoutActive) {
        if (pick < 0) {
            g_wasmPopoutActive = false;
            popoutHide();
            return;
        }
        ImBridgeOutcome out;
        if (imBridgePick((uint32_t)pick, &out)) {
            applyWasmOutcome(&out);
        }
        return;
    }
    PopoutContent content = g_target.content;
    char typed[MAX_WORD];
    snprintf(typed, sizeof(typed), "%s", g_target.typed);
    popoutHide();

    if (pick == POPOUT_PICK_ADD) {
        // Keep what was typed (undoing a correction if there was one) and
        // make it a real word from now on.
        if (!replaceTarget(typed, NULL)) return;
        if (addToPersonalDictionary(typed)) learnNoteAdded(typed);
        return;
    }
    if (pick < 0 || pick >= content.offerCount) return; // the first chip: keep it as it is

    char before[MAX_TEXT];
    snprintf(before, sizeof(before), "%s", g_current.text);
    long start;
    if (!replaceTarget(content.offers[pick], &start)) return;

    // Putting back what was typed is an undo, with the same consequences —
    // including the follow-up popout offering to add it.
    if (content.lastIsUndo && pick == content.offerCount - 1) {
        noteUndone(typed);
        learnNoteUndo(typed);
        showRestoredPopout(before, (size_t)start, typed, content.shown);
    }
}

static void tryCorrect(void) {
    if (!g_autocorrectDictReady) return;
    ImState *s = &g_current;
    if (!s->active) return;
    if (!contentIsProse(s->hint, s->purpose)) return;
    reloadUserDictionaryIfChanged();

    size_t textLen = strlen(s->text);
    uint32_t cursor = s->cursor;
    if (cursor > textLen) cursor = (uint32_t)textLen;

    if (hasSelection(s)) setUndo(false); // Backspace is for the selection
    if (g_haveLast && cursor == g_lastCursor && strcmp(s->text, g_lastText) == 0) {
        return; // nothing changed since the last time we looked
    }
    setUndo(false); // the text or the cursor moved on from the last correction
    settleSent(s->text, textLen, cursor);
    memcpy(g_lastText, s->text, textLen + 1);
    g_lastCursor = cursor;
    g_haveLast = true;

    CompletedWord w;
    if (!findCompletedWord(s->text, cursor, &w)) return;

    // Our own correction may come back for re-evaluation as a later word
    // of it: "the dog" for "thedog" returns "dog".
    size_t fixEnd = g_lastFix.start + strlen(g_lastFix.corrected);
    if (g_lastFix.active && w.start >= g_lastFix.start && w.start + w.len <= fixEnd) {
        if (w.start == g_lastFix.start && strcmp(w.word, g_lastFix.original) == 0) {
            // Our correction was reverted: suggest the word, and leave it be.
            g_lastFix.active = false;
            noteUndone(w.word);
            learnNoteUndo(w.word);
            showRestoredPopout(s->text, w.start, w.word, g_lastFix.corrected);
            return;
        }
        // Otherwise it's our own correction coming back — keep watching.
    } else if (g_lastFix.active) {
        g_lastFix.active = false; // moved on to another word; no undo
    }
    // Only a word the user just finished, not one the cursor went back to,
    // or that was there when the field got the focus, or came by a paste.
    if (g_typed == 0 || cursor - g_typed <= w.start) return;
    if (wasUndone(w.word)) return;

    Decision d;
    decideWord(s->text, &w, s->hint, s->purpose, &d);
    bool spellingFixed = d.spellingFixed;
    const char *replacement = d.replacement;
    // Unknown and left alone: a candidate for the personal dictionary.
    if (!spellingFixed && !d.runOn && standsAlone(s->text, w.start) && !dictIsWord(w.word)) learnObserveUnknown(w.word);

    // The popout: shown for each correction or uncertain word, and gone
    // once a few more words have followed it (it's about a word now well
    // behind the cursor). Our own correction coming back for
    // re-evaluation doesn't count as a new word.
    // A correction's popout waits until it's seen to land (see g_sent).
    bool inTarget = w.start >= g_target.start && w.start < g_target.start + strlen(g_target.word);
    bool wantPopout = d.offerCount > 0 || d.offerAdd;
    if (wantPopout && !d.replace) {
        showPopout(s->text, &w, &d);
    } else if (wantPopout) {
        popoutHide(); // picks mustn't reach the old word meanwhile
        preparePopout(s->text, &w, &d);
    } else if (popoutVisible() && !inTarget && ++g_target.wordsSince >= 3) {
        popoutHide();
    }
    if (!d.replace) return;

    // Delete "<word><tail>" (contiguous bytes immediately before the
    // cursor) and re-insert "<corrected><tail>" in one atomic commit.
    zwp_input_method_v2_delete_surrounding_text(g_im, (uint32_t)(cursor - w.start), 0);
    zwp_input_method_v2_commit_string(g_im, replacement);
    zwp_input_method_v2_commit(g_im, g_done_count);

    g_lastFix.active = false; // until it lands
    setUndo(false);
    g_sent.active = true;
    g_sent.learnable = spellingFixed; // capitalization alone isn't "learnable"
    g_sent.showPopout = wantPopout;
    g_sent.start = w.start;
    size_t ctx = w.start < ANCHOR_CONTEXT ? w.start : ANCHOR_CONTEXT;
    memcpy(g_sent.context, s->text + w.start - ctx, ctx);
    g_sent.context[ctx] = '\0';
    memcpy(g_sent.original, w.word, w.len + 1);
    size_t correctedLen = strlen(replacement) - strlen(w.tail);
    memcpy(g_sent.corrected, replacement, correctedLen);
    g_sent.corrected[correctedLen] = '\0';
}

// --- bracket pairs (see pairs.h) -------------------------------------------

// Settings > Input's switches, from input.conf: "Autocorrect"
// (MYSHELL_AUTOCORRECT_ENABLED) and "Auto-close brackets"
// (MYSHELL_AUTOCLOSE_ENABLED), each on unless "0". Found as Settings finds it
// (tools/settings/ime_store.cpp): MYSHELL_INPUT_CONF, else the machine file
// ($STILLWATER_STATE_DIR or /var/lib/stillwater, /machine/input.conf) when
// that folder is writable, else ~/.config/myshell/input.conf. Read again
// only when the file's mtime changes.
static void readInputConf(void) {
    static char path[1024];
    static struct timespec seen = { -1, 0 };
    if (!path[0]) {
        const char *o = getenv("MYSHELL_INPUT_CONF");
        const char *s = getenv("STILLWATER_STATE_DIR");
        if (!s || !*s) s = getenv("MYSHELL_STATE_DIR");
        char dir[900];
        snprintf(dir, sizeof(dir), "%s/machine", s && *s ? s : "/var/lib/stillwater");
        struct stat ds;
        const char *home = getenv("HOME");
        if (o && *o) snprintf(path, sizeof(path), "%s", o);
        else if (stat(dir, &ds) == 0 && S_ISDIR(ds.st_mode) && access(dir, W_OK) == 0) snprintf(path, sizeof(path), "%s/input.conf", dir);
        else snprintf(path, sizeof(path), "%s/.config/myshell/input.conf", home ? home : "");
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        seen.tv_sec = -1;
        g_correctOn = g_autocloseOn = true; // no file: the defaults
        return;
    }
    if (st.st_mtim.tv_sec == seen.tv_sec && st.st_mtim.tv_nsec == seen.tv_nsec) return;
    seen = st.st_mtim;
    g_correctOn = g_autocloseOn = true;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        const char *t = line;
        while (*t == ' ' || *t == '\t') t++;
        if (strncmp(t, "MYSHELL_AUTOCLOSE_ENABLED=", 26) == 0) g_autocloseOn = t[26] != '0';
        if (strncmp(t, "MYSHELL_AUTOCORRECT_ENABLED=", 28) == 0) g_correctOn = t[28] != '0';
    }
    fclose(f);
}

// The closer goes in front of the cursor only with the compositor's
// step_back (picks v4): input-method-v2 alone can only insert before it.
static bool pairsAvailable(void) {
    return g_picks && zmyshell_autocorrect_v1_get_version(g_picks) >= ZMYSHELL_AUTOCORRECT_V1_STEP_BACK_SINCE_VERSION &&
           g_autocloseOn;
}

// Before tryCorrect(), in the same fields autocorrect works in. True when
// this state is our own closer landing (before its step back): not
// something the user typed, so tryCorrect() must not look at it.
static bool runPairs(void) {
    const ImState *s = &g_current;
    if (!pairsAvailable() || !contentIsEligible(s->hint, s->purpose)) {
        pairsReset();
        return false;
    }
    if (hasSelection(s)) return false;
    bool echo = false;
    PairAction a = pairsUpdate(s->text, s->cursor, &echo);
    switch (a.kind) {
    case PAIR_INSERT:
        zwp_input_method_v2_commit_string(g_im, a.text);
        zwp_input_method_v2_commit(g_im, g_done_count);
        // After the commit: the app has the closer before the Left taps.
        zmyshell_autocorrect_v1_step_back(g_picks, (uint32_t)strlen(a.text));
        break;
    case PAIR_DELETE_AFTER:
        zwp_input_method_v2_delete_surrounding_text(g_im, 0, 1);
        zwp_input_method_v2_commit(g_im, g_done_count);
        break;
    case PAIR_NONE:
        break;
    }
    return echo;
}

// --- emoji shortcodes (see emoji.h) ----------------------------------------

// Same route as runPairs(): eligible in any non-secret, non-terminal field,
// independent of autocorrect and language packs. True when we sent a
// replacement or are seeing its echo land (so tryCorrect() skips it).
static bool runEmoji(void) {
    const ImState *s = &g_current;
    if (!contentIsEligible(s->hint, s->purpose)) {
        emojiReset();
        return false;
    }
    if (hasSelection(s)) return false;
    bool echo = false;
    EmojiAction a = emojiUpdate(s->text, s->cursor, &echo);
    if (a.kind == EMOJI_REPLACE) {
        zwp_input_method_v2_delete_surrounding_text(g_im, a.deleteBefore, 0);
        zwp_input_method_v2_commit_string(g_im, a.text);
        zwp_input_method_v2_commit(g_im, g_done_count);
        g_lastFix.active = false;
        setUndo(false);
        return true;
    }
    return echo;
}

// --- keyboard grab + virtual keyboard for WASM IME ---------------------

// Keys the input method took: the app never saw them pressed, so it isn't
// told of their release either.
#define MAX_KEY 768
static bool g_taken[MAX_KEY];

// A key held down that the input method takes repeats here: an app repeats
// only the keys it gets. (repeat_info: rate a second, delay in ms.)
static int g_repeatFd = -1, g_repeatRate = 0, g_repeatDelay = 0;
static uint32_t g_repeatKey = 0;
static bool g_repeating = false;

static void repeatStop(void) {
    if (!g_repeating) return;
    g_repeating = false;
    timerfd_settime(g_repeatFd, 0, &(struct itimerspec){0}, NULL);
}

static void repeatStart(uint32_t key) {
    repeatStop();
    if (g_repeatRate <= 0) return;
    if (g_repeatFd < 0) g_repeatFd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (g_repeatFd < 0) return;
    const long every = 1000000000L / g_repeatRate, first = g_repeatDelay > 0 ? g_repeatDelay : 1;
    const struct itimerspec t = {
        .it_interval = {.tv_sec = every / 1000000000L, .tv_nsec = every % 1000000000L},
        .it_value = {.tv_sec = first / 1000, .tv_nsec = first % 1000 * 1000000L},
    };
    if (timerfd_settime(g_repeatFd, 0, &t, NULL) < 0) return;
    g_repeatKey = key;
    g_repeating = true;
}

static void releaseGrab(void) {
    repeatStop();
    memset(g_taken, 0, sizeof(g_taken));
    if (g_grab) {
        zwp_input_method_keyboard_grab_v2_release(g_grab);
        g_grab = NULL;
    }
    if (g_xkbState) { xkb_state_unref(g_xkbState); g_xkbState = NULL; }
    if (g_xkbKeymap) { xkb_keymap_unref(g_xkbKeymap); g_xkbKeymap = NULL; }
}

static void grabKeymap(void *d, struct zwp_input_method_keyboard_grab_v2 *grab, uint32_t format, int32_t fd, uint32_t size) {
    (void)d; (void)grab;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0) {
        close(fd);
        return;
    }
    void *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map != MAP_FAILED) {
        if (!g_xkbCtx) g_xkbCtx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        struct xkb_keymap *km = g_xkbCtx
            ? xkb_keymap_new_from_string(g_xkbCtx, (const char *)map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS)
            : NULL;
        munmap(map, size);
        if (km) {
            if (g_xkbState) xkb_state_unref(g_xkbState);
            if (g_xkbKeymap) xkb_keymap_unref(g_xkbKeymap);
            g_xkbKeymap = km;
            g_xkbState = xkb_state_new(km);
        }
    }
    if (g_vk) {
        zwp_virtual_keyboard_v1_keymap(g_vk, format, fd, size);
        g_vkHasKeymap = true;
    }
    close(fd);
}

// Asks the input method about a key and does what it says; whether it took it.
static bool imeKey(uint32_t key, bool pressed) {
    uint32_t sym = 0;
    uint32_t mods = 0;
    char utf8[64] = {0};
    if (g_xkbState) {
        xkb_keycode_t code = (xkb_keycode_t)(key + 8);
        sym = xkb_state_key_get_one_sym(g_xkbState, code);
        if (pressed) xkb_state_key_get_utf8(g_xkbState, code, utf8, sizeof(utf8));
        if (xkb_state_mod_name_is_active(g_xkbState, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0) mods |= 1u;
        if (xkb_state_mod_name_is_active(g_xkbState, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) mods |= 2u;
        if (xkb_state_mod_name_is_active(g_xkbState, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0) mods |= 4u;
        if (xkb_state_mod_name_is_active(g_xkbState, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0) mods |= 8u;
    }
    ImBridgeOutcome out;
    if (g_activeSource.hasWasm && imBridgeKey(sym, mods, pressed, utf8[0] ? utf8 : NULL, &out)) {
        if (out.handled) {
            applyWasmOutcome(&out);
            return true;
        }
    }
    return false;
}

static void forwardKey(uint32_t time, uint32_t key, uint32_t state) {
    if (g_vk && g_vkHasKeymap) zwp_virtual_keyboard_v1_key(g_vk, time, key, state);
}

static void grabKey(void *d, struct zwp_input_method_keyboard_grab_v2 *grab, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
    (void)d; (void)grab; (void)serial;
    const bool pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    if (!pressed && g_repeating && g_repeatKey == key) repeatStop();
    const bool took = imeKey(key, pressed);
    if (!pressed) {
        // The release goes where the press went, whatever the input method makes of it.
        const bool wasTaken = key < MAX_KEY && g_taken[key];
        if (key < MAX_KEY) g_taken[key] = false;
        if (!wasTaken) forwardKey(time, key, state);
        return;
    }
    if (key < MAX_KEY) g_taken[key] = took;
    // (Shift and the like don't repeat, and leave alone what does.)
    if (g_xkbKeymap && xkb_keymap_key_repeats(g_xkbKeymap, (xkb_keycode_t)(key + 8))) {
        if (took) repeatStart(key);
        else repeatStop();
    }
    if (!took) forwardKey(time, key, state);
}

// The held key again. Once the input method has no more use for it
// (Backspace, with nothing left to compose) it is the app's, which repeats
// it from there.
static void repeatTimer(void) {
    uint64_t times;
    if (read(g_repeatFd, &times, sizeof(times)) != sizeof(times) || !g_repeating) return;
    const uint32_t key = g_repeatKey;
    if (imeKey(key, true)) return;
    repeatStop();
    if (key < MAX_KEY) g_taken[key] = false;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    forwardKey((uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000), key, WL_KEYBOARD_KEY_STATE_PRESSED);
}

static void grabModifiers(void *d, struct zwp_input_method_keyboard_grab_v2 *grab, uint32_t serial,
                          uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    (void)d; (void)grab; (void)serial;
    g_modsDepressed = depressed;
    g_modsLatched = latched;
    g_modsLocked = locked;
    g_modsGroup = group;
    if (g_xkbState) {
        xkb_state_update_mask(g_xkbState, depressed, latched, locked, 0, 0, group);
    }
    if (g_vk && g_vkHasKeymap) {
        zwp_virtual_keyboard_v1_modifiers(g_vk, depressed, latched, locked, group);
    }
}

static void grabRepeatInfo(void *d, struct zwp_input_method_keyboard_grab_v2 *grab, int32_t rate, int32_t delay) {
    (void)d; (void)grab;
    g_repeatRate = rate;
    g_repeatDelay = delay;
}

static const struct zwp_input_method_keyboard_grab_v2_listener g_grab_listener = {
    .keymap = grabKeymap,
    .key = grabKey,
    .modifiers = grabModifiers,
    .repeat_info = grabRepeatInfo,
};

static void syncGrabState(void) {
    bool wantGrab = g_current.active && g_activeSource.hasWasm && contentIsEligible(g_current.hint, g_current.purpose);
    if (wantGrab && !g_grab && g_im) {
        if (!g_vk && g_vk_manager && g_seat) {
            g_vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(g_vk_manager, g_seat);
            g_vkHasKeymap = false;
        }
        g_grab = zwp_input_method_v2_grab_keyboard(g_im);
        if (g_grab) zwp_input_method_keyboard_grab_v2_add_listener(g_grab, &g_grab_listener, NULL);
    } else if (!wantGrab && g_grab) {
        releaseGrab();
    }
}

// --- zwp_input_method_v2 listener (double-buffered: events fill g_pending,
// done() applies it to g_current) ------------------------------------------

static void handleActivate(void *d, struct zwp_input_method_v2 *im) {
    memset(&g_pending, 0, sizeof(g_pending));
    g_pending.active = true;
    g_haveLast = false;
    typedReset(&g_typedState);
    g_lastFix.active = false;
    g_sent.active = false;
    setUndo(false);
    pairsReset();
    emojiReset();
    learnBeginField();
}

static void handleDeactivate(void *d, struct zwp_input_method_v2 *im) {
    g_pending.active = false;
}

static void handleSurroundingText(void *d, struct zwp_input_method_v2 *im,
                                   const char *text, uint32_t cursor, uint32_t anchor) {
    if (text) {
        strncpy(g_pending.text, text, MAX_TEXT - 1);
        g_pending.text[MAX_TEXT - 1] = '\0';
    } else {
        g_pending.text[0] = '\0';
    }
    g_pending.cursor = cursor;
    g_pending.anchor = anchor;
}

static void handleTextChangeCause(void *d, struct zwp_input_method_v2 *im, uint32_t cause) {
    (void)im; (void)cause;
}

static void handleContentType(void *d, struct zwp_input_method_v2 *im, uint32_t hint, uint32_t purpose) {
    (void)im;
    g_pending.hint = hint;
    g_pending.purpose = purpose;
}

static void handleDone(void *d, struct zwp_input_method_v2 *im) {
    (void)d; (void)im;
    g_done_count++;
    g_current = g_pending;
    g_typed = g_current.active ? typedUpdate(&g_typedState, g_current.text, g_current.cursor, g_current.anchor) : 0;
    if (!g_current.active) {
        if (g_prevFieldActive && g_activeSource.hasWasm) {
            imBridgeReset();
            imBridgeFocus(false, 0, 0);
        }
        g_prevFieldActive = false;
        g_wasmPopoutActive = false;
        g_composing = false; // the field dropped it
        syncGrabState();
        popoutHide(); // the field lost focus
        pairsReset();
        emojiReset();
        return;
    }
    if (!g_prevFieldActive && g_activeSource.hasWasm) {
        imBridgeFocus(true, g_current.hint, g_current.purpose);
    }
    g_prevFieldActive = true;
    syncGrabState();
    if (g_activeSource.hasWasm) {
        ImBridgeOutcome out;
        if (imBridgeSurrounding(g_current.text, g_current.cursor, &out)) {
            applyWasmOutcome(&out);
        }
        return;
    }
    if (runPairs()) return;
    if (runEmoji()) return;
    tryCorrect();
}

static void handleUnavailable(void *d, struct zwp_input_method_v2 *im) {
    (void)d; (void)im;
    fprintf(stderr, "[autocorrect] compositor already has an active input-method client "
                     "(only one is supported at a time) — exiting\n");
    g_running = false;
}

static const struct zwp_input_method_v2_listener g_im_listener = {
    .activate = handleActivate,
    .deactivate = handleDeactivate,
    .surrounding_text = handleSurroundingText,
    .text_change_cause = handleTextChangeCause,
    .content_type = handleContentType,
    .done = handleDone,
    .unavailable = handleUnavailable,
};

// --- registry ---------------------------------------------------------

static void registryGlobal(void *d, struct wl_registry *reg, uint32_t name,
                            const char *iface, uint32_t ver) {
    (void)d;
    if (strcmp(iface, wl_seat_interface.name) == 0) {
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface, 7);
    } else if (strcmp(iface, zwp_input_method_manager_v2_interface.name) == 0) {
        g_im_manager = wl_registry_bind(reg, name, &zwp_input_method_manager_v2_interface, 1);
    } else if (strcmp(iface, wl_compositor_interface.name) == 0 && ver >= 4) {
        g_compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        g_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        g_viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        g_fractional = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_cursor_shape_manager_v1_interface.name) == 0) {
        g_cursorShape = wl_registry_bind(reg, name, &wp_cursor_shape_manager_v1_interface, 1);
    } else if (strcmp(iface, zmyshell_autocorrect_v1_interface.name) == 0) {
        g_picks = wl_registry_bind(reg, name, &zmyshell_autocorrect_v1_interface, ver < 5 ? ver : 5);
    } else if (strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
        g_vk_manager = wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    }
}
static void registryRemove(void *d, struct wl_registry *reg, uint32_t name) {
    (void)d; (void)reg; (void)name;
}
static const struct wl_registry_listener g_registry_listener = {
    .global = registryGlobal,
    .global_remove = registryRemove,
};

static void handleSignal(int sig) {
    (void)sig;
    g_running = false;
}

// The active source (a new one, or its files were updated) loaded in place
// of what was; a field being typed in goes on with it.
static bool switchSource(void) {
    releaseGrab();
    dropComposition();
    g_wasmPopoutActive = false;
    popoutHide();
    setUndo(false);
    g_lastFix.active = g_sent.active = false;
    g_undoneCount = g_undoneNext = 0; // the other language's words
    dictFree();
    if (!loadDictionary()) return false;
    if (g_prevFieldActive && g_activeSource.hasWasm) imBridgeFocus(true, g_current.hint, g_current.purpose);
    syncGrabState();
    return true;
}

int main(void) {
    signal(SIGINT, handleSignal);
    signal(SIGTERM, handleSignal);

    resolveUserPaths();
    imBridgeInit();
    if (imBridgeExternalMode()) {
        fprintf(stderr, "[autocorrect] external IME mode active (Fcitx5/IBus) — exiting\n");
        imBridgeFree();
        return 0;
    }
    readInputConf();
    if (!loadDictionary()) return 1;

    struct wl_display *display = wl_display_connect(NULL);
    if (!display) {
        fprintf(stderr, "[autocorrect] failed to connect to a Wayland display\n");
        return 1;
    }

    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &g_registry_listener, NULL);
    wl_display_roundtrip(display);

    if (!g_seat || !g_im_manager) {
        fprintf(stderr, "[autocorrect] compositor does not advertise zwp_input_method_manager_v2 "
                        "(or has no wl_seat) — nothing to do\n");
        return 1;
    }

    g_im = zwp_input_method_manager_v2_get_input_method(g_im_manager, g_seat);
    zwp_input_method_v2_add_listener(g_im, &g_im_listener, NULL);

    PopoutGlobals popout = {
        .compositor = g_compositor, .shm = g_shm, .seat = g_seat, .viewporter = g_viewporter,
        .fractional = g_fractional, .cursorShape = g_cursorShape, .picks = g_picks, .im = g_im,
        .onPick = applyPick,
        .onUndo = undoLastFix,
        .onCommitText = commitExternalText,
    };
    if (!popoutInit(&popout)) {
        fprintf(stderr, "[autocorrect] no wl_compositor/wl_shm — running without the suggestion popout\n");
    }

    // Wayland events plus the popout's auto-hide timer and 1s language/IM config poll.
    int displayFd = wl_display_get_fd(display);
    time_t lastLangPoll = 0;
    while (g_running) {
        time_t now = time(NULL);
        if (now != lastLangPoll) {
            lastLangPoll = now;
            if (imBridgePollChanged()) {
                if (imBridgeExternalMode()) {
                    fprintf(stderr, "[autocorrect] switched to external IME mode — releasing slot\n");
                    break;
                }
                if (!switchSource()) break;
            }
            const bool wasOn = g_correctOn;
            readInputConf();
            if (g_correctOn != wasOn && !switchSource()) break;
        }
        // A pack's corrector that keeps failing was given up: ours, if there are words for it (English's are built in).
        if (g_ownCheck && !imBridgeCorrectorLive() && !loadDictionary()) break;
        // An input method that crashed or hung was let go of: the keys go to apps again.
        if (g_activeSource.hasWasm && !imBridgeWasmLive()) {
            g_activeSource.hasWasm = false;
            g_wasmPopoutActive = false;
            dropComposition();
            popoutHide();
            syncGrabState();
        }
        while (wl_display_prepare_read(display) != 0) wl_display_dispatch_pending(display);
        if (wl_display_flush(display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(display);
            break;
        }
        // (poll() passes over an fd below 0.)
        struct pollfd fds[3] = { { displayFd, POLLIN, 0 }, { popoutTimerFd(), POLLIN, 0 }, { g_repeatFd, POLLIN, 0 } };
        if (poll(fds, 3, 1000) < 0) {
            wl_display_cancel_read(display);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) {
            if (wl_display_read_events(display) < 0) break;
        } else {
            wl_display_cancel_read(display);
        }
        if (fds[0].revents & (POLLERR | POLLHUP)) break;
        if (wl_display_dispatch_pending(display) < 0) break;
        if (fds[1].revents & POLLIN) popoutHandleTimer();
        if (fds[2].revents & POLLIN) repeatTimer(); // after the events: a release among them ended it
    }

    releaseGrab();
    if (g_vk) zwp_virtual_keyboard_v1_destroy(g_vk);
    if (g_xkbCtx) xkb_context_unref(g_xkbCtx);
    if (g_im) zwp_input_method_v2_destroy(g_im);
    imBridgeFree();
    learnFree();
    fixesFree();
    dictFree();
    wl_display_disconnect(display);
    return 0;
}
