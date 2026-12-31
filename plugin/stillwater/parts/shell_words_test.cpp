#include "shell_words.hpp"

#include "services/palette_controller.hpp"
#include "shell_ui/prompts/card_words.hpp"

#include <cstdio>

using namespace stillwater;
static int failed = 0;
static void is(int line, const std::string &got, const std::string &want) {
    if (got != want) std::printf("FAIL %d: \"%s\", not \"%s\"\n", line, got.c_str(), want.c_str()), ++failed;
}
#define IS(a, b) is(__LINE__, a, b)

int main() {
    svc::PaletteModel m;
    svc::PaletteController c(m);
    iface::PaletteWords w;
    c.opened();
    IS(w.look(c, m), "Command palette. Type an app, a window or a command");
    m.feed("provider a AppLauncher ff,Firefox,Web%20browser,,ff,0;fi,Files,,,fi,0 ff=open,Open,,,ff,0/p,Private,,,p,0/by,From%20Fedora,,,,0 -");
    m.feed("provider r Running%20Apps switch_1,Tide,Notes,,switch%3A1,0 - -");
    m.feed("provider s Settings dark,Dark%20mode,,,x,0 - dark=on,On,,,setval%3Aon,0/off,Off,Now,,setval%3Aoff,0");
    c.modelChanged();
    IS(w.look(c, m), "Tide, Notes, window, 1 of 1");
    IS(w.look(c, m), "");  // nothing new
    c.edited("fi");
    IS(w.look(c, m), "Firefox, Web browser, app, 1 of 2");
    c.down();
    IS(w.look(c, m), "Files, app, 2 of 2");
    c.edited("fire");
    IS(w.look(c, m), "Firefox, Web browser, app, 1 of 1");
    c.edited("firef");
    IS(w.look(c, m), "");
    c.edited("fi");
    IS(w.look(c, m), "Firefox, Web browser, app, 1 of 2");
    c.edited("fire");
    w.look(c, m);
    c.tab();
    IS(w.look(c, m), "Menu of Firefox, From Fedora. Open, 1 of 3");
    c.down();
    IS(w.look(c, m), "Private, 2 of 3");
    c.escape();
    IS(w.look(c, m), "Firefox, Web browser, app, 1 of 1");
    c.edited("zzz");
    IS(w.look(c, m), "Nothing found");
    c.edited("stng");
    c.edited("stng ");
    IS(w.look(c, m), "Settings. Dark mode, opens a list, 1 of 1");
    c.enter();
    IS(w.look(c, m), "Settings, Dark mode. On, Dark mode, 1 of 2");
    c.down();
    IS(w.look(c, m), "Off, Now, 2 of 2");
    c.escape(), c.escape(), c.escape();
    c.edited("calc 2^");
    w.look(c, m);
    c.edited("calc 2^10");
    IS(w.look(c, m), "equals 1024");
    w.end();
    IS(w.look(c, m).substr(0, 15), "Command palette");

    IS(iface::switcherWords("Inbox", "Mail", "workspace 2", 0, 4), "Inbox, Mail, workspace 2, 1 of 4");
    IS(iface::switcherWords("Tide - Firefox", "Firefox", "", 1, 2), "Tide - Firefox, 2 of 2");
    IS(iface::switcherWords("", "Mail", "home", 0, 2), "Mail, home, 1 of 2");
    using namespace ui::kit;
    iface::PopoutWords p;
    AccessNode n;
    n.key = "a", n.is = {.role = Role::Toggle, .name = "Sound", .description = "45% · Speakers", .states = kAccCheckable | kAccChecked};
    IS(p.look("Control", "", n), "Control. Sound, 45%, Speakers, on");
    IS(p.look("Control", "", n), "");
    n.is.states = kAccCheckable, n.is.description = "Muted";
    IS(p.look("Control", "", n), "off");
    n.key = "b", n.is = {.role = Role::Slider, .name = "Volume", .range = {0, 150, 5, 45}};
    IS(p.look("Control", "", n), "Volume, 45 percent");
    n.is.range.value = 50;
    IS(p.look("Control", "", n), "50 percent");
    n.key = "c", n.is = {.role = Role::Radio, .name = "Saver", .states = kAccCheckable | kAccChecked};
    IS(p.look("Battery", "78%, 2 h left, POWER MODE", n), "Battery. 78%, 2 h left, Power mode. Saver, selected");
    n.key = "d", n.is = {.role = Role::Button, .name = "Lock"};
    IS(p.look("Battery", "", n), "Lock, button");

    // A password asked for: wrong, checked, asked again; a finger first, then the password.
    iface::CardTeller t;
    ui::CardWords k{.what = "Authentication required. To install", .once = "Escape: cancel", .at = "Password, Mira", .note = {}, .again = 0};
    IS(t.look(1, k), "Authentication required. To install. Password, Mira. Escape: cancel");
    IS(t.look(1, k), "");
    k.at.clear();
    IS(t.look(1, k), "");  // being checked
    k.note = "That didn't work. Try again.", k.again = 1;
    IS(t.look(1, k), "That didn't work. Try again.");
    k.at = "Password, Mira";
    IS(t.look(1, k), "");  // the same field: the error isn't cut off
    k.again = 2;
    IS(t.look(1, k), "That didn't work. Try again.");
    k = {.what = "Authentication required. To mount", .once = "Escape: cancel", .at = "Touch the reader", .note = {}, .again = 0};
    IS(t.look(2, k), "Authentication required. To mount. Touch the reader. Escape: cancel");
    k.at = "Password, Mira";
    IS(t.look(2, k), "Password, Mira");
    t.end();
    k = {.what = "Shut down?", .once = "Enter: Shut down", .at = {}, .note = {}, .again = 0};
    IS(t.look(2, k), "Shut down? Enter: Shut down");

    std::puts(failed ? "failed" : "ok");
    return failed != 0;
}
