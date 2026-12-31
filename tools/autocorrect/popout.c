#define _GNU_SOURCE
#include "popout.h"

#include <wayland-client.h>
#include "input-method-unstable-v2-client-protocol.h"
#include "myshell-autocorrect-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"

#include <pango/pangocairo.h>
#include <linux/input-event-codes.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Logical-pixel metrics.
#define PAD 5.0         // container edge to chips
#define CHIP_H 30.0
#define CHIP_PAD_X 11.0
#define GAP 3.0
#define FONT_PX 14.0    // the shell's label/body size (Theme.fontLabelLarge)
#define NUMBER_PX 11.0  // ... and its smallest (Theme.fontLabelSmall)
#define NUMBER_GAP 6.0
#define HIDE_AFTER_SEC 6

// --- theme --------------------------------------------------------------

static PopoutRgb hex(const char *s) {
    unsigned v = 0;
    if (*s == '#') s++;
    sscanf(s, "%6x", &v);
    return (PopoutRgb){ ((v >> 16) & 0xff) / 255.0, ((v >> 8) & 0xff) / 255.0, (v & 0xff) / 255.0 };
}

void popoutLoadTheme(PopoutTheme *t) {
    // Material 3 dark defaults (the shell's default seed), in case the
    // shell hasn't written its theme yet.
    t->container = hex("2b2930");
    t->outline = hex("49454f");
    t->text = hex("e6e0e9");
    t->textDim = hex("cac4d0");
    t->primary = hex("d0bcff");
    t->onPrimary = hex("381e72");
    t->hover = hex("4a4458");
    t->onHover = hex("e8def8");
    snprintf(t->font, sizeof(t->font), "sans-serif");
    t->radius = 12.0;

    char path[1024];
    const char *config = getenv("XDG_CONFIG_HOME");
    if (config && *config) snprintf(path, sizeof(path), "%s/myshell/ime_popup.conf", config);
    else snprintf(path, sizeof(path), "%s/.config/myshell/ime_popup.conf", getenv("HOME") ? getenv("HOME") : "");
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = '\0';
        const char *key = line, *value = eq + 1;
        if (strcmp(key, "surfaceContainerHigh") == 0) t->container = hex(value);
        else if (strcmp(key, "outlineVariant") == 0) t->outline = hex(value);
        else if (strcmp(key, "colorOnSurface") == 0) t->text = hex(value);
        else if (strcmp(key, "colorOnSurfaceVariant") == 0) t->textDim = hex(value);
        else if (strcmp(key, "primary") == 0) t->primary = hex(value);
        else if (strcmp(key, "colorOnPrimary") == 0) t->onPrimary = hex(value);
        else if (strcmp(key, "secondaryContainer") == 0) t->hover = hex(value);
        else if (strcmp(key, "colorOnSecondaryContainer") == 0) t->onHover = hex(value);
        else if (strcmp(key, "font") == 0 && *value) snprintf(t->font, sizeof(t->font), "%s", value);
        else if (strcmp(key, "radius") == 0) t->radius = atof(value);
    }
    fclose(f);
}

// --- layout & drawing ---------------------------------------------------

static PangoLayout *makeLayout(cairo_t *cr, const PopoutTheme *t, const char *text, double px, bool medium) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_from_string(t->font);
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    if (medium) pango_font_description_set_weight(fd, PANGO_WEIGHT_MEDIUM);
    pango_layout_set_font_description(layout, fd);
    pango_font_description_free(fd);
    pango_layout_set_text(layout, text, -1);
    return layout;
}

static double textWidth(cairo_t *cr, const PopoutTheme *t, const char *text, double px, bool medium) {
    PangoLayout *layout = makeLayout(cr, t, text, px, medium);
    PangoRectangle logical;
    pango_layout_get_extents(layout, NULL, &logical);
    g_object_unref(layout);
    return logical.width / (double)PANGO_SCALE;
}

