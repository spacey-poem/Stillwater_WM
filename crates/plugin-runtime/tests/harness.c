/*
 * The runtime's end-to-end test, written as a host would use swr.h: it loads the test plugin
 * (guest/), drives every export, answers every import through callbacks that record what they
 * were asked, and checks permissions, storage confinement, reloads, and the failure paths
 * (deadline, crash, memory). Run by run.sh:  harness <guest.wasm> <scratch dir>
 */
#define _POSIX_C_SOURCE 200809L
#include "stillwater/swr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <dirent.h>

static int failures = 0;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            failures++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);   \
            fprintf(stderr, __VA_ARGS__);                                      \
            fprintf(stderr, "\n");                                             \
        }                                                                      \
    } while (0)

/* ---- what the callbacks saw ---- */
static char logbuf[1 << 16];
static size_t loglen = 0;
static struct {
    int rects, paths, path_cmds, texts, icons, buttons, glass, images_made, images_drawn, images_dropped;
    int invalidated, frames_requested, wm_actions, last_action, opened_urls, settings_set;
    uint64_t last_window, last_arg, invalidated_cookie, image_cookie;
    char last_text[256];
    /* the app world */
    int text_areas, moves, quits;
    uint64_t moved_cookie;
    char last_area_text[256], opened[256];
} seen;

static swr_str S(const char *s) { swr_str r = {s, strlen(s)}; return r; }
struct pal_seen;
static void pal_each(void *ud, const swr_palette_entry *e) {
    int **seen = (int **)ud; /* rows, child, query */
    ++*seen[0];
    if (e->parent.len == 4 && memcmp(e->parent.ptr, "open", 4) == 0 && e->id.len == 5) *seen[1] = 1;
    if (e->query && e->detail.len > 0) *seen[2] = 1;
}

static int logged(const char *needle) { return strstr(logbuf, needle) != NULL; }
static void log_clear(void) { loglen = 0; logbuf[0] = 0; }

