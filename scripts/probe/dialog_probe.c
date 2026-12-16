// Dialog placement probe: a parent window (app id "parent", takes the size
// it is configured to) and, one after another, the dialogs that used to
// land on a desktop of their own or in a corner:
//   1. "child":  xdg_toplevel.set_parent right after get_toplevel (GTK/Qt);
//   2. "late":   on a second connection (as Electron's GTK does), mapped
//                first and parented ~600 ms later through xdg-foreign v2
//                (export on the parent's connection, set_parent_of on its own);
//                draws the size it is configured to, its own 360x240 at 0x0;
//   3. "splash": no parent, fixed size (min = max = 320x180).
//   4. "picker": on a second connection, parented through xdg-foreign after
//                its first commit but before its first buffer (files-neo's
//                picker before it set the parent first; some portals).
//   5. "helper": no parent, fixed size, from a forked child process on its own
//                connection (a helper's dialog: the owner is its parent process's window).
//   dialog_probe [SECONDS]   (PROBE_CASES: any of "clsph", default "cls"; "-": the parent alone)
//   PROBE_DIALOG_DELAY: seconds between the parent and the first dialog (default 3), e.g. to
//   turn the view to another workspace meanwhile.
// Prints a line per step. Built by build.sh next to it.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"
#include "xdg-foreign-unstable-v2.h"

struct conn {
    struct wl_display *dpy;
    struct wl_compositor *comp;
    struct wl_shm *shm;
    struct xdg_wm_base *wm;
    struct zxdg_exporter_v2 *exporter;
    struct zxdg_importer_v2 *importer;
};

struct win {
    struct conn *c;
    struct wl_surface *s;
    struct xdg_surface *xs;
    struct xdg_toplevel *tl;
    int nat_w, nat_h;  // its own size (a 0x0 configure)
    int cw, ch;        // the size configured
    int follow;        // draws the configured size
    int configured, dirty;
    int bw, bh;        // the buffer it has now
};

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    struct conn *c = d;
    if (!strcmp(iface, "wl_compositor")) c->comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) c->shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) c->wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, "zxdg_exporter_v2")) c->exporter = wl_registry_bind(r, name, &zxdg_exporter_v2_interface, 1);
    else if (!strcmp(iface, "zxdg_importer_v2")) c->importer = wl_registry_bind(r, name, &zxdg_importer_v2_interface, 1);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, global_remove};
static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_l = {ping};

static int connect_to(struct conn *c) {
    memset(c, 0, sizeof *c);
    c->dpy = wl_display_connect(NULL);
    if (!c->dpy) return 0;
    wl_registry_add_listener(wl_display_get_registry(c->dpy), &reg_l, c);
    wl_display_roundtrip(c->dpy);
    if (!c->comp || !c->shm || !c->wm) return 0;
    xdg_wm_base_add_listener(c->wm, &wm_l, NULL);
    return 1;
}

static struct wl_buffer *buffer(struct conn *c, int w, int h, uint32_t colour) {
    int stride = w * 4, size = stride * h, fd = memfd_create("dialog-probe", 0);
    if (ftruncate(fd, size) < 0) return NULL;
    uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < w * h; i++) px[i] = colour;
    munmap(px, size);
    struct wl_shm_pool *pool = wl_shm_create_pool(c->shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return b;
}

static void surface_configure(void *d, struct xdg_surface *s, uint32_t serial) {
    struct win *w = d;
    xdg_surface_ack_configure(s, serial);
    w->configured = 1;
    w->dirty = 1;
}
static const struct xdg_surface_listener surf_l = {surface_configure};
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t cw, int32_t ch, struct wl_array *s) {
    struct win *w = d;
    w->cw = cw;
    w->ch = ch;
}
static void tl_close(void *d, struct xdg_toplevel *t) {}
static const struct xdg_toplevel_listener tl_l = {tl_configure, tl_close};

