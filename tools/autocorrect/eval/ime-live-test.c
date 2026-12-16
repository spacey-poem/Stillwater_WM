// ime-live-test: end-to-end check of autocorrect inside a real compositor.
//
// Plays a minimal text editor — an xdg toplevel holding a text buffer that
// it reports through text-input-v3, applying whatever the input method
// sends back — and presses keys through zwp_virtual_keyboard_v1, so the
// whole live path is exercised: compositor relay, myshell-autocorrect's
// decisions, its popout's Alt+digit picks, and Backspace undo.
//
// Needs myshell-compositor started with MYSHELL_TEST_VIRTUAL_KEYBOARD=1
// (headless, in a private XDG_RUNTIME_DIR) and myshell-autocorrect
// running against it; see the run line in autocorrect/CMakeLists.txt.
//
//   ime-live-test [SCREENSHOT_CMD]   exit status = failed checks
#define _GNU_SOURCE
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <xkbcommon/xkbcommon.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static struct wl_display *g_display;
static struct wl_compositor *g_compositor;
static struct wl_shm *g_shm;
static struct xdg_wm_base *g_wm;
static struct wl_seat *g_seat;
static struct zwp_text_input_manager_v3 *g_tiManager;
static struct zwp_virtual_keyboard_manager_v1 *g_vkManager;
static struct zwlr_layer_shell_v1 *g_layerShell;

static struct wl_surface *g_surface;
static struct zwp_text_input_v3 *g_ti;
static struct zwp_virtual_keyboard_v1 *g_vk;
static bool g_configured, g_entered;
static uint32_t g_altMask;

// The "document".
static char g_text[4096];
static size_t g_cursor;
// What the input method sent, applied on `done`.
static char g_pendingCommit[512];
static bool g_havePendingCommit;
static uint32_t g_pendingDeleteBefore, g_pendingDeleteAfter;
// Keys the app itself received — a pick or undo must never leak here.
static int g_keysReceived;

static int g_failed;

static void check(bool ok, const char *what) {
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_failed++;
}

static double nowMs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

// Dispatches events for `ms` milliseconds.
static void pump(int ms) {
    double until = nowMs() + ms;
    for (;;) {
        wl_display_flush(g_display);
        double left = until - nowMs();
        if (left <= 0) break;
        struct pollfd pfd = { wl_display_get_fd(g_display), POLLIN, 0 };
        if (poll(&pfd, 1, (int)left) > 0) {
            if (wl_display_dispatch(g_display) < 0) exit(99);
        } else {
            wl_display_dispatch_pending(g_display);
        }
    }
}

