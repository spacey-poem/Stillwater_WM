// image_capture_probe: an ext-image-copy-capture client for scripts/probe/screen_capture.sh.
//
//   image_capture_probe globals
//       which capture globals this client sees (one name a line).
//   image_capture_probe list
//       the windows the toplevel list names (app id, title).
//   image_capture_probe output OUT.ppm [FRAMES]
//   image_capture_probe window APP_ID OUT.ppm [FRAMES]
//       capture the first output / the window with that app id; FRAMES frames one after the
//       other (default 1); each prints "ready WxH center=RRGGBB gray=0|1" or "failed REASON",
//       the last one written to OUT.ppm.
//   image_capture_probe pick PICKER OUT.ppm [FRAMES]
//       as xdg-desktop-portal-wlr does: runs PICKER (sh -c) as a child with the dmenu labels
//       on its stdin ("Monitor: NAME DESC", "Window: TITLE (IDENT)"), reads the chosen line,
//       prints "picked <line>" (or "cancelled"), then captures that source.
// Exit: 0 when every frame was ready, 1 otherwise, 2 when a global is missing.
#define _GNU_SOURCE
#include "ext-foreign-toplevel-list-v1.h"
#include "ext-image-capture-source-v1.h"
#include "ext-image-copy-capture-v1.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-client.h>

static struct wl_shm *shm;
static struct wl_output *output;
static char output_name[64] = "?", output_desc[128] = "";
static struct ext_image_copy_capture_manager_v1 *copy_mgr;
static struct ext_output_image_capture_source_manager_v1 *out_src_mgr;
static struct ext_foreign_toplevel_image_capture_source_manager_v1 *tl_src_mgr;
static struct ext_foreign_toplevel_list_v1 *tl_list;
static int list_globals;

struct toplevel {
    struct ext_foreign_toplevel_handle_v1 *h;
    char title[256], app_id[128], ident[128];
};
static struct toplevel tls[64];
static int ntls;

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *make, const char *model, int32_t t) {}
static void out_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {}
static void out_done(void *d, struct wl_output *o) {}
static void out_scale(void *d, struct wl_output *o, int32_t s) {}
static void out_name(void *d, struct wl_output *o, const char *n) { snprintf(output_name, sizeof output_name, "%s", n); }
static void out_desc(void *d, struct wl_output *o, const char *n) { snprintf(output_desc, sizeof output_desc, "%s", n); }
static const struct wl_output_listener out_l = {out_geometry, out_mode, out_done, out_scale, out_name, out_desc};

static void tl_title(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *t) { snprintf(((struct toplevel *)d)->title, 256, "%s", t); }
static void tl_app_id(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *a) { snprintf(((struct toplevel *)d)->app_id, 128, "%s", a); }
static void tl_ident(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *i) { snprintf(((struct toplevel *)d)->ident, 128, "%s", i); }
static void tl_closed(void *d, struct ext_foreign_toplevel_handle_v1 *h) {}
static void tl_done(void *d, struct ext_foreign_toplevel_handle_v1 *h) {}
static const struct ext_foreign_toplevel_handle_v1_listener tl_l = {tl_closed, tl_done, tl_title, tl_app_id, tl_ident};

static void list_toplevel(void *d, struct ext_foreign_toplevel_list_v1 *l, struct ext_foreign_toplevel_handle_v1 *h) {
    if (ntls >= 64) return;
    struct toplevel *t = &tls[ntls++];
    memset(t, 0, sizeof *t);
    t->h = h;
    ext_foreign_toplevel_handle_v1_add_listener(h, &tl_l, t);
}
static void list_finished(void *d, struct ext_foreign_toplevel_list_v1 *l) {}
static const struct ext_foreign_toplevel_list_v1_listener list_l = {list_toplevel, list_finished};

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    if (list_globals &&
        (!strcmp(iface, "zwlr_screencopy_manager_v1") || !strcmp(iface, ext_image_copy_capture_manager_v1_interface.name) ||
         !strcmp(iface, ext_output_image_capture_source_manager_v1_interface.name) ||
         !strcmp(iface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name)))
        printf("%s\n", iface);
    if (!strcmp(iface, wl_shm_interface.name)) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, wl_output_interface.name) && !output) {
        output = wl_registry_bind(r, name, &wl_output_interface, ver < 4 ? ver : 4);
        wl_output_add_listener(output, &out_l, NULL);
    } else if (!strcmp(iface, ext_image_copy_capture_manager_v1_interface.name))
        copy_mgr = wl_registry_bind(r, name, &ext_image_copy_capture_manager_v1_interface, 1);
    else if (!strcmp(iface, ext_output_image_capture_source_manager_v1_interface.name))
        out_src_mgr = wl_registry_bind(r, name, &ext_output_image_capture_source_manager_v1_interface, 1);
    else if (!strcmp(iface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name))
        tl_src_mgr = wl_registry_bind(r, name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
    else if (!strcmp(iface, ext_foreign_toplevel_list_v1_interface.name)) {
        tl_list = wl_registry_bind(r, name, &ext_foreign_toplevel_list_v1_interface, 1);
        ext_foreign_toplevel_list_v1_add_listener(tl_list, &list_l, NULL);
    }
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, global_remove};

