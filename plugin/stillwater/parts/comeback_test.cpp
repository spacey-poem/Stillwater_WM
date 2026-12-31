// The windows of a core that is gone, found again on the next (parts/comeback.hpp).
#include "comeback.hpp"

#include <cstdio>
#include <sstream>
#include <unistd.h>

using namespace stillwater::iface;

static int fails = 0;
static void check(const char *what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}
static void feed(Comeback &c, const std::string &text) {
    std::istringstream in(text);
    for (std::string l, kind; std::getline(in, l);) {
        std::istringstream f(l);
        std::getline(f, kind, '\t');
        c.line(kind, f);
    }
}

int main() {
    std::ostringstream o;
    // Workspace 2: two lanes, 5 | 6 over 7. Workspace 3: 8. One in the tray, one on a monitor, two of a browser.
    TileTree a, b;
    a.setSpace({{0, 0, 1900, 1100}, 10, {}, {}});
    a.take(0, {});
    std::istringstream two("N 0 2 0.6 1 5 1 0.4 2 6 0.7 7 0.3"), three("N 0 1 1 1 8 1");
    check("the trees read", a.load(two) && b.load(three));
    o << "tiles\t2\t", a.save(o), o << '\n';
    o << "tiles\t3\t", b.save(o), o << '\n';
    Comeback::save(o, {5, 100, 1000, 2, 0, false, false, "", "term", "one \"quoted\" \\ and\ta tab", {}, 0});
    Comeback::save(o, {6, 101, 1001, 2, 0, false, false, "", "edit", "a file\nof two lines", {}, 0});
    Comeback::save(o, {7, 100, 1000, 2, 0, false, false, "", "term", "two", {}, 0});
    Comeback::save(o, {8, 102, 1002, 3, 0, false, false, "", "web", "News", {}, 0});
    Comeback::save(o, {9, 102, 1002, 0, 4, true, false, "", "web", "Mail", {}, 0});
    Comeback::save(o, {10, 103, 1003, 0, 0, false, false, "DP-2", "", "no app id", {}, 0});
    o << "was-active\t2 0 6\nfloat-user\t10 1 2 3 4\non-top\t10 1\n";
    Comeback c;
    feed(c, o.str());
    check("no scopes said, none to stop", c.takeScopes([](const Comeback::Was &) { return true; }).empty());
    c.alive = [](uint32_t pid) -> uint64_t { return pid == 100 ? 1000 : pid == 101 ? 77 : 0; };  // 101 is somebody else's now
    check("six windows, whatever their titles", c.all().size() == 6 && c.all()[0].title == "one \"quoted\" \\ and a tab" && c.all()[1].title == "a file of two lines");
    check("the rest", c.active == 2 && c.focused == 6 && c.floats.count(10) && c.onTop[10] && c.all()[5].output == "DP-2" && c.all()[4].fixed == 4);
    const auto none = [](uint64_t) { return false; };
    const auto any = [](uint64_t) { return true; };

    check("another program", !c.claim(50, 200, 5, "other", "two"));
    const auto *w = c.claim(51, 100, 1000, "term", "two");
    check("by its process and title", w && w->id == 7);
    check("alone in its tree", c.lanes(*w, none).windows() == std::vector<uint64_t>{51});
    check("the same number with another start isn't it", !c.claim(52, 100, 999, "term", "three"));
    w = c.claim(53, 100, 1000, "term", "a new title");
    check("by its process alone", w && w->id == 5);
    check("two lanes again", c.lanes(*w, any).lanes().size() == 2 && c.lanes(*w, any).lanes()[0].tiles[0].id == 53);
    check("asked again: the same", c.claim(53, 1, 1, "x", "y") == w);
    check("a title of a program that lives isn't enough", !c.claim(54, 300, 9, "term", "one"));
    w = c.claim(55, 301, 9, "edit", "a file\nof two lines");
    check("its process ended: by app and title", w && w->id == 6);
    const auto l = c.lanes(*w, any);
    check("all three as they were", l.lanes().size() == 2 && l.lanes()[0].weight == 0.6 && l.lanes()[1].tiles.size() == 2 && l.lanes()[1].tiles[0].id == 55 &&
                                        l.lanes()[1].tiles[0].weight == 0.7 && l.lanes()[1].tiles[1].id == 51);
    check("one of them closed since", c.lanes(*w, [](uint64_t id) { return id != 53; }).lanes().size() == 1);

    check("what ended, once each, named only", c.ended() == std::vector<std::string>{"web"});
    check("another title: not it", !c.claim(56, 400, 9, "web", "New tab"));
    c.reopening("web");
    w = c.claim(57, 400, 9, "web", "Mail");
    check("opened again: the title first", w && w->id == 9 && w->minimized);
    w = c.claim(58, 400, 9, "web", "New tab");
    check("then any", w && w->id == 8);
    check("no more than it had", !c.claim(59, 400, 9, "web", "New tab") && c.ended().empty());

    Comeback bad;
    feed(bad, "was\t\nwas\t1 2\ntiles\tx\ntiles\t1\t N 0 9999999 1\nout-tiles\t3\t N 1 1 -1 1 4 1\nwas-active\tq\nfloat-user\t1\n\nwas\t1 2 3 4 5 1 0 \"\" \"a");
    check("nonsense is no window", !bad.on() && bad.floats.empty() && !bad.claim(1, 2, 3, "a", "b"));
    check("a process's start", Comeback::procStart(uint32_t(getpid())) > 0 && Comeback::procStart(0) == 0 && Comeback::procStart(0x7ffffff0) == 0);
    // What an ended program left running.
    std::ostringstream left;
    Comeback::save(left, {1, 100, 1000, 0, 0, false, false, "", "lm", "a", {"app-myshell-LM-1.scope", "app-org.chromium.Chromium-100.scope"}, 0});
    Comeback::save(left, {2, 100, 1000, 0, 0, false, false, "", "lm", "b", {"app-myshell-LM-1.scope"}, 0});
    Comeback::save(left, {3, 101, 1001, 0, 0, false, false, "", "lm", "lives", {"app-myshell-LM-2.scope"}, 0});
    Comeback::save(left, {4, 102, 1002, 0, 0, false, false, "", "other", "", {"app-myshell-other-1.scope"}, 0});
    Comeback d;
    feed(d, left.str());
    d.alive = [](uint32_t pid) -> uint64_t { return pid == 101 ? 1001 : 0; };
    const auto lm = [](const Comeback::Was &w) { return w.app == "lm"; };
    check("the scopes of an app that ended, each once", d.takeScopes(lm) == std::vector<std::string>{"app-myshell-LM-1.scope", "app-org.chromium.Chromium-100.scope"});
    check("only once", d.takeScopes(lm).empty());
    Comeback e;
    feed(e, "free-ws\t2\nfree-ws\tx\nfree-ws\t5");
    check("the workspaces that floated", e.floating == std::set<uint32_t>{2, 5});
    std::printf("%d failed\n", fails);
    return fails != 0;
}
