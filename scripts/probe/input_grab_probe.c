// An input method that grabs the keyboard, and a locker, for scripts/probe/input_grab.sh.
//   input_grab_probe grab    says whether the input method and virtual keyboard globals are
//                            there, grabs, prints each key pressed; SIGUSR1: lets go, grabs again
//   input_grab_probe type K N  taps key K (evdev) on a virtual keyboard, N times, 0.2 s apart
//   input_grab_probe lock S  locks the session (ext-session-lock, nothing drawn) for S seconds
#define _GNU_SOURCE  // memfd_create
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-session-lock-v1.h"
#include "input-method-unstable-v2.h"
#include "virtual-keyboard-unstable-v1.h"

static struct wl_seat *seat;
static struct zwp_input_method_manager_v2 *ims;
static struct ext_session_lock_manager_v1 *locks;
static int vkbd;
static struct zwp_virtual_keyboard_manager_v1 *vkbds;
static volatile sig_atomic_t again;

static void on_global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
    (void)d, (void)v;
    if (!strcmp(i, wl_seat_interface.name)) seat = wl_registry_bind(r, n, &wl_seat_interface, 1);
    if (!strcmp(i, zwp_input_method_manager_v2_interface.name))
        ims = wl_registry_bind(r, n, &zwp_input_method_manager_v2_interface, 1);
    if (!strcmp(i, ext_session_lock_manager_v1_interface.name))
        locks = wl_registry_bind(r, n, &ext_session_lock_manager_v1_interface, 1);
    if (!strcmp(i, zwp_virtual_keyboard_manager_v1_interface.name)) vkbd = 1, vkbds = wl_registry_bind(r, n, &zwp_virtual_keyboard_manager_v1_interface, 1);
}
static void on_gone(void *d, struct wl_registry *r, uint32_t n) { (void)d, (void)r, (void)n; }
static const struct wl_registry_listener registry = {on_global, on_gone};

static void keymap(void *d, struct zwp_input_method_keyboard_grab_v2 *k, uint32_t f, int fd, uint32_t s) {
    (void)d, (void)k, (void)f, (void)s;
    close(fd);
}
static void key(void *d, struct zwp_input_method_keyboard_grab_v2 *k, uint32_t s, uint32_t t, uint32_t c, uint32_t st) {
    (void)d, (void)k, (void)s, (void)t;
    if (st) printf("key %u\n", c);
}
static void mods(void *d, struct zwp_input_method_keyboard_grab_v2 *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) {
    (void)d, (void)k, (void)s, (void)a, (void)b, (void)c, (void)g;
}
static void repeat(void *d, struct zwp_input_method_keyboard_grab_v2 *k, int32_t r, int32_t w) { (void)d, (void)k, (void)r, (void)w; }
static const struct zwp_input_method_keyboard_grab_v2_listener keys = {keymap, key, mods, repeat};

static void locked(void *d, struct ext_session_lock_v1 *l) { (void)d, (void)l, puts("locked"); }
static void finished(void *d, struct ext_session_lock_v1 *l) { (void)d, (void)l, puts("lock refused"), exit(1); }
static const struct ext_session_lock_v1_listener lock_events = {locked, finished};

static void on_usr1(int s) { (void)s, again = 1; }

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy || argc < 2) return 1;
    wl_registry_add_listener(wl_display_get_registry(dpy), &registry, NULL);
    wl_display_roundtrip(dpy);

    if (!strcmp(argv[1], "lock")) {
        if (!locks) return puts("no session lock"), 1;
        struct ext_session_lock_v1 *l = ext_session_lock_manager_v1_lock(locks);
        ext_session_lock_v1_add_listener(l, &lock_events, NULL);
        wl_display_roundtrip(dpy);
        for (int i = 10 * (argc > 2 ? atoi(argv[2]) : 3); i > 0; i--) {  // "locked" comes once it covers the screen
            wl_display_roundtrip(dpy);
            usleep(100000);
        }
        ext_session_lock_v1_unlock_and_destroy(l);
        wl_display_roundtrip(dpy);
        puts("unlocked");
        return 0;
    }

    if (!strcmp(argv[1], "type")) {
        if (!vkbds || !seat || argc < 4) return puts("no virtual keyboard"), 2;
        static const char map[] = "xkb_keymap { xkb_keycodes { include \"evdev+aliases(qwerty)\" }; xkb_types { include \"complete\" };"
                                  " xkb_compat { include \"complete\" }; xkb_symbols { include \"pc+us+inet(evdev)\" }; };";
        const int fd = memfd_create("keymap", MFD_CLOEXEC);
        if (fd < 0 || write(fd, map, sizeof map) != sizeof map) return 1;
        struct zwp_virtual_keyboard_v1 *k = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(vkbds, seat);
        zwp_virtual_keyboard_v1_keymap(k, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, sizeof map);
        for (int i = 0; i < atoi(argv[3]); i++) {
            zwp_virtual_keyboard_v1_key(k, 0, atoi(argv[2]), 1);
            zwp_virtual_keyboard_v1_key(k, 0, atoi(argv[2]), 0);
            if (wl_display_roundtrip(dpy) < 0) return 3;
            usleep(200000);
        }
        puts("typed");
        return 0;
    }

    printf("input method %s, virtual keyboard %s\n", ims ? "visible" : "hidden", vkbd ? "visible" : "hidden");
    if (!ims || !seat) return 2;
    struct sigaction sa = {.sa_handler = on_usr1};
    sigaction(SIGUSR1, &sa, NULL);
    struct zwp_input_method_v2 *im = zwp_input_method_manager_v2_get_input_method(ims, seat);
    struct zwp_input_method_keyboard_grab_v2 *grab = NULL;
    for (;;) {
        if (grab) zwp_input_method_keyboard_grab_v2_release(grab);
        grab = zwp_input_method_v2_grab_keyboard(im);
        zwp_input_method_keyboard_grab_v2_add_listener(grab, &keys, NULL);
        wl_display_roundtrip(dpy);
        puts("grab asked");
        // libwayland's own dispatch sleeps through signals.
        for (again = 0; !again;) {
            struct pollfd p = {wl_display_get_fd(dpy), POLLIN, 0};
            wl_display_flush(dpy);
            if (poll(&p, 1, 100) > 0 && wl_display_dispatch(dpy) < 0) return 3;
        }
    }
}
