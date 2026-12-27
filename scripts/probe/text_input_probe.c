// A text field (text-input-v3) for scripts/probe/autocorrect.sh: says what it holds as its keys and
// clicks would change it, does what the input method asks (as GTK does: a commit takes the place of
// the selection), and prints what came of it: "NAME: [text] cursor".
//   text_input_probe NAME...     the cases, in main(); "key" ones print READY first and wait for a real key
//   text_input_probe keys MS     a field for MS ms that says what is composed in it ("preedit [k]") and which keys the
//                                app gets ("app key 14 down"), for scripts/probe/wasm_ime.sh
#define _GNU_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "text-input-unstable-v3.h"
#include "xdg-shell.h"

static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct xdg_wm_base *wm;
static struct zwp_text_input_manager_v3 *manager;
static struct zwp_text_input_v3 *ti;
static struct wl_surface *surf;
static int entered, mapped;

static char text[4096], commit[4096];
static int cursor, anchor, committed;
static unsigned before, after, purpose;
static char preedit[4096], composed[4096];
static int telling;

static void on_global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
    (void)d, (void)v;
    if (!strcmp(i, wl_compositor_interface.name)) comp = wl_registry_bind(r, n, &wl_compositor_interface, 4);
    if (!strcmp(i, wl_shm_interface.name)) shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
    if (!strcmp(i, wl_seat_interface.name)) seat = wl_registry_bind(r, n, &wl_seat_interface, 1);
    if (!strcmp(i, xdg_wm_base_interface.name)) wm = wl_registry_bind(r, n, &xdg_wm_base_interface, 1);
    if (!strcmp(i, zwp_text_input_manager_v3_interface.name)) manager = wl_registry_bind(r, n, &zwp_text_input_manager_v3_interface, 1);
}
static void on_gone(void *d, struct wl_registry *r, uint32_t n) { (void)d, (void)r, (void)n; }
static const struct wl_registry_listener registry = {on_global, on_gone};

static void ping(void *d, struct xdg_wm_base *w, uint32_t s) { (void)d, xdg_wm_base_pong(w, s); }
static const struct xdg_wm_base_listener wm_events = {ping};
static void configure(void *d, struct xdg_surface *x, uint32_t s) {
    (void)d;
    xdg_surface_ack_configure(x, s);
    if (mapped++) return;
    const int w = 600, h = 400;
    const int fd = memfd_create("text-input-probe", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, w * h * 4) < 0) exit(1);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, w * h * 4);
    wl_surface_attach(surf, wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888), 0, 0);
    wl_surface_damage(surf, 0, 0, w, h);
    wl_surface_commit(surf);
    close(fd);
}
static const struct xdg_surface_listener surface_events = {configure};
static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *a) { (void)d, (void)t, (void)w, (void)h, (void)a; }
static void top_close(void *d, struct xdg_toplevel *t) { (void)d, (void)t; }
static const struct xdg_toplevel_listener top_events = {top_configure, top_close};

static void tell(int cause) {
    zwp_text_input_v3_set_surrounding_text(ti, text, cursor, anchor);
    zwp_text_input_v3_set_text_change_cause(ti, cause);
    zwp_text_input_v3_set_content_type(ti, 0, purpose);
    zwp_text_input_v3_commit(ti);
}

static void enter(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s) { (void)d, (void)t, (void)s, entered = 1; }
static void leave(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s) { (void)d, (void)t, (void)s, entered = 0; }
static void on_preedit(void *d, struct zwp_text_input_v3 *t, const char *s, int32_t b, int32_t e) { (void)d, (void)t, (void)b, (void)e, snprintf(preedit, sizeof preedit, "%s", s ? s : ""); }
static void on_commit(void *d, struct zwp_text_input_v3 *t, const char *s) {
    (void)d, (void)t;
    committed = 1;
    snprintf(commit, sizeof commit, "%s", s ? s : "");
}
static void on_delete(void *d, struct zwp_text_input_v3 *t, uint32_t b, uint32_t a) { (void)d, (void)t, before = b, after = a; }
static void done(void *d, struct zwp_text_input_v3 *t, uint32_t s) {
    (void)d, (void)t, (void)s;
    if (telling && strcmp(composed, preedit)) printf("preedit [%s]\n", preedit);
    strcpy(composed, preedit);
    preedit[0] = 0;  // (none in the next one: gone)
    if (!committed && !before && !after) return;
    int lo = cursor < anchor ? cursor : anchor, hi = cursor < anchor ? anchor : cursor;
    const int start = (int)before > lo ? 0 : lo - (int)before;
    char next[sizeof text];
    snprintf(next, sizeof next, "%.*s%s%s", start, text, committed ? commit : "", text + hi + after);
    cursor = anchor = start + (committed ? (int)strlen(commit) : 0);
    strcpy(text, next);
    committed = 0, before = after = 0;
    tell(ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_INPUT_METHOD);
}
static const struct zwp_text_input_v3_listener events = {enter, leave, on_preedit, on_commit, on_delete, done};

static void kb_keymap(void *d, struct wl_keyboard *k, uint32_t f, int32_t fd, uint32_t s) { (void)d, (void)k, (void)f, (void)s, close(fd); }
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *f, struct wl_array *a) { (void)d, (void)k, (void)s, (void)f, (void)a; }
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *f) { (void)d, (void)k, (void)s, (void)f; }
static void kb_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st) {
    (void)d, (void)k, (void)s, (void)t, printf("app key %u %s\n", key, st ? "down" : "up");
}
static void kb_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) { (void)d, (void)k, (void)s, (void)a, (void)b, (void)c, (void)g; }
static const struct wl_keyboard_listener kb_events = {kb_keymap, kb_enter, kb_leave, kb_key, kb_mods};

