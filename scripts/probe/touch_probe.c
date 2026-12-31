// A window that says what fingers do to it. PROBE_TOUCH=1: it knows touch (made a wl_touch),
// PROBE_PEN=1: pens (tablet-v2), else only a pointer. A finger (or
// button) down in its top 40 px asks for the window to be moved; one in its bottom right 80 px opens a pop-up with a grab.
//   touch_probe SECONDS   (PROBE_APP_ID)     Built by build.sh.
#define _GNU_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"
#include "tablet-v2.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static struct wl_surface *top, *pop;
static struct xdg_surface *xtop, *xpop;
static struct xdg_toplevel *tl;
static struct xdg_popup *popup;
static int cw = 400, ch = 300, touch;

static struct wl_buffer *buffer(int w, int h, uint32_t c) {
    int size = w * h * 4, fd = memfd_create("probe", 0);
    if (ftruncate(fd, size) < 0) return NULL;
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w * h; i++) px[i] = c;
    munmap(px, size);
    struct wl_shm_pool *p = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(p, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(p);
    close(fd);
    return b;
}
static void draw(struct wl_surface *s, int w, int h, uint32_t c) {
    wl_surface_attach(s, buffer(w, h, c), 0, 0);
    wl_surface_damage(s, 0, 0, w, h);
    wl_surface_commit(s);
}
static void surf(void *d, struct xdg_surface *x, uint32_t serial) {
    xdg_surface_ack_configure(x, serial);
    if (x == xtop) draw(top, cw, ch, 0x304060);
    else draw(pop, 150, 100, 0xa06030);
}
static const struct xdg_surface_listener surf_l = {surf};
static void tconf(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) { if (w > 0 && h > 0) cw = w, ch = h; }
static void tclose(void *d, struct xdg_toplevel *t) { exit(0); }
static const struct xdg_toplevel_listener tl_l = {tconf, tclose};
static void pconf(void *d, struct xdg_popup *p, int32_t x, int32_t y, int32_t w, int32_t h) {}
static void pdone(void *d, struct xdg_popup *p) {
    printf("popup done\n");
    xdg_popup_destroy(popup), xdg_surface_destroy(xpop), wl_surface_destroy(pop);
    popup = NULL, pop = NULL;
}
static const struct xdg_popup_listener pop_l = {pconf, pdone};