static void cb_log(void *ctx, uint32_t sev, swr_str m) {
    (void)ctx;
    (void)sev;
    if (loglen + m.len + 2 < sizeof logbuf) {
        memcpy(logbuf + loglen, m.ptr, m.len);
        loglen += m.len;
        logbuf[loglen++] = '\n';
        logbuf[loglen] = 0;
    }
}
static uint32_t cb_timer_start(void *ctx, uint32_t ms, int32_t rep) { (void)ctx; (void)ms; (void)rep; return 7; }
static int32_t cb_open_url(void *ctx, swr_str url, swr_out *err) { (void)ctx; (void)url; (void)err; seen.opened_urls++; return 0; }
static int32_t cb_settings_get(void *ctx, swr_str key, swr_out *out) {
    (void)ctx;
    if (key.len == 7 && memcmp(key.ptr, "minutes", 7) == 0) {
        swr_value v = {0};
        v.kind = SWR_VALUE_INTEGER;
        v.integer = 25;
        swr_out_value(out, &v);
        return 1;
    }
    return 0;
}
static int32_t cb_settings_set(void *ctx, swr_str key, const swr_value *v, swr_out *err) {
    (void)ctx;
    (void)v;
    if (key.len == 7 && memcmp(key.ptr, "minutes", 7) == 0) {
        seen.settings_set++;
        return 0;
    }
    swr_out_str(err, S("undeclared key"));
    return 1;
}
static void cb_wm_windows(void *ctx, swr_out *out) {
    (void)ctx;
    swr_window w = {0};
    w.id = 41;
    w.app_id = S("org.example.a");
    w.title = S("A");
    swr_out_window(out, &w);
    w.id = 42;
    w.title = S("B");
    w.state = SWR_WIN_FOCUSED;
    swr_out_window(out, &w);
}
static int32_t cb_wm_focused(void *ctx, uint64_t *w) { (void)ctx; *w = 42; return 1; }
static uint32_t cb_wm_action(void *ctx, uint32_t action, uint64_t window, uint64_t arg) {
    (void)ctx;
    seen.wm_actions++;
    seen.last_action = (int)action;
    seen.last_window = window;
    seen.last_arg = arg;
    return window == 42 ? SWR_WM_OK : SWR_WM_NO_SUCH_WINDOW;
}
static uint32_t cb_notify_send(void *ctx, swr_str t, swr_str b, swr_str icon) { (void)ctx; (void)t; (void)b; (void)icon; return 9; }
static swr_extent cb_extent(void *ctx, swr_cookie c) { (void)ctx; (void)c; swr_extent e = {200, 100}; return e; }
static void cb_invalidate(void *ctx, swr_cookie s) { (void)ctx; seen.invalidated++; seen.invalidated_cookie = s; }
static void cb_request_frame(void *ctx, swr_cookie s) { (void)ctx; (void)s; seen.frames_requested++; }
static void cb_rect(void *ctx, swr_cookie c, swr_rect r, swr_radii k, swr_paint p) { (void)ctx; (void)c; (void)r; (void)k; (void)p; seen.rects++; }
static void cb_path(void *ctx, swr_cookie c, const swr_path_cmd *cmds, size_t n, swr_paint p) {
    (void)ctx; (void)c; (void)p;
    seen.paths++;
    seen.path_cmds = (int)n;
    if (n >= 3) CHECK(cmds[2].verb == SWR_PATH_CUBIC && cmds[2].p[2].x == 5.0f, "path cmd 2 is the cubic");
}
static void cb_text(void *ctx, swr_cookie c, swr_str s, swr_point at, const swr_text_style *st) {
    (void)ctx; (void)c; (void)at;
    seen.texts++;
    size_t n = s.len < sizeof seen.last_text - 1 ? s.len : sizeof seen.last_text - 1;
    memcpy(seen.last_text, s.ptr, n);
    seen.last_text[n] = 0;
    CHECK(st->size == 14.0f && st->weight == SWR_WEIGHT_MEDIUM, "text style crosses intact");
}
static void cb_icon(void *ctx, swr_cookie c, swr_str n, swr_rect r, int32_t ht, swr_color t) { (void)ctx; (void)c; (void)n; (void)r; (void)ht; (void)t; seen.icons++; }
static void cb_glass(void *ctx, swr_cookie c, swr_rect r, swr_radii k) { (void)ctx; (void)c; (void)r; (void)k; seen.glass++; }
static swr_extent cb_measure(void *ctx, swr_str s, const swr_text_style *st) { (void)ctx; (void)st; swr_extent e = {(float)s.len * 7, 14}; return e; }
static swr_cookie cb_image_rgba(void *ctx, uint32_t w, uint32_t h, swr_bytes px, swr_out *err) {
    (void)ctx; (void)err;
    CHECK(w == 1 && h == 1 && px.len == 4 && px.ptr[0] == 255, "rgba pixels cross intact");
    seen.images_made++;
    return seen.image_cookie = 500;
}
static void cb_image(void *ctx, swr_cookie c, swr_cookie img, swr_rect r, swr_radii k) { (void)ctx; (void)c; (void)r; (void)k; CHECK(img == 500, "image cookie"); seen.images_drawn++; }
static void cb_image_drop(void *ctx, swr_cookie img) { (void)ctx; CHECK(img == 500, "dropped cookie"); seen.images_dropped++; }
static void cb_button(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str label, swr_str icon, uint32_t e) {
    (void)ctx; (void)c; (void)r; (void)label; (void)e;
    CHECK(icon.ptr == NULL, "absent optional string is NULL");
    CHECK(id.len == 2 && memcmp(id.ptr, "go", 2) == 0, "button id");
    seen.buttons++;
}

static void cb_text_area(void *ctx, swr_cookie c, swr_str id, swr_rect r, swr_str text, swr_str ph) {
    (void)ctx; (void)c; (void)r; (void)ph;
    seen.text_areas++;
    snprintf(seen.last_area_text, sizeof seen.last_area_text, "%.*s=%.*s", (int)id.len, id.ptr, (int)text.len, text.ptr);
}
static void cb_begin_move(void *ctx, swr_cookie s) { (void)ctx; seen.moves++; seen.moved_cookie = s; }
/* Records the window to make after the call returns (the plugin can't be re-entered). */
static int32_t cb_open_window(void *ctx, swr_str id, swr_out *err) {
    (void)ctx;
    if (id.len == 4 && memcmp(id.ptr, "main", 4) == 0) {
        snprintf(seen.opened, sizeof seen.opened, "%.*s", (int)id.len, id.ptr);
        return 0;
    }
    swr_out_str(err, S("no such window"));
    return 1;
}
static int32_t cb_storage_key(void *ctx, uint8_t *out) {
    (void)ctx;
    static const uint8_t key[32] = {
        0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
        0x98, 0xa9, 0xba, 0xcb, 0xdc, 0xed, 0xfe, 0x0f,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
        0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00,
    };
    memcpy(out, key, sizeof key);
    return 1;
}
static void cb_quit(void *ctx) { (void)ctx; seen.quits++; }

