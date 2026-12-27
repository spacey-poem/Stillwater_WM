// X11 windows that ask for always-on-top, for float_on_top.sh.
//   on_top_probe CLASS KIND W H
// KIND: utility | none | dialog | splash (its _NET_WM_WINDOW_TYPE), each asking to be above;
//   fixed (utility, one size only: the core floats it); plain (not above); owned (above, transient for a shown window of its own);
//   zoom (Zoom's share: a main window, the floating video, the controls as an override-redirect tooltip).
// Prints a line per click and per change of place or size.
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static Display *d;
static Window root;
static Atom A(const char *n) { return XInternAtom(d, n, False); }

static Window make(const char *title, const char *cls, int x, int y, int w, int h, unsigned long bg, int redirect, const char *type, int above, Window owner) {
    XSetWindowAttributes a = {0};
    a.background_pixel = bg;
    a.override_redirect = redirect;
    a.event_mask = ButtonPressMask | StructureNotifyMask;
    Window q = XCreateWindow(d, root, x, y, w, h, 0, CopyFromParent, InputOutput, CopyFromParent, CWBackPixel | CWOverrideRedirect | CWEventMask, &a);
    XStoreName(d, q, title);
    XClassHint c = {(char *)cls, (char *)cls};
    XSetClassHint(d, q, &c);
    XSizeHints z = {0};
    z.flags = USPosition | USSize;
    z.x = x, z.y = y, z.width = w, z.height = h;
    XSetWMNormalHints(d, q, &z);
    if (type) {
        Atom t = A(type);
        XChangeProperty(d, q, A("_NET_WM_WINDOW_TYPE"), XA_ATOM, 32, PropModeReplace, (void *)&t, 1);
    }
    if (above) {
        Atom s = A("_NET_WM_STATE_ABOVE");
        XChangeProperty(d, q, A("_NET_WM_STATE"), XA_ATOM, 32, PropModeReplace, (void *)&s, 1);
    }
    if (owner) XSetTransientForHint(d, q, owner);
    return q;
}

int main(int argc, char **argv) {
    if (argc < 5) return fprintf(stderr, "usage: on_top_probe CLASS KIND W H\n"), 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!(d = XOpenDisplay(NULL))) return fprintf(stderr, "no display\n"), 1;
    root = DefaultRootWindow(d);
    const char *cls = argv[1], *kind = argv[2];
    const int w = atoi(argv[3]), h = atoi(argv[4]);
    Window win = 0, bar = 0;
    if (!strcmp(kind, "zoom") || !strcmp(kind, "owned")) {
        Window first = make("main", cls, 0, 0, 900, 600, 0x2040c0, 0, NULL, 0, 0);
        XMapWindow(d, first);
        XFlush(d);
        sleep(1);
        Window helper = XCreateSimpleWindow(d, root, 0, 0, 1, 1, 0, 0, 0);  // never shown, as Zoom's
        const int zoom = kind[0] == 'z';
        win = make("float", cls, DisplayWidth(d, 0) - w - 20, 150, w, h, 0xe0c020, 0, "_NET_WM_WINDOW_TYPE_UTILITY", 1, zoom ? helper : first);
        XMapWindow(d, win);
        if (zoom) {
            XFlush(d);
            sleep(1);
            bar = make("controls", cls, 102, 0, 853, 86, 0x20c040, 1, "_NET_WM_WINDOW_TYPE_TOOLTIP", 0, helper);
            XMapWindow(d, bar);
        }
    } else {
        const char *type = !strcmp(kind, "utility") || !strcmp(kind, "fixed") ? "_NET_WM_WINDOW_TYPE_UTILITY" : !strcmp(kind, "dialog") ? "_NET_WM_WINDOW_TYPE_DIALOG" : !strcmp(kind, "splash") ? "_NET_WM_WINDOW_TYPE_SPLASH" : NULL;
        win = make("float", cls, 200, 200, w, h, 0xe0c020, 0, type, strcmp(kind, "plain") != 0, 0);
        if (!strcmp(kind, "fixed")) {
            XSizeHints z = {0};
            z.flags = USSize | PMinSize | PMaxSize;
            z.width = z.min_width = z.max_width = w, z.height = z.min_height = z.max_height = h;
            XSetWMNormalHints(d, win, &z);
        }
        XMapWindow(d, win);
    }
    for (;;) {
        XEvent e;
        XNextEvent(d, &e);
        const char *n = e.xany.window == bar ? "controls" : e.xany.window == win ? "float" : "main";
        if (e.type == ButtonPress) printf("click %s\n", n);
        if (e.type == ConfigureNotify) printf("size %s %dx%d\n", n, e.xconfigure.width, e.xconfigure.height);
    }
}