// The label a chip shows: the first chip is the word as it reads now
// ("teh?" while only guessing), offers get an undo arrow when they'd put
// back what was typed, and the last may be "+ Add".
int popoutChoiceCount(const PopoutContent *c) {
    return c->offerCount + (c->offerAdd ? 1 : 0);
}

// The number a chip answers to (Alt+n), or 0 for the unnumbered first chip.
static int chipNumber(const PopoutContent *c, int pick) {
    if (pick == POPOUT_PICK_ADD) return c->offerCount + 1;
    return pick >= 0 ? pick + 1 : 0;
}

static void chipLabel(const PopoutContent *c, int pick, char *out, size_t size) {
    if (pick == POPOUT_PICK_NONE) snprintf(out, size, "Alt");
    else if (pick == POPOUT_PICK_ADD) snprintf(out, size, "+ Add");
    else if (pick < 0) snprintf(out, size, "%s%s", c->shown, c->guessing ? "?" : "");
    else if (c->lastIsUndo && pick == c->offerCount - 1) snprintf(out, size, "↩ %s", c->offers[pick]);
    else snprintf(out, size, "%s", c->offers[pick]);
}

int popoutLayout(const PopoutContent *c, const PopoutTheme *t, PopoutChip *chips, double *width, double *height) {
    cairo_surface_t *probe = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(probe);
    double x = PAD;
    int n = 0;
    int picks[POPOUT_MAX_CHIPS], count = 0;
    picks[count++] = POPOUT_PICK_DISMISS;
    picks[count++] = POPOUT_PICK_NONE; // every popout has a numbered chip
    for (int i = 0; i < c->offerCount; ++i) picks[count++] = i;
    if (c->offerAdd) picks[count++] = POPOUT_PICK_ADD;
    for (int k = 0; k < count; ++k) {
        int pick = picks[k];
        bool first = pick == POPOUT_PICK_DISMISS;
        char label[POPOUT_MAX_WORD + 8], number[4];
        chipLabel(c, pick, label, sizeof(label));
        if (pick == POPOUT_PICK_NONE) {
            double w = textWidth(cr, t, label, NUMBER_PX, false) + 2 * GAP;
            chips[n++] = (PopoutChip){ x, PAD, w, CHIP_H, pick };
            x += w + GAP;
            continue;
        }
        double w = 2 * CHIP_PAD_X + textWidth(cr, t, label, FONT_PX, first);
        if (!first) {
            snprintf(number, sizeof(number), "%d", chipNumber(c, pick));
            w += textWidth(cr, t, number, NUMBER_PX, false) + NUMBER_GAP;
        }
        chips[n++] = (PopoutChip){ x, PAD, w, CHIP_H, pick };
        x += w + GAP;
    }
    cairo_destroy(cr);
    cairo_surface_destroy(probe);
    *width = x - GAP + PAD;
    *height = CHIP_H + 2 * PAD;
    return n;
}

static void roundedRect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

static void setRgb(cairo_t *cr, PopoutRgb c) { cairo_set_source_rgb(cr, c.r, c.g, c.b); }

static void drawText(cairo_t *cr, const PopoutTheme *t, const char *text, double px, bool medium,
                     double x, double centerY, PopoutRgb color) {
    PangoLayout *layout = makeLayout(cr, t, text, px, medium);
    PangoRectangle logical;
    pango_layout_get_extents(layout, NULL, &logical);
    setRgb(cr, color);
    cairo_move_to(cr, x, centerY - logical.height / (2.0 * PANGO_SCALE));
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}

