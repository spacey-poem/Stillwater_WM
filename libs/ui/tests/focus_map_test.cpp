// Where Tab, F6 and the arrows go (kit/focus_map.hpp), from the nodes alone.
#include "ui/kit/focus_map.hpp"
#include "ui/kit/ui.hpp"

#include <cstdio>

using namespace stillwater::ui::kit;

static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); ++failed; } } while (0)

namespace {
struct Win {
    std::vector<AccessNode> n;
    int group(const char *key, Role role, int parent = -1) {
        AccessNode g;
        g.key = std::string("g:") + key, g.parent = parent, g.is.role = role;
        n.push_back(g);
        return int(n.size()) - 1;
    }
    void add(const std::string &id, int parent, float x, float y, float w = 30, float h = 30, Role role = Role::Button, uint32_t more = 0,
             const char *name = "") {
        AccessNode a;
        a.id = id, a.key = "h:" + id, a.parent = parent, a.x = x, a.y = y, a.w = w, a.h = h;
        a.is.role = role, a.is.states = kAccPressable | more, a.is.name = name;
        n.push_back(a);
    }
};
// A titlebar drawn out of order with a search field in it, a sidebar with a button in a row, rows, a page.
Win window() {
    Win w;
    const int files = w.group("folder", Role::List);
    for (int k = 0; k < 6; ++k) w.add("file/" + std::to_string(k), files, 200.f + float(k % 3) * 100, 100.f + float(k / 3) * 100, 90, 90, Role::ListItem);
    const int side = w.group("sidebar", Role::List);
    w.add("place/home", side, 0, 60, 180, 36, Role::ListItem, 0, "Home");
    w.add("place/usb", side, 0, 100, 180, 48, Role::ListItem, kAccSelected, "Disk");
    w.add("eject/usb", side, 150, 110, 28, 28);
    w.add("place/docs", side, 0, 150, 180, 36, Role::ListItem, 0, "Documents");
    const int bar = w.group("titlebar", Role::ToolBar);
    w.add("close", bar, 760, 8);
    w.add("back", bar, 40, 8);
    w.add("forward", bar, 80, 8, 30, 30, Role::Button, kAccDisabled);
    w.add("filter", bar, 400, 8, 200, 30, Role::Entry);
    w.add("sort", bar, 700, 8);
    return w;
}
const FocusMap::Rules kRules{.scope = "", .order = {"titlebar", "sidebar", "folder", "page"}, .asDrawn = {"page"}, .skip = {}};
std::string walk(const FocusMap &m, int from, int dir, int steps, const std::string &home = "folder", FocusMap::Memory last = {}) {
    std::string s;
    for (int i = from; steps-- > 0;) {
        i = m.tab(i, dir, home, last);
        s += (s.empty() ? "" : " ") + (i < 0 ? std::string("-") : m[i].id);
    }
    return s;
}
}  // namespace

