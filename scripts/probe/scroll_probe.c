// A window with a scrolling panel, for scroll capture (glue/scroll_capture_glue.cpp):
//   scroll_probe SECONDS
// A 40 px title band and a 120 px sidebar stay put; right of the sidebar a
// panel with a 30 px sticky header and a 20 px sticky footer scrolls its
// content (PROBE_CONTENT px tall, default 2400: lines of "text", light or
// PROBE_DARK=1) by the pointer's axis events while the pointer is over it.
// PROBE_BLINK=1: a caret in the panel blinks every 500 ms (damage: its rect only).
// PROBE_DUMP=FILE: once configured, the panel's whole content as a PPM
// (what a perfect capture between the sticky bars gives).
// Prints "offset N" after each scroll ("offset X,Y" with PROBE_WIDE), "stop" on axis_stop. PROBE_GAIN=N
// scales the axis (Chrome: 12).
// PROBE_WIDE=W: the content is W px wide and scrolls sideways too (the horizontal axis); its header
// moves sideways with it (a table's), the footer stays. PROBE_DUMP then holds the header's rows above
// the content: what a perfect 2D capture of the area gives.
// PROBE_START=X,Y: the scroll position to start at.
// PROBE_INNER=1: areas in the content that scroll by themselves, as a shop's page has them: carousels
// (sideways) at 80 and 1000 px down, a list (down) at 700, as wide as half the content, a list as wide as all
// of it at 1500, and at 2200 a "map" that keeps every scroll to itself (it changes, it doesn't move). As browsers do, a gesture
// goes to the innermost that can move that way and stays with it until the pointer leaves. Prints
// "inner K N" when one moves. The dump has them unscrolled.
// PROBE_BANNER=MS: a banner at 640..780 px down that turns every MS (its picture all new).
// App id "scrollprobe".
#define _GNU_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"

#define TITLE 40
#define SIDE 120
#define HEADER 30
#define FOOTER 20

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_seat *seat;
static struct wl_surface *surf;
static int configured, cw = 480, ch = 400, contentH = 2400, dark, blink, caretOn;
static double offset, offsetX, px, py;
static int wide;  // PROBE_WIDE: the content's width (0: as wide as the panel, no sideways scroll)
static double gain = 1;  // PROBE_GAIN: px per axis unit (Chrome: 12)
static int over;

static uint32_t hash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352d;
    x ^= x >> 15;
    x *= 0x846ca68b;
    x ^= x >> 16;
    return x;
}

// The content's pixel at (x, y): lines of words, 22 px apart, on a plain page.
static int contentW(void) { return wide ? wide : cw - SIDE; }
static uint32_t text(int x, int y);

// The areas that scroll by themselves (content px; w < 0: the content's width less that).
struct inner {
    int x, y, w, h, side, size;  // side: sideways; size: its content's px that way (0: a map)
    double at;
};
static struct inner inners[] = {{20, 80, -20, 130, 1, 3000, 0}, {20, 1000, -20, 130, 1, 3000, 0}, {60, 700, 0, 240, 0, 900, 0},
                                {10, 1500, -10, 200, 0, 1100, 0}, {40, 2200, -40, 260, 0, 0, 0}};
#define INNERS 5
static int inner, banner, bannerN, latch = -2;  // latch: the gesture's area (-1: the page, -2: none yet)
static int innerW(const struct inner *n) { return n->w > 0 ? n->w : n->w < 0 ? contentW() - n->x + n->w : contentW() / 2 - n->x; }
static int innerAt(int x, int y) {
    for (int i = 0; inner && i < INNERS; ++i)
        if (x >= inners[i].x && x < inners[i].x + innerW(&inners[i]) && y >= inners[i].y && y < inners[i].y + inners[i].h) return i;
    return -1;
}
static uint32_t innerPixel(const struct inner *n, int x, int y) {  // x, y: from its corner
    if (n->side) {
        // Cards, 150 px and a gap of 12.
        const int cx = x + (int)n->at, k = cx / 162, in = cx % 162;
        if (in >= 150) return dark ? 0xff1c1c20 : 0xfff4f4f0;
        const uint32_t n2 = hash((uint32_t)(k * 7919 + n->y));
        if (y > 90 && y < 110 && in > 10 && in < 120) return hash((uint32_t)(k * 131 + in / 3 * 17 + y / 3)) & 1 ? 0xffffffff : 0xff202020;
        return 0xff000000u | (n2 & 0x7f7f7f) | 0x303030;
    }
    if (!n->size) return 0xff406040u + (hash((uint32_t)(x / 9 * 733 + y / 9 * 37 + (int)n->at)) & 0x3f3f3f);
    if (x < 2 || y < 2 || x >= innerW(n) - 2 || y >= n->h - 2) return 0xff888888;
    return text(x + 4000, y + (int)n->at + 100000 / 22 * 22 + n->y / 22 * 22) & 0xffffd0ff;
}
static uint32_t content(int x, int y) {
    const int i = innerAt(x, y);
    if (i >= 0) return innerPixel(&inners[i], x - inners[i].x, y - inners[i].y);
    if (banner && y >= 640 && y < 780) return 0xff303060u + (hash((uint32_t)(x / 7 * 9973 + y / 5 * 31 + bannerN * 77)) & 0x7f7f7f);
    return text(x, y);
}
static uint32_t text(int x, int y) {
    const uint32_t bg = dark ? 0xff1c1c20 : 0xfff4f4f0;
    const int line = y / 22, in = y % 22;
    if (in < 5 || in >= 17 || x < 14 || (x < 4000 && x >= contentW() - 14)) return bg;
    // Words: runs of ink and gaps along the line, from the line's own seed.
    int pos = x < 4000 ? 14 : 4014, w = 0;
    for (int k = 0; pos <= x; ++k) {
        w = 12 + (int)(hash(line * 977 + k) % 50);
        if (x < pos + w) {
            const uint32_t n = hash((uint32_t)(line * 131071 + x * 31 + in));
            if (n & 3) {
                const uint32_t v = dark ? 200 + n % 40 : 20 + n % 40;
                return 0xff000000u | (v << 16) | ((v / 2 + 40) << 8) | (uint32_t)((line * 37) & 0xff);
            }
            return bg;
        }
        pos += w + 9;
    }
    return bg;
}

