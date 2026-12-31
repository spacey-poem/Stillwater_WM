#pragma once

#include <stdbool.h>
#include <cairo.h>

// The suggestion popout: a small pill under the text cursor (an
// input-method popup surface, which the compositor places there — see
// InputMethodRelay::repositionPopups()) that follows each autocorrect
// change or uncertain word, so it can be checked and swapped at a glance:
//
//   after a correction:   [ the ]  Alt  1 then   2 ten   3 ↩ teh   4 + Add
//   unsure, unchanged:    [ teh? ]  Alt  1 the   2 tech   3 ten   4 + Add
//   unknown, no guess:    [ trabeculectomy ]  Alt  1 + Add
//   after an undo:        [ teh ]  Alt  1 the   2 + Add
//
// Numbered chips are picked by click, tap or Alt+number (the compositor
// routes those here, see protocols/myshell-autocorrect-v1.xml; the dim
// "Alt" says so); the first chip, or Escape, just dismisses. It never
// takes keyboard focus. The compositor keeps it by the word while typing
// goes on, and fades it in and out.

#define POPOUT_MAX_OFFERS 9 // Alt+1..9: a WASM input method's candidates
#define POPOUT_MAX_WORD 64

typedef struct {
    bool guessing;                  // `shown` is what was typed; nothing changed
    bool restored;                  // `shown` was just put back by an undo
    char shown[POPOUT_MAX_WORD];    // the word as it now reads
    int offerCount;                 // numbered 1..offerCount
    char offers[POPOUT_MAX_OFFERS][POPOUT_MAX_WORD];
    bool lastIsUndo;                // the last offer puts back what was typed
    bool offerAdd;                  // a final "+ Add" chip (number offerCount + 1)
    bool ime;                       // an input method's candidates: `shown` is being composed,
                                    // and they stay up until it says otherwise
    int selected;                   // ime: the candidate it has highlighted
} PopoutContent;

// Pick numbers: 0..offerCount-1 for offers, POPOUT_PICK_ADD for "+ Add",
// POPOUT_PICK_DISMISS for the first chip; POPOUT_PICK_NONE is the "Alt"
// label, which isn't a chip to pick.
#define POPOUT_PICK_DISMISS (-1)
#define POPOUT_PICK_ADD (-2)
#define POPOUT_PICK_NONE (-3)

// Numbered choices on screen (what Alt+1..n can pick).
int popoutChoiceCount(const PopoutContent *c);

typedef struct { double r, g, b; } PopoutRgb;

// Colors, font and corner radius, from the shell's theme
// (~/.config/myshell/ime_popup.conf, written by AppearanceManager) —
// Material defaults if it's missing.
typedef struct {
    PopoutRgb container, outline, text, textDim, primary, onPrimary, hover, onHover;
    char font[128];
    double radius;  // the theme's corner setting (Theme.windowRadius)
} PopoutTheme;

// --- drawing (no Wayland; also used by eval/popout-render-test) ----------

#define POPOUT_MAX_CHIPS (POPOUT_MAX_OFFERS + 3) // the word, "Alt", offers, "+ Add"

typedef struct {
    double x, y, w, h;  // logical pixels
    int pick;           // an offer index, POPOUT_PICK_ADD or POPOUT_PICK_DISMISS
} PopoutChip;

void popoutLoadTheme(PopoutTheme *theme);

// Lays the chips out; returns how many, and the popout's logical size.
int popoutLayout(const PopoutContent *c, const PopoutTheme *theme,
                 PopoutChip *chips, double *width, double *height);

// Draws at logical scale into `cr` (the caller scales for HiDPI).
// `hovered`: index into `chips`, or -1.
void popoutDraw(cairo_t *cr, const PopoutContent *c, const PopoutTheme *theme,
                const PopoutChip *chips, int chipCount, double width, double height, int hovered);

// --- Wayland ---------------------------------------------------------------

struct wl_compositor;
struct wl_shm;
struct wl_seat;
struct wp_viewporter;
struct wp_fractional_scale_manager_v1;
struct wp_cursor_shape_manager_v1;
struct zmyshell_autocorrect_v1;
struct zwp_input_method_v2;

// Called with an offer index, POPOUT_PICK_ADD or POPOUT_PICK_DISMISS.
typedef void (*PopoutPickFn)(int pick);

typedef struct {
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wp_viewporter *viewporter;                 // optional
    struct wp_fractional_scale_manager_v1 *fractional; // optional
    struct wp_cursor_shape_manager_v1 *cursorShape;    // optional
    struct zmyshell_autocorrect_v1 *picks;             // optional: Alt+digit
    struct zwp_input_method_v2 *im;
    PopoutPickFn onPick;
    void (*onUndo)(void); // Backspace right after a correction (picks v3)
    void (*onCommitText)(const char *text); // UTF-8 insert from shell (picks v5)
} PopoutGlobals;

// False if the popout can't work here (no compositor/shm); autocorrect
// then just runs without it.
bool popoutInit(const PopoutGlobals *globals);
void popoutShow(const PopoutContent *content);
void popoutHide(void);
bool popoutVisible(void);
// For the main loop's poll(): readable when the auto-hide timer fires,
// then call popoutHandleTimer().
int popoutTimerFd(void);
void popoutHandleTimer(void);