int main() {
    {   // One stop for a toolbar and a list, one for the field; regions in their order, round at the end
        const FocusMap m(window().n, kRules);
        CHECK(walk(m, m.findId("back"), 1, 4) == "filter place/usb file/0 back");
        CHECK(walk(m, m.findId("back"), -1, 4) == "file/0 place/usb filter back");
        CHECK(walk(m, -1, 1, 1) == "file/0" && walk(m, -1, -1, 1) == "place/usb");
        // Back to where a stop was left
        CHECK(walk(m, m.findId("filter"), -1, 1, "folder", {{m.stopOf(m.findId("sort")), "h:sort"}}) == "sort");
        CHECK(m[m.region(m.findId("filter"), 1, "folder", {})].id == "place/usb");
        CHECK(m[m.region(m.findId("file/2"), -1, "folder", {})].id == "place/usb");
        CHECK(m[m.region(m.findId("place/home"), -1, "folder", {})].id == "back");
        CHECK(m.findId("forward") < 0);
    }
    {   // Arrows: past the field, over the disabled one, into and out of a row's own button
        const FocusMap m(window().n, kRules);
        const auto go = [&](const char *from, int dx, int dy, bool wrap = false) {
            const int i = m.arrow(m.findId(from), dx, dy, wrap);
            return i < 0 ? std::string("-") : m[i].id;
        };
        CHECK(go("back", 1, 0) == "sort" && go("sort", -1, 0) == "back" && go("close", 1, 0) == "-" && go("back", 0, 1) == "-");
        CHECK(go("place/home", 0, 1) == "place/usb" && go("place/usb", 0, 1) == "place/docs" && go("place/usb", 1, 0) == "eject/usb");
        CHECK(go("eject/usb", -1, 0) == "place/usb" && go("eject/usb", 0, 1) == "place/docs" && go("place/docs", 0, -1) == "place/usb");
        CHECK(go("place/docs", 0, 1) == "-" && go("place/docs", 0, 1, true) == "place/home");
        CHECK(go("file/1", 0, 1) == "file/4" && go("file/4", 0, -1) == "file/1" && go("file/4", 1, 0) == "file/5");
        CHECK(m[m.end(m.findId("place/usb"), true)].id == "place/docs" && m[m.end(m.findId("sort"), false)].id == "back");
        CHECK(m[m.named(m.findId("place/home"), "d")].id == "place/usb" && m[m.named(m.findId("place/usb"), "D")].id == "place/docs");
        CHECK(m.named(m.findId("place/home"), "z") < 0);
    }
    {   // A page: each control a stop, as drawn; a run of numbered ones is one, read on past a row's end
        Win w;
        const int p = w.group("page", Role::Panel);
        w.add("page/a", p, 10, 10);
        for (int k = 0; k < 4; ++k) w.add("page/child/" + std::to_string(k), p, 10.f + float(k % 2) * 50, 50.f + float(k / 2) * 40);
        w.add("page/b", p, 400, 10);
        w.add("page/vol", p, 400, 50, 100, 20, Role::Slider);
        w.n.back().is.states = 0, w.n.back().is.range = {.to = 1};
        w.add("page/below", p, 400, 900, 30, 30, Role::Button, kAccHidden | kAccScrolled);
        w.add("page/under", p, 400, 80, 30, 30, Role::Button, kAccHidden);
        const FocusMap m(w.n, kRules);
        CHECK(walk(m, -1, 1, 6, "page") == "page/a page/child/0 page/b page/vol page/below page/a");
        CHECK(m[m.arrow(m.findId("page/child/1"), 1, 0, false)].id == "page/child/2");
        CHECK(m.roves(m.findId("page/child/1")) && !m.roves(m.findId("page/a")) && m.arrow(m.findId("page/a"), 0, 1, false) < 0);
        CHECK(m[m.nearest("page", 60, 95)].id == "page/child/3");
        // Past a stop's end the arrows go on to what lies that way; what floats over a page that scrolls hides nothing of it
        CHECK(m[m.beyond(m.findId("page/a"), 0, 1)].id == "page/child/0" && m[m.beyond(m.findId("page/b"), 0, 1)].id == "page/vol");
        CHECK(m.beyond(m.findId("page/a"), 0, -1) < 0);
        FocusMap::Rules r = kRules;
        r.under = {"page"};
        CHECK(m.findId("page/under") < 0 && FocusMap(w.n, r).findId("page/under") >= 0);
    }
    {   // A dialog holds the keyboard, by place whatever was drawn first; without it, it isn't there
        Win w = window();
        const int d = w.group("dlg", Role::Dialog);
        w.add("dlg/ok", d, 500, 400);
        w.add("dlg/cancel", d, 420, 400);
        w.add("dlg/field", d, 300, 300, 230, 40, Role::Entry, kAccFocused);
        FocusMap::Rules r = kRules;
        r.scope = "dlg";
        const FocusMap m(w.n, r);
        CHECK(m.typing() == m.findId("dlg/field"));
        CHECK(walk(m, m.typing(), 1, 3, "") == "dlg/cancel dlg/ok dlg/field" && walk(m, m.typing(), -1, 1, "") == "dlg/ok");
        CHECK(FocusMap(w.n, kRules).findId("dlg/ok") < 0);
    }
    {   // A menu opens on what is ticked in it, else on its first row
        Win w;
        const int g = w.group("menu", Role::Menu);
        w.add("menu/a", g, 0, 0, 200, 34, Role::MenuItem);
        w.add("menu/b", g, 0, 34, 200, 34, Role::CheckItem, kAccChecked);
        FocusMap::Rules r = kRules;
        r.scope = "menu";
        CHECK(FocusMap(w.n, r).entry() == 2 && FocusMap(w.n, r).entry(true) == 2);
        w.n[2].is.states &= ~uint32_t(kAccChecked);
        CHECK(FocusMap(w.n, r).entry() == 1);
    }
    {   // Its row has gone: the nearest of the same list, not what else is near
        Win w;
        const int g = w.group("folder", Role::Panel), l = w.group("songs", Role::List, g);
        w.add("play", g, 0, 90, 40, 40);
        w.add("song/4", l, 0, 200, 300, 40, Role::ListItem);
        w.add("song/5", l, 0, 240, 300, 40, Role::ListItem);
        const FocusMap m(w.n, kRules);
        CHECK(m[m.nearest("folder", 20, 100, "songs/*")].id == "song/4");
        CHECK(m[m.nearest("folder", 20, 100, "gone")].id == "play" && m[m.nearest("folder", 20, 100)].id == "play");
    }
    CHECK(FocusMap({}, kRules).tab(-1, 1, "folder", {}) < 0);
    std::printf(failed ? "%d failed\n" : "ok\n", failed);
    return failed != 0;
}
