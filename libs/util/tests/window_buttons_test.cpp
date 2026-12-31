// util/window_buttons.cpp: ours, GNOME's and KDE's way of saying where a window's buttons are.
#include "util/window_buttons.hpp"

#include <cstdio>
#include <string>

using namespace stillwater::winbuttons;

static int failed = 0;
static void is(const char *what, const std::string &a, const std::string &b) {
    if (a == b) return;
    ++failed;
    std::printf("FAIL %s: '%s', not '%s'\n", what, a.c_str(), b.c_str());
}
static void yes(const char *what, bool ok) { is(what, ok ? "yes" : "no", "yes"); }
static std::string kde(const Kde &k) { return k.left + "|" + k.right; }

int main() {
    is("nothing said", text(parse("")), ":minimize,maximize,close");
    is("quoted, spaced", text(parse("\" close : minimize , maximize \"")), "close:minimize,maximize");
    is("twice and strange", text(parse("close,close,evil:close,minimize")), "close:minimize");
    is("always a close button", text(parse("minimize:")), "close,minimize:");
    is("... at the right otherwise", text(parse(":maximize")), ":maximize,close");
    is("no colon is the left", text(fromGnome("'close,minimize'")), "close,minimize:");

    is("GNOME's own words kept", toGnome(parse("close,minimize,maximize:"), "'appmenu:minimize,maximize,close'"), "close,minimize,maximize,appmenu:");
    is("... where they were", toGnome(parse(":minimize,maximize,close"), "icon,close:menu"), "icon:menu,minimize,maximize,close");
    is("... round trip", toGnome(fromGnome("menu:minimize,spacer,close"), "menu:minimize,spacer,close"), "menu:minimize,close,spacer");
    yes("stock", gnomeStock("'appmenu:close'") && gnomeStock(":close") && gnomeStock(""));
    yes("not stock", !gnomeStock("close:") && !gnomeStock(":minimize,maximize,close"));

    is("KDE's stock", text(fromKde("MS", "HIAX")), ":minimize,maximize,close");
    is("KDE's left", text(fromKde("XIA", "M")), "close,minimize,maximize:");
    is("KDE's others kept", kde(toKde(parse("close,minimize,maximize:"), kdeStock())), "XIAMS|H");
    is("... and back", kde(toKde(parse(":minimize,maximize,close"), {"XIAMS", "H"})), "MS|HIAX");
    is("... in their places", kde(toKde(parse(":minimize,maximize,close"), {"M", "FIAXB"})), "M|FIAXB");

    Layout l;
    l.toSide(true);
    is("to the left, close outermost", text(l), "close,minimize,maximize:");
    l.remove(Button::Minimize);
    l.add(Button::Minimize);
    is("off and on again", text(l), "close,minimize,maximize:");
    l.toSide(false);
    is("to the right", text(l), ":minimize,maximize,close");
    l.remove(Button::Maximize), l.add(Button::Maximize);
    is("on again at the right", text(l), ":minimize,maximize,close");
    l.remove(Button::Maximize), l.remove(Button::Minimize), l.add(Button::Maximize);
    is("beside close", text(l), ":maximize,close");
    l = parse("");
    l.place(Button::Close, true, 5);
    is("dragged over", text(l), "close:minimize,maximize");
    l.place(Button::Maximize, false, 0);
    is("dragged along", text(l), "close:maximize,minimize");
    std::printf(failed ? "%d failed\n" : "window_buttons ok\n", failed);
    return failed != 0;
}
