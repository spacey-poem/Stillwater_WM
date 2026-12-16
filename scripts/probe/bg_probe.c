// A translucent xdg toplevel (app id "bgprobe") that asks for blur behind
// part of itself with ext-background-effect-v1.
//   bg_probe SECS MODE[,MODE...]    each mode held SECS/count seconds
// MODE: whole (one region over it all), two (a sidebar + a title bar),
// five (five small rects: the core takes their bounds), null (no blur).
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
#include "ext-background-effect-v1.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct ext_background_effect_manager_v1 *mgr;
static int configured;
enum { W = 640, H = 420 };

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, "ext_background_effect_manager_v1")) mgr = wl_registry_bind(r, name, &ext_background_effect_manager_v1_interface, 1);
}
static void gone(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener rl = {global, gone};
static void ping(void *d, struct xdg_wm_base *b, uint32_t s) { xdg_wm_base_pong(b, s); }
static const struct xdg_wm_base_listener wl = {ping};
static void xcfg(void *d, struct xdg_surface *s, uint32_t serial) { xdg_surface_ack_configure(s, serial); configured = 1; }
static const struct xdg_surface_listener xl = {xcfg};
static void tcfg(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) {}
static void tclose(void *d, struct xdg_toplevel *t) { exit(0); }
static const struct xdg_toplevel_listener tl = {tcfg, tclose};
static void caps(void *d, struct ext_background_effect_manager_v1 *m, uint32_t c) {}
static const struct ext_background_effect_manager_v1_listener ml = {caps};

static struct wl_buffer *paint(void) {
    int fd = memfd_create("bg", 0);
    ftruncate(fd, W * H * 4);
    uint32_t *px = mmap(NULL, W * H * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            // Premultiplied: a faint white film, the sidebar and bar a little stronger.
            int a = 40;
            if (x < 180 || y < 56) a = 70;
            if (((x / 40) + (y / 40)) % 2 == 0 && x > 180 && y > 56) a = 20;
            px[y * W + x] = (uint32_t)a << 24 | (uint32_t)a << 16 | (uint32_t)a << 8 | (uint32_t)a;
        }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, W * H * 4);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, W, H, W * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    return b;
}

int main(int argc, char **argv) {
    int secs = argc > 1 ? atoi(argv[1]) : 20;
    char *modes = strdup(argc > 2 ? argv[2] : "whole");
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &rl, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm || !mgr) { fprintf(stderr, "missing globals (mgr %p)\n", (void *)mgr); return 1; }
    xdg_wm_base_add_listener(wm, &wl, NULL);
    ext_background_effect_manager_v1_add_listener(mgr, &ml, NULL);
    struct wl_surface *s = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, s);
    xdg_surface_add_listener(xs, &xl, NULL);
    struct xdg_toplevel *tp = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tp, &tl, NULL);
    xdg_toplevel_set_app_id(tp, "bgprobe");
    xdg_toplevel_set_title(tp, "bgprobe");
    wl_surface_commit(s);
    while (!configured) wl_display_roundtrip(dpy);
    struct ext_background_effect_surface_v1 *fx = ext_background_effect_manager_v1_get_background_effect(mgr, s);
    int n = 1;
    for (char *c = modes; *c; c++) n += *c == ',';
    int each = secs / n > 0 ? secs / n : 1;
    char *save, *m = strtok_r(modes, ",", &save);
    struct wl_buffer *buf = paint();
    while (m) {
        struct wl_region *r = NULL;
        if (strcmp(m, "null")) {
            r = wl_compositor_create_region(comp);
            if (!strcmp(m, "whole")) wl_region_add(r, 0, 0, W, H);
            else if (!strcmp(m, "two")) { wl_region_add(r, 0, 0, 180, H); wl_region_add(r, 180, 0, W - 180, 56); }
            else if (!strcmp(m, "five")) for (int i = 0; i < 5; i++) wl_region_add(r, 30 + i * 110, 60 + (i % 2) * 140, 80, 100);
        }
        ext_background_effect_surface_v1_set_blur_region(fx, r);
        if (r) wl_region_destroy(r);  // the client may drop it at once
        wl_surface_attach(s, buf, 0, 0);
        wl_surface_damage_buffer(s, 0, 0, W, H);
        wl_surface_commit(s);
        wl_display_roundtrip(dpy);
        printf("mode %s\n", m);
        fflush(stdout);
        for (int t = 0; t < each * 10; t++) { usleep(100000); wl_display_roundtrip(dpy); }
        m = strtok_r(NULL, ",", &save);
    }
    return 0;
}