// Reports the buffer the way GTK does: whole text, cursor, caret rectangle.
static void sendState(void) {
    zwp_text_input_v3_set_surrounding_text(g_ti, g_text, (int32_t)g_cursor, (int32_t)g_cursor);
    zwp_text_input_v3_set_text_change_cause(g_ti, ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_OTHER);
    zwp_text_input_v3_set_content_type(g_ti, ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE,
                                       ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
    zwp_text_input_v3_set_cursor_rectangle(g_ti, 20 + (int)g_cursor * 7, 40, 1, 18);
    zwp_text_input_v3_commit(g_ti);
}

// The user typing one character.
static void typeChar(char c) {
    memmove(g_text + g_cursor + 1, g_text + g_cursor, strlen(g_text + g_cursor) + 1);
    g_text[g_cursor++] = c;
    sendState();
    pump(c == ' ' || c == '.' ? 150 : 20); // a word just ended: give the IME a moment
}

static void typeText(const char *s) {
    while (*s) typeChar(*s++);
}

// Typing faster than the input method answers: every character's state
// goes out at once, so a correction for the first word arrives computed
// against text that has already changed.
static void typeFast(const char *s) {
    while (*s) {
        memmove(g_text + g_cursor + 1, g_text + g_cursor, strlen(g_text + g_cursor) + 1);
        g_text[g_cursor++] = *s++;
        sendState();
    }
    wl_display_flush(g_display);
}

// --- text-input-v3 --------------------------------------------------------

static void tiEnter(void *d, struct zwp_text_input_v3 *ti, struct wl_surface *s) {
    (void)d; (void)s;
    g_entered = true;
    zwp_text_input_v3_enable(ti);
    sendState();
}
static void tiLeave(void *d, struct zwp_text_input_v3 *ti, struct wl_surface *s) {
    (void)d; (void)s;
    g_entered = false;
    zwp_text_input_v3_disable(ti);
    zwp_text_input_v3_commit(ti);
}
static void tiPreedit(void *d, struct zwp_text_input_v3 *ti, const char *t, int32_t b, int32_t e) {
    (void)d; (void)ti; (void)t; (void)b; (void)e;
}
static void tiCommit(void *d, struct zwp_text_input_v3 *ti, const char *text) {
    (void)d; (void)ti;
    snprintf(g_pendingCommit, sizeof(g_pendingCommit), "%s", text ? text : "");
    g_havePendingCommit = true;
}
static void tiDelete(void *d, struct zwp_text_input_v3 *ti, uint32_t before, uint32_t after) {
    (void)d; (void)ti;
    g_pendingDeleteBefore = before;
    g_pendingDeleteAfter = after;
}
static void tiDone(void *d, struct zwp_text_input_v3 *ti, uint32_t serial) {
    (void)d; (void)ti; (void)serial;
    bool changed = false;
    if (g_pendingDeleteBefore || g_pendingDeleteAfter) {
        size_t before = g_pendingDeleteBefore > g_cursor ? g_cursor : g_pendingDeleteBefore;
        size_t start = g_cursor - before;
        size_t end = g_cursor + g_pendingDeleteAfter;
        if (end > strlen(g_text)) end = strlen(g_text);
        memmove(g_text + start, g_text + end, strlen(g_text + end) + 1);
        g_cursor = start;
        g_pendingDeleteBefore = g_pendingDeleteAfter = 0;
        changed = true;
    }
    if (g_havePendingCommit) {
        size_t n = strlen(g_pendingCommit);
        memmove(g_text + g_cursor + n, g_text + g_cursor, strlen(g_text + g_cursor) + 1);
        memcpy(g_text + g_cursor, g_pendingCommit, n);
        g_cursor += n;
        g_havePendingCommit = false;
        changed = true;
    }
    if (changed) sendState();
}
static const struct zwp_text_input_v3_listener kTiListener = {
    .enter = tiEnter, .leave = tiLeave, .preedit_string = tiPreedit,
    .commit_string = tiCommit, .delete_surrounding_text = tiDelete, .done = tiDone,
};

// --- keyboard (only to count what reaches the app) ------------------------

static void kbKeymap(void *d, struct wl_keyboard *k, uint32_t f, int32_t fd, uint32_t s) {
    (void)d; (void)k; (void)f; (void)s;
    close(fd);
}
static void kbEnter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su, struct wl_array *a) {
    (void)d; (void)k; (void)s; (void)su; (void)a;
}
static void kbLeave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su) {
    (void)d; (void)k; (void)s; (void)su;
}
static uint32_t g_modsDown; // depressed modifiers, as the app was told
static int g_leftPresses;
static uint32_t g_leftMods; // g_modsDown at the last Left press
static void kbKey(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t state) {
    (void)d; (void)k; (void)s; (void)t;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    g_keysReceived++;
    if (key == KEY_LEFT) {
        // Like a text field: the cursor moves (a Shift held would select;
        // this app just records it), and the field reports its new state.
        g_leftPresses++;
        g_leftMods = g_modsDown;
        if (g_cursor) g_cursor--;
        sendState();
    }
}
static void kbMods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) {
    (void)d; (void)k; (void)s; (void)b; (void)c; (void)g;
    g_modsDown = a;
}
static void kbRepeat(void *d, struct wl_keyboard *k, int32_t r, int32_t de) { (void)d; (void)k; (void)r; (void)de; }
static const struct wl_keyboard_listener kKbListener = {
    .keymap = kbKeymap, .enter = kbEnter, .leave = kbLeave, .key = kbKey,
    .modifiers = kbMods, .repeat_info = kbRepeat,
};

// --- virtual keyboard -------------------------------------------------------

static uint32_t g_keyTime;

