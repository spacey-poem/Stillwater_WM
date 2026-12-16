// A test client for drag and drop with the plugin's canvases: a window that
// starts a text drag on a press (PROBE_DRAG_TEXT, copy|move) and prints how
// it ends, and takes any text dropped on it and prints it.
//   dnd_probe SECONDS
// Lines: "offer <mime>", "enter", "leave", "drop <text>", "source target <mime>",
// "source action <n>", "source send <mime>", "source performed", "source finished",
// "source cancelled".
#define _GNU_SOURCE
#include <fcntl.h>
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
static struct wl_seat *seat;
static struct wl_data_device_manager *ddm;
static struct wl_data_device *dev;
static struct wl_surface *surf;
static struct wl_data_offer *cur;
static int configured, cw = 400, ch = 300, have_text;
static uint32_t enter_serial;
static const char *drag_text;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, "wl_seat")) seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
    else if (!strcmp(iface, "wl_data_device_manager")) ddm = wl_registry_bind(r, name, &wl_data_device_manager_interface, 3);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, global_remove};
static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_l = {ping};
static void surface_configure(void *d, struct xdg_surface *s, uint32_t serial) { xdg_surface_ack_configure(s, serial); configured = 1; }
static const struct xdg_surface_listener surf_l = {surface_configure};
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) { if (w > 0 && h > 0) cw = w, ch = h; }
static void tl_close(void *d, struct xdg_toplevel *t) {}
static const struct xdg_toplevel_listener tl_l = {tl_configure, tl_close};

// The source (our drag).
static void s_target(void *d, struct wl_data_source *s, const char *m) { printf("source target %s\n", m ? m : "-"); fflush(stdout); }
static void s_send(void *d, struct wl_data_source *s, const char *m, int32_t fd) {
    printf("source send %s\n", m);
    fflush(stdout);
    if (write(fd, drag_text, strlen(drag_text)) < 0) {}
    close(fd);
}
static void s_cancelled(void *d, struct wl_data_source *s) { printf("source cancelled\n"); fflush(stdout); wl_data_source_destroy(s); }
static void s_performed(void *d, struct wl_data_source *s) { printf("source performed\n"); fflush(stdout); }
static void s_finished(void *d, struct wl_data_source *s) { printf("source finished\n"); fflush(stdout); wl_data_source_destroy(s); }
static void s_action(void *d, struct wl_data_source *s, uint32_t a) { printf("source action %u\n", a); fflush(stdout); }
static const struct wl_data_source_listener src_l = {s_target, s_send, s_cancelled, s_performed, s_finished, s_action};

