// A client of zmyshell_apps_v1 (protocols/myshell-apps-v1.xml): the session's own apps.
//   apps_probe list                 prints each app (app <id> | <name> | <comment> | <icon>), then "done"
//   apps_probe watch SECS           the list, then every change for SECS seconds
//   apps_probe launch ID [ARG...]   asks the session to start the app (the arguments one per line)
// Built by build.sh next to it.
#define _GNU_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wayland-client.h>
#include "myshell-apps-v1.h"

static struct zmyshell_apps_v1 *apps;
static int dones;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    (void)d, (void)v;
    if (!strcmp(iface, "zmyshell_apps_v1")) apps = wl_registry_bind(r, name, &zmyshell_apps_v1_interface, 1);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t name) { (void)d, (void)r, (void)name; }
static const struct wl_registry_listener reg = {global, global_remove};

static void on_app(void *d, struct zmyshell_apps_v1 *a, const char *id, const char *name, const char *comment, const char *icon) {
    (void)d, (void)a;
    printf("app %s | %s | %s | %s\n", id, name, comment, icon);
}
static void on_removed(void *d, struct zmyshell_apps_v1 *a, const char *id) {
    (void)d, (void)a;
    printf("removed %s\n", id);
}
static void on_done(void *d, struct zmyshell_apps_v1 *a) {
    (void)d, (void)a;
    printf("done\n");
    fflush(stdout);
    ++dones;
}
static const struct zmyshell_apps_v1_listener listener = {on_app, on_removed, on_done};

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: apps_probe list | watch SECS | launch ID [ARG...]\n");
        return 2;
    }
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) {
        fprintf(stderr, "no Wayland display\n");
        return 1;
    }
    struct wl_registry *r = wl_display_get_registry(dpy);
    wl_registry_add_listener(r, &reg, NULL);
    wl_display_roundtrip(dpy);
    if (!apps) {
        fprintf(stderr, "no zmyshell_apps_v1\n");
        return 1;
    }
    zmyshell_apps_v1_add_listener(apps, &listener, NULL);
    if (!strcmp(argv[1], "launch") && argc >= 3) {
        char args[4096] = "";
        for (int i = 3; i < argc; ++i) {
            if (i > 3) strncat(args, "\n", sizeof args - strlen(args) - 1);
            strncat(args, argv[i], sizeof args - strlen(args) - 1);
        }
        zmyshell_apps_v1_launch(apps, argv[2], args);
        wl_display_roundtrip(dpy);
        printf("launch sent\n");
    } else {
        wl_display_roundtrip(dpy);
        if (!strcmp(argv[1], "watch") && argc >= 3) {
            const time_t until = time(NULL) + atoi(argv[2]);
            while (time(NULL) < until) {
                wl_display_flush(dpy);
                struct pollfd p = {wl_display_get_fd(dpy), POLLIN, 0};
                if (poll(&p, 1, 200) > 0 && wl_display_dispatch(dpy) < 0) break;
            }
        }
    }
    zmyshell_apps_v1_destroy(apps);
    wl_display_roundtrip(dpy);
    wl_display_disconnect(dpy);
    return 0;
}