static uint32_t pixel(int x, int y) {
    if (y < TITLE) return 0xff5a5a8c;
    if (x < SIDE) return (y - TITLE) % 32 < 12 && x > 10 && x < SIDE - 10 ? 0xff783c3c : 0xffe6e6e6;
    const int bx = x - SIDE, by = y - TITLE, ph = ch - TITLE;
    if (by < HEADER) {
        // A table's header: with PROBE_WIDE it moves sideways with the content (its column marks).
        const int hx = bx + (int)offsetX;
        if (wide) return hx % 120 > 8 && hx % 120 < 60 + (hx / 120) % 50 && by > 8 && by < 20 ? 0xffffffff : 0xff3c8c3c;
        return bx > 8 && bx < 90 && by > 8 && by < 20 ? 0xffffffff : 0xff3c8c3c;
    }
    if (by >= ph - FOOTER) return bx > 200 && bx < 260 && by > ph - 14 && by < ph - 6 ? 0xffffffff : 0xff8c3c8c;
    if (blink && caretOn && bx >= 40 && bx < 42 && by >= HEADER + 44 && by < HEADER + 60) return 0xff0000ff;
    return content(bx + (int)offsetX, (int)offset + by - HEADER);
}

static int bodyH(void) { return ch - TITLE - HEADER - FOOTER; }

static void draw(int x, int y, int w, int h) {
    int stride = cw * 4, size = stride * ch, fd = memfd_create("scrollprobe", 0);
    if (ftruncate(fd, size) < 0) exit(1);
    uint32_t *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int yy = 0; yy < ch; ++yy)
        for (int xx = 0; xx < cw; ++xx) p[yy * cw + xx] = pixel(xx, yy);
    munmap(p, size);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, cw, ch, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_surface_attach(surf, b, 0, 0);
    wl_surface_damage_buffer(surf, x, y, w, h);
    wl_surface_commit(surf);
    wl_buffer_destroy(b);  // the compositor keeps its copy alive until released
}

static void dump(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    const int w = contentW(), top = wide ? HEADER : 0;
    fprintf(f, "P6\n%d %d\n255\n", w, contentH + top);
    const double keepX = offsetX;
    offsetX = 0;
    for (int y = -top; y < contentH; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t c = y < 0 ? pixel(SIDE + x - 0, TITLE + HEADER + y) : content(x, y);
            const unsigned char rgb[3] = {(c >> 16) & 0xff, (c >> 8) & 0xff, c & 0xff};
            fwrite(rgb, 1, 3, f);
        }
    offsetX = keepX;
    fclose(f);
}

static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) {
    over = sf == surf;
    latch = -2;
    px = wl_fixed_to_double(x);
    py = wl_fixed_to_double(y);
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) { over = 0; }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    px = wl_fixed_to_double(x);
    py = wl_fixed_to_double(y);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v) {
    if (!over || px < SIDE || py < TITLE) return;
    if (inner) {
        const int side = axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL;
        const double by = gain * wl_fixed_to_double(v);
        if (latch == -2 && by != 0) {
            const int i = innerAt((int)(px - SIDE + offsetX), (int)(py - TITLE - HEADER + offset));
            const struct inner *n = i >= 0 ? &inners[i] : NULL;
            latch = -1;
            if (n && !n->size) latch = i;
            else if (n && n->side == side && (by > 0 ? n->at < n->size - (side ? innerW(n) : n->h) : n->at > 0)) latch = i;
        }
        if (latch >= 0) {
            struct inner *n = &inners[latch];
            const double max = n->size ? n->size - (n->side ? innerW(n) : n->h) : 1e9;
            if (n->size && n->side != side) return;
            n->at += by;
            if (n->size && n->at < 0) n->at = 0;
            if (n->at > max) n->at = max;
            printf("inner %d %d\n", latch, (int)n->at);
            fflush(stdout);
            draw(SIDE, TITLE + HEADER, cw - SIDE, bodyH());
            return;
        }
    }
    if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL) {
        if (!wide) return;
        const double maxX = wide - (cw - SIDE);
        offsetX += gain * wl_fixed_to_double(v);
        if (offsetX < 0) offsetX = 0;
        if (offsetX > maxX) offsetX = maxX;
        printf("offset %d,%d\n", (int)offsetX, (int)offset);
        fflush(stdout);
        draw(SIDE, TITLE, cw - SIDE, ch - TITLE);
        return;
    }
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    const double max = contentH - bodyH();
    offset += gain * wl_fixed_to_double(v);
    if (offset < 0) offset = 0;
    if (offset > max) offset = max;
    // Fractions kept, as real clients keep them (a stream of small deltas adds up); drawn at whole px.
    if (wide) printf("offset %d,%d\n", (int)offsetX, (int)offset);
    else printf("offset %d\n", (int)offset);
    fflush(stdout);
    draw(SIDE, TITLE + HEADER, cw - SIDE, bodyH());
}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_source(void *d, struct wl_pointer *p, uint32_t s) {}
// A stop is where a client starts a fling: logged so a test can see none came.
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {
    printf("stop\n");
    fflush(stdout);
}
static void p_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener ptr_l = {p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_source, p_stop, p_discrete};