static swr_host make_host(void) {
    swr_host h;
    memset(&h, 0, sizeof h);
    h.struct_size = sizeof h;
    h.log = cb_log;
    h.timer_start = cb_timer_start;
    h.open_url = cb_open_url;
    h.settings_get = cb_settings_get;
    h.settings_set = cb_settings_set;
    h.wm_windows = cb_wm_windows;
    h.wm_focused = cb_wm_focused;
    h.wm_action = cb_wm_action;
    h.notify_send = cb_notify_send;
    h.surface_extent = cb_extent;
    h.surface_invalidate = cb_invalidate;
    h.surface_request_frame = cb_request_frame;
    h.canvas_extent = cb_extent;
    h.canvas_rect = cb_rect;
    h.canvas_path = cb_path;
    h.canvas_text = cb_text;
    h.canvas_icon = cb_icon;
    h.canvas_glass = cb_glass;
    h.canvas_image = cb_image;
    h.measure_text = cb_measure;
    h.image_from_rgba = cb_image_rgba;
    h.image_drop = cb_image_drop;
    h.control_button = cb_button;
    h.control_text_area = cb_text_area;
    h.surface_begin_move = cb_begin_move;
    h.app_open_window = cb_open_window;
    h.app_quit = cb_quit;
    h.storage_key = cb_storage_key;
    /* deliberately left NULL: launch_app, wm_add_rule, theme_*, canvas_save, ... */
    return h;
}

static char app_wasm[4096];
static char wasm[4096], dir[4096], data_dir[4200], assets_dir[4200];

static swr_plugin *load(uint32_t world, uint32_t perms, char **why) {
    swr_plugin_config c;
    memset(&c, 0, sizeof c);
    c.struct_size = sizeof c;
    c.id = S("dev.test.guest");
    c.world = world;
    c.wasm_path = S(wasm);
    c.data_dir = S(data_dir);
    c.assets_dir = S(assets_dir);
    c.permissions = perms;
    c.storage_mib = 1;
    swr_host h = make_host();
    swr_buf err = {0};
    swr_plugin *p = swr_plugin_load(&c, &h, NULL, &err);
    if (why) *why = err.ptr ? strdup(err.ptr) : NULL;
    swr_buf_free(&err);
    return p;
}