void popoutDraw(cairo_t *cr, const PopoutContent *c, const PopoutTheme *t,
                const PopoutChip *chips, int chipCount, double width, double height, int hovered) {
    cairo_save(cr);
    // Clear our own rectangle only (the corners outside the pill stay
    // transparent); whatever else `cr` holds is left alone.
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_clip(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    // The container, with a hairline edge so it reads against any text.
    // Corners from the theme, as Theme.shapeRadius(h); the chips inside
    // are concentric with it.
    double outer = fmin(t->radius, height / 3.0);
    double inner = fmax(0.0, outer - PAD);
    roundedRect(cr, 0.5, 0.5, width - 1, height - 1, fmax(0.0, outer - 0.5));
    setRgb(cr, t->container);
    cairo_fill_preserve(cr);
    setRgb(cr, t->outline);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    for (int i = 0; i < chipCount; ++i) {
        const PopoutChip *ch = &chips[i];
        char label[POPOUT_MAX_WORD + 8];
        chipLabel(c, ch->pick, label, sizeof(label));
        double cy = ch->y + ch->h / 2;
        bool hover = i == hovered;
        bool first = ch->pick == POPOUT_PICK_DISMISS;
        PopoutRgb fg = t->text;

        if (ch->pick == POPOUT_PICK_NONE) {
            drawText(cr, t, label, NUMBER_PX, false, ch->x + GAP, cy, t->textDim);
            continue;
        }
        if (c->ime ? ch->pick == c->selected : first && !c->guessing && !c->restored) {
            // What autocorrect put in, or the input method would: the filled, primary chip.
            roundedRect(cr, ch->x, ch->y, ch->w, ch->h, inner);
            setRgb(cr, t->primary);
            cairo_fill(cr);
            fg = t->onPrimary;
        } else if (hover) {
            roundedRect(cr, ch->x, ch->y, ch->w, ch->h, inner);
            setRgb(cr, t->hover);
            cairo_fill(cr);
            fg = t->onHover;
        } else if (first) {
            fg = t->textDim; // the word as typed: uncertain, or just restored
        }

        double x = ch->x + CHIP_PAD_X;
        if (!first) {
            char number[4];
            snprintf(number, sizeof(number), "%d", chipNumber(c, ch->pick));
            drawText(cr, t, number, NUMBER_PX, false, x, cy, c->ime && ch->pick == c->selected ? t->onPrimary : hover ? t->onHover : t->textDim);
            x += textWidth(cr, t, number, NUMBER_PX, false) + NUMBER_GAP;
        }
        drawText(cr, t, label, FONT_PX, first, x, cy, fg);
    }
    cairo_restore(cr);
}

// --- Wayland --------------------------------------------------------------

static PopoutGlobals g;
static struct wl_surface *g_surface;
static struct zwp_input_popup_surface_v2 *g_popup;
static struct wp_viewport *g_viewport;
static struct wp_fractional_scale_v1 *g_fractional;
static struct wl_pointer *g_pointer;
static struct wl_touch *g_touch;
static struct wp_cursor_shape_device_v1 *g_cursorShape;
static int g_timerFd = -1;

static PopoutTheme g_theme;
static struct timespec g_themeStamp;
static PopoutContent g_content;
static PopoutChip g_chips[POPOUT_MAX_CHIPS];
static int g_chipCount;
static double g_width, g_height;
static bool g_visible;
static int g_hovered = -1;
static uint32_t g_scale120 = 120; // preferred scale, in 120ths
static bool g_pointerInside;
static double g_touchX, g_touchY;
static int32_t g_touchId = -1;

static void reloadThemeIfChanged(void) {
    char path[1024];
    const char *config = getenv("XDG_CONFIG_HOME");
    if (config && *config) snprintf(path, sizeof(path), "%s/myshell/ime_popup.conf", config);
    else snprintf(path, sizeof(path), "%s/.config/myshell/ime_popup.conf", getenv("HOME") ? getenv("HOME") : "");
    struct stat st;
    struct timespec stamp = {0, 0};
    if (stat(path, &st) == 0) stamp = st.st_mtim;
    if (g_theme.font[0] && stamp.tv_sec == g_themeStamp.tv_sec && stamp.tv_nsec == g_themeStamp.tv_nsec) return;
    g_themeStamp = stamp;
    popoutLoadTheme(&g_theme);
}

static void bufferRelease(void *data, struct wl_buffer *buffer) {
    (void)data;
    wl_buffer_destroy(buffer);
}
static const struct wl_buffer_listener kBufferListener = { .release = bufferRelease };

// Draws the current content into a fresh shm buffer at the preferred
// scale and commits it (small and rare, so no buffer reuse).
static void render(void) {
    if (!g_visible) return;
    double scale = g_scale120 / 120.0;
    int bw = (int)ceil(g_width * scale), bh = (int)ceil(g_height * scale);
    int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, bw);
    size_t size = (size_t)stride * bh;

    int fd = memfd_create("myshell-autocorrect-popout", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) {
        if (fd >= 0) close(fd);
        return;
    }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return;
    }
    cairo_surface_t *cs = cairo_image_surface_create_for_data(data, CAIRO_FORMAT_ARGB32, bw, bh, stride);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, bw / g_width, bh / g_height);
    popoutDraw(cr, &g_content, &g_theme, g_chips, g_chipCount, g_width, g_height, g_hovered);
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);
    munmap(data, size);

    struct wl_shm_pool *pool = wl_shm_create_pool(g.shm, fd, (int32_t)size);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, bw, bh, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(buffer, &kBufferListener, NULL);

    wl_surface_attach(g_surface, buffer, 0, 0);
    if (g_viewport) {
        wp_viewport_set_destination(g_viewport, (int)ceil(g_width), (int)ceil(g_height));
    } else {
        wl_surface_set_buffer_scale(g_surface, 1);
    }
    wl_surface_damage_buffer(g_surface, 0, 0, bw, bh);
    wl_surface_commit(g_surface);
}