// The pointer: a press starts the drag.
static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f, wl_fixed_t x, wl_fixed_t y) {}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f) {}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t b, uint32_t st) {
    if (!st || !drag_text || !dev) return;
    struct wl_data_source *src = wl_data_device_manager_create_data_source(ddm);
    wl_data_source_add_listener(src, &src_l, NULL);
    wl_data_source_offer(src, "text/plain;charset=utf-8");
    wl_data_source_offer(src, "text/plain");
    wl_data_source_set_actions(src, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY | WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
    wl_data_device_start_drag(dev, src, surf, NULL, serial);
    printf("drag started\n");
    fflush(stdout);
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {}
static void p_nop(void) {}
static const struct wl_pointer_listener ptr_l = {p_enter, p_leave, p_motion, p_button, p_axis, (void *)p_nop, (void *)p_nop, (void *)p_nop, (void *)p_nop, (void *)p_nop, (void *)p_nop};

// The target (drops on us).
static void o_offer(void *d, struct wl_data_offer *o, const char *m) {
    printf("offer %s\n", m);
    fflush(stdout);
    if (!strcmp(m, "text/plain;charset=utf-8")) have_text = 1;
}
static void o_source_actions(void *d, struct wl_data_offer *o, uint32_t a) {}
static void o_action(void *d, struct wl_data_offer *o, uint32_t a) {}
static const struct wl_data_offer_listener off_l = {o_offer, o_source_actions, o_action};
static void d_offer(void *d, struct wl_data_device *dd, struct wl_data_offer *o) { have_text = 0; wl_data_offer_add_listener(o, &off_l, NULL); }
static void d_enter(void *d, struct wl_data_device *dd, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *o) {
    printf("enter\n");
    fflush(stdout);
    cur = o;
    enter_serial = serial;
    if (!o) return;
    wl_data_offer_accept(o, serial, have_text ? "text/plain;charset=utf-8" : NULL);
    // PROBE_TAKE_MOVE: the move the source offers (default: a copy).
    const uint32_t want = getenv("PROBE_TAKE_MOVE") ? WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE : WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
    wl_data_offer_set_actions(o, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY | WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE, want);
}
static void d_leave(void *d, struct wl_data_device *dd) { printf("leave\n"); fflush(stdout); cur = NULL; }
static void d_motion(void *d, struct wl_data_device *dd, uint32_t t, wl_fixed_t x, wl_fixed_t y) {}
static void d_drop(void *d, struct wl_data_device *dd) {
    if (!cur) return;
    struct wl_data_offer *o = cur;  // a leave may come while it's read
    int fds[2];
    if (pipe(fds) < 0) return;
    wl_data_offer_receive(o, "text/plain;charset=utf-8", fds[1]);
    close(fds[1]);
    wl_display_flush(wl_proxy_get_display((struct wl_proxy *)dd));
    char buf[65536];
    ssize_t n, tot = 0;
    struct wl_display *dpy = (struct wl_display *)d;
    // The source may be the compositor (it writes from a thread) or a client: keep dispatching.
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    for (int i = 0; i < 400; ++i) {
        n = read(fds[0], buf + tot, sizeof buf - 1 - tot);
        if (n == 0) break;
        if (n > 0) { tot += n; continue; }
        wl_display_roundtrip(dpy);
        usleep(5000);
    }
    buf[tot] = 0;
    close(fds[0]);
    printf("drop %s\n", buf);
    fflush(stdout);
    wl_data_offer_finish(o);
    wl_data_offer_destroy(o);
    if (cur == o) cur = NULL;
}
static void d_selection(void *d, struct wl_data_device *dd, struct wl_data_offer *o) {}
static const struct wl_data_device_listener dev_l = {d_offer, d_enter, d_leave, d_motion, d_drop, d_selection};

static struct wl_buffer *buffer(int w, int h) {
    int stride = w * 4, size = stride * h, fd = memfd_create("probe", 0);
    if (ftruncate(fd, size) < 0) return NULL;
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w * h; i++) px[i] = 0xff305040;
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return b;
}

int main(int argc, char **argv) {
    double secs = argc > 1 ? atof(argv[1]) : 5;
    drag_text = getenv("PROBE_DRAG_TEXT");
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm || !seat || !ddm) return 1;
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    dev = wl_data_device_manager_get_data_device(ddm, seat);
    wl_data_device_add_listener(dev, &dev_l, dpy);
    wl_pointer_add_listener(wl_seat_get_pointer(seat), &ptr_l, NULL);
    surf = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(xs, &surf_l, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    const char *app = getenv("PROBE_APP_ID");
    xdg_toplevel_set_app_id(tl, app && *app ? app : "dndprobe");
    wl_surface_commit(surf);
    while (!configured) wl_display_dispatch(dpy);
    wl_surface_attach(surf, buffer(cw, ch), 0, 0);
    wl_surface_commit(surf);
    printf("up %dx%d\n", cw, ch);
    fflush(stdout);
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        wl_display_flush(dpy);
        wl_display_roundtrip(dpy);
        usleep(20000);
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec - t0.tv_sec + (t.tv_nsec - t0.tv_nsec) / 1e9 > secs) break;
    }
    return 0;
}
