// What a frame tells assistive technology (kit/access.hpp): no GPU, no bus, only the log and its nodes.
#include "ui/kit/access.hpp"
#include "ui/kit/ui.hpp"

#include <cstdio>

using namespace stillwater::ui::kit;

static int failed = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); ++failed; } } while (0)

namespace {
using R = AccessLog::Rect;
constexpr R kAll{0, 0, 800, 600};

struct Frame : AccessLog {
    void hit(const char *id, R b, uint32_t flags = kClick, R clipTo = kAll) { regions.push_back({id, b, clipTo, flags, group, order++}); }
    void say(const char *id, R b, Access a, bool part = false) { said.push_back({id, b, kAll, std::move(a), part, group, order++}); }
    void write(const char *s, R b, R clipTo = kAll, float size = 14) { runs.push_back({s, b, clipTo, size, group, order++, false, false}); }
    void icon(const char *s, R b) { runs.push_back({s, b, kAll, 20, group, order, false, true}); }
    int open(const char *key, Role role, const char *name = "") {
        groups.push_back({key, role, name, group, order++});
        const int was = group;
        group = int(groups.size()) - 1;
        return was;
    }
    std::vector<AccessNode> nodes() const { return buildAccess(*this, 800, 600); }
};
const AccessNode *byId(const std::vector<AccessNode> &n, const std::string &id) {
    for (const auto &a : n)
        if (a.id == id) return &a;
    return nullptr;
}
const AccessNode *byName(const std::vector<AccessNode> &n, const std::string &name) {
    for (const auto &a : n)
        if (a.is.name == name) return &a;
    return nullptr;
}
}  // namespace