static void fractionalPreferredScale(void *data, struct wp_fractional_scale_v1 *f, uint32_t scale) {
    (void)data; (void)f;
    if (scale == g_scale120) return;
    g_scale120 = scale;
    render();
}
static const struct wp_fractional_scale_v1_listener kFractionalListener = {
    .preferred_scale = fractionalPreferredScale,
};

static void popupRectangle(void *data, struct zwp_input_popup_surface_v2 *p,
                           int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)data; (void)p; (void)x; (void)y; (void)w; (void)h; // the compositor places us
}
static const struct zwp_input_popup_surface_v2_listener kPopupListener = {
    .text_input_rectangle = popupRectangle,
};

static int chipAt(double x, double y) {
    for (int i = 0; i < g_chipCount; ++i) {
        const PopoutChip *c = &g_chips[i];
        if (c->pick == POPOUT_PICK_NONE) continue;
        if (x >= c->x && x < c->x + c->w && y >= 0 && y < g_height) return i;
    }
    return -1;
}

static void setHovered(int index) {
    if (index == g_hovered) return;
    g_hovered = index;
    render();
}

static void activateChip(int index) {
    if (index < 0 || index >= g_chipCount || !g_visible) return;
    int pick = g_chips[index].pick;
    if (g.onPick) g.onPick(pick); // the callback hides or replaces us
}

// pointer --------------------------------------------------------------