// Like a real keyboard: the Alt key itself is pressed and released around
// the key (that's what apps watch to open their menu bar on an Alt tap).
static void pressKey(uint32_t key, bool alt) {
    if (alt) {
        zwp_virtual_keyboard_v1_key(g_vk, g_keyTime++, KEY_LEFTALT, WL_KEYBOARD_KEY_STATE_PRESSED);
        zwp_virtual_keyboard_v1_modifiers(g_vk, g_altMask, 0, 0, 0);
    }
    if (key) {
        zwp_virtual_keyboard_v1_key(g_vk, g_keyTime++, key, WL_KEYBOARD_KEY_STATE_PRESSED);
        zwp_virtual_keyboard_v1_key(g_vk, g_keyTime++, key, WL_KEYBOARD_KEY_STATE_RELEASED);
    }
    if (alt) {
        zwp_virtual_keyboard_v1_key(g_vk, g_keyTime++, KEY_LEFTALT, WL_KEYBOARD_KEY_STATE_RELEASED);
        zwp_virtual_keyboard_v1_modifiers(g_vk, 0, 0, 0, 0);
    }
    pump(250);
}

static void setupVirtualKeyboard(void) {
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_rule_names names = { .layout = "us" };
    struct xkb_keymap *keymap = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    char *str = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    size_t size = strlen(str) + 1;
    int fd = memfd_create("keymap", MFD_CLOEXEC);
    if (ftruncate(fd, (off_t)size) < 0) exit(98);
    void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    memcpy(map, str, size);
    munmap(map, size);
    g_altMask = 1u << xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_ALT);
    g_vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(g_vkManager, g_seat);
    zwp_virtual_keyboard_v1_keymap(g_vk, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)size);
    close(fd);
    free(str);
    xkb_keymap_unref(keymap);
    xkb_context_unref(ctx);
}

// --- window -----------------------------------------------------------------

static void wmPing(void *d, struct xdg_wm_base *wm, uint32_t serial) { (void)d; xdg_wm_base_pong(wm, serial); }
static const struct xdg_wm_base_listener kWmListener = { .ping = wmPing };

static void surfaceConfigure(void *d, struct xdg_surface *xs, uint32_t serial) {
    (void)d;
    xdg_surface_ack_configure(xs, serial);
    g_configured = true;
}
static const struct xdg_surface_listener kXdgSurfaceListener = { .configure = surfaceConfigure };

static void topConfigure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) {
    (void)d; (void)t; (void)w; (void)h; (void)s;
}
static void topClose(void *d, struct xdg_toplevel *t) { (void)d; (void)t; }
static const struct xdg_toplevel_listener kTopListener = { .configure = topConfigure, .close = topClose };

static void layerConfigure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h) {
    (void)w; (void)h;
    zwlr_layer_surface_v1_ack_configure(l, serial);
    *(bool *)d = true;
}
static void layerClosed(void *d, struct zwlr_layer_surface_v1 *l) { (void)d; (void)l; }
static const struct zwlr_layer_surface_v1_listener kLayerListener = { .configure = layerConfigure, .closed = layerClosed };

static void attachBuffer(struct wl_surface *surface, int w, int h, uint8_t gray);

// The compositor holds its boot splash until the shell's desktop surface
// maps (BootSplash::notifyShellMapped()) — a plain grey stand-in lifts it,
// so screenshots show the window and popout.
static void liftBootSplash(void) {
    if (!g_layerShell) return;
    struct wl_surface *surface = wl_compositor_create_surface(g_compositor);
    struct zwlr_layer_surface_v1 *layer = zwlr_layer_shell_v1_get_layer_surface(
        g_layerShell, surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "myshell-desktop-shell");
    bool configured = false;
    zwlr_layer_surface_v1_add_listener(layer, &kLayerListener, &configured);
    zwlr_layer_surface_v1_set_anchor(layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    wl_surface_commit(surface);
    while (!configured) {
        if (wl_display_dispatch(g_display) < 0) exit(93);
    }
    attachBuffer(surface, 1280, 720, 0x60);
}

static void attachWhiteBuffer(int w, int h) { attachBuffer(g_surface, w, h, 0xff); }

static void attachBuffer(struct wl_surface *surface, int w, int h, uint8_t gray) {
    int stride = w * 4;
    size_t size = (size_t)stride * h;
    int fd = memfd_create("buffer", MFD_CLOEXEC);
    if (ftruncate(fd, (off_t)size) < 0) exit(97);
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    memset(data, gray, size);
    munmap(data, size);
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, w, h);
    wl_surface_commit(surface);
}

