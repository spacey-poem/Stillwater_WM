// A test client that stands in for a browser and its PWAs: one process, one connection, toplevels
// under several app ids (a Chrome-family browser draws every installed web app's windows itself).
//   hosted_probe SECONDS APP@T[:fixed] ...
// Each APP opens as an xdg toplevel T seconds in; ":fixed" makes it fixed-size (min = max =
// 300x200, no parent: a web app's popup the core floats).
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

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, global_remove};
static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_l = {ping};

struct win {
    char app[128];
    double at;
    int fixed, opened, configured, w, h, drawn;
    struct wl_surface *s;
};

static void surface_configure(void *d, struct xdg_surface *s, uint32_t serial) {
    xdg_surface_ack_configure(s, serial);
    ((struct win *)d)->configured = 1;
}
static const struct xdg_surface_listener surf_l = {surface_configure};
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) {
    struct win *x = d;
    if (w > 0 && h > 0 && !x->fixed) x->w = w, x->h = h;
}
static void tl_close(void *d, struct xdg_toplevel *t) {}
static const struct xdg_toplevel_listener tl_l = {tl_configure, tl_close};

static struct wl_buffer *buffer(int w, int h) {
    int stride = w * 4, size = stride * h, fd = memfd_create("probe", 0);
    if (ftruncate(fd, size) < 0) return NULL;
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w * h; i++) px[i] = 0xff406030;
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    munmap(px, size);
    close(fd);
    return b;
}

int main(int argc, char **argv) {
    double secs = argc > 1 ? atof(argv[1]) : 5;
    int n = argc > 2 ? argc - 2 : 0;
    struct win *ws = calloc(n ? n : 1, sizeof *ws);
    for (int i = 0; i < n; i++) {
        char spec[160];
        snprintf(spec, sizeof spec, "%s", argv[i + 2]);
        char *at = strchr(spec, '@');
        if (at) {
            *at++ = 0;
            ws[i].at = atof(at);
            ws[i].fixed = strstr(at, ":fixed") != NULL;
        }
        snprintf(ws[i].app, sizeof ws[i].app, "%s", spec);
        ws[i].w = ws[i].fixed ? 300 : 400;
        ws[i].h = ws[i].fixed ? 200 : 300;
    }
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm) return 1;
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &t);
        const double now = t.tv_sec - t0.tv_sec + (t.tv_nsec - t0.tv_nsec) / 1e9;
        if (now > secs) break;
        for (int i = 0; i < n; i++) {
            struct win *x = &ws[i];
            if (!x->opened && now >= x->at) {
                x->opened = 1;
                x->s = wl_compositor_create_surface(comp);
                struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, x->s);
                xdg_surface_add_listener(xs, &surf_l, x);
                struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
                xdg_toplevel_add_listener(tl, &tl_l, x);
                xdg_toplevel_set_app_id(tl, x->app);
                if (x->fixed) {
                    xdg_toplevel_set_min_size(tl, x->w, x->h);
                    xdg_toplevel_set_max_size(tl, x->w, x->h);
                }
                wl_surface_commit(x->s);
                printf("open %s%s at %.1f\n", x->app, x->fixed ? " (fixed)" : "", now);
                fflush(stdout);
            }
            if (x->configured && !x->drawn) {
                x->drawn = 1;
                wl_surface_attach(x->s, buffer(x->w, x->h), 0, 0);
                wl_surface_commit(x->s);
            }
        }
        wl_display_flush(dpy);
        wl_display_roundtrip(dpy);
        usleep(50000);
    }
    return 0;
}
