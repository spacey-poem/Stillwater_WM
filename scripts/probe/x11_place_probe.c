// An X11 app that counts in places on the screen, as Zoom does, for x11_places.sh.
//   x11_place_probe CLASS X Y W H [dialog|fixed]
// A main window that asks for W x H at X, Y. A press of the left button in it opens a menu (a pop-up window) just where
// it was pressed, by where the app takes its window to be; the right button's press the same, by the pointer's place on
// the screen; a press in it closes it. The left button in its top 60 px opens a panel, a window of its own, 40 px under the press. `dialog`: also a dialog,
// 60, 50 px into the main window, 2 s after it is shown; `fixed`: the main window is of one size.
// Prints a line for each place it is told and each click ("click menu").
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Display *d;
static Window root;

static Window make(const char *title, const char *cls, int x, int y, int w, int h, unsigned long bg, int popup, Window owner, int fixed) {
    XSetWindowAttributes a = {0};
    a.background_pixel = bg;
    a.override_redirect = popup;
    a.event_mask = ButtonPressMask | StructureNotifyMask;
    Window q = XCreateWindow(d, root, x, y, w, h, 0, CopyFromParent, InputOutput, CopyFromParent, CWBackPixel | CWOverrideRedirect | CWEventMask, &a);
    XStoreName(d, q, title);
    XClassHint c = {(char *)cls, (char *)cls};
    XSetClassHint(d, q, &c);
    XSizeHints z = {0};
    z.flags = PPosition | PSize | (fixed ? PMinSize | PMaxSize : 0);
    z.x = x, z.y = y, z.width = z.min_width = z.max_width = w, z.height = z.min_height = z.max_height = h;
    XSetWMNormalHints(d, q, &z);
    if (owner) XSetTransientForHint(d, q, owner);
    XMapWindow(d, q);
    XFlush(d);
    return q;
}

int main(int argc, char **argv) {
    if (argc < 6) return fprintf(stderr, "usage: x11_place_probe CLASS X Y W H [dialog|fixed]\n"), 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!(d = XOpenDisplay(NULL))) return fprintf(stderr, "no display\n"), 1;
    root = DefaultRootWindow(d);
    const char *cls = argv[1], *kind = argc > 6 ? argv[6] : "";
    Window win = make("main", cls, atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]), 0x2040c0, 0, 0, !strcmp(kind, "fixed")), menu = 0, panel = 0, dialog = 0;
    int x = 0, y = 0;  // where the window is, as the app was told
    for (;;) {
        if (!strcmp(kind, "dialog") && !dialog && !XPending(d)) {
            struct pollfd p = {ConnectionNumber(d), POLLIN, 0};
            static int quiet = 0;
            if (!poll(&p, 1, 500) && ++quiet == 4) dialog = make("dialog", cls, x + 60, y + 50, 200, 120, 0xa020a0, 0, win, 0);
            if (!XPending(d)) continue;
        }
        XEvent e;
        XNextEvent(d, &e);
        const char *n = e.xany.window == win ? "main" : e.xany.window == menu ? "menu" : e.xany.window == panel ? "panel" : "dialog";
        if (e.type == ConfigureNotify) {
            printf("at %s %d,%d %dx%d\n", n, e.xconfigure.x, e.xconfigure.y, e.xconfigure.width, e.xconfigure.height);
            if (e.xany.window == win) x = e.xconfigure.x, y = e.xconfigure.y;
        }
        if (e.type != ButtonPress) continue;
        printf("click %s root %d,%d\n", n, e.xbutton.x_root, e.xbutton.y_root);
        if (menu && e.xany.window == menu) {
            XDestroyWindow(d, menu);
            menu = 0;
        }
        if (e.xany.window != win) continue;
        const int px = e.xbutton.button == 1 ? x + e.xbutton.x : e.xbutton.x_root, py = e.xbutton.button == 1 ? y + e.xbutton.y : e.xbutton.y_root;
        if (e.xbutton.button == 1 && e.xbutton.y < 60) {
            if (panel) XDestroyWindow(d, panel);
            panel = make("panel", cls, px, py + 40, 260, 180, 0x20c040, 0, 0, 0);
        } else {
            if (menu) XDestroyWindow(d, menu);
            menu = make("menu", cls, px, py, 180, 140, 0xe0c020, 1, 0, 0);
        }
    }
}