static long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void run(int ms) {
    for (const long end = now_ms() + ms;;) {
        wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        const long left = end - now_ms();
        if (left <= 0) return;
        struct pollfd p = {wl_display_get_fd(dpy), POLLIN, 0};
        if (poll(&p, 1, (int)left) > 0 && wl_display_dispatch(dpy) < 0) exit(3);
    }
}

// A new field with `t` in it, the cursor at `at`.
static void field(const char *t, int at, unsigned kind) {
    zwp_text_input_v3_disable(ti);
    zwp_text_input_v3_commit(ti);
    run(60);
    strcpy(text, t);
    cursor = anchor = at;
    purpose = kind;
    zwp_text_input_v3_enable(ti);
    tell(ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_OTHER);
    run(200);
}
static void set(int at, int other) {
    cursor = at, anchor = other;
    tell(ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_OTHER);
    run(200);
}
// Types `s`, a letter at a time.
static void type(const char *s) {
    for (size_t i = 0; s[i];) {
        size_t n = 1;
        while ((s[i + n] & 0xc0) == 0x80) n++;
        char next[sizeof text];
        snprintf(next, sizeof next, "%.*s%.*s%s", cursor, text, (int)n, s + i, text + cursor);
        strcpy(text, next);
        i += n;
        set(cursor + (int)n, cursor + (int)n);
    }
}
// The object of the field typed in destroyed with no disable, and another one made (or made before: `ready`).
static void replaced(int ready) {
    struct zwp_text_input_v3 *next = ready ? zwp_text_input_manager_v3_get_text_input(manager, seat) : NULL;
    field("", 0, 0), type("teh ");
    zwp_text_input_v3_destroy(ti);
    ti = next ? next : zwp_text_input_manager_v3_get_text_input(manager, seat);
    zwp_text_input_v3_add_listener(ti, &events, NULL);
    run(200);
    text[0] = 0, cursor = anchor = 0;
    zwp_text_input_v3_enable(ti), tell(ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_OTHER), run(200);
    type("adn ");
}
static void say(const char *name) { printf("%s: [%s] %d\n", name, text, cursor); }

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    wl_registry_add_listener(wl_display_get_registry(dpy), &registry, NULL);
    wl_display_roundtrip(dpy);
    if (!manager || !wm) return puts("no text input"), 1;
    xdg_wm_base_add_listener(wm, &wm_events, NULL);
    surf = wl_compositor_create_surface(comp);
    struct xdg_surface *x = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(x, &surface_events, NULL);
    struct xdg_toplevel *top = xdg_surface_get_toplevel(x);
    xdg_toplevel_add_listener(top, &top_events, NULL);
    xdg_toplevel_set_app_id(top, "dev.stillwater.text-input-probe");
    ti = zwp_text_input_manager_v3_get_text_input(manager, seat);
    zwp_text_input_v3_add_listener(ti, &events, NULL);
    wl_surface_commit(surf);
    for (int i = 0; i < 80 && !entered; ++i) run(100);
    if (!entered) return puts("no focus"), 1;

    for (int i = 1; i < argc; ++i) {
        const char *c = argv[i];
        if (!strcmp(c, "typed")) field("", 0, 0), type("teh ");
        else if (!strcmp(c, "middle")) field("I saw cat", 6, 0), type("teh ");
        else if (!strcmp(c, "moved")) field("teh cat sat", 11, 0), set(4, 4);
        else if (!strcmp(c, "focused")) field("teh cat", 4, 0);
        else if (!strcmp(c, "selected")) field("a teh cat", 9, 0), set(6, 9);
        else if (!strcmp(c, "pasted")) field("", 0, 0), strcpy(text, "I saw teh "), set(10, 10);
        else if (!strcmp(c, "url")) field("", 0, 5), type("teh ");
        else if (!strcmp(c, "digits")) field("", 0, 2), type("teh ");
        else if (!strcmp(c, "umlaut")) field("", 0, 0), type("Müller ");
        else if (!strcmp(c, "own")) field("", 0, 0), type("hte ");
        else if (!strcmp(c, "gtk")) field("", 0, 0), type("wsa ");
        else if (!strcmp(c, "compound")) field("", 0, 0), type("Die Haustur ");
        else if (!strcmp(c, "sentence")) field("", 0, 0), type("Ich glaube, das ");
        else if (!strcmp(c, "french")) field("", 0, 0), type("et jai ");
        else if (!strcmp(c, "german")) field("", 0, 0), type("das ist garnicht ");
        else if (!strcmp(c, "bracket")) field("", 0, 0), type("(");
        else if (!strcmp(c, "key-undo")) field("", 0, 0), type("teh "), puts("READY"), run(1000);
        else if (!strcmp(c, "key-clicked")) field("", 0, 0), type("adn "), type("cat sat"), set(6, 6), puts("READY"), run(1000);
        else if (!strcmp(c, "key-clicked-at-once")) field("cat sat", 0, 0), type("adn "), set(6, 6), puts("READY"), run(1000);
        else if (!strcmp(c, "replaced")) replaced(0);
        else if (!strcmp(c, "replaced-other")) replaced(1);
        else if (!strcmp(c, "keys") && i + 1 < argc) {
            wl_keyboard_add_listener(wl_seat_get_keyboard(seat), &kb_events, NULL);
            telling = 1;
            field("", 0, 0), puts("READY"), run(atoi(argv[++i]));
            printf("at last [%s]\n", composed);
        } else return printf("no case %s\n", c), 1;
        say(c);
    }
    return 0;
}