static void draw(struct win *w, uint32_t colour) {
    int bw = w->nat_w, bh = w->nat_h;
    if (w->follow && w->cw > 0 && w->ch > 0) bw = w->cw, bh = w->ch;
    w->dirty = 0;
    if (bw == w->bw && bh == w->bh) return;
    w->bw = bw, w->bh = bh;
    wl_surface_attach(w->s, buffer(w->c, bw, bh, colour), 0, 0);
    wl_surface_damage(w->s, 0, 0, bw, bh);
    wl_surface_commit(w->s);
    printf("  %s draws %dx%d\n", w->follow ? "it" : "dialog", bw, bh);
    fflush(stdout);
}

// Makes the toplevel; `before_commit` runs between get_toplevel and the first commit.
static void open_win(struct win *w, struct conn *c, const char *app, int nat_w, int nat_h, int follow) {
    memset(w, 0, sizeof *w);
    w->c = c, w->nat_w = nat_w, w->nat_h = nat_h, w->follow = follow;
    w->s = wl_compositor_create_surface(c->comp);
    w->xs = xdg_wm_base_get_xdg_surface(c->wm, w->s);
    xdg_surface_add_listener(w->xs, &surf_l, w);
    w->tl = xdg_surface_get_toplevel(w->xs);
    xdg_toplevel_add_listener(w->tl, &tl_l, w);
    xdg_toplevel_set_app_id(w->tl, app);
    xdg_toplevel_set_title(w->tl, app);
}
static void map_win(struct win *w, uint32_t colour) {
    wl_surface_commit(w->s);
    while (!w->configured) wl_display_dispatch(w->c->dpy);
    draw(w, colour);
}

static char handle[128];
static void exported_handle(void *d, struct zxdg_exported_v2 *e, const char *h) { snprintf(handle, sizeof handle, "%s", h); }
static const struct zxdg_exported_v2_listener exported_l = {exported_handle};

static struct win *all[8];
static int nall;
static const uint32_t colours[4] = {0xff304060, 0xff806030, 0xff308050, 0xff703070};

// Serves both connections for `secs`, redrawing whatever was reconfigured.
static void pump(double secs) {
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        for (int i = 0; i < nall; i++) {
            struct wl_display *d = all[i]->c->dpy;
            wl_display_flush(d);
            wl_display_roundtrip(d);
        }
        for (int i = 0; i < nall; i++)
            if (all[i]->dirty) draw(all[i], colours[i % 4]);
        usleep(20000);
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec - t0.tv_sec + (t.tv_nsec - t0.tv_nsec) / 1e9 > secs) break;
    }
}

