// A test client for xdg-activation: opens a toplevel (app id PROBE_APP_ID, else "actprobe"),
// waits DELAY seconds, then asks to be activated, and stays up until SECONDS.
//   activation_probe SECONDS DELAY TOKEN   activate with TOKEN (a launch's, or a made-up one)
//   activation_probe SECONDS DELAY self    ask for a token of its own (no input serial), then use it
//   activation_probe SECONDS DELAY env     use $XDG_ACTIVATION_TOKEN, as an app started by a launch does
//   activation_probe SECONDS DELAY input   at once on keyboard focus, a token with that event's serial; used after DELAY
// Built by build.sh next to it.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"
#include "xdg-activation-v1.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct xdg_activation_v1 *act;
static int configured, cw = 400, ch = 300;
static char *own_token;
static struct wl_seat *seat;
static uint32_t enter_serial;
static int entered;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, "wl_seat")) seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
    else if (!strcmp(iface, "xdg_activation_v1")) act = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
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
static void tl_close(void *d, struct xdg_toplevel *t) {}
static const struct xdg_toplevel_listener tl_l = {tl_configure, tl_close};
static void k_keymap(void *d, struct wl_keyboard *k, uint32_t f, int32_t fd, uint32_t sz) { close(fd); }
static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) {
    enter_serial = serial;
    entered = 1;
}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t st) {}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t a, uint32_t b, uint32_t c, uint32_t g) {}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) {}
static const struct wl_keyboard_listener kb_l = {k_keymap, k_enter, k_leave, k_key, k_mods, k_repeat};
static void token_done(void *d, struct xdg_activation_token_v1 *t, const char *token) { own_token = strdup(token); }
static const struct xdg_activation_token_v1_listener tok_l = {token_done};

static struct wl_buffer *buffer(int w, int h) {
    int stride = w * 4, size = stride * h, fd = memfd_create("probe", 0);
    if (ftruncate(fd, size) < 0) return NULL;
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w * h; i++) px[i] = 0xff604030;
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return b;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

// Dispatches for `secs`.
static void run(struct wl_display *dpy, double secs) {
    const double end = now() + secs;
    while (now() < end) {
        wl_display_flush(dpy);
        wl_display_dispatch_pending(dpy);
        if (wl_display_prepare_read(dpy) == 0) {
            usleep(20000);
            wl_display_read_events(dpy);
        }
        wl_display_dispatch_pending(dpy);
    }
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    const double secs = atof(argv[1]), delay = atof(argv[2]);
    const char *mode = argv[3];
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm || !act) {
        fprintf(stderr, "activation_probe: no xdg_activation_v1\n");
        return 1;
    }
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    struct wl_surface *s = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, s);
    xdg_surface_add_listener(xs, &surf_l, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    const char *app = getenv("PROBE_APP_ID");
    xdg_toplevel_set_app_id(tl, app && *app ? app : "actprobe");
    wl_surface_commit(s);
    while (!configured) wl_display_dispatch(dpy);
    if (!strcmp(mode, "input") && seat) wl_keyboard_add_listener(wl_seat_get_keyboard(seat), &kb_l, NULL);
    wl_surface_attach(s, buffer(cw, ch), 0, 0);
    wl_surface_commit(s);
    if (!strcmp(mode, "input")) {
        // The token now, while it has the keyboard, from the focus event's serial.
        const double give_up = now() + 3;
        while (!entered && now() < give_up) run(dpy, 0.05);
        printf("keyboard %s\n", entered ? "entered" : "never entered");
        struct xdg_activation_token_v1 *t = xdg_activation_v1_get_activation_token(act);
        xdg_activation_token_v1_add_listener(t, &tok_l, NULL);
        xdg_activation_token_v1_set_serial(t, enter_serial, seat);
        xdg_activation_token_v1_set_surface(t, s);
        xdg_activation_token_v1_commit(t);
        while (!own_token) wl_display_dispatch(dpy);
    }
    run(dpy, delay);
    const char *token = mode;
    if (!strcmp(mode, "env")) {
        token = getenv("XDG_ACTIVATION_TOKEN");
        if (!token) token = "";
    } else if (!strcmp(mode, "input")) {
        token = own_token;
    } else if (!strcmp(mode, "self")) {
        struct xdg_activation_token_v1 *t = xdg_activation_v1_get_activation_token(act);
        xdg_activation_token_v1_add_listener(t, &tok_l, NULL);
        xdg_activation_token_v1_set_surface(t, s);  // no set_serial: no input event behind it
        xdg_activation_token_v1_commit(t);
        while (!own_token) wl_display_dispatch(dpy);
        token = own_token;
    }
    printf("activate with %s\n", *token ? token : "(none)");
    fflush(stdout);
    xdg_activation_v1_activate(act, token, s);
    run(dpy, secs - delay);
    return 0;
}
