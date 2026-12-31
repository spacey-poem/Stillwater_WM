// A test client that logs what its wl_keyboard gets: opens a toplevel (app id "keyprobe") and
// prints one line per event until SECONDS pass:
//   key <evdev code> down|up
//   mods <depressed> <latched> <locked>      (xkb masks: Shift 0x1, Lock 0x2, Control 0x4, Mod1 0x8, Mod4 0x40)
//   enter | leave
// For sticky modifiers (scripts/probe/sticky_keys.sh). Built by build.sh next to it.
//   key_probe SECONDS
// PROBE_APP_ID sets the app id; PROBE_INHIBIT=1 asks for every key (keyboard-shortcuts-inhibit, as a
// VM or a game does); PROBE_POINTER=1 logs its wl_pointer too (pointer enter|motion <x> <y>, button
// <code> down|up, axis <0|1> <px>, discrete <0|1> <steps>, axis_stop <0|1>); PROBE_LOCK=1 locks the pointer over it (pointer-constraints, a game's mouse look).
// PROBE_COLOR=AARRGGBB; PROBE_MIN=WxH: its own smallest size; PROBE_MOVE=1: a left press anywhere on it is its
// title bar (xdg_toplevel.move), so it can be dragged like a real window.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"
#include "keyboard-shortcuts-inhibit-unstable-v1.h"
#include "pointer-constraints-unstable-v1.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static struct zwp_keyboard_shortcuts_inhibit_manager_v1 *inhibit_mgr;
static struct zwp_pointer_constraints_v1 *constraints;
static int configured, cw = 400, ch = 300, dw, dh;  // dw x dh: the size drawn last
static struct xdg_toplevel *top;
static int move_on_press;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, "wl_seat")) seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
    else if (!strcmp(iface, "zwp_keyboard_shortcuts_inhibit_manager_v1"))
        inhibit_mgr = wl_registry_bind(r, name, &zwp_keyboard_shortcuts_inhibit_manager_v1_interface, 1);
    else if (!strcmp(iface, "zwp_pointer_constraints_v1")) constraints = wl_registry_bind(r, name, &zwp_pointer_constraints_v1_interface, 1);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, global_remove};
static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_l = {ping};
static void surface_configure(void *d, struct xdg_surface *s, uint32_t serial) {
    xdg_surface_ack_configure(s, serial);
    configured = 1;
}
static const struct xdg_surface_listener surf_l = {surface_configure};
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) {
    if (w > 0 && h > 0) cw = w, ch = h;
}
static void tl_close(void *d, struct xdg_toplevel *t) {  // PROBE_CLOSE=1: it goes when asked to
    if (getenv("PROBE_CLOSE")) exit(0);
}
static const struct xdg_toplevel_listener tl_l = {tl_configure, tl_close};
static void k_keymap(void *d, struct wl_keyboard *k, uint32_t f, int32_t fd, uint32_t sz) { close(fd); }
static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) {
    printf("enter\n");
    fflush(stdout);
}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {
    printf("leave\n");
    fflush(stdout);
}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t st) {
    printf("key %u %s\n", key, st ? "down" : "up");
    fflush(stdout);
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t g) {
    printf("mods 0x%x 0x%x 0x%x\n", dep, lat, lock);
    fflush(stdout);
}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) {}
static const struct wl_keyboard_listener kb_l = {k_keymap, k_enter, k_leave, k_key, k_mods, k_repeat};

static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    printf("pointer enter %.1f %.1f\n", wl_fixed_to_double(x), wl_fixed_to_double(y));
    fflush(stdout);
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    printf("pointer leave\n");
    fflush(stdout);
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    printf("pointer motion %.1f %.1f\n", wl_fixed_to_double(x), wl_fixed_to_double(y));
    fflush(stdout);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t b, uint32_t st) {
    printf("button %u %s\n", b, st ? "down" : "up");
    if (move_on_press && st && b == 0x110) xdg_toplevel_move(top, seat, serial);
    fflush(stdout);
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v) {
    printf("axis %u %.1f\n", axis, wl_fixed_to_double(v));
    fflush(stdout);
}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_source(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis) {
    printf("axis_stop %u\n", axis);
    fflush(stdout);
}
static void p_discrete(void *d, struct wl_pointer *p, uint32_t axis, int32_t n) {
    printf("discrete %u %d\n", axis, n);
    fflush(stdout);
}
static const struct wl_pointer_listener ptr_l = {p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_source, p_stop, p_discrete};

static void buf_release(void *d, struct wl_buffer *b) { wl_buffer_destroy(b); }
static const struct wl_buffer_listener buf_l = {buf_release};

static struct wl_buffer *buffer(int w, int h) {
    int stride = w * 4, size = stride * h, fd = memfd_create("probe", 0);
    if (ftruncate(fd, size) < 0) return NULL;
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    const char *col = getenv("PROBE_COLOR");  // AARRGGBB hex
    const uint32_t c = col && *col ? (uint32_t)strtoul(col, NULL, 16) : 0xff304060;
    for (int i = 0; i < w * h; i++) px[i] = c;
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    munmap(px, size);
    close(fd);
    wl_buffer_add_listener(b, &buf_l, NULL);
    return b;
}

static void draw(struct wl_surface *s) {
    dw = cw, dh = ch;
    wl_surface_attach(s, buffer(cw, ch), 0, 0);
    wl_surface_damage_buffer(s, 0, 0, cw, ch);
    wl_surface_commit(s);
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
    const double secs = argc > 1 ? atof(argv[1]) : 30;
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm || !seat) return 1;
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    wl_keyboard_add_listener(wl_seat_get_keyboard(seat), &kb_l, NULL);
    const char *ptr = getenv("PROBE_POINTER"), *mv = getenv("PROBE_MOVE");
    move_on_press = mv && *mv == '1';
    if ((ptr && *ptr == '1') || move_on_press) wl_pointer_add_listener(wl_seat_get_pointer(seat), &ptr_l, NULL);
    struct wl_surface *s = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, s);
    xdg_surface_add_listener(xs, &surf_l, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    top = tl;
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    const char *app = getenv("PROBE_APP_ID");
    xdg_toplevel_set_app_id(tl, app && *app ? app : "keyprobe");
    if (getenv("PROBE_TITLE")) xdg_toplevel_set_title(tl, getenv("PROBE_TITLE"));
    int mw = 0, mh = 0;  // PROBE_MIN=WxH: its own smallest size
    if (getenv("PROBE_MIN") && sscanf(getenv("PROBE_MIN"), "%dx%d", &mw, &mh) == 2) xdg_toplevel_set_min_size(tl, mw, mh);
    wl_surface_commit(s);
    while (!configured) wl_display_dispatch(dpy);
    draw(s);
    const char *inh = getenv("PROBE_INHIBIT"), *lock = getenv("PROBE_LOCK");
    if (inh && *inh == '1' && inhibit_mgr) zwp_keyboard_shortcuts_inhibit_manager_v1_inhibit_shortcuts(inhibit_mgr, s, seat);
    if (lock && *lock == '1' && constraints)
        zwp_pointer_constraints_v1_lock_pointer(constraints, s, wl_seat_get_pointer(seat), NULL, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
    const double end = now() + secs;
    while (now() < end && !wl_display_get_error(dpy)) {
        wl_display_flush(dpy);
        wl_display_dispatch_pending(dpy);
        if (wl_display_prepare_read(dpy) == 0) {
            usleep(20000);
            wl_display_read_events(dpy);
        }
        wl_display_dispatch_pending(dpy);
        if (cw != dw || ch != dh) draw(s);
    }
    return 0;
}