// ---- a session ----
static uint32_t buf_w, buf_h, shm_fmt = UINT32_MAX;
static int constraints_done, session_stopped;
static void s_size(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t w, uint32_t h) { buf_w = w, buf_h = h; }
static void s_shm(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t f) {
    if (shm_fmt == UINT32_MAX) shm_fmt = f;
}
static void s_dev(void *d, struct ext_image_copy_capture_session_v1 *s, struct wl_array *a) {}
static void s_dmabuf(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t f, struct wl_array *m) {}
static void s_done(void *d, struct ext_image_copy_capture_session_v1 *s) { constraints_done = 1; }
static void s_stopped(void *d, struct ext_image_copy_capture_session_v1 *s) { session_stopped = 1; }
static const struct ext_image_copy_capture_session_v1_listener s_l = {s_size, s_shm, s_dev, s_dmabuf, s_done, s_stopped};

static int frame_state;  // 0 waiting, 1 ready, 2 failed
static uint32_t fail_reason;
static void f_transform(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t t) {}
static void f_damage(void *d, struct ext_image_copy_capture_frame_v1 *f, int32_t x, int32_t y, int32_t w, int32_t h) {}
static void f_time(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t a, uint32_t b, uint32_t c) {}
static void f_ready(void *d, struct ext_image_copy_capture_frame_v1 *f) { frame_state = 1; }
static void f_failed(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t r) { frame_state = 2, fail_reason = r; }
static const struct ext_image_copy_capture_frame_v1_listener f_l = {f_transform, f_damage, f_time, f_ready, f_failed};

static int capture(struct wl_display *dpy, struct ext_image_capture_source_v1 *src, const char *out, int frames) {
    struct ext_image_copy_capture_session_v1 *s = ext_image_copy_capture_manager_v1_create_session(copy_mgr, src, 0);
    ext_image_copy_capture_session_v1_add_listener(s, &s_l, NULL);
    while (!constraints_done && !session_stopped)
        if (wl_display_dispatch(dpy) < 0) return 1;
    if (session_stopped) return printf("stopped\n"), 1;
    int ok = 1;
    for (int i = 0; i < frames; ++i) {
        constraints_done = 0;
        const uint32_t w = buf_w, h = buf_h, stride = w * 4, size = stride * h;
        int fd = memfd_create("probe", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, size) != 0) return 1;
        uint8_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
        struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, (int32_t)w, (int32_t)h, (int32_t)stride, shm_fmt);
        struct ext_image_copy_capture_frame_v1 *f = ext_image_copy_capture_session_v1_create_frame(s);
        ext_image_copy_capture_frame_v1_add_listener(f, &f_l, NULL);
        ext_image_copy_capture_frame_v1_attach_buffer(f, b);
        ext_image_copy_capture_frame_v1_damage_buffer(f, 0, 0, (int32_t)w, (int32_t)h);
        ext_image_copy_capture_frame_v1_capture(f);
        frame_state = 0;
        while (frame_state == 0)
            if (wl_display_dispatch(dpy) < 0) return 1;
        if (frame_state == 1) {
            const uint8_t *c = px + (h / 2) * stride + (w / 2) * 4;
            int gray = 1;  // every sampled pixel the blank gray (0.5: 0x7f or 0x80)
            for (uint32_t y = 0; y < h; y += h / 8 + 1)
                for (uint32_t x = 0; x < w; x += w / 8 + 1) {
                    const uint8_t *p = px + y * stride + x * 4;
                    for (int k = 0; k < 3; ++k)
                        if (p[k] != 0x7f && p[k] != 0x80) gray = 0;
                }
            printf("ready %ux%u center=%02x%02x%02x gray=%d\n", w, h, c[0], c[1], c[2], gray);
            if (i == frames - 1 && out) {
                FILE *o = fopen(out, "wb");
                if (o) {
                    fprintf(o, "P6\n%u %u\n255\n", w, h);
                    for (uint32_t y = 0; y < h; ++y)
                        for (uint32_t x = 0; x < w; ++x) fwrite(px + y * stride + x * 4, 1, 3, o);  // ABGR8888 little-endian: R,G,B first
                    fclose(o);
                }
            }
        } else {
            printf("failed %u\n", fail_reason);
            ok = 0;
            if (fail_reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS) {
                while (!constraints_done && !session_stopped) wl_display_dispatch(dpy);  // new size: go again
                ok = 1, --i;
                if (session_stopped) return printf("stopped\n"), 1;
            } else if (fail_reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED) {
                break;
            }
        }
        fflush(stdout);
        ext_image_copy_capture_frame_v1_destroy(f);
        wl_buffer_destroy(b);
        wl_shm_pool_destroy(pool);
        munmap(px, size);
        close(fd);
    }
    return ok ? 0 : 1;
}