static void pointerEnter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s,
                         wl_fixed_t x, wl_fixed_t y) {
    (void)d;
    g_pointerInside = s == g_surface;
    if (!g_pointerInside) return;
    if (g_cursorShape) wp_cursor_shape_device_v1_set_shape(g_cursorShape, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
    (void)p;
    setHovered(chipAt(wl_fixed_to_double(x), wl_fixed_to_double(y)));
}
static void pointerLeave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)d; (void)p; (void)serial;
    if (s != g_surface) return;
    g_pointerInside = false;
    setHovered(-1);
}
static void pointerMotion(void *d, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)time;
    if (g_pointerInside) setHovered(chipAt(wl_fixed_to_double(x), wl_fixed_to_double(y)));
}
static void pointerButton(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time,
                          uint32_t button, uint32_t state) {
    (void)d; (void)p; (void)serial; (void)time;
    if (g_pointerInside && button == BTN_LEFT && state == WL_POINTER_BUTTON_STATE_RELEASED) {
        activateChip(g_hovered);
    }
}
static void pointerAxis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)d; (void)p; (void)t; (void)a; (void)v;
}
static void pointerFrame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void pointerAxisSource(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void pointerAxisStop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {
    (void)d; (void)p; (void)t; (void)a;
}
static void pointerAxisDiscrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {
    (void)d; (void)p; (void)a; (void)v;
}
static const struct wl_pointer_listener kPointerListener = {
    .enter = pointerEnter, .leave = pointerLeave, .motion = pointerMotion, .button = pointerButton,
    .axis = pointerAxis, .frame = pointerFrame, .axis_source = pointerAxisSource,
    .axis_stop = pointerAxisStop, .axis_discrete = pointerAxisDiscrete,
};

// touch ----------------------------------------------------------------

static void touchDown(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, struct wl_surface *s,
                      int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)t; (void)serial; (void)time;
    if (s != g_surface) return;
    g_touchId = id;
    g_touchX = wl_fixed_to_double(x);
    g_touchY = wl_fixed_to_double(y);
    setHovered(chipAt(g_touchX, g_touchY));
}
static void touchUp(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id) {
    (void)d; (void)t; (void)serial; (void)time;
    if (id != g_touchId) return;
    g_touchId = -1;
    activateChip(chipAt(g_touchX, g_touchY));
}
static void touchMotion(void *d, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)t; (void)time;
    if (id != g_touchId) return;
    g_touchX = wl_fixed_to_double(x);
    g_touchY = wl_fixed_to_double(y);
    setHovered(chipAt(g_touchX, g_touchY));
}
static void touchFrame(void *d, struct wl_touch *t) { (void)d; (void)t; }
static void touchCancel(void *d, struct wl_touch *t) {
    (void)d; (void)t;
    g_touchId = -1;
    setHovered(-1);
}
static void touchShape(void *d, struct wl_touch *t, int32_t id, wl_fixed_t a, wl_fixed_t b) {
    (void)d; (void)t; (void)id; (void)a; (void)b;
}
static void touchOrientation(void *d, struct wl_touch *t, int32_t id, wl_fixed_t o) {
    (void)d; (void)t; (void)id; (void)o;
}
static const struct wl_touch_listener kTouchListener = {
    .down = touchDown, .up = touchUp, .motion = touchMotion, .frame = touchFrame,
    .cancel = touchCancel, .shape = touchShape, .orientation = touchOrientation,
};

// seat -----------------------------------------------------------------

static void seatCapabilities(void *d, struct wl_seat *seat, uint32_t caps) {
    (void)d;
    bool wantPointer = caps & WL_SEAT_CAPABILITY_POINTER, wantTouch = caps & WL_SEAT_CAPABILITY_TOUCH;
    if (wantPointer && !g_pointer) {
        g_pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g_pointer, &kPointerListener, NULL);
        if (g.cursorShape) g_cursorShape = wp_cursor_shape_manager_v1_get_pointer(g.cursorShape, g_pointer);
    } else if (!wantPointer && g_pointer) {
        if (g_cursorShape) wp_cursor_shape_device_v1_destroy(g_cursorShape);
        g_cursorShape = NULL;
        wl_pointer_release(g_pointer);
        g_pointer = NULL;
    }
    if (wantTouch && !g_touch) {
        g_touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(g_touch, &kTouchListener, NULL);
    } else if (!wantTouch && g_touch) {
        wl_touch_release(g_touch);
        g_touch = NULL;
    }
}
static void seatName(void *d, struct wl_seat *s, const char *name) { (void)d; (void)s; (void)name; }
static const struct wl_seat_listener kSeatListener = { .capabilities = seatCapabilities, .name = seatName };

// picks (Alt+digit, routed by the compositor) -------------------------------