static uint32_t g_autocorrectVersion; // advertised zmyshell_autocorrect_v1 (not bound: the daemon's)

static void registryGlobal(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    (void)d;
    if (!strcmp(iface, "zmyshell_autocorrect_v1")) g_autocorrectVersion = ver;
    if (!strcmp(iface, wl_compositor_interface.name)) g_compositor = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, wl_shm_interface.name)) g_shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, xdg_wm_base_interface.name)) g_wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, wl_seat_interface.name)) g_seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
    else if (!strcmp(iface, zwp_text_input_manager_v3_interface.name))
        g_tiManager = wl_registry_bind(r, name, &zwp_text_input_manager_v3_interface, 1);
    else if (!strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name))
        g_vkManager = wl_registry_bind(r, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
        g_layerShell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
}
static void registryRemove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener kRegistryListener = { .global = registryGlobal, .global_remove = registryRemove };

// Erasing like Backspace does in a field (the key itself would go through
// the compositor's undo handling; only the text change matters here).
static void eraseChar(void) {
    if (!g_cursor) return;
    memmove(g_text + g_cursor - 1, g_text + g_cursor, strlen(g_text + g_cursor) + 1);
    g_cursor--;
    sendState();
    pump(150);
}

// The word ending just before the cursor's trailing space.
static void lastWord(char *out, size_t size) {
    size_t end = g_cursor;
    while (end > 0 && g_text[end - 1] == ' ') end--;
    size_t start = end;
    while (start > 0 && g_text[start - 1] != ' ') start--;
    snprintf(out, size, "%.*s", (int)(end - start), g_text + start);
}

static bool fileHas(const char *path, const char *needle) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[256];
    bool found = false;
    while (fgets(line, sizeof(line), f)) if (strstr(line, needle)) found = true;
    fclose(f);
    return found;
}