// As xdpw: the picker as a child, the labels on its stdin, one line back.
static int run_picker(const char *cmd, char *picked, size_t cap) {
    int in[2], out[2];
    if (pipe(in) || pipe(out)) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in[0], 0), dup2(out[1], 1);
        close(in[1]), close(out[0]);
        execl("/bin/sh", "/bin/sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(in[0]), close(out[1]);
    FILE *w = fdopen(in[1], "w");
    fprintf(w, "Monitor: %s %s\n", output_name, output_desc);
    for (int i = 0; i < ntls; ++i) fprintf(w, "Window: %s (%s)\n", tls[i].title, tls[i].ident);
    fclose(w);
    FILE *r = fdopen(out[0], "r");
    picked[0] = 0;
    if (!fgets(picked, (int)cap, r)) picked[0] = 0;
    fclose(r);
    int st = 0;
    waitpid(pid, &st, 0);
    picked[strcspn(picked, "\n")] = 0;
    return picked[0] ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "usage: see the top of image_capture_probe.c\n"), 2;
    const char *mode = argv[1];
    list_globals = !strcmp(mode, "globals");
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 2;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    wl_display_roundtrip(dpy);
    wl_display_roundtrip(dpy);
    if (list_globals) return 0;
    if (!strcmp(mode, "list")) {
        for (int i = 0; i < ntls; ++i) printf("%s\t%s\n", tls[i].app_id, tls[i].title);
        return 0;
    }
    if (!copy_mgr || !out_src_mgr || !tl_src_mgr || !shm || !output) return printf("missing globals\n"), 2;

    struct ext_image_capture_source_v1 *src = NULL;
    const char *out = NULL;
    int frames = 1;
    if (!strcmp(mode, "output") && argc >= 3) {
        out = argv[2];
        if (argc >= 4) frames = atoi(argv[3]);
        src = ext_output_image_capture_source_manager_v1_create_source(out_src_mgr, output);
    } else if (!strcmp(mode, "window") && argc >= 4) {
        out = argv[3];
        if (argc >= 5) frames = atoi(argv[4]);
        for (int i = 0; i < ntls; ++i)
            if (!strcmp(tls[i].app_id, argv[2])) src = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(tl_src_mgr, tls[i].h);
        if (!src) return printf("no window %s\n", argv[2]), 1;
    } else if (!strcmp(mode, "pick") && argc >= 4) {
        out = argv[3];
        if (argc >= 5) frames = atoi(argv[4]);
        char picked[512];
        if (run_picker(argv[2], picked, sizeof picked) != 0) return printf("cancelled\n"), 1;
        printf("picked %s\n", picked);
        fflush(stdout);
        if (!strncmp(picked, "Monitor: ", 9)) src = ext_output_image_capture_source_manager_v1_create_source(out_src_mgr, output);
        for (int i = 0; i < ntls && !src; ++i) {
            char label[512];
            snprintf(label, sizeof label, "Window: %s (%s)", tls[i].title, tls[i].ident);
            if (!strcmp(label, picked)) src = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(tl_src_mgr, tls[i].h);
        }
        if (!src) return printf("unknown pick\n"), 1;
    } else {
        return fprintf(stderr, "usage: see the top of image_capture_probe.c\n"), 2;
    }
    return capture(dpy, src, out, frames);
}
