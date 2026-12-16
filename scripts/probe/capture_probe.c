// A stand-in for the shell's privacy monitor: binds
// zmyshell_capture_monitor_v1 (if it's advertised to this process) and
// prints every session, its description and end, and every screenshot,
// for SECONDS. With BLANK=<executable> it asks for that one's captures gray.
//   capture_probe SECONDS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "myshell-capture-monitor-v1.h"

static struct zmyshell_capture_monitor_v1 *mon;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "zmyshell_capture_monitor_v1")) mon = wl_registry_bind(r, name, &zmyshell_capture_monitor_v1_interface, 2);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, global_remove};

static void s_client(void *d, struct zmyshell_capture_session_v1 *s, int32_t pid, const char *exe, const char *app) {
    printf("session client pid %d exe %s app '%s'\n", pid, exe, app);
}
static void s_source(void *d, struct zmyshell_capture_session_v1 *s, uint32_t type, const char *name, uint32_t win) {
    printf("session source %u %s %u\n", type, name, win);
}
static void s_protocol(void *d, struct zmyshell_capture_session_v1 *s, uint32_t p) { printf("session protocol %u\n", p); }
static void s_cursor(void *d, struct zmyshell_capture_session_v1 *s) { printf("session cursor\n"); }
static void s_done(void *d, struct zmyshell_capture_session_v1 *s) { printf("session done\n"); fflush(stdout); }
static void s_stopped(void *d, struct zmyshell_capture_session_v1 *s) { printf("session stopped\n"); fflush(stdout); }
static void s_blanked(void *d, struct zmyshell_capture_session_v1 *s, uint32_t b) { printf("session blanked %u\n", b); }
static const struct zmyshell_capture_session_v1_listener s_l = {s_client, s_source, s_protocol, s_cursor, s_done, s_stopped, s_blanked};

static void m_session(void *d, struct zmyshell_capture_monitor_v1 *m, struct zmyshell_capture_session_v1 *s) {
    printf("session\n");
    zmyshell_capture_session_v1_add_listener(s, &s_l, NULL);
}
static void m_screenshot(void *d, struct zmyshell_capture_monitor_v1 *m, int32_t pid, const char *exe, const char *app, uint32_t type,
                         const char *name, uint32_t win, uint32_t proto) {
    printf("screenshot pid %d exe %s source %s\n", pid, exe, name);
    fflush(stdout);
}
static const struct zmyshell_capture_monitor_v1_listener m_l = {m_session, m_screenshot};

int main(int argc, char **argv) {
    double secs = argc > 1 ? atof(argv[1]) : 5;
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    printf("monitor %s\n", mon ? "advertised" : "not advertised");
    fflush(stdout);
    if (!mon) return 0;
    zmyshell_capture_monitor_v1_add_listener(mon, &m_l, NULL);
    const char *blank = getenv("BLANK");
    if (blank && *blank) zmyshell_capture_monitor_v1_set_blank(mon, blank, 1);
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        wl_display_roundtrip(dpy);
        usleep(50000);
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec - t0.tv_sec + (t.tv_nsec - t0.tv_nsec) / 1e9 > secs) break;
    }
    return 0;
}
