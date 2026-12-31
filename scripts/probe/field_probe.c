// A window with two text fields, for the on-screen keyboard's coming and going (osk.sh): its upper half is an ordinary one, its lower half
// a password's; a press at the right (the last 100 px) leaves them. It says what it does and which keys it hears: "field text|password|none",
// "key CODE down|up". PROBE_TOUCH=1: it takes fingers itself, else they are a mouse to it.
//   field_probe SECONDS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "text-input-unstable-v3.h"
#include "xdg-shell.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct xdg_wm_base *base;
static struct zwp_text_input_manager_v3 *manager;
static struct zwp_text_input_v3 *ti;
static struct wl_surface *surface;
static struct wl_buffer *buffer;
static int w = 600, h = 400, bw, bh, field = -1, entered;
static double px, py;

static void nothing() {}
static void say(void) {
    if (!entered) return;
    if (field < 0) zwp_text_input_v3_disable(ti);
    else {
        zwp_text_input_v3_enable(ti);
        zwp_text_input_v3_set_surrounding_text(ti, "", 0, 0);
        zwp_text_input_v3_set_content_type(ti, field ? 0xc0 : 0, field ? 8 : 0);  // hidden, sensitive; a password
        zwp_text_input_v3_set_cursor_rectangle(ti, (int)px, (int)py - 9, 1, 18);
    }
    zwp_text_input_v3_commit(ti);
}
static void press(double x, double y) {
    px = x, py = y;
    const int to = x > w - 100 ? -1 : y > h / 2;
    if (to != field || to >= 0) field = to, say();
    printf("field %s\n", to < 0 ? "none" : to ? "password" : "text"), fflush(stdout);
}
static void ti_enter(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s) { (void)d, (void)t, (void)s, entered = 1; if (field >= 0) say(); }
static void ti_leave(void *d, struct zwp_text_input_v3 *t, struct wl_surface *s) { (void)d, (void)t, (void)s, entered = 0; }
static const struct zwp_text_input_v3_listener text = {ti_enter, ti_leave, (void *)nothing, (void *)nothing, (void *)nothing, (void *)nothing};

static void p_move(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) { (void)d, (void)p, (void)t, px = wl_fixed_to_double(x), py = wl_fixed_to_double(y); }
static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f, wl_fixed_t x, wl_fixed_t y) { (void)s, (void)f, p_move(d, p, 0, x, y); }
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t on) { (void)d, (void)p, (void)s, (void)t, (void)b; if (on) press(px, py); }
static const struct wl_pointer_listener pointer = {p_enter, (void *)nothing, p_move, p_button, (void *)nothing, (void *)nothing, (void *)nothing, (void *)nothing, (void *)nothing};
static void t_down(void *d, struct wl_touch *t, uint32_t s, uint32_t m, struct wl_surface *f, int32_t i, wl_fixed_t x, wl_fixed_t y) { (void)d, (void)t, (void)s, (void)m, (void)f, (void)i, press(wl_fixed_to_double(x), wl_fixed_to_double(y)); }
static const struct wl_touch_listener touch = {t_down, (void *)nothing, (void *)nothing, (void *)nothing, (void *)nothing, (void *)nothing, (void *)nothing};
static void k_map(void *d, struct wl_keyboard *k, uint32_t f, int fd, uint32_t n) { (void)d, (void)k, (void)f, (void)n, close(fd); }
static void k_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t c, uint32_t on) { (void)d, (void)k, (void)s, (void)t, printf("key %u %s\n", c, on ? "down" : "up"), fflush(stdout); }
static const struct wl_keyboard_listener keys = {k_map, (void *)nothing, (void *)nothing, k_key, (void *)nothing, (void *)nothing};
static void caps(void *d, struct wl_seat *s, uint32_t c) {
    (void)d;
    static int had;
    if (c & ~had & WL_SEAT_CAPABILITY_POINTER) wl_pointer_add_listener(wl_seat_get_pointer(s), &pointer, NULL);
    if (c & ~had & WL_SEAT_CAPABILITY_KEYBOARD) wl_keyboard_add_listener(wl_seat_get_keyboard(s), &keys, NULL);
    if (c & ~had & WL_SEAT_CAPABILITY_TOUCH && getenv("PROBE_TOUCH")) wl_touch_add_listener(wl_seat_get_touch(s), &touch, NULL);
    had |= c;
}
static const struct wl_seat_listener seats = {caps, (void *)nothing};

static void global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
    (void)d, (void)v;
    if (!strcmp(i, wl_compositor_interface.name)) comp = wl_registry_bind(r, n, &wl_compositor_interface, 4);
    if (!strcmp(i, wl_shm_interface.name)) shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
    if (!strcmp(i, wl_seat_interface.name)) seat = wl_registry_bind(r, n, &wl_seat_interface, 5), wl_seat_add_listener(seat, &seats, NULL);
    if (!strcmp(i, xdg_wm_base_interface.name)) base = wl_registry_bind(r, n, &xdg_wm_base_interface, 1);
    if (!strcmp(i, zwp_text_input_manager_v3_interface.name)) manager = wl_registry_bind(r, n, &zwp_text_input_manager_v3_interface, 1);
}
static const struct wl_registry_listener globals = {global, (void *)nothing};
static void ping(void *d, struct xdg_wm_base *b, uint32_t s) { (void)d, xdg_wm_base_pong(b, s); }
static const struct xdg_wm_base_listener wm = {ping};

static void draw(void) {
    if (bw != w || bh != h) {
        const int size = w * h * 4, fd = memfd_create("field", 0);
        if (ftruncate(fd, size)) exit(1);
        uint32_t *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) p[y * w + x] = x > w - 100 ? 0xff303840 : y > h / 2 ? 0xff6a4a5a : 0xffe8e8ee;
        munmap(p, size);
        struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
        buffer = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
        wl_shm_pool_destroy(pool), close(fd);
        bw = w, bh = h;
    }
    wl_surface_attach(surface, buffer, 0, 0), wl_surface_damage(surface, 0, 0, w, h), wl_surface_commit(surface);
}
static void configure(void *d, struct xdg_surface *x, uint32_t s) { (void)d, xdg_surface_ack_configure(x, s), draw(); }
static const struct xdg_surface_listener xdg = {configure};
static void size(void *d, struct xdg_toplevel *t, int32_t nw, int32_t nh, struct wl_array *a) { (void)d, (void)t, (void)a; if (nw > 0 && nh > 0) w = nw, h = nh; }
static void closed(void *d, struct xdg_toplevel *t) { (void)d, (void)t, exit(0); }
static const struct xdg_toplevel_listener top = {size, closed, (void *)nothing, (void *)nothing};

int main(int argc, char **argv) {
    alarm(argc > 1 ? atoi(argv[1]) : 60);
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    wl_registry_add_listener(wl_display_get_registry(dpy), &globals, NULL);
    wl_display_roundtrip(dpy), wl_display_roundtrip(dpy);
    if (!comp || !shm || !seat || !base || !manager) return puts("something isn't offered"), 1;
    xdg_wm_base_add_listener(base, &wm, NULL);
    ti = zwp_text_input_manager_v3_get_text_input(manager, seat);
    zwp_text_input_v3_add_listener(ti, &text, NULL);
    surface = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(base, surface);
    xdg_surface_add_listener(xs, &xdg, NULL);
    struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(t, &top, NULL);
    const char *app = getenv("PROBE_APP_ID");
    xdg_toplevel_set_app_id(t, app ? app : "probe.field"), xdg_toplevel_set_title(t, "Fields");
    wl_surface_commit(surface);
    while (wl_display_dispatch(dpy) != -1) {}
    return 0;
}