static void caps(void *d, struct wl_seat *s, uint32_t c) {
    if (c & WL_SEAT_CAPABILITY_POINTER) wl_pointer_add_listener(wl_seat_get_pointer(s), &ptr_l, NULL);
}
static void seat_name(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_l = {caps, seat_name};

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, "wl_seat")) {
        seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
        wl_seat_add_listener(seat, &seat_l, NULL);
    }
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = {global, global_remove};
static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_l = {ping};
static int pendingDraw;
static void surface_configure(void *d, struct xdg_surface *s, uint32_t serial) {
    xdg_surface_ack_configure(s, serial);
    configured = 1;
    pendingDraw = 1;
}
static const struct xdg_surface_listener surf_l = {surface_configure};
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) {
    if (w > 0 && h > 0) cw = w, ch = h;
}
static void tl_close(void *d, struct xdg_toplevel *t) { exit(0); }
static const struct xdg_toplevel_listener tl_l = {tl_configure, tl_close};

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
    const double secs = argc > 1 ? atof(argv[1]) : 30;
    if (getenv("PROBE_CONTENT")) contentH = atoi(getenv("PROBE_CONTENT"));
    dark = getenv("PROBE_DARK") && strcmp(getenv("PROBE_DARK"), "0");
    if (getenv("PROBE_GAIN")) gain = atof(getenv("PROBE_GAIN"));
    blink = getenv("PROBE_BLINK") && strcmp(getenv("PROBE_BLINK"), "0");
    inner = getenv("PROBE_INNER") && strcmp(getenv("PROBE_INNER"), "0");
    if (getenv("PROBE_BANNER")) banner = atoi(getenv("PROBE_BANNER"));
    if (getenv("PROBE_WIDE")) wide = atoi(getenv("PROBE_WIDE"));
    if (getenv("PROBE_START")) {
        int sx = 0, sy = 0;
        if (sscanf(getenv("PROBE_START"), "%d,%d", &sx, &sy) == 2) offsetX = sx, offset = sy;
    }
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    wl_display_roundtrip(dpy);
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    surf = wl_compositor_create_surface(comp);
    struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(xs, &surf_l, NULL);
    struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    xdg_toplevel_set_app_id(tl, "scrollprobe");
    xdg_toplevel_set_title(tl, "scroll probe");
    wl_surface_commit(surf);
    int dumped = 0;
    const double end = now_s() + secs;
    double nextBlink = now_s() + 0.5, nextBanner = now_s() + banner / 1000.0;
    while (now_s() < end) {
        wl_display_flush(dpy);
        struct pollfd pfd = {wl_display_get_fd(dpy), POLLIN, 0};
        if (poll(&pfd, 1, 50) > 0 && wl_display_dispatch(dpy) < 0) break;
        if (pendingDraw) {
            pendingDraw = 0;
            if (offset > contentH - bodyH()) offset = contentH - bodyH() > 0 ? contentH - bodyH() : 0;
            if (contentH < bodyH()) contentH = bodyH();  // no taller than its view: it doesn't scroll down
            if (wide && offsetX > wide - (cw - SIDE)) offsetX = wide - (cw - SIDE) > 0 ? wide - (cw - SIDE) : 0;
            draw(0, 0, cw, ch);
            if (!dumped && getenv("PROBE_DUMP")) {
                dump(getenv("PROBE_DUMP"));
                dumped = 1;
                printf("size %d %d\n", cw, ch);
                fflush(stdout);
            }
        }
        if (banner && configured && now_s() >= nextBanner) {
            ++bannerN;
            nextBanner += banner / 1000.0;
            draw(SIDE, TITLE + HEADER, cw - SIDE, bodyH());
        }
        if (blink && configured && now_s() >= nextBlink) {
            caretOn = !caretOn;
            nextBlink += 0.5;
            draw(SIDE + 40, TITLE + HEADER + 44, 2, 16);
        }
    }
    return 0;
}