int main(int argc, char **argv) {
    double secs = argc > 1 ? atof(argv[1]) : 20;
    const char *cases = getenv("PROBE_CASES");
    if (!cases || !*cases) cases = "cls";
    struct conn a, b;
    if (!connect_to(&a)) return 1;
    static struct win parent, child, late, splash;

    open_win(&parent, &a, "parent", 640, 480, 1);
    map_win(&parent, colours[0]);
    all[nall++] = &parent;
    printf("parent mapped\n");
    fflush(stdout);
    // PROBE_HANDLE_FILE: the parent's xdg-foreign handle written there, for a
    // real dialog to name (stillwater-files-neo --pick with "parent HANDLE").
    if (const char *hf = getenv("PROBE_HANDLE_FILE"); hf && *hf && a.exporter) {
        struct zxdg_exported_v2 *ex = zxdg_exporter_v2_export_toplevel(a.exporter, parent.s);
        zxdg_exported_v2_add_listener(ex, &exported_l, NULL);
        wl_display_roundtrip(a.dpy);
        FILE *f = fopen(hf, "w");
        if (f) fprintf(f, "%s\n", handle), fclose(f);
        printf("parent handle in %s\n", hf);
        fflush(stdout);
    }
    const char *delay = getenv("PROBE_DIALOG_DELAY");
    pump(delay && *delay ? atof(delay) : 3);

    if (strchr(cases, 'c')) {
        open_win(&child, &a, "child", 300, 200, 0);
        xdg_toplevel_set_parent(child.tl, parent.tl);
        map_win(&child, colours[1]);
        all[nall++] = &child;
        printf("child mapped (set_parent before its first commit)\n");
        fflush(stdout);
        pump(3);
    }

    if (strchr(cases, 'l')) {
        if (!a.exporter || !connect_to(&b) || !b.importer) {
            printf("late: no xdg-foreign v2\n");
            return 2;
        }
        // The parent's handle first (Electron asks for it as it opens the dialog).
        struct zxdg_exported_v2 *ex = zxdg_exporter_v2_export_toplevel(a.exporter, parent.s);
        zxdg_exported_v2_add_listener(ex, &exported_l, NULL);
        wl_display_roundtrip(a.dpy);
        printf("parent exported\n");
        // The dialog, from GTK's own connection: shown before it knows its parent.
        open_win(&late, &b, "late", 360, 240, 1);
        map_win(&late, colours[2]);
        all[nall++] = &late;
        printf("late mapped (no parent yet)\n");
        fflush(stdout);
        pump(0.6);
        struct zxdg_imported_v2 *im = zxdg_importer_v2_import_toplevel(b.importer, handle);
        zxdg_imported_v2_set_parent_of(im, late.s);
        wl_display_flush(b.dpy);
        printf("late parented (set_parent_of)\n");
        fflush(stdout);
        pump(3);
    }

    if (strchr(cases, 'p')) {
        struct conn pc;
        if (!a.exporter || !connect_to(&pc) || !pc.importer) {
            printf("picker: no xdg-foreign v2\n");
            return 2;
        }
        struct zxdg_exported_v2 *ex = zxdg_exporter_v2_export_toplevel(a.exporter, parent.s);
        zxdg_exported_v2_add_listener(ex, &exported_l, NULL);
        wl_display_roundtrip(a.dpy);
        static struct win picker;
        open_win(&picker, &pc, "picker", 420, 300, 0);
        wl_surface_commit(picker.s);
        wl_display_roundtrip(pc.dpy);
        printf("picker committed (no parent yet)\n");
        struct zxdg_imported_v2 *im = zxdg_importer_v2_import_toplevel(pc.importer, handle);
        zxdg_imported_v2_set_parent_of(im, picker.s);
        wl_display_roundtrip(pc.dpy);
        printf("picker parented, mapping\n");
        while (!picker.configured) wl_display_dispatch(pc.dpy);
        draw(&picker, colours[3]);
        all[nall++] = &picker;
        fflush(stdout);
        pump(3);
    }

    if (strchr(cases, 's')) {
        open_win(&splash, &a, "splash", 320, 180, 0);
        xdg_toplevel_set_min_size(splash.tl, 320, 180);
        xdg_toplevel_set_max_size(splash.tl, 320, 180);
        map_win(&splash, colours[3]);
        all[nall++] = &splash;
        printf("splash mapped (fixed 320x180, no parent)\n");
        fflush(stdout);
    }
    if (strchr(cases, 'h')) {
        fflush(stdout);
        pid_t kid = fork();
        if (kid == 0) {
            // The child: a connection and a fixed-size window of its own (its pid isn't the parent's).
            struct conn hc;
            static struct win helper;
            if (!connect_to(&hc)) _exit(1);
            nall = 0;
            open_win(&helper, &hc, "helper", 300, 160, 0);
            xdg_toplevel_set_min_size(helper.tl, 300, 160);
            xdg_toplevel_set_max_size(helper.tl, 300, 160);
            map_win(&helper, colours[2]);
            all[nall++] = &helper;
            printf("helper mapped (fixed 300x160, no parent, child pid %d)\n", getpid());
            fflush(stdout);
            pump(secs);
            _exit(0);
        }
        pump(secs);
        if (kid > 0) waitpid(kid, NULL, 0);
        return 0;
    }
    pump(secs);
    return 0;
}
