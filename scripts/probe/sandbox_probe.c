// A test client for security-context-v1: acts as a sandbox would (Flatpak's), then as the app
// inside it. It lists the globals it sees plainly, makes a security context (engine
// "org.stillwater.probe", app id PROBE_APP_ID, else "org.stillwater.SandboxProbe") on a socket
// of its own, connects through that socket, lists the globals the sandboxed connection sees,
// then opens a toplevel there with that app id and stays up for SECONDS.
//   sandbox_probe SECONDS
// Lines: "plain <iface>", "sandboxed <iface>", then "window up". Built by build.sh next to it.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"
#include "security-context-v1.h"

static struct wp_security_context_manager_v1 *mgr;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static int configured, cw = 400, ch = 300;

static void plain_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    printf("plain %s\n", iface);
    if (!strcmp(iface, "wp_security_context_manager_v1"))
        mgr = wl_registry_bind(r, name, &wp_security_context_manager_v1_interface, 1);
}
static void sandboxed_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    printf("sandboxed %s\n", iface);
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener plain_l = {plain_global, global_remove};
static const struct wl_registry_listener sandboxed_l = {sandboxed_global, global_remove};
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

static struct wl_buffer *buffer(int w, int h) {
    int stride = w * 4, size = stride * h, fd = memfd_create("probe", 0);
    if (ftruncate(fd, size) < 0) return NULL;
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w * h; i++) px[i] = 0xff306040;
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return b;
}

int main(int argc, char **argv) {
    const double secs = argc > 1 ? atof(argv[1]) : 5;
    const char *app = getenv("PROBE_APP_ID");
    if (!app || !*app) app = "org.stillwater.SandboxProbe";
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &plain_l, NULL);
    wl_display_roundtrip(dpy);
    if (!mgr) {
        printf("no wp_security_context_manager_v1\n");
        return 1;
    }

    // The sandbox's side: a socket of its own, and a pipe whose hangup ends it.
    char path[108];
    snprintf(path, sizeof path, "%s/sw-sandbox-probe-%d", getenv("XDG_RUNTIME_DIR"), getpid());
    unlink(path);
    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un sa = {.sun_family = AF_UNIX};
    strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
    if (bind(lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(lfd, 8) < 0) return 1;
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) return 1;
    struct wp_security_context_v1 *ctx = wp_security_context_manager_v1_create_listener(mgr, lfd, pipefd[0]);
    wp_security_context_v1_set_sandbox_engine(ctx, "org.stillwater.probe");
    wp_security_context_v1_set_app_id(ctx, app);
    wp_security_context_v1_set_instance_id(ctx, "1");
    wp_security_context_v1_commit(ctx);
    wl_display_roundtrip(dpy);
    close(lfd);
    close(pipefd[0]);

    // The app inside: connects through it.
    struct wl_display *inner = wl_display_connect(path);
    if (!inner) {
        printf("could not connect through the security context\n");
        return 1;
    }
    struct wl_registry *ireg = wl_display_get_registry(inner);
    wl_registry_add_listener(ireg, &sandboxed_l, NULL);
    wl_display_roundtrip(inner);
    fflush(stdout);
    if (!comp || !shm || !wm) return 1;
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    struct wl_surface *s = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, s);
    xdg_surface_add_listener(xs, &surf_l, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    xdg_toplevel_set_app_id(tl, app);
    xdg_toplevel_set_title(tl, "sandbox probe");
    wl_surface_commit(s);
    while (!configured) wl_display_dispatch(inner);
    wl_surface_attach(s, buffer(cw, ch), 0, 0);
    wl_surface_commit(s);
    wl_display_flush(inner);
    printf("window up\n");
    fflush(stdout);
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec - t0.tv_sec + (t.tv_nsec - t0.tv_nsec) / 1e9 >= secs) break;
        wl_display_flush(inner);
        wl_display_dispatch_pending(inner);
        wl_display_flush(dpy);
        wl_display_dispatch_pending(dpy);
        if (wl_display_prepare_read(inner) == 0) {
            usleep(20000);
            wl_display_read_events(inner);
        }
    }
    close(pipefd[1]);
    unlink(path);
    return 0;
}