static void press(uint32_t serial, struct wl_surface *on, double x, double y) {
    if (on != top) return;
    if (y < 40) xdg_toplevel_move(tl, seat, serial);
    if (x > cw - 80 && y > ch - 80 && !popup) {
        struct xdg_positioner *p = xdg_wm_base_create_positioner(wm);
        xdg_positioner_set_size(p, 150, 100);
        xdg_positioner_set_anchor_rect(p, 20, 60, 1, 1);
        xdg_positioner_set_gravity(p, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
        pop = wl_compositor_create_surface(comp);
        xpop = xdg_wm_base_get_xdg_surface(wm, pop);
        xdg_surface_add_listener(xpop, &surf_l, NULL);
        popup = xdg_surface_get_popup(xpop, xtop, p);
        xdg_popup_add_listener(popup, &pop_l, NULL);
        xdg_popup_grab(popup, seat, serial);
        wl_surface_commit(pop);
        xdg_positioner_destroy(p);
        printf("popup\n");
    }
}

static double px, py;
static struct wl_surface *pon;
static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f, wl_fixed_t x, wl_fixed_t y) {
    pon = f, px = wl_fixed_to_double(x), py = wl_fixed_to_double(y);
    printf("ptr enter %.0f %.0f\n", px, py);
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f) { printf("ptr leave\n"); }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    px = wl_fixed_to_double(x), py = wl_fixed_to_double(y);
    printf("ptr motion %.0f %.0f\n", px, py);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {
    printf("ptr button %s %u\n", b == 0x110 ? "left" : b == 0x111 ? "right" : "other", st);
    if (st && b == 0x110) press(s, pon, px, py);
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) { printf("ptr axis %u %.1f\n", a, wl_fixed_to_double(v)); }
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_source(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { printf("ptr stop %u\n", a); }
static void p_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener ptr_l = {p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_source, p_stop, p_discrete};

static void t_down(void *d, struct wl_touch *w, uint32_t s, uint32_t t, struct wl_surface *f, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    printf("touch down %d %s %.0f %.0f\n", id, f == top ? "top" : "popup", wl_fixed_to_double(x), wl_fixed_to_double(y));
    press(s, f, wl_fixed_to_double(x), wl_fixed_to_double(y));
}
static void t_up(void *d, struct wl_touch *w, uint32_t s, uint32_t t, int32_t id) { printf("touch up %d\n", id); }
static void t_motion(void *d, struct wl_touch *w, uint32_t t, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    printf("touch motion %d %.0f %.0f\n", id, wl_fixed_to_double(x), wl_fixed_to_double(y));
}
static void t_frame(void *d, struct wl_touch *w) {}
static void t_cancel(void *d, struct wl_touch *w) { printf("touch cancel\n"); }
static const struct wl_touch_listener touch_l = {t_down, t_up, t_motion, t_frame, t_cancel};

// A pen, a line a frame: what it is, where, how hard.
static struct zwp_tablet_manager_v2 *pens;
static double tx, ty;
static unsigned tp, tserial;
static char tkind[8];
static void k_type(void *d, struct zwp_tablet_tool_v2 *t, uint32_t k) { zwp_tablet_tool_v2_set_user_data(t, k == ZWP_TABLET_TOOL_V2_TYPE_ERASER ? "eraser" : "pen"); }
static void k_none(void *d, struct zwp_tablet_tool_v2 *t) {}
static void k_two(void *d, struct zwp_tablet_tool_v2 *t, uint32_t a, uint32_t b) {}
static void k_cap(void *d, struct zwp_tablet_tool_v2 *t, uint32_t a) {}
static void k_removed(void *d, struct zwp_tablet_tool_v2 *t) { printf("pen removed\n"), zwp_tablet_tool_v2_destroy(t); }
static void k_in(void *d, struct zwp_tablet_tool_v2 *t, uint32_t s, struct zwp_tablet_v2 *b, struct wl_surface *f) {
    snprintf(tkind, sizeof tkind, "%s", (char *)zwp_tablet_tool_v2_get_user_data(t));
    printf("%s in %s\n", tkind, f == top ? "top" : "popup"), pon = f;
}
static void k_out(void *d, struct zwp_tablet_tool_v2 *t) { printf("%s out\n", (char *)zwp_tablet_tool_v2_get_user_data(t)); }
static void k_down(void *d, struct zwp_tablet_tool_v2 *t, uint32_t s) { printf("%s down\n", tkind), tserial = s; }
static void k_up(void *d, struct zwp_tablet_tool_v2 *t) { printf("%s up\n", tkind); }
static void k_motion(void *d, struct zwp_tablet_tool_v2 *t, wl_fixed_t x, wl_fixed_t y) { tx = wl_fixed_to_double(x), ty = wl_fixed_to_double(y); }
static void k_press(void *d, struct zwp_tablet_tool_v2 *t, uint32_t p) { tp = p; }
static void k_tilt(void *d, struct zwp_tablet_tool_v2 *t, wl_fixed_t x, wl_fixed_t y) { printf("%s tilt %.0f %.0f\n", tkind, wl_fixed_to_double(x), wl_fixed_to_double(y)); }
static void k_fixed(void *d, struct zwp_tablet_tool_v2 *t, wl_fixed_t v) {}
static void k_slider(void *d, struct zwp_tablet_tool_v2 *t, int32_t v) {}
static void k_wheel(void *d, struct zwp_tablet_tool_v2 *t, wl_fixed_t v, int32_t n) {}
static void k_button(void *d, struct zwp_tablet_tool_v2 *t, uint32_t s, uint32_t b, uint32_t st) { printf("%s button %x %u\n", tkind, b, st); }
static void k_frame(void *d, struct zwp_tablet_tool_v2 *t, uint32_t time) {
    printf("%s at %.0f %.0f press %u\n", tkind, tx, ty, tp * 100 / 65535);
    if (tserial) { uint32_t s = tserial; tserial = 0; press(s, pon, tx, ty); }
}
static const struct zwp_tablet_tool_v2_listener tool_l = {k_type, k_two, k_two, k_cap, k_none, k_removed, k_in, k_out, k_down, k_up, k_motion,
                                                          k_press, k_cap, k_tilt, k_fixed, k_slider, k_wheel, k_button, k_frame};
static void b_name(void *d, struct zwp_tablet_v2 *b, const char *n) { printf("tablet %s\n", n); }
static void b_id(void *d, struct zwp_tablet_v2 *b, uint32_t v, uint32_t p) {}
static void b_none(void *d, struct zwp_tablet_v2 *b) {}
static void b_removed(void *d, struct zwp_tablet_v2 *b) { printf("tablet removed\n"), zwp_tablet_v2_destroy(b); }
static const struct zwp_tablet_v2_listener tablet_l = {b_name, b_id, b_name, b_none, b_removed};
static void s_tablet(void *d, struct zwp_tablet_seat_v2 *s, struct zwp_tablet_v2 *b) { zwp_tablet_v2_add_listener(b, &tablet_l, NULL); }
static void s_tool(void *d, struct zwp_tablet_seat_v2 *s, struct zwp_tablet_tool_v2 *t) { zwp_tablet_tool_v2_add_listener(t, &tool_l, "pen"); }
static void s_pad(void *d, struct zwp_tablet_seat_v2 *s, struct zwp_tablet_pad_v2 *p) {}
static const struct zwp_tablet_seat_v2_listener pens_l = {s_tablet, s_tool, s_pad};

static void caps(void *d, struct wl_seat *s, uint32_t c) {
    static int have;
    if ((c & WL_SEAT_CAPABILITY_POINTER) && !(have & 1)) have |= 1, wl_pointer_add_listener(wl_seat_get_pointer(s), &ptr_l, NULL);
    if ((c & WL_SEAT_CAPABILITY_TOUCH) && !(have & 2) && touch) have |= 2, wl_touch_add_listener(wl_seat_get_touch(s), &touch_l, NULL), printf("has touch\n");
}
static void sname(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_l = {caps, sname};
static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_l = {ping};
static void global(void *d, struct wl_registry *r, uint32_t name, const char *i, uint32_t v) {
    if (!strcmp(i, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(i, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(i, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1), xdg_wm_base_add_listener(wm, &wm_l, NULL);
    else if (!strcmp(i, "zwp_tablet_manager_v2") && getenv("PROBE_PEN")) pens = wl_registry_bind(r, name, &zwp_tablet_manager_v2_interface, 1);
    else if (!strcmp(i, "wl_seat")) seat = wl_registry_bind(r, name, &wl_seat_interface, 5), wl_seat_add_listener(seat, &seat_l, NULL);
}
static void gone(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, gone};

int main(int argc, char **argv) {
    const double secs = argc > 1 ? atof(argv[1]) : 5;
    touch = getenv("PROBE_TOUCH") != NULL;
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm || !seat) return 1;
    if (pens) zwp_tablet_seat_v2_add_listener(zwp_tablet_manager_v2_get_tablet_seat(pens, seat), &pens_l, NULL);
    top = wl_compositor_create_surface(comp);
    xtop = xdg_wm_base_get_xdg_surface(wm, top);
    xdg_surface_add_listener(xtop, &surf_l, NULL);
    tl = xdg_surface_get_toplevel(xtop);
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    const char *app = getenv("PROBE_APP_ID");
    xdg_toplevel_set_app_id(tl, app && *app ? app : "probe");
    wl_surface_commit(top);
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (;;) {
        wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        struct pollfd p = {wl_display_get_fd(dpy), POLLIN, 0};
        if (poll(&p, 1, 200) > 0 && wl_display_dispatch(dpy) < 0) return 0;
        clock_gettime(CLOCK_MONOTONIC, &b);
        if (b.tv_sec - a.tv_sec > secs) return 0;
    }
}
