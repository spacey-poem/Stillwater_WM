// A "game" for scripts/probe/full_screen.sh: a window that asks for full screen at once and draws a pattern
// at the size it is given, or always at PROBE_SIZE=WxH; every frame anew with PROBE_FRAMES=1. PROBE_OUTPUT=NAME
// asks for that monitor, PROBE_THEN=NAME for another one 4 s later. PROBE_MS=20,24: a frame every so many ms by its own clock, in turn. PROBE_TEAR=1: asks to tear (tearing-control-v1). PROBE_FIXED=1: can't be resized (it floats). Lines: "size W H", "frames N" (each second), "ptr X Y" (surface coordinates),
// "formats N": answers to its questions for a surface's own formats, as every EGL and Vulkan program asks them (before it is shown, 2 s later, and
// for a child surface then).
//   cover_probe SECONDS     (PROBE_APP_ID, PROBE_ALPHA=1: half see-through, PROBE_WINDOWED=1: no full screen)
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "linux-dmabuf-v1.h"
#include "tearing-control-v1.h"
#include "xdg-shell.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_subcompositor *subs;
static struct zwp_linux_dmabuf_v1 *dmabuf;
static int told;
static struct xdg_wm_base *wm;
static struct wl_surface *surf;
static struct { struct wl_output *o; char name[64]; } outs[8];
static int nouts, cw = 640, ch = 400, fixed, frames, tick, ready, bw, bh;
static struct wl_buffer *buf[2];
static uint32_t *px[2];

static void o_none(void *d, struct wl_output *o, int32_t a, int32_t b, int32_t c, int32_t e, int32_t f, const char *g, const char *h, int32_t i) {}
static void o_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {}
static void o_done(void *d, struct wl_output *o) {}
static void o_scale(void *d, struct wl_output *o, int32_t s) {}
static void o_name(void *d, struct wl_output *o, const char *n) { snprintf(d, 64, "%s", n); }
static void o_desc(void *d, struct wl_output *o, const char *n) {}
static const struct wl_output_listener out_l = {o_none, o_mode, o_done, o_scale, o_name, o_desc};

