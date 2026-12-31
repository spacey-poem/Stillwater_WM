// A test client for the plugin's protocols on a plain window: opens an
// xdg toplevel (app id "probe"), gives it a kde-appmenu address, offers 3
// autocorrect choices, and prints every pick/dismiss for SECONDS.
//   window_probe SECONDS   (PROBE_MENU_SERVICE: the menu address's bus name, else a dead one)
// Built by build.sh next to it (wayland-scanner over the repo's XMLs).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"
#include "kde-appmenu.h"
#include "myshell-autocorrect-v1.h"
#include "xdg-decoration-unstable-v1.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct org_kde_kwin_appmenu_manager *menus;
static struct zmyshell_autocorrect_v1 *ac;
static struct wl_seat *seat;
static struct zxdg_decoration_manager_v1 *deco;
static int configured, cw = 400, ch = 300;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, "wl_seat")) seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
    else if (!strcmp(iface, "org_kde_kwin_appmenu_manager")) menus = wl_registry_bind(r, name, &org_kde_kwin_appmenu_manager_interface, 2);
    else if (!strcmp(iface, "zxdg_decoration_manager_v1")) deco = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
    else if (!strcmp(iface, "zmyshell_autocorrect_v1")) ac = wl_registry_bind(r, name, &zmyshell_autocorrect_v1_interface, 2);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, global_remove};

static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_l = {ping};
static void surface_configure(void *d, struct xdg_surface *s, uint32_t serial) {
    xdg_surface_ack_configure(s, serial);
    *(int *)d = 1;  // that window's own
}
static const struct xdg_surface_listener surf_l = {surface_configure};
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) {
    if (w > 0 && h > 0) {
        cw = w;
        ch = h;
    }
}
static void tl_close(void *d, struct xdg_toplevel *t) {
    if (getenv("PROBE_CLOSES")) exit(0);  // else it stays, as an app with unsaved work does
}
static const struct xdg_toplevel_listener tl_l = {tl_configure, tl_close};

static void pick(void *d, struct zmyshell_autocorrect_v1 *a, uint32_t index) { printf("pick %u\n", index); fflush(stdout); }
static void dismiss(void *d, struct zmyshell_autocorrect_v1 *a) { printf("dismiss\n"); fflush(stdout); }
static const struct zmyshell_autocorrect_v1_listener ac_l = {pick, dismiss};

// PROBE_POINTER: print what the pointer does over this window.
static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f, wl_fixed_t x, wl_fixed_t y) { printf("ptr enter %.0f %.0f\n", wl_fixed_to_double(x), wl_fixed_to_double(y)); fflush(stdout); }
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f) { printf("ptr leave\n"); fflush(stdout); }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) { printf("ptr motion %.0f %.0f\n", wl_fixed_to_double(x), wl_fixed_to_double(y)); fflush(stdout); }
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) { printf("ptr button %u %u\n", b, st); fflush(stdout); }
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {}
static void p_nop(void) {}
static const struct wl_pointer_listener ptr_l = {p_enter, p_leave, p_motion, p_button, p_axis, (void *)p_nop, (void *)p_nop, (void *)p_nop, (void *)p_nop, (void *)p_nop, (void *)p_nop};

static struct wl_buffer *buffer(int w, int h) {
    int stride = w * 4, size = stride * h, fd = memfd_create("probe", 0);
    if (ftruncate(fd, size) < 0) return NULL;
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    // PROBE_SPLIT: white top half, black bottom half (orientation checks).
    const int split = getenv("PROBE_SPLIT") != NULL;
    // PROBE_PATTERN: light, with a dark bar every 120 px (where a blur reads from shows).
    const int pattern = getenv("PROBE_PATTERN") != NULL;
    for (int i = 0; i < w * h; i++)
        px[i] = pattern ? ((i % w) % 120 < 40 ? 0xff203048 : 0xffe8ecf0) : split ? (i / w < h / 2 ? 0xffffffff : 0xff000000) : 0xff304060;
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return b;
}