static void picksPick(void *d, struct zmyshell_autocorrect_v1 *p, uint32_t index) {
    (void)d; (void)p;
    if (!g_visible || !g.onPick) return;
    if ((int)index < g_content.offerCount) g.onPick((int)index);
    else if (g_content.offerAdd && (int)index == g_content.offerCount) g.onPick(POPOUT_PICK_ADD);
}
static void picksDismiss(void *d, struct zmyshell_autocorrect_v1 *p) {
    (void)d; (void)p;
    popoutHide();
}
static void picksUndo(void *d, struct zmyshell_autocorrect_v1 *p) {
    (void)d; (void)p;
    if (g.onUndo) g.onUndo();
}
static void picksCommitText(void *d, struct zmyshell_autocorrect_v1 *p, const char *text) {
    (void)d; (void)p;
    if (g.onCommitText && text && text[0]) g.onCommitText(text);
}
static const struct zmyshell_autocorrect_v1_listener kPicksListener = {
    .pick = picksPick, .dismiss = picksDismiss, .undo = picksUndo, .commit_text = picksCommitText,
};

// public -------------------------------------------------------------------

bool popoutInit(const PopoutGlobals *globals) {
    g = *globals;
    if (!g.compositor || !g.shm || !g.im) return false;
    g_surface = wl_compositor_create_surface(g.compositor);
    g_popup = zwp_input_method_v2_get_input_popup_surface(g.im, g_surface);
    zwp_input_popup_surface_v2_add_listener(g_popup, &kPopupListener, NULL);
    if (g.viewporter) g_viewport = wp_viewporter_get_viewport(g.viewporter, g_surface);
    if (g.fractional) {
        g_fractional = wp_fractional_scale_manager_v1_get_fractional_scale(g.fractional, g_surface);
        wp_fractional_scale_v1_add_listener(g_fractional, &kFractionalListener, NULL);
    }
    if (g.seat) wl_seat_add_listener(g.seat, &kSeatListener, NULL);
    if (g.picks) zmyshell_autocorrect_v1_add_listener(g.picks, &kPicksListener, NULL);
    g_timerFd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    return true;
}

void popoutShow(const PopoutContent *content) {
    if (!g_surface || popoutChoiceCount(content) <= 0) return;
    reloadThemeIfChanged();
    g_content = *content;
    g_chipCount = popoutLayout(&g_content, &g_theme, g_chips, &g_width, &g_height);
    g_visible = true;
    g_hovered = -1;
    // First the choices — which also pin the popout at the caret — then the
    // picture, so it appears in its new place (see the protocol).
    if (g.picks) zmyshell_autocorrect_v1_set_choices(g.picks, (uint32_t)popoutChoiceCount(&g_content));
    render();
    struct itimerspec it = { .it_value = { .tv_sec = content->ime ? 0 : HIDE_AFTER_SEC } };
    timerfd_settime(g_timerFd, 0, &it, NULL);
}

void popoutHide(void) {
    if (!g_visible) return;
    g_visible = false;
    g_hovered = -1;
    wl_surface_attach(g_surface, NULL, 0, 0);
    wl_surface_commit(g_surface);
    if (g.picks) zmyshell_autocorrect_v1_set_choices(g.picks, 0);
    struct itimerspec off = {0};
    timerfd_settime(g_timerFd, 0, &off, NULL);
}

bool popoutVisible(void) { return g_visible; }
int popoutTimerFd(void) { return g_timerFd; }

void popoutHandleTimer(void) {
    uint64_t expirations;
    if (read(g_timerFd, &expirations, sizeof(expirations)) < 0) return;
    // Still being pointed at: give it another round rather than vanish
    // from under the cursor.
    if (g_pointerInside || g_touchId >= 0) {
        struct itimerspec it = { .it_value = { .tv_sec = 2 } };
        timerfd_settime(g_timerFd, 0, &it, NULL);
        return;
    }
    popoutHide();
}
