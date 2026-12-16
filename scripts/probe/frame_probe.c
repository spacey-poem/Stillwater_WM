// A frame-callback client: opens an xdg toplevel (app id "frameprobe") and
// redraws on every wl_surface.frame callback, printing once a second how
// many callbacks came and the spread of the gaps between them:
//   frame_probe SECONDS
//   cb/s 60 gap_ms min 16.4 avg 16.7 max 17.1
// PROBE_NODAMAGE=1: after the first buffer, commit with no attach/damage
// (a client idling on frame callbacks), the case an empty frame answers.
// PROBE_TIMER=1: also commit a new buffer every 16 ms whatever the
// callbacks do (a client with its own clock, like a browser playing video):
// while hidden these commits must not make the compositor draw (check
// `myshell-core msg stats`).
// PROBE_FIXED=1: a fixed-size window (min = max), which the plugin floats.
// PROBE_DAMAGE=x,y,w,h: damage only that rect on each redraw (a cursor
// blink), for checking what a small damage costs things above the window.
// PROBE_SUBSURFACE=1: the window itself commits once; a desynced subsurface in it
// takes a new colour every 16 ms (a player's video, a browser's page).
// A window that isn't on screen should print "cb/s 0" while it's hidden.
// Built by build.sh next to it.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>
#include <wayland-client.h>
#include "xdg-shell.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_surface *surf, *sub;
static struct wl_subcompositor *subcomp;
static struct wl_buffer *subbufs[8];
static struct wl_buffer *bufs[3];  // three: one seen every second frame still changes
static int configured, cw = 400, ch = 300, nodamage, timermode, flip;
static int count, dmg[4] = {-1, 0, 0, 0};
static double last_cb, gap_min = 1e9, gap_max, gap_sum;

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "wl_subcompositor")) subcomp = wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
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
    if (w > 0 && h > 0) {
        cw = w;
        ch = h;
    }
}
static void tl_close(void *d, struct xdg_toplevel *t) {}
static const struct xdg_toplevel_listener tl_l = {tl_configure, tl_close};

static struct wl_buffer *buffer(int w, int h, uint32_t color) {
    int stride = w * 4, size = stride * h, fd = memfd_create("frameprobe", 0);
    if (ftruncate(fd, size) < 0) return NULL;
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w * h; i++) px[i] = color;
    munmap(px, size);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return b;
}

static void draw(void);
static void frame_done(void *d, struct wl_callback *cb, uint32_t time) {
    wl_callback_destroy(cb);
    double t = now_ms();
    if (last_cb > 0) {
        double g = t - last_cb;
        if (g < gap_min) gap_min = g;
        if (g > gap_max) gap_max = g;
        gap_sum += g;
    }
    last_cb = t;
    count++;
    draw();
}
static const struct wl_callback_listener frame_l = {frame_done};

// Ask for the next callback and commit: a new buffer with damage, or (no
// damage) just the request.
static void draw(void) {
    struct wl_callback *cb = wl_surface_frame(surf);
    wl_callback_add_listener(cb, &frame_l, NULL);
    if (!nodamage) {
        flip = (flip + 1) % 3;
        wl_surface_attach(surf, bufs[flip], 0, 0);
        if (dmg[0] >= 0) wl_surface_damage(surf, dmg[0], dmg[1], dmg[2], dmg[3]);
        else wl_surface_damage(surf, 0, 0, cw, ch);
    }
    wl_surface_commit(surf);
}

int main(int argc, char **argv) {
    double secs = argc > 1 ? atof(argv[1]) : 10;
    nodamage = getenv("PROBE_NODAMAGE") && strcmp(getenv("PROBE_NODAMAGE"), "0");
    timermode = getenv("PROBE_TIMER") && strcmp(getenv("PROBE_TIMER"), "0");
    if (getenv("PROBE_DAMAGE")) sscanf(getenv("PROBE_DAMAGE"), "%d,%d,%d,%d", &dmg[0], &dmg[1], &dmg[2], &dmg[3]);
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm) return 1;
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    surf = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(xs, &surf_l, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    if (getenv("PROBE_FIXED")) { xdg_toplevel_set_min_size(tl, cw, ch); xdg_toplevel_set_max_size(tl, cw, ch); }
    xdg_toplevel_set_app_id(tl, "frameprobe");
    wl_surface_commit(surf);
    while (!configured) wl_display_dispatch(dpy);
    bufs[0] = buffer(cw, ch, 0xff304060);
    bufs[1] = buffer(cw, ch, 0xff406030);
    bufs[2] = buffer(cw, ch, 0xff604030);
    wl_surface_attach(surf, bufs[0], 0, 0);
    wl_surface_damage(surf, 0, 0, cw, ch);
    if (getenv("PROBE_SUBSURFACE") && subcomp) {
        sub = wl_compositor_create_surface(comp);
        struct wl_subsurface *ss = wl_subcompositor_get_subsurface(subcomp, sub, surf);
        wl_subsurface_set_position(ss, cw / 4, ch / 4);
        wl_subsurface_set_desync(ss);
        for (int i = 0; i < 8; i++) subbufs[i] = buffer(cw / 2, ch / 2, 0xff000000u | (uint32_t)(i * 32) << 16 | (uint32_t)(255 - i * 32) << 8 | 0x40);
        timermode = 1;
        wl_surface_commit(surf);
    } else {
        draw();
    }

    double start = now_ms(), tick = start, next_commit = start + 16;
    printf("frameprobe up (%s%s)\n", nodamage ? "no damage" : "damage", timermode ? ", timer" : "");
    fflush(stdout);
    while (now_ms() - start < secs * 1e3) {
        wl_display_flush(dpy);
        struct pollfd p = {wl_display_get_fd(dpy), POLLIN, 0};
        double until = tick + 1000;
        if (timermode && next_commit < until) until = next_commit;
        int left = (int)(until - now_ms());
        if (poll(&p, 1, left > 0 ? left : 0) > 0) {
            if (wl_display_dispatch(dpy) < 0) return 1;
        } else {
            wl_display_dispatch_pending(dpy);
        }
        if (sub && now_ms() >= next_commit) {
            flip = (flip + 1) % 8;
            wl_surface_attach(sub, subbufs[flip], 0, 0);
            wl_surface_damage(sub, 0, 0, cw, ch);
            wl_surface_commit(sub);
            next_commit += 16;
        } else if (timermode && now_ms() >= next_commit) {
            flip = (flip + 1) % 3;
            wl_surface_attach(surf, bufs[flip], 0, 0);
            if (dmg[0] >= 0) wl_surface_damage(surf, dmg[0], dmg[1], dmg[2], dmg[3]);
            else wl_surface_damage(surf, 0, 0, cw, ch);
            wl_surface_commit(surf);
            next_commit += 16;
        }
        if (now_ms() - tick >= 1000) {
            if (count > 1)
                printf("cb/s %d gap_ms min %.1f avg %.1f max %.1f\n", count, gap_min, gap_sum / (count - 1), gap_max);
            else
                printf("cb/s %d\n", count);
            fflush(stdout);
            count = 0;
            gap_min = 1e9;
            gap_max = gap_sum = 0;
            last_cb = 0;
            tick = now_ms();
        }
    }
    return 0;
}