int main() {
    {   // A row: its first text names it, the rest describes it; the text isn't a label as well
        Frame f;
        f.hit("row", {10, 10, 300, 56});
        f.write("Wi-Fi", {60, 16, 60, 18});
        f.write("Connected", {60, 36, 80, 16}, kAll, 12);
        const auto n = f.nodes();
        CHECK(n.size() == 1);
        CHECK(n[0].is.role == Role::Button && n[0].is.name == "Wi-Fi" && n[0].is.description == "Connected");
        CHECK(n[0].is.states == kAccPressable);
    }
    {   // A switch drawn in its row is the row's; in one that takes no press it stands alone, named by it
        Frame f;
        f.hit("row", {10, 10, 300, 40});
        f.write("Dark mode", {20, 20, 80, 18});
        f.say("row/sw", {250, 14, 48, 28}, {.role = Role::Toggle, .states = kAccCheckable | kAccChecked}, true);
        auto n = f.nodes();
        CHECK(n.size() == 1 && n[0].id == "row" && n[0].is.role == Role::Toggle && n[0].is.name == "Dark mode");
        CHECK(n.size() == 1 && (n[0].is.states & kAccChecked) && (n[0].is.states & kAccPressable));
        Frame g;
        g.say("row", {10, 10, 300, 40}, {.role = Role::ListItem, .name = "Dark mode"});
        g.say("row/sw", {250, 14, 48, 28}, {.role = Role::Toggle, .states = kAccCheckable}, true);
        n = g.nodes();
        const auto *sw = byId(n, "row/sw");
        CHECK(sw && sw->is.name == "Dark mode" && (sw->is.states & kAccDisabled) && !(sw->is.states & kAccPressable));
    }
    {   // Nothing drawn in it: the tooltip, else what is written beside it, else its glyph
        Frame f;
        f.hit("close", {700, 10, 36, 36});
        f.icon("close", {708, 18, 20, 20});
        f.tips["close"] = "Close\nEsc";
        f.write("Volume", {20, 104, 60, 18});
        f.hit("vol", {100, 100, 200, 28}, kDrag);
        f.say("vol", {100, 100, 200, 28}, {.role = Role::Slider, .range = {0, 100, 1, 40}});
        f.hit("star", {400, 100, 36, 36});
        f.icon("star_half", {408, 108, 20, 20});
        const auto n = f.nodes();
        CHECK(byId(n, "close") && byId(n, "close")->is.name == "Close");
        CHECK(byId(n, "vol") && byId(n, "vol")->is.name == "Volume" && !(byId(n, "vol")->is.states & kAccPressable));
        CHECK(byId(n, "star") && byId(n, "star")->is.name == "Star half");
        CHECK(byName(n, "Volume"));
    }
    {   // A field's text is its value, never its name; a secret's is what the component said
        Frame f;
        f.hit("pw", {10, 10, 300, 40}, kClick | kNoHover);
        f.say("pw", {10, 10, 300, 40}, {.role = Role::Password, .name = "Password", .text = "•••"});
        f.write("shown", {20, 20, 80, 18});
        const auto n = f.nodes();
        CHECK(n.size() == 1 && n[0].is.name == "Password" && n[0].is.text == "•••" && n[0].is.description.empty());
    }
    {   // A paragraph's lines are one label, in its group; a scrolled-out one is there but not shown
        Frame f;
        const int was = f.open("content", Role::Panel, "Display");
        f.write("The first line of it", {20, 100, 200, 18});
        f.write("and the second", {20, 118, 140, 18});
        f.write("Far below", {20, 900, 80, 18}, {0, 50, 800, 550});
        f.group = was;
        const auto n = f.nodes();
        CHECK(n.size() == 3 && n[0].is.role == Role::Panel && n[0].is.name == "Display");
        CHECK(n.size() == 3 && n[1].is.name == "The first line of it and the second" && n[1].parent == 0);
        CHECK(n.size() == 3 && (n[2].is.states & kAccHidden) && !(n[1].is.states & kAccHidden));
        CHECK(n[0].y == 100 && n[0].h == 36);  // as large as what is in view
    }
    {   // A dialog's scrim covers what is under it, and isn't a button; its first words name it
        Frame f;
        f.hit("under", {20, 20, 100, 40});
        f.write("Under", {30, 30, 60, 18});
        f.open("ask", Role::Dialog);
        f.hit("ask/scrim", kAll);
        f.hit("ask/card", {200, 150, 400, 300}, kClick | kNoHover);
        f.write("Delete it?", {220, 170, 100, 24});
        f.hit("ask/yes", {480, 400, 90, 32});
        f.write("Delete", {500, 408, 50, 16});
        const auto n = f.nodes();
        CHECK(byId(n, "under") && (byId(n, "under")->is.states & kAccHidden));
        CHECK(!byId(n, "ask/scrim") && !byId(n, "ask/card"));
        const auto *d = byName(n, "Delete it?");
        CHECK(d && d->is.role == Role::Dialog);
        CHECK(byId(n, "ask/yes") && !(byId(n, "ask/yes")->is.states & kAccHidden) && byId(n, "ask/yes")->is.name == "Delete");
    }
    {   // Labels keep their key while only their numbers change; a file's is its path, not its place
        Frame a, b;
        a.write("Battery 42%", {10, 10, 90, 18});
        b.write("Battery 43%", {10, 10, 90, 18});
        CHECK(a.nodes()[0].key == b.nodes()[0].key);
        Frame f;
        f.hit("file/3", {10, 10, 90, 90});
        f.say("file/3", {10, 10, 90, 90}, {.role = Role::ListItem, .name = "a.txt", .key = "file:/x/a.txt"});
        const auto n = f.nodes();
        CHECK(n.size() == 1 && n[0].key == "k:file:/x/a.txt" && n[0].id == "file/3");
    }
    {   // An elided text is told whole
        Frame f;
        f.whole["Quart…"] = "Quarterly report";
        CHECK(f.whole.size() == 1);
        f.clear();
        CHECK(f.whole.empty() && f.order == 0);
    }
    std::printf(failed ? "%d failed\n" : "ok\n", failed);
    return failed ? 1 : 0;
}