int main(int argc, char **argv) {
    double secs = argc > 1 ? atof(argv[1]) : 5;
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm) return 1;
    printf("appmenu %s, autocorrect %s\n", menus ? "yes" : "no", ac ? "yes" : "no");
    if (seat && getenv("PROBE_POINTER")) wl_pointer_add_listener(wl_seat_get_pointer(seat), &ptr_l, NULL);
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    struct wl_surface *s = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, s);
    xdg_surface_add_listener(xs, &surf_l, &configured);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    const char *app = getenv("PROBE_APP_ID");
    xdg_toplevel_set_app_id(tl, app && *app ? app : "probe");
    if (const char *title = getenv("PROBE_TITLE"); title && *title) xdg_toplevel_set_title(tl, title);
    // PROBE_SSD: asks for a titlebar of the compositor's, and draws at each new size (as apps do).
    const int ssd = deco && getenv("PROBE_SSD") != NULL;
    if (ssd) zxdg_toplevel_decoration_v1_set_mode(zxdg_decoration_manager_v1_get_toplevel_decoration(deco, tl), ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    if (menus) {
        struct org_kde_kwin_appmenu *m = org_kde_kwin_appmenu_manager_create(menus, s);
        // PROBE_MENU_SERVICE: a real dbusmenu's bus name (scripts/probe/menu_server.py prints it).
        const char *menuSvc = getenv("PROBE_MENU_SERVICE");
        org_kde_kwin_appmenu_set_address(m, menuSvc && *menuSvc ? menuSvc : ":1.42", "/MenuBar/1");
    }
    // PROBE_OPENS=max|full: asks to be maximized or full screen before it is shown.
    const char *opens = getenv("PROBE_OPENS");
    if (opens && !strcmp(opens, "max")) xdg_toplevel_set_maximized(tl);
    if (opens && !strcmp(opens, "full")) xdg_toplevel_set_fullscreen(tl, NULL);
    // PROBE_FIXED: a fixed-size window (min = max = 400x300: an installer, a splash).
    const int fixed = getenv("PROBE_FIXED") != NULL;
    if (fixed) {
        xdg_toplevel_set_min_size(tl, 400, 300);
        xdg_toplevel_set_max_size(tl, 400, 300);
    }
    wl_surface_commit(s);
    while (!configured) wl_display_dispatch(dpy);
    if (fixed) cw = 400, ch = 300;
    wl_surface_attach(s, buffer(cw, ch), 0, 0);
    wl_surface_commit(s);
    if (ac) {
        zmyshell_autocorrect_v1_add_listener(ac, &ac_l, NULL);
        zmyshell_autocorrect_v1_set_choices(ac, 3);
    }
    // PROBE_CHILD_APP_ID: a second toplevel with xdg_toplevel.set_parent (a
    // dialog) under that app id, opened 3 s in.
    if (const char *child = getenv("PROBE_CHILD_APP_ID"); child && *child) {
        sleep(3);
        static int childConfigured;
        struct wl_surface *cs = wl_compositor_create_surface(comp);
        struct xdg_surface *cxs = xdg_wm_base_get_xdg_surface(wm, cs);
        xdg_surface_add_listener(cxs, &surf_l, &childConfigured);
        struct xdg_toplevel *ctl = xdg_surface_get_toplevel(cxs);
        xdg_toplevel_add_listener(ctl, &tl_l, NULL);
        xdg_toplevel_set_app_id(ctl, child);
        xdg_toplevel_set_parent(ctl, tl);
        wl_surface_commit(cs);
        while (!childConfigured) wl_display_dispatch(dpy);
        wl_surface_attach(cs, buffer(200, 150), 0, 0);
        wl_surface_commit(cs);
    }
    fflush(stdout);
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        wl_display_flush(dpy);
        wl_display_roundtrip(dpy);
        static int dw, dh;
        if (ssd && (dw != cw || dh != ch)) {
            if (dw) {
                wl_surface_attach(s, buffer(cw, ch), 0, 0);
                wl_surface_damage(s, 0, 0, cw, ch);
                wl_surface_commit(s);
                printf("size %d %d\n", cw, ch);
                fflush(stdout);
            }
            dw = cw, dh = ch;
        }
        usleep(50000);
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec - t0.tv_sec + (t.tv_nsec - t0.tv_nsec) / 1e9 > secs) break;
    }
    return 0;
}