int main(int argc, char **argv) {
    g_display = wl_display_connect(NULL);
    if (!g_display) return 90;
    struct wl_registry *reg = wl_display_get_registry(g_display);
    wl_registry_add_listener(reg, &kRegistryListener, NULL);
    wl_display_roundtrip(g_display);
    if (!g_compositor || !g_shm || !g_wm || !g_seat || !g_tiManager || !g_vkManager) {
        fprintf(stderr, "ime-live-test: missing globals (virtual keyboard needs MYSHELL_TEST_VIRTUAL_KEYBOARD=1)\n");
        return 91;
    }
    xdg_wm_base_add_listener(g_wm, &kWmListener, NULL);
    if (argc > 1) liftBootSplash(); // only matters for the screenshot
    // A headless seat has no keyboard until the virtual one exists.
    setupVirtualKeyboard();
    wl_display_roundtrip(g_display);
    struct wl_keyboard *kb = wl_seat_get_keyboard(g_seat);
    wl_keyboard_add_listener(kb, &kKbListener, NULL);

    g_surface = wl_compositor_create_surface(g_compositor);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(g_wm, g_surface);
    xdg_surface_add_listener(xs, &kXdgSurfaceListener, NULL);
    struct xdg_toplevel *top = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(top, &kTopListener, NULL);
    xdg_toplevel_set_title(top, "ime-live-test");
    wl_surface_commit(g_surface);
    while (!g_configured) {
        if (wl_display_dispatch(g_display) < 0) return 92;
    }
    attachWhiteBuffer(640, 240);

    g_ti = zwp_text_input_manager_v3_get_text_input(g_tiManager, g_seat);
    zwp_text_input_v3_add_listener(g_ti, &kTiListener, NULL);
    for (int i = 0; i < 50 && !g_entered; ++i) pump(100);
    pump(1200); // the input method activates (typing sooner can race it)
    check(g_entered, "text field focused and enabled");

    char word[64];
    const char *dataHome = getenv("XDG_DATA_HOME");
    char suggestions[1024];
    snprintf(suggestions, sizeof(suggestions), "%s/MyShell/autocorrect/suggestions.tsv", dataHome ? dataHome : "/nonexistent");

    printf("autocorrect:\n");
    typeText("I think teh ");
    check(strcmp(g_text, "I think the ") == 0, "\"teh \" corrected to \"the \"");

    printf("popout pick (Alt+number):\n");
    typeText("wrok ");
    lastWord(word, sizeof(word));
    check(strcmp(word, "work") == 0, "\"wrok\" corrected to \"work\"");
    if (argc > 1) { pump(2500); if (system(argv[1]) != 0) printf("  (screenshot command failed)\n"); }
    int keysBefore = g_keysReceived;
    pressKey(KEY_1, true);
    lastWord(word, sizeof(word));
    check(strcmp(word, "week") == 0, "Alt+1 swapped in the first alternative (\"week\")");
    check(g_keysReceived == keysBefore, "no key of Alt+1 reached the app — not even Alt (no menu-bar tap)");

    typeText("I thnk ");
    lastWord(word, sizeof(word));
    check(strcmp(word, "thnk") == 0, "unsure about \"thnk\": left as typed");
    pressKey(KEY_1, true);
    lastWord(word, sizeof(word));
    check(strcmp(word, "think") == 0, "Alt+1 took the first guess (\"think\")");

    printf("Alt still works for apps while the popout shows:\n");
    typeText("teh ");
    keysBefore = g_keysReceived;
    pressKey(0, true);
    check(g_keysReceived == keysBefore + 1, "a plain Alt tap reaches the app (its menu bar still opens)");
    typeText("teh ");
    keysBefore = g_keysReceived;
    pressKey(KEY_E, true); // (Alt+F/H/L/N/Q are compositor shortcuts)
    check(g_keysReceived == keysBefore + 2, "Alt+E reaches the app as Alt, then E");

    printf("+ Add after a correction:\n");
    char enchantList[1024];
    const char *configHome = getenv("XDG_CONFIG_HOME");
    snprintf(enchantList, sizeof(enchantList), "%s/enchant/en_US.dic", configHome ? configHome : "/nonexistent");
    typeText("the wrok ");
    lastWord(word, sizeof(word));
    check(strcmp(word, "work") == 0, "\"wrok\" corrected again");
    keysBefore = g_keysReceived;
    pressKey(KEY_4, true); // 1 week, 2 weak, 3 undo, 4 + Add
    lastWord(word, sizeof(word));
    check(strcmp(word, "wrok") == 0, "Alt+4 (+ Add) put back \"wrok\"");
    check(fileHas(enchantList, "wrok"), "...and added it to the shared word list");
    check(g_keysReceived == keysBefore, "...without a key reaching the app");
    typeText("wrok ");
    lastWord(word, sizeof(word));
    check(strcmp(word, "wrok") == 0, "\"wrok\" is now left alone");

    printf("Backspace undo, then + Add:\n");
    typeText("you recieve ");
    lastWord(word, sizeof(word));
    check(strcmp(word, "receive") == 0, "\"recieve\" fixed by the table");
    keysBefore = g_keysReceived;
    pressKey(KEY_BACKSPACE, false);
    lastWord(word, sizeof(word));
    check(strcmp(word, "recieve") == 0, "Backspace put back \"recieve\"");
    check(g_keysReceived == keysBefore, "that Backspace never reached the app");
    pump(300);
    check(fileHas(suggestions, "recieve\tundo"), "the undo queued a quiet suggestion in Settings");
    pressKey(KEY_2, true); // the follow-up popout: 1 receive, 2 + Add
    check(fileHas(enchantList, "recieve"), "Alt+2 (+ Add) on the follow-up popout added it");
    check(!fileHas(suggestions, "recieve\t"), "...and cleared the Settings suggestion");
    typeText("it ");
    check(strstr(g_text, "recieve it ") != NULL, "\"recieve\" stays as typed");

    printf("missed space:\n");
    typeText("see thedog ");
    check(strstr(g_text, "see the dog ") != NULL, "\"thedog\" split into \"the dog\"");
    keysBefore = g_keysReceived;
    pressKey(KEY_BACKSPACE, false);
    check(strstr(g_text, "see thedog ") != NULL, "Backspace put back \"thedog\"");
    check(g_keysReceived == keysBefore, "that Backspace never reached the app");
    pump(300);
    check(fileHas(suggestions, "thedog\tundo"), "the daemon saw the undo (\"dog\" coming back didn't end its watch)");

    printf("typing ran ahead of a correction:\n");
    typeFast("so teh x");
    pump(400);
    check(strstr(g_text, "so teh x") != NULL, "the refused correction left the text as typed");
    keysBefore = g_keysReceived;
    pressKey(KEY_1, true);
    check(strstr(g_text, "so the x") != NULL, "...and the popout offered it instead: Alt+1 put it in");
    check(g_keysReceived == keysBefore, "...without a key reaching the app");
    typeText(" ");

    printf("Escape:\n");
    typeText("thnk ");
    keysBefore = g_keysReceived;
    pressKey(KEY_ESC, false);
    check(g_keysReceived == keysBefore, "Escape hid the popout and never reached the app");
    pressKey(KEY_1, true);
    check(g_keysReceived == keysBefore + 2, "...so Alt+1 reaches the app again");
    pressKey(KEY_ESC, false);
    check(g_keysReceived == keysBefore + 3, "with no popout, Escape reaches the app");

    printf("popout gone:\n");
    typeText("lern ");
    pump(7000); // auto-hide after 6 s
    keysBefore = g_keysReceived;
    pressKey(KEY_1, true);
    check(g_keysReceived == keysBefore + 2, "after it hides, Alt+1 reaches the app again");
    lastWord(word, sizeof(word));
    check(strcmp(word, "lern") == 0, "...and changes nothing");

    if (g_autocorrectVersion >= 4) {
        printf("bracket pairs:\n");
        typeText(". ");
        size_t base = g_cursor;
        typeText("(");
        pump(300);
        check(strcmp(g_text + base, "()") == 0 && g_cursor == base + 1,
              "\"(\" put \")\" in front of the cursor");
        typeText("see");
        check(strcmp(g_text + base, "(see)") == 0 && g_cursor == base + 4, "typing goes inside the pair");
        typeText(")");
        pump(300);
        check(strcmp(g_text + base, "(see)") == 0 && g_cursor == base + 5, "typing \")\" stepped over the closer");

        typeText(" ");
        base = g_cursor;
        typeText("[");
        pump(300);
        eraseChar();
        pump(300);
        check(strcmp(g_text + base, "") == 0 && g_cursor == base, "Backspace on an empty pair took both");

        printf("bracket typed with Shift held:\n");
        int lefts = g_leftPresses;
        zwp_virtual_keyboard_v1_key(g_vk, g_keyTime++, KEY_LEFTSHIFT, WL_KEYBOARD_KEY_STATE_PRESSED);
        pump(100);
        uint32_t shifted = g_modsDown;
        typeText("{");
        pump(300);
        check(shifted != 0, "the app saw Shift down");
        check(g_leftPresses == lefts + 1, "one Left tap stepped back over the closer");
        check(g_leftMods == 0, "...with no modifier down (no Shift+Left selection)");
        check(g_modsDown == shifted, "...and Shift down again for the app after it");
        zwp_virtual_keyboard_v1_key(g_vk, g_keyTime++, KEY_LEFTSHIFT, WL_KEYBOARD_KEY_STATE_RELEASED);
        pump(100);
        check(strcmp(g_text + base, "{}") == 0 && g_cursor == base + 1, "\"{\" got \"}\" in front of the cursor");
        typeText("}");
        pump(300);
        check(strcmp(g_text + base, "{}") == 0 && g_cursor == base + 2, "\"}\" stepped over it");
        typeText(" ");
    } else {
        printf("bracket pairs: skipped (compositor has zmyshell_autocorrect_v1 v%u, needs v4)\n", g_autocorrectVersion);
    }

    if (argc > 1) {
        // For the eye (late, once the boot splash is long gone): the popout
        // stays by its word while typing goes on.
        typeText("teh ");
        pump(800);
        if (system(argv[1]) != 0) printf("  (screenshot command failed)\n");
        typeText("and more ");
        pump(800);
        if (system(argv[1]) != 0) printf("  (screenshot command failed)\n");
    }

    printf("text: \"%s\"\n%d failed\n", g_text, g_failed);
    return g_failed;
}