/* run-command: the status, and the result or error text in out (static). */
static char cmdout[4096];
static swr_status cmd(swr_plugin *p, const char *id, const char *arg) {
    swr_str a = S(arg ? arg : "");
    swr_buf out = {0};
    swr_status s = swr_plugin_run_command(p, S(id), &a, arg ? 1 : 0, &out);
    snprintf(cmdout, sizeof cmdout, "%s", out.ptr ? out.ptr : "");
    swr_buf_free(&out);
    return s;
}

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int count_files(const char *path) {
    DIR *d = opendir(path);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) if (e->d_name[0] != '.') n++;
    closedir(d);
    return n;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: harness <guest.wasm> <assets dir> <scratch dir> [app.wasm]\n");
        return 2;
    }
    if (argc > 4) snprintf(app_wasm, sizeof app_wasm, "%s", argv[4]);
    snprintf(wasm, sizeof wasm, "%s", argv[1]);
    snprintf(assets_dir, sizeof assets_dir, "%s", argv[2]);
    snprintf(dir, sizeof dir, "%s", argv[3]);
    snprintf(data_dir, sizeof data_dir, "%s/data", dir);

    const uint32_t perms = SWR_PERM_WM_READ | SWR_PERM_WM_MANAGE | SWR_PERM_NOTIFY; /* no rules, no launch */
    char *why = NULL;
    double t0 = now_ms();
    swr_plugin *p = load(SWR_WORLD_SHELL, perms, &why);
    double cold = now_ms() - t0;
    CHECK(p != NULL, "load: %s", why ? why : "?");
    if (!p) return 1;

    /* ---- plugin ---- */
    swr_buf err = {0};
    CHECK(swr_plugin_init(p, NULL, &err) == SWR_OK, "init");
    swr_buf_free(&err);
    CHECK(logged("init\n"), "init ran");
    CHECK(logged("minutes=25"), "settings.get reached the host");
    CHECK(logged("timer=7"), "timer-start returned the host's id");
    CHECK(logged("windows=2"), "wm.windows came through swr_out_window");

    swr_bytes fail = {(const uint8_t *)"fail", 4};
    CHECK(swr_plugin_init(p, &fail, &err) == SWR_ERR, "init error is SWR_ERR");
    CHECK(err.ptr && strcmp(err.ptr, "asked to fail") == 0, "init error text: %s", err.ptr ? err.ptr : "");
    swr_buf_free(&err);

    swr_buf st = {0};
    CHECK(swr_plugin_stash(p, &st) == SWR_OK && st.ptr && strcmp(st.ptr, "stash-v1") == 0, "stash");
    swr_buf_free(&st);

    CHECK(swr_plugin_timer(p, 7) == SWR_OK && logged("tick 7"), "timer");
    swr_value v = {0};
    v.kind = SWR_VALUE_TEXT;
    v.text = S("hello");
    CHECK(swr_plugin_setting_changed(p, S("label"), &v) == SWR_OK && logged("setting label=") && logged("\"hello\""), "setting-changed");

    /* ---- commands, imports and permissions ---- */
    swr_str two[2] = {S("a"), S("b")};
    swr_buf out = {0};
    CHECK(swr_plugin_run_command(p, S("echo"), two, 2, &out) == SWR_OK && strcmp(out.ptr, "a b") == 0, "echo");
    swr_buf_free(&out);
    CHECK(cmd(p, "fail", NULL) == SWR_ERR && strcmp(cmdout, "command failed") == 0, "command error");
    CHECK(cmd(p, "float", "42") == SWR_OK && strcmp(cmdout, "floated") == 0, "float: %s", cmdout);
    CHECK(seen.last_action == SWR_WM_SET_FLOATING && seen.last_window == 42 && seen.last_arg == 1, "wm_action args");
    CHECK(cmd(p, "float", "7") == SWR_ERR && strstr(cmdout, "no-such-window"), "wm error: %s", cmdout);
    CHECK(cmd(p, "focused", NULL) == SWR_OK && strcmp(cmdout, "Some(42)") == 0, "focused: %s", cmdout);
    CHECK(cmd(p, "rule", NULL) == SWR_ERR && strstr(cmdout, "not-allowed"), "rules need wm.rules: %s", cmdout);
    CHECK(cmd(p, "launch", "org.gnome.Calculator") == SWR_ERR && strstr(cmdout, "not allowed"), "launch needs launch: %s", cmdout);
    CHECK(cmd(p, "url", "file:///etc/passwd") == SWR_ERR && seen.opened_urls == 0, "file: URLs refused");
    CHECK(cmd(p, "url", "https://example.com") == SWR_OK && seen.opened_urls == 1, "https URL opened");
    CHECK(cmd(p, "notify", NULL) == SWR_OK && strcmp(cmdout, "notified 9") == 0, "notify: %s", cmdout);
    CHECK(cmd(p, "storage", NULL) == SWR_OK && strcmp(cmdout, "value [\"a/../../b\"] true") == 0, "storage: %s", cmdout);
    {
        char sdir[4300];
        snprintf(sdir, sizeof sdir, "%s/storage", data_dir);
        struct stat sb;
        CHECK(stat(sdir, &sb) == 0 && (sb.st_mode & 0777) == 0700, "storage folder is 0700");
        CHECK(count_files(data_dir) == 1, "nothing written outside storage/ (found %d entries)", count_files(data_dir));
        /* Write a persistent entry through WASM and verify on disk: 0600, SWKV1\0, no plaintext. */
        CHECK(cmd(p, "storage-keep", NULL) == SWR_OK && strcmp(cmdout, "kept") == 0, "storage-keep: %s", cmdout);
        DIR *sd = opendir(sdir);
        struct dirent *de;
        int checked = 0;
        while (sd && (de = readdir(sd))) {
            if (de->d_name[0] == '.') continue;
            char fpath[4600];
            snprintf(fpath, sizeof fpath, "%s/%s", sdir, de->d_name);
            CHECK(stat(fpath, &sb) == 0 && (sb.st_mode & 0777) == 0600, "storage entry is 0600");
            FILE *fp = fopen(fpath, "rb");
            unsigned char buf[256] = {0};
            size_t n = fp ? fread(buf, 1, sizeof buf, fp) : 0;
            if (fp) fclose(fp);
            CHECK(n >= 34 && memcmp(buf, "SWKV1\0", 6) == 0, "storage entry has SWKV1 magic");
            int found_plain = 0;
            for (size_t i = 0; i + 18 <= n; i++)
                if (memcmp(buf + i, "plain-secret-value", 18) == 0) found_plain = 1;
            CHECK(!found_plain, "storage entry does not contain plaintext");
            checked++;
        }
        if (sd) closedir(sd);
        CHECK(checked == 1, "expected 1 encrypted storage entry (found %d)", checked);
    }
    CHECK(cmd(p, "quota", NULL) == SWR_ERR && strstr(cmdout, "quota"), "quota enforced: %s", cmdout);
    CHECK(cmd(p, "asset", NULL) == SWR_OK && strcmp(cmdout, "62 true") == 0, "assets confined: %s", cmdout);
    CHECK(cmd(p, "set", "minutes") == SWR_OK && seen.settings_set == 1, "settings.set");
    {
        swr_str a[2] = {S("other"), S("1")};
        swr_buf o = {0};
        CHECK(swr_plugin_run_command(p, S("set"), a, 2, &o) == SWR_ERR && strcmp(o.ptr, "undeclared key") == 0, "settings.set refusal text");
        swr_buf_free(&o);
    }
    CHECK(cmd(p, "clock", NULL) == SWR_OK && strcmp(cmdout, "true true") == 0, "wall clock: %s", cmdout);

    /* ---- wm-events ---- */
    swr_window w = {0};
    w.id = 5;
    w.title = S("Editor");
    w.state = SWR_WIN_FLOATING | SWR_WIN_FOCUSED;
    CHECK(swr_wm_window_opened(p, &w) == SWR_OK && logged("opened 5 Editor"), "window-opened");
    CHECK(swr_wm_window_changed(p, &w) == SWR_OK && logged("changed 5 WindowState(FOCUSED | FLOATING)"), "window-changed flags");
    CHECK(swr_wm_window_closed(p, 5) == SWR_OK && logged("closed 5"), "window-closed");
    CHECK(swr_wm_focus_changed(p, 0, 0) == SWR_OK && logged("focus None"), "focus none");
    CHECK(swr_wm_workspace_changed(p, 3) == SWR_OK && logged("workspace 3"), "workspace-changed");

    /* ---- bar widget ---- */
    swr_face face = {0};
    CHECK(swr_bar_widget_face(p, S("w1"), &face) == SWR_OK, "face");
    CHECK(face.icon.ptr && strcmp(face.icon.ptr, "timer") == 0, "face icon");
    CHECK(face.label.ptr && strcmp(face.label.ptr, "w1 25:00") == 0, "face label");
    CHECK(face.badge.ptr == NULL, "face badge none");
    swr_face_free(&face);

    swr_obj pop = 0;
    CHECK(swr_popout_new(p, S("w1"), 100, &pop) == SWR_OK && pop != 0 && logged("popout w1"), "popout");
    CHECK(swr_obj_frame(p, pop, 16) == SWR_OK, "frame");
    CHECK(swr_obj_paint(p, pop, 200) == SWR_OK, "paint");
    CHECK(seen.rects == 1 && seen.paths == 1 && seen.path_cmds == 4 && seen.texts == 1 && seen.icons == 1 && seen.buttons == 1, "paint calls (%d rects %d paths %d cmds %d texts %d icons %d buttons)", seen.rects, seen.paths, seen.path_cmds, seen.texts, seen.icons, seen.buttons);
    CHECK(strcmp(seen.last_text, "Focus 35") == 0, "measure-text went through the host: %s", seen.last_text);
    CHECK(seen.images_made == 1 && seen.images_drawn == 1 && seen.images_dropped == 1, "image made, drawn, dropped");
    swr_control_value cv = {0};
    cv.kind = SWR_CONTROL_CLICKED;
    CHECK(swr_obj_control(p, pop, S("go"), &cv) == SWR_OK && logged("control go ") && logged(" 1\n"), "control");
    CHECK(seen.invalidated == 1 && seen.invalidated_cookie == 100, "surface.invalidate reached cookie 100");
    swr_pointer_event pe = {0};
    pe.kind = SWR_POINTER_PRESS;
    int32_t handled = -1;
    CHECK(swr_obj_pointer(p, pop, &pe, &handled) == SWR_OK && handled == 1, "pointer press handled");
    swr_key_event ke = {0};
    ke.sym = 0xff0d;
    ke.text = S("\r");
    CHECK(swr_obj_key(p, pop, &ke, &handled) == SWR_OK && handled == 1 && logged("key 65293 Some(\"\\r\")"), "key");
    CHECK(swr_obj_drop(p, pop) == SWR_OK && logged("popout dropped"), "popout drop");
    CHECK(swr_obj_paint(p, pop, 200) == SWR_BAD_ARG, "a dropped object is gone");

    /* ---- desktop widget ---- */
    swr_obj card = 0;
    CHECK(swr_card_new(p, S("today"), 3, 300, &card) == SWR_OK && logged("card today 3"), "card");
    CHECK(swr_obj_paint(p, card, 201) == SWR_OK && seen.glass == 1 && strcmp(seen.last_text, "card 3") == 0, "card paint");
    pe.kind = SWR_POINTER_MOTION;
    CHECK(swr_obj_pointer(p, card, &pe, &handled) == SWR_OK && handled == 0 && seen.frames_requested == 1, "card pointer");
    CHECK(swr_obj_key(p, card, &ke, &handled) == SWR_OK && handled == 0, "card ignores keys");

    /* ---- bar style ---- */
    swr_bytes bst = {(const uint8_t *)"s", 1};
    swr_obj bar = 0;
    CHECK(swr_bar_new(p, S("slim"), 400, &bst, &bar) == SWR_OK && logged("bar slim stash=Some(\"s\")"), "bar");
    swr_bar_cell cells[2] = {{1, {"a", 1}, {"A", 1}, 1}, {2, {"b", 1}, {"B", 1}, 0}};
    swr_bar_group group = {10, 1, cells, 2};
    swr_media media = {1, {"Song", 4}, {"Band", 4}};
    swr_bar_state bs;
    memset(&bs, 0, sizeof bs);
    bs.width = 1280;
    bs.height = 24;
    bs.scale = 1.25f;
    bs.groups = &group;
    bs.n_groups = 1;
    bs.media = &media;
    bs.clock = S("14:05");
    CHECK(swr_bar_update(p, bar, &bs) == SWR_OK && logged("bar update groups=1 cells=2 clock=14:05 media=Song"), "bar update");
    CHECK(swr_obj_paint(p, bar, 202) == SWR_OK && strcmp(seen.last_text, "14:05") == 0, "bar paint");
    swr_buf hov = {0};
    CHECK(swr_bar_hovered(p, bar, &hov) == SWR_OK && hov.ptr && strcmp(hov.ptr, "clock") == 0, "hovered");
    swr_buf_free(&hov);
    swr_rect tr = {0};
    int32_t found = 0;
    CHECK(swr_bar_target_rect(p, bar, S("clock"), &tr, &found) == SWR_OK && found && tr.x == 100 && tr.w == 60, "target-rect");
    CHECK(swr_bar_target_rect(p, bar, S("media"), &tr, &found) == SWR_OK && !found, "target-rect none");
    swr_buf bstash = {0};
    CHECK(swr_bar_stash(p, bar, &bstash) == SWR_OK && strcmp(bstash.ptr, "bar-stash") == 0, "bar stash");
    swr_buf_free(&bstash);
    CHECK(swr_bar_update(p, card, &bs) == SWR_BAD_ARG, "bar calls refuse other objects");
    CHECK(swr_page_new(p, S("main"), 1, NULL) == SWR_BAD_ARG && swr_plugin_alive(p), "a settings-ui call on a shell plugin is refused, not a trap");

    swr_plugin_free(p); /* the card and the bar are dropped by free */

    /* ---- a reload: compiled once per process, and nothing compiled goes to disk ---- */
    CHECK(count_files(dir) == 1, "only the data folder was made (found %d)", count_files(dir));
    t0 = now_ms();
    p = load(SWR_WORLD_SHELL, perms, &why);
    double warm = now_ms() - t0;
    CHECK(p != NULL, "reload: %s", why ? why : "?");
    fprintf(stderr, "load: cold %.1f ms, again %.1f ms\n", cold, warm);
    CHECK(warm < cold, "the second load compiles nothing");

    /* ---- compiled ahead, off the caller's thread ---- */
    CHECK(swr_precompile(S(wasm)) == 1, "what is loaded already needs no compiling");
    if (argc > 4) {
        t0 = now_ms();
        CHECK(swr_precompile(S(app_wasm)) == 0, "a new one is in progress");
        double asked = now_ms() - t0;
        CHECK(asked < 10, "asking doesn't wait (%.1f ms)", asked);
        int n = 0;
        while (!swr_precompile(S(app_wasm)) && n++ < 1000) nanosleep(&(struct timespec){0, 5000000}, NULL);
        CHECK(n < 1000, "compiled on its thread");
    }
    CHECK(swr_precompile(S("/nonexistent.wasm")) == 1, "nothing to wait for without a file");

    /* ---- the compile service's folder: refused while this account could write it ---- */
    {
        char own[4300], at[8600];
        snprintf(own, sizeof own, "%s/own", data_dir);
        mkdir(own, 0755);
        FILE *f = fopen(wasm, "rb");
        static uint8_t code[4 << 20];
        size_t len = fread(code, 1, sizeof code, f);
        fclose(f);
        swr_buf name = {0}, out = {0};
        CHECK(swr_compile_name((swr_bytes){code, len}, &name) == SWR_OK && name.len == 70, "a compiled plugin's name");
        CHECK(swr_compile((swr_bytes){code, len}, &out) == SWR_OK && out.len > len, "compiled for the service");
        snprintf(at, sizeof at, "%s/%s", own, name.ptr);
        f = fopen(at, "wb");
        fwrite(out.ptr, 1, out.len, f);
        fclose(f);
        swr_set_compiled_dir(S(own));
        CHECK(!swr_has_compiled(S(wasm)), "a folder of this account's is not trusted");
        swr_buf_free(&name);
        swr_buf_free(&out);
        CHECK(swr_compile((swr_bytes){(const uint8_t *)"not wasm", 8}, &out) == SWR_ERR && out.len, "garbage is refused");
        swr_buf_free(&out);
    }

    /* ---- deadline: an endless loop traps; the plugin is dead after ---- */
    log_clear();
    t0 = now_ms();
    CHECK(cmd(p, "spin", NULL) == SWR_TRAP, "spin traps");
    double spun = now_ms() - t0;
    fprintf(stderr, "spin trapped after %.0f ms (deadline 250)\n", spun);
    CHECK(spun >= 240 && spun < 1000, "trapped near the deadline: %.0f ms", spun);
    CHECK(!swr_plugin_alive(p), "dead after a trap");
    CHECK(cmd(p, "echo", "x") == SWR_DEAD, "calls after a trap are SWR_DEAD");
    swr_buf le = {0};
    swr_plugin_last_error(p, &le);
    CHECK(le.ptr && strstr(le.ptr, "run-command"), "last error names the call: %s", le.ptr ? le.ptr : "");
    swr_buf_free(&le);
    CHECK(logged("trapped, now disabled"), "the trap was logged to the host");
    swr_plugin_free(p);

    /* ---- palette: rows, a pick that asks for an app ---- */
    p = load(SWR_WORLD_SHELL, perms, NULL);
    if (p) {
        CHECK(swr_plugin_init(p, NULL, NULL) == SWR_OK, "palette plugin init");
        int rows = 0, child_ok = 0, query_ok = 0;
        struct pal_seen { int *rows, *child, *query; } seen = {&rows, &child_ok, &query_ok};
        CHECK(swr_palette_entries(p, 50, pal_each, &seen) == SWR_OK && rows == 2 && child_ok && query_ok, "palette entries (%d rows)", rows);
        int open = 0;
        swr_buf app = {0}, args = {0};
        log_clear();
        CHECK(swr_palette_activate(p, 50, S("open"), S("hello"), &open, &app, &args) == SWR_OK && open == 1 && app.ptr &&
                  strcmp(app.ptr, "notes") == 0 && args.len == 11 && memcmp(args.ptr, "find\0hello\0", 11) == 0 && logged("palette open hello"),
              "palette activate asks for an app");
        swr_buf_free(&app);
        swr_buf_free(&args);
        open = 7;
        CHECK(swr_palette_activate(p, 50, S("child"), S(""), &open, NULL, NULL) == SWR_OK && open == 0, "palette activate, nothing asked");
        swr_plugin_free(p);
    }

    /* ---- a crash (out-of-bounds index) ---- */
    p = load(SWR_WORLD_SHELL, perms, NULL);
    CHECK(p && cmd(p, "boom", NULL) == SWR_TRAP && !swr_plugin_alive(p), "crash traps");
    swr_plugin_free(p);

    /* ---- memory: 512 MiB against the 64 MiB cap ---- */
    p = load(SWR_WORLD_SHELL, perms, NULL);
    CHECK(p && cmd(p, "eat", NULL) == SWR_TRAP, "memory cap traps");
    swr_plugin_free(p);

    /* ---- the wrong world is refused at load ---- */
    p = load(SWR_WORLD_SETTINGS_UI, perms, &why);
    CHECK(p == NULL && why && *why, "a shell plugin doesn't load as settings-ui");
    if (why) fprintf(stderr, "(expected) %s\n", why);

    /* ---- a host built against an older, smaller swr_host still loads ---- */
    {
        swr_plugin_config c;
        memset(&c, 0, sizeof c);
        c.struct_size = sizeof c;
        c.id = S("dev.test.old");
        c.wasm_path = S(wasm);
        c.data_dir = S(data_dir);
        swr_host h = make_host();
        h.struct_size = offsetof(swr_host, timer_start); /* only `log` */
        swr_plugin *old = swr_plugin_load(&c, &h, NULL, NULL);
        log_clear();
        CHECK(old && swr_plugin_init(old, NULL, NULL) == SWR_OK && logged("timer=0") && logged("windows=0"), "missing callbacks give neutral answers");
        swr_plugin_free(old);
    }

    /* ---- the standalone world (app.wasm, run by stillwater-app in its own process) ---- */
    if (*app_wasm) {
        swr_plugin_config c;
        memset(&c, 0, sizeof c);
        c.struct_size = sizeof c;
        c.id = S("dev.test.app");
        c.world = SWR_WORLD_STANDALONE;
        c.wasm_path = S(app_wasm);
        char app_data[4300];
        snprintf(app_data, sizeof app_data, "%s/app-data", dir);
        c.data_dir = S(app_data);
        swr_host h = make_host();
        swr_buf e = {0};
        swr_plugin *a = swr_plugin_load(&c, &h, NULL, &e);
        CHECK(a != NULL, "app load: %s", e.ptr ? e.ptr : "?");
        swr_buf_free(&e);
        log_clear();
        CHECK(a && swr_plugin_init(a, NULL, NULL) == SWR_OK && logged("app init note=\"\""), "app init");
        swr_str args[1] = {S("--new")};
        CHECK(swr_app_activate(a, S("pad"), args, 1) == SWR_OK && logged("activate pad [\"--new\"]"), "activate with args");
        CHECK(strcmp(seen.opened, "main") == 0, "open-window reached the host: %s", seen.opened);
        CHECK(logged("open nope: no such window"), "open-window's refusal reached the app");
        swr_obj w = 0;
        CHECK(swr_window_new(a, S("main"), 500, &w) == SWR_OK && w && logged("window main"), "window made after the call");
        CHECK(swr_obj_paint(a, w, 600) == SWR_OK && seen.text_areas == 1 && strcmp(seen.last_area_text, "note=") == 0, "text-area drawn: %s", seen.last_area_text);
        swr_control_value ed = {0};
        ed.kind = SWR_CONTROL_EDITED;
        ed.text = S("hello");
        CHECK(swr_obj_control(a, w, S("note"), &ed) == SWR_OK && logged("main edited note hello"), "edited reached the app");
        CHECK(swr_obj_paint(a, w, 601) == SWR_OK && strcmp(seen.last_area_text, "note=hello") == 0, "the app passes its text back: %s", seen.last_area_text);
        swr_pointer_event press = {0};
        press.kind = SWR_POINTER_PRESS;
        press.pos.x = 50; press.pos.y = 10;
        int32_t hd = 0;
        CHECK(swr_obj_pointer(a, w, &press, &hd) == SWR_OK && hd && seen.moves == 1 && seen.moved_cookie == 500, "a press on the header begins a move");
        swr_key_event esc = {0};
        esc.sym = 0xff1b;
        esc.pressed = 1;
        hd = 1;
        CHECK(swr_obj_key(a, w, &esc, &hd) == SWR_OK && hd == 0, "Escape unhandled (the host may close)");
        int32_t close = 0;
        CHECK(swr_window_close_requested(a, w, &close) == SWR_OK && close == 1, "close-requested agrees");
        ed.text = S("keep");
        swr_obj_control(a, w, S("note"), &ed);
        CHECK(swr_window_close_requested(a, w, &close) == SWR_OK && close == 0, "close-requested can refuse");
        CHECK(swr_obj_drop(a, w) == SWR_OK && logged("window main dropped"), "window dropped");
        CHECK(swr_popout_new(a, S("w1"), 1, NULL) == SWR_BAD_ARG && swr_page_new(a, S("p"), 1, NULL) == SWR_BAD_ARG && swr_plugin_alive(a), "other worlds' calls refused, not traps");
        CHECK(cmd(a, "quit", NULL) == SWR_OK && seen.quits == 1, "app-host.quit reached the host");
        swr_plugin_free(a);
        /* storage carries over: a new process reads the note */
        a = swr_plugin_load(&c, &h, NULL, NULL);
        log_clear();
        CHECK(a && swr_plugin_init(a, NULL, NULL) == SWR_OK && logged("app init note=\"keep\""), "the app's storage survives it");
        swr_plugin_free(a);
        p = load(SWR_WORLD_STANDALONE, perms, &why);
        CHECK(p == NULL && why && *why, "a shell plugin doesn't load as an app");
        CHECK(swr_window_new(NULL, S("main"), 1, NULL) == SWR_BAD_ARG, "no plugin: bad arg");
    } else {
        fprintf(stderr, "(no app.wasm given: the standalone checks are skipped)\n");
    }

    if (argc > 5) { /* a lock screen: no storage folder, nothing it can keep or send */
        swr_plugin_config c = {0};
        c.struct_size = sizeof c;
        c.id = S("dev.example.lock");
        c.world = SWR_WORLD_LOCK;
        c.wasm_path = S(argv[5]);
        swr_host h = make_host();
        swr_buf e = {0};
        swr_plugin *a = swr_plugin_load(&c, &h, NULL, &e);
        CHECK(a != NULL, "lock load without a data folder: %s", e.ptr ? e.ptr : "?");
        swr_buf_free(&e);
        log_clear();
        CHECK(a && swr_plugin_init(a, NULL, NULL) == SWR_OK && logged("lock init refused set=true url=true"), "settings and links refused");
        swr_obj w = 0;
        CHECK(swr_screen_new(a, S("backlit"), 700, &w) == SWR_OK && w && logged("screen backlit"), "a screen");
        CHECK(swr_obj_paint(a, w, 701) == SWR_OK && logged("paint backlit"), "it paints");
        CHECK(swr_window_new(a, S("w"), 1, NULL) == SWR_BAD_ARG && swr_popout_new(a, S("w1"), 1, NULL) == SWR_BAD_ARG && swr_plugin_alive(a), "no windows or popouts");
        CHECK(swr_obj_drop(a, w) == SWR_OK, "screen dropped");
        swr_plugin_free(a);
        c.wasm_path = S(app_wasm);
        CHECK(swr_plugin_load(&c, &h, NULL, NULL) == NULL, "an app doesn't load as a lock screen");
    }

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    fprintf(stderr, "all checks passed\n");
    return 0;
}