static struct wp_tearing_control_manager_v1 *tearing;
static void global(void *d, struct wl_registry *r, uint32_t name, const char *i, uint32_t v) {
    if (!strcmp(i, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(i, "wl_subcompositor")) subs = wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
    else if (!strcmp(i, "zwp_linux_dmabuf_v1") && v >= 4) dmabuf = wl_registry_bind(r, name, &zwp_linux_dmabuf_v1_interface, 4);
    else if (!strcmp(i, "wp_tearing_control_manager_v1")) tearing = wl_registry_bind(r, name, &wp_tearing_control_manager_v1_interface, 1);
    else if (!strcmp(i, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(i, "wl_seat")) seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
    else if (!strcmp(i, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(i, "wl_output") && nouts < 8 && v >= 4) {
        outs[nouts].o = wl_registry_bind(r, name, &wl_output_interface, 4);
        wl_output_add_listener(outs[nouts].o, &out_l, outs[nouts].name);
        nouts++;
    }
}
static void gone(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, gone};

static void f_done(void *d, struct zwp_linux_dmabuf_feedback_v1 *f) { printf("formats %d\n", ++told); fflush(stdout); }
static void f_table(void *d, struct zwp_linux_dmabuf_feedback_v1 *f, int32_t fd, uint32_t n) { close(fd); }
static void f_array(void *d, struct zwp_linux_dmabuf_feedback_v1 *f, struct wl_array *a) {}
static void f_end(void *d, struct zwp_linux_dmabuf_feedback_v1 *f) {}
static void f_flags(void *d, struct zwp_linux_dmabuf_feedback_v1 *f, uint32_t v) {}
static const struct zwp_linux_dmabuf_feedback_v1_listener feed_l = {f_done, f_table, f_array, f_end, f_array, f_array, f_flags};
static void ask(struct wl_surface *s) {
    if (dmabuf) zwp_linux_dmabuf_feedback_v1_add_listener(zwp_linux_dmabuf_v1_get_surface_feedback(dmabuf, s), &feed_l, NULL);
}

static void draw(void);
static void done(void *d, struct wl_callback *c, uint32_t t) {
    wl_callback_destroy(c);
    frames++;
    draw();
}
static const struct wl_callback_listener frame_l = {done};

static void draw(void) {
    if (bw != cw || bh != ch) {
        for (int i = 0; i < 2; ++i) {
            const int n = cw * ch * 4, fd = memfd_create("cover", 0);
            if (ftruncate(fd, n)) exit(1);
            px[i] = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            struct wl_shm_pool *p = wl_shm_create_pool(shm, fd, n);
            const int alpha = getenv("PROBE_ALPHA") != NULL;
            buf[i] = wl_shm_pool_create_buffer(p, 0, cw, ch, cw * 4, alpha ? WL_SHM_FORMAT_ARGB8888 : WL_SHM_FORMAT_XRGB8888);
            wl_shm_pool_destroy(p);
            close(fd);
            for (int y = 0; y < ch; ++y)
                for (int x = 0; x < cw; ++x) px[i][y * cw + x] = alpha ? 0x80400000u : 0xff000000u | (uint32_t)(((x / 40 + y / 40) & 1 ? 0x40 : 0x90) << 16 | (x * 255 / cw) << 8 | y * 255 / ch);
        }
        bw = cw, bh = ch;
        printf("size %d %d\n", cw, ch);
        fflush(stdout);
    }
    const int i = tick++ & 1;
    if (getenv("PROBE_FRAMES") || getenv("PROBE_MS")) {
        for (int k = 0; k < 64 * 64; ++k) px[i][(k / 64) * cw + k % 64] = 0xff000000u | (uint32_t)(tick * 4 & 255);
        if (!getenv("PROBE_MS")) wl_callback_add_listener(wl_surface_frame(surf), &frame_l, NULL);
    }
    wl_surface_attach(surf, buf[i], 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, cw, ch);
    wl_surface_commit(surf);
}

static void ping(void *d, struct xdg_wm_base *b, uint32_t s) { xdg_wm_base_pong(b, s); }
static const struct xdg_wm_base_listener wm_l = {ping};
static void conf(void *d, struct xdg_surface *s, uint32_t serial) {
    xdg_surface_ack_configure(s, serial);
    if (!ready || bw != cw || bh != ch || !getenv("PROBE_FRAMES")) ready = 1, draw();
}
static const struct xdg_surface_listener surf_l = {conf};
static void tl_conf(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) {
    if (w > 0 && h > 0 && !fixed) cw = w, ch = h;
}
static void tl_close(void *d, struct xdg_toplevel *t) { exit(0); }
static const struct xdg_toplevel_listener tl_l = {tl_conf, tl_close};

static void say(wl_fixed_t x, wl_fixed_t y) { printf("ptr %.0f %.0f\n", wl_fixed_to_double(x), wl_fixed_to_double(y)); fflush(stdout); }
static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f, wl_fixed_t x, wl_fixed_t y) { say(x, y); }
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f) { printf("ptr left\n"); fflush(stdout); }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) { say(x, y); }
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {}
static const struct wl_pointer_listener ptr_l = {p_enter, p_leave, p_motion, p_button, p_axis};

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(int argc, char **argv) {
    const double end = now() + (argc > 1 ? atof(argv[1]) : 10);
    const char *size = getenv("PROBE_SIZE"), *app = getenv("PROBE_APP_ID"), *want = getenv("PROBE_OUTPUT");
    if (size && sscanf(size, "%dx%d", &cw, &ch) == 2) fixed = 1;
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    wl_registry_add_listener(wl_display_get_registry(dpy), &reg_l, NULL);
    wl_display_roundtrip(dpy);
    wl_display_roundtrip(dpy);
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    wl_pointer_add_listener(wl_seat_get_pointer(seat), &ptr_l, NULL);
    surf = wl_compositor_create_surface(comp);
    ask(surf);
    if (tearing && getenv("PROBE_TEAR"))
        wp_tearing_control_v1_set_presentation_hint(wp_tearing_control_manager_v1_get_tearing_control(tearing, surf), WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(xs, &surf_l, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    xdg_toplevel_set_app_id(tl, app ? app : "cover");
    struct wl_output *on = NULL;
    for (int i = 0; want && i < nouts; ++i)
        if (!strcmp(outs[i].name, want)) on = outs[i].o;
    if (!getenv("PROBE_WINDOWED")) xdg_toplevel_set_fullscreen(tl, on);
    if (getenv("PROBE_FIXED")) xdg_toplevel_set_min_size(tl, cw, ch), xdg_toplevel_set_max_size(tl, cw, ch);
    wl_surface_commit(surf);
    const char *then = getenv("PROBE_THEN");
    const double at = now() + 4, again = now() + 2;
    int asked = 0;
    double tell = now() + 1, due = now();
    int steps[8], nsteps = 0, step = 0;
    for (const char *m = getenv("PROBE_MS"); m && *m && nsteps < 8; m = strchr(m, ',') ? strchr(m, ',') + 1 : NULL) steps[nsteps++] = atoi(m) > 0 ? atoi(m) : 1;
    while (now() < end) {
        wl_display_dispatch_pending(dpy);
        wl_display_flush(dpy);
        struct timespec ts = {0, 100000000};
        if (nsteps && ready) {
            if (now() >= due) {
                draw(), frames++;
                wl_display_flush(dpy);
                due = (now() > due + 0.1 ? now() : due) + steps[step++ % nsteps] / 1000.0;
            }
            const double left = due - now();
            ts.tv_nsec = left <= 0 ? 0 : left < 0.1 ? (long)(left * 1e9) : 100000000;
        }
        if (wl_display_dispatch_timeout(dpy, &ts) < 0) return 1;
        if (!asked && now() >= again) {
            asked = 1;
            ask(surf);
            struct wl_surface *child = wl_compositor_create_surface(comp);
            wl_subcompositor_get_subsurface(subs, child, surf);
            ask(child);
        }
        if (then && now() >= at) {
            for (int i = 0; i < nouts; ++i)
                if (!strcmp(outs[i].name, then)) xdg_toplevel_set_fullscreen(tl, outs[i].o);
            then = NULL;
        }
        if (now() >= tell) {
            printf("frames %d\n", frames);
            fflush(stdout);
            frames = 0, tell += 1;
        }
    }
    return 0;
}
