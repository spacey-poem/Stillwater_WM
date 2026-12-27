// --window: the stand-in compositor in a Wayland window, to look at. M the next painter, S hangs the interface for 500 ms,
// K kills it, Q quits. The title says who paints and how many frames had an interface older than themselves.
#include "core.hpp"

#include "xdg-shell-client-protocol.h"

#include <poll.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl.h>

#include <cstring>

namespace splitlab {

namespace {

struct Win {
    wl_display *dpy = nullptr;
    wl_compositor *comp = nullptr;
    xdg_wm_base *wm = nullptr;
    wl_seat *seat = nullptr;
    wl_keyboard *kb = nullptr;
    wl_surface *surf = nullptr;
    int w = 1280, h = 800;
    bool running = true, configured = false, drawNow = false;
    uint32_t key = 0;
};

void nop(void *, wl_keyboard *, uint32_t, wl_surface *) {}
const wl_keyboard_listener kKb = {
    [](void *, wl_keyboard *, uint32_t, int32_t fd, uint32_t) { close(fd); },
    [](void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {},
    nop,
    [](void *d, wl_keyboard *, uint32_t, uint32_t, uint32_t key, uint32_t state) { if (state) static_cast<Win *>(d)->key = key; },
    [](void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {},
    [](void *, wl_keyboard *, int32_t, int32_t) {},
};
const wl_seat_listener kSeat = {
    [](void *d, wl_seat *seat, uint32_t caps) {
        auto &w = *static_cast<Win *>(d);
        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !w.kb) wl_keyboard_add_listener(w.kb = wl_seat_get_keyboard(seat), &kKb, d);
    },
    [](void *, wl_seat *, const char *) {},
};
const xdg_wm_base_listener kWm = {[](void *, xdg_wm_base *wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }};
const xdg_surface_listener kXs = {[](void *d, xdg_surface *xs, uint32_t serial) {
    xdg_surface_ack_configure(xs, serial);
    static_cast<Win *>(d)->configured = true;
}};
const xdg_toplevel_listener kTop = {
    [](void *, xdg_toplevel *, int32_t, int32_t, wl_array *) {},  // the size stays the lab's
    [](void *d, xdg_toplevel *) { static_cast<Win *>(d)->running = false; },
    [](void *, xdg_toplevel *, int32_t, int32_t) {},
    [](void *, xdg_toplevel *, wl_array *) {},
};
const wl_registry_listener kReg = {
    [](void *d, wl_registry *r, uint32_t name, const char *iface, uint32_t version) {
        auto &w = *static_cast<Win *>(d);
        if (!std::strcmp(iface, "wl_compositor")) w.comp = static_cast<wl_compositor *>(wl_registry_bind(r, name, &wl_compositor_interface, 4));
        else if (!std::strcmp(iface, "xdg_wm_base")) xdg_wm_base_add_listener(w.wm = static_cast<xdg_wm_base *>(wl_registry_bind(r, name, &xdg_wm_base_interface, 1)), &kWm, d);
        else if (!std::strcmp(iface, "wl_seat") && !w.seat) wl_seat_add_listener(w.seat = static_cast<wl_seat *>(wl_registry_bind(r, name, &wl_seat_interface, 4)), &kSeat, d);
    },
    [](void *, wl_registry *, uint32_t) {},
};
const wl_callback_listener kFrame = {[](void *d, wl_callback *cb, uint32_t) {
    wl_callback_destroy(cb);
    static_cast<Win *>(d)->drawNow = true;
}};

}  // namespace

int windowMain(Mode mode, float scale) {
    Win w;
    w.dpy = wl_display_connect(nullptr);
    if (!w.dpy) return std::fprintf(stderr, "split-lab: no Wayland display\n"), 1;
    wl_registry_add_listener(wl_display_get_registry(w.dpy), &kReg, &w);
    wl_display_roundtrip(w.dpy);
    if (!w.comp || !w.wm) return std::fprintf(stderr, "split-lab: the compositor lacks xdg-shell\n"), 1;
    w.surf = wl_compositor_create_surface(w.comp);
    xdg_surface *xs = xdg_wm_base_get_xdg_surface(w.wm, w.surf);
    xdg_surface_add_listener(xs, &kXs, &w);
    xdg_toplevel *top = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(top, &kTop, &w);
    xdg_toplevel_set_app_id(top, "stillwater-split-lab");
    xdg_toplevel_set_min_size(top, w.w, w.h);
    xdg_toplevel_set_max_size(top, w.w, w.h);
    wl_surface_commit(w.surf);
    while (!w.configured && wl_display_dispatch(w.dpy) >= 0) {}

    Egl egl;
    if (!egl.upWayland(w.dpy)) return std::fprintf(stderr, "split-lab: no EGL on this display\n"), 1;
    wl_egl_window *ew = wl_egl_window_create(w.surf, w.w, w.h);
    EGLSurface es = eglCreateWindowSurface(egl.dpy, egl.config, reinterpret_cast<EGLNativeWindowType>(ew), nullptr);
    if (es == EGL_NO_SURFACE || !egl.current(es)) return 1;
    eglSwapInterval(egl.dpy, 0);  // paced by the frame callbacks
    stillwater::ui::setDarkOverride(1);
    stillwater::ui::Theme theme;
    stillwater::ui::loadTheme(theme);
    Core core;
    if (!core.up(w.w, w.h, std::min(scale, 1.1f))) return 1;
    std::unique_ptr<Painter> p;
    auto use = [&](Mode m) {
        p.reset();
        p = Painter::make(mode = m, egl, theme);
        return p->canvas(kBar, float(core.W) / core.S, kBarH, core.S) && p->canvas(kPopout, kPopW, kPopH, core.S);
    };
    if (!use(mode)) return 1;

    const int64_t t0 = nowNs();
    int64_t last = t0, period = 16666666, titled = 0;
    uint32_t frame = 0;
    int frames = 0, stale = 0;
    uint32_t stall = 0;
    w.drawNow = true;
    while (w.running) {
        if (!w.drawNow) {
            if (wl_display_dispatch(w.dpy) < 0) break;
            continue;
        }
        w.drawNow = false;
        const int64_t start = nowNs();
        if (start - last > 3000000 && start - last < 40000000) period = (period * 7 + (start - last)) / 8;
        last = start;
        if (const uint32_t k = std::exchange(w.key, 0)) {  // evdev codes
            if (k == 16) break;
            if (k == 31) stall = 500;
            if (k == 37) p->kill();
            if (k == 50 && !use(kModes[(int(mode) + 1) % 4])) return 1;
            frames = stale = 0;
        }
        State s = stateAt(uint32_t(double(start - t0) / 1e9 * 1000), 1000);
        s.frame = ++frame;
        State b = s;
        b.px = b.py = -1;
        s.stallMs = std::exchange(stall, 0);
        p->drain();
        if (!p->busy(kBar)) p->request(kBar, b);
        if (!p->busy(kPopout)) p->request(kPopout, s);
        const int64_t until = start + period / 2;
        while (p->anyBusy() && nowNs() < until) {
            std::vector<int> fds;
            p->waitFds(fds);
            std::vector<pollfd> pf;
            for (int f : fds) pf.push_back({f, POLLIN, 0});
            poll(pf.data(), pf.size(), std::max(1, int((until - nowNs()) / 1000000)));
            p->drain();
        }
        ++frames;
        stale += p->front(kPopout).frame != frame || p->front(kBar).frame != frame;
        core.draw(s, *p, true);
        core.toWindow(w.w, w.h);
        if (start - titled > 500000000) {
            titled = start;
            char t[200];
            std::snprintf(t, sizeof t, "Split lab: %s, %.0f Hz, stale %d of %d, restarts %d  (M painter, S hang, K kill, Q quit)", modeName(mode), 1e9 / double(period), stale, frames, p->restarts);
            xdg_toplevel_set_title(top, t);
        }
        wl_callback_add_listener(wl_surface_frame(w.surf), &kFrame, &w);
        eglSwapBuffers(egl.dpy, es);
    }
    std::printf("%s: %d frames, %d stale, %d restarts\n", modeName(mode), frames, stale, p->restarts);
    p.reset();
    eglDestroySurface(egl.dpy, es);
    wl_egl_window_destroy(ew);
    egl.down();
    wl_display_disconnect(w.dpy);
    return 0;
}

}  // namespace splitlab
