// The palette's model, controller and calculator against the shell's
// behaviour (core/commandpalette.cpp, PaletteBody.qml, core/calculator.cpp).
// Built with -DMYSHELL_TESTS=ON; run build/.../palette_model_test.

#include "services/calculator.hpp"
#include "services/palette_controller.hpp"
#include "services/palette_model.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>

namespace {

int failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const auto va = (a);                                                               \
        const auto vb = (b);                                                               \
        if (!(va == vb)) {                                                                 \
            std::printf("FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);             \
            ++failures;                                                                    \
        }                                                                                  \
    } while (0)

std::string enc(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += char(c);
        else o += '%', o += hex[c >> 4], o += hex[c & 15];
    }
    return o;
}

struct E {
    std::string id, text, desc, icon, action;
};

std::string entries(const std::vector<E> &v, char sep) {
    if (v.empty()) return "-";
    std::string o;
    for (const E &e : v) {
        if (!o.empty()) o += sep;
        o += enc(e.id) + ',' + enc(e.text) + ',' + enc(e.desc) + ',' + enc(e.icon) + ',' + enc(e.action) + ",0";
    }
    return o;
}

std::string nested(const std::vector<std::pair<std::string, std::vector<E>>> &v) {
    if (v.empty()) return "-";
    std::string o;
    for (auto &[parent, list] : v) {
        if (!o.empty()) o += ';';
        o += enc(parent) + '=' + entries(list, '/');
    }
    return o;
}

std::string provider(const std::string &pid, const std::string &group, const std::vector<E> &items,
                     const std::vector<std::pair<std::string, std::vector<E>>> &ctx = {},
                     const std::vector<std::pair<std::string, std::vector<E>>> &kids = {}) {
    return "provider " + enc(pid) + ' ' + enc(group) + ' ' + entries(items, ';') + ' ' + nested(ctx) + ' ' + nested(kids);
}

std::vector<std::string> texts(const stillwater::svc::PaletteModel &m) {
    std::vector<std::string> v;
    for (const auto &r : m.rows()) v.push_back(r.e->text);
    return v;
}

void feedSample(stillwater::svc::PaletteModel &m) {
    m.feed(provider("provider_1", "AppLauncher",
                    {{"firefox", "Firefox", "Web browser", "firefox", "firefox.desktop"},
                     {"code", "Visual Studio Code", "Editor", "code", "code.desktop"},
                     {"term", "Terminal", "Command line", "utilities-terminal", "term.desktop"}},
                    {{"firefox", {{"open", "Open", "", "open_in_new", "firefox.desktop"},
                                  {"private", "New Private Window", "", "visibility_off", "action:private:firefox"},
                                  {"info", "Installed from Fedora", "", "info", ""}}}}));
    m.feed(provider("provider_2", "Settings",
                    {{"setting:dark", "Dark mode", "Appearance · On", "symbol:dark_mode", "setting:dark"},
                     {"setting:dim", "Screen dim", "Power · 2 min", "symbol:brightness_low", "setting:dim"}},
                    {{"setting:dark", {{"open", "Open in Settings", "", "settings", "opensettings:appearance"}}}},
                    {{"setting:dark", {{"dark:off", "Off", "Light theme", "", "setval:dark:0"}, {"dark:on", "On", "Current", "", "setval:dark:1"}}},
                     {"setting:dim", {{"dim:1", "1 min", "", "", "setval:dim:60"}, {"dim:5", "5 min", "", "", "setval:dim:300"}}}}));
    m.addGroup("Scratchpad", "scpd");  // a plugin's group (the scratchpad package)
    m.feed(provider("provider_3", "Scratchpad",
                    {{"continue", "Continue current page", "", "symbol:edit_note", "continue"},
                     {"search", "Search the scratchpad", "", "symbol:search", "query:search"}}));
    m.feed(provider("provider_4", "This App",
                    {{"app", "Firefox", "", "", ""}, {"edit", "Edit", "", "", ""}}, {},
                    {{"edit", {{"m1", "Paste", "Ctrl+V", "", "menu:1"}, {"m2", "Copy", "Ctrl+C", "", "menu:2"}}}}));
}

void testMatcher() {
    using utf8::fold;
    // The manager's numbers: "f" at the start of "Firefox" is 10 + 15.
    CHECK_EQ(stillwater::svc::fuzzyScore(fold("f"), fold("Firefox")), 25);
    // "ff": F (25), then f in "fox" after 'e' (10, no bonus).
    CHECK_EQ(stillwater::svc::fuzzyScore(fold("ff"), fold("Firefox")), 35);
    // Greedy: the first s is in "Visual" (10), the c starts "Code" (25).
    CHECK_EQ(stillwater::svc::fuzzyScore(fold("vsc"), fold("Visual Studio Code")), 60);
    CHECK_EQ(stillwater::svc::fuzzyScore(fold("zz"), fold("Firefox")), 0);
    CHECK_EQ(stillwater::svc::fuzzyScore(fold(""), fold("x")), 1);
    CHECK_EQ(stillwater::svc::fuzzyScore(fold("é"), fold("Écran")), 25);
    const auto at = stillwater::svc::fuzzyPositions(fold("vsc"), fold("Visual Studio Code"));
    CHECK((at == std::vector<int>{0, 2, 14}));
}

// "agent", an app, then a sentence (glue/web_agent_glue.cpp).
void testAsks() {
    stillwater::svc::PaletteModel m;
    m.clock = [] { return int64_t(1'000'000'000'000); };
    feedSample(m);
    m.addGroup("AI Agent", "agent", true);
    m.addWord("agnt", "AI Agent");
    m.feed(provider("plugin.agent", "AI Agent", {{"chrome", "Google Chrome", "", "", ""}, {"text", "Text Editor", "", "", ""}}, {},
                    {{"chrome", {{"ask:chrome", "What should it do?", "", "", "query:run"}}}, {"text", {{"ask:text", "What should it do?", "", "", "query:run"}}}}));
    m.feed("meta a=AppLauncher AppLauncher,,apps");  // the shell's tables: ours stay
    CHECK_EQ(m.scopeFor("agnt"), std::string("AI Agent"));
    CHECK_EQ(m.scopeFor("Agent"), std::string("AI Agent"));
    CHECK(!m.keepsRecents("plugin.agent"));
    m.search("text editor");
    CHECK(texts(m).empty());  // only by its word
    stillwater::svc::PaletteController c(m);
    c.opened();
    std::string typed;
    const auto type = [&](const std::string &s) {
        for (char ch : s) typed = c.text() + ch, c.edited(typed);
    };
    type("agent ");
    CHECK((texts(m) == std::vector<std::string>{"Google Chrome", "Text Editor"}));
    type("chrome ");
    CHECK(m.levelAsks());
    CHECK((texts(m) == std::vector<std::string>{"What should it do?"}));
    c.takeActions();
    c.enter();
    CHECK(c.takeActions().empty());  // nothing said yet
    type("Play the latest: a  b");
    CHECK((texts(m) == std::vector<std::string>{"Play the latest: a  b"}));
    c.enter();
    bool ran = false;
    for (const auto &a : c.takeActions())
        if (a.kind == stillwater::svc::PaletteAction::Activate) ran = a.a == "plugin.agent" && a.b == "ask:chrome" && a.c == "query:run:Play the latest: a  b";
    CHECK(ran);
}

void testSearch() {
    stillwater::svc::PaletteModel m;
    m.clock = [] { return int64_t(1'000'000'000'000); };
    feedSample(m);
    CHECK_EQ(m.providerCount(), size_t(4));

    m.search("fire");
    // "This App" is scopedOnly: its Firefox row stays out of the plain search.
    CHECK((texts(m) == std::vector<std::string>{"Firefox"}));

    m.search("stng dark");
    CHECK(m.prefixScoped());
    CHECK((texts(m) == std::vector<std::string>{"Dark mode"}));

    m.search("stng");
    CHECK((texts(m) == std::vector<std::string>{"Dark mode", "Screen dim"}));

    // The query row: "scpd hello" lists the row as "<text> for “hello”".
    m.search("scpd hello");
    bool queryRow = false;
    for (const auto &r : m.rows())
        if (r.e->action == "query:search:hello") queryRow = r.e->text == "Search the scratchpad for “hello”";
    CHECK(queryRow);

    // Categories.
    m.search(">");
    CHECK(m.rows().size() >= 9);
    CHECK_EQ(*m.rows()[0].group, std::string("Categories"));
    m.search("> sett");
    CHECK_EQ(m.rows()[0].e->text, std::string("Settings"));

    // Recent: empty box, within two days.
    m.feed("recent provider_1,code," + std::to_string(int64_t(1'000'000'000'000) - 1000));
    m.search("");
    CHECK((texts(m) == std::vector<std::string>{"Visual Studio Code", "Menus of Firefox"}));
    CHECK_EQ(*m.rows()[0].group, std::string("Recent"));

    // This App searches its tree: "this paste" finds Edit › Paste.
    m.search("this paste");
    CHECK(!m.rows().empty() && m.rows()[0].e->text == "Paste" && m.rows()[0].e->desc == "Edit · Ctrl+V");

    // Grouping: the best provider first.
    m.search("e");
    CHECK(!m.rows().empty());
}

// With no prefix: apps, windows and the front app's menus, one row for the rest, and the rest itself when they have nothing.
void testEveryday() {
    using namespace stillwater::svc;
    PaletteModel m;
    m.clock = [] { return int64_t(1'000'000'000'000); };
    feedSample(m);
    m.feed(provider("plugin.running", "Running Apps",
                    {{"switch_3", "Harbour notes", "Text Editor", "", "switch:3"}, {"switch_2", "Tide tables", "Firefox · minimized", "", "switch:2"}, {"switch_1", "Dark room", "Firefox", "", "switch:1"}}));
    m.setFront("switch_1");
    m.search("");
    CHECK((texts(m) == std::vector<std::string>{"Harbour notes", "Tide tables", "Menus of Firefox"}));  // not the one in front
    CHECK_EQ(*m.row(0)->group, std::string("Open windows"));
    CHECK(m.availableGroups().empty());
    m.feed("recent plugin.running,switch_2," + std::to_string(int64_t(1'000'000'000'000) - 1000));
    CHECK((texts(m) == std::vector<std::string>{"Tide tables", "Harbour notes", "Menus of Firefox"}));  // once

    m.search("fire");  // the app, and its windows by whose they are
    CHECK((texts(m) == std::vector<std::string>{"Firefox", "Tide tables", "Dark room"}));
    m.search("paste");
    CHECK((texts(m) == std::vector<std::string>{"Paste"}));
    CHECK_EQ(m.row(0)->e->desc, std::string("Edit · Ctrl+V"));
    m.search("aste");
    CHECK(m.rows().empty() || m.row(0)->e->text != "Paste");

    m.search("dark");
    CHECK((texts(m) == std::vector<std::string>{"Dark room", "1 more in Settings"}));
    m.search("dim");  // nothing everyday: Settings by itself
    CHECK(!m.rows().empty() && m.row(0)->e->text == "Screen dim" && m.row(int(m.rows().size()) - 1)->e->id != "more");

    PaletteController c(m);
    c.opened();
    c.edited("dark");
    CHECK_EQ(c.chips().size(), size_t(1));
    c.down();
    c.takeActions();
    c.enter();
    CHECK(c.takeActions().empty());
    CHECK((texts(m) == std::vector<std::string>{"Dark room", "Dark mode"}) || (texts(m) == std::vector<std::string>{"Dark mode", "Dark room"}));
    CHECK(m.row(c.current()) && m.row(c.current())->e->text == "Dark mode");
    CHECK_EQ(c.text(), std::string("dark"));
    c.edited("");
    c.edited("dark");
    CHECK_EQ(m.rows().back().e->id, std::string("more"));  // the next search is a small one again

    // A word that is a list's and an app's: the app, and the way to the list; Space still goes into it.
    m.feed(provider("provider_9", "AppLauncher", {{"set", "Settings", "Preferences", "", "set.desktop"}, {"clocks", "Clocks", "", "", "c"}, {"lo", "LibreOffice Writer", "", "", "w"}, {"gp", "GParted", "", "", "g"}}));
    m.search("settings");
    CHECK((texts(m) == std::vector<std::string>{"Settings", "All of Settings"}));
    m.search("stng");
    CHECK((texts(m) == std::vector<std::string>{"Dark mode", "Screen dim"}));
    c.edited("");
    c.edited("settings");
    c.edited("settings ");
    CHECK_EQ(m.scope(), std::string("Settings"));
    c.escape();

    // A word starts at a capital too, never in the middle.
    m.feed(provider("plugin.session", "Session", {{"lock", "Lock the screen", "", "", "lock"}}));
    m.search("office");
    CHECK_EQ(m.row(0)->e->text, std::string("LibreOffice Writer"));
    m.search("parted");
    CHECK_EQ(m.row(0)->e->text, std::string("GParted"));
    m.search("lock");
    CHECK_EQ(m.row(0)->e->text, std::string("Lock the screen"));
    m.search("file");  // nobody lists files: no empty list for it
    for (const auto &r : m.rows()) CHECK(*r.group != "Unified Files");
    m.search("copy");
    CHECK(!m.rows().empty() && m.row(0)->e->text == "Copy");
}

void testTree() {
    stillwater::svc::PaletteModel m;
    feedSample(m);
    m.setScope("Settings");
    m.search("dark");
    CHECK_EQ(m.rows()[0].e->text, std::string("Dark mode"));
    CHECK(m.descend(0));
    CHECK((m.treePath() == std::vector<std::string>{"Settings", "Dark mode"}));
    CHECK((texts(m) == std::vector<std::string>{"Off", "On"}));
    m.search("light");  // the description fallback, at half score
    CHECK((texts(m) == std::vector<std::string>{"Off"}));
    // A push that drops the level's item takes the tree back.
    m.feed(provider("provider_2", "Settings", {{"setting:dim", "Screen dim", "", "", "setting:dim"}}));
    CHECK_EQ(m.treeDepth(), 0);
    CHECK(m.scope().empty());
}

void testController() {
    stillwater::svc::PaletteModel m;
    feedSample(m);
    stillwater::svc::PaletteController c(m);
    c.opened();
    auto acts = c.takeActions();
    CHECK(!acts.empty() && acts[0].kind == stillwater::svc::PaletteAction::Opened);

    // stng + Space locks; dark + Space descends; off + Enter applies.
    auto type = [&](const std::string &s) {
        for (char ch : s) c.edited(c.text() + ch);
    };
    type("stng ");
    CHECK_EQ(m.scope(), std::string("Settings"));
    CHECK(c.text().empty());
    type("dark ");
    CHECK_EQ(m.treeDepth(), 1);
    type("off");
    c.enter();
    acts = c.takeActions();
    CHECK(acts.size() == 2 && acts[0].kind == stillwater::svc::PaletteAction::Activate && acts[0].c == "setval:dark:0"
          && acts[0].d == "setting:dark" && acts[1].kind == stillwater::svc::PaletteAction::Close);

    // Backspace on the empty level backs out with its text back.
    c.closed();
    c.opened();
    c.takeActions();
    type("stng dark");
    CHECK_EQ(m.scope(), std::string("Settings"));
    c.edited("dar");  // (an edit that isn't a space)
    CHECK(m.treeDepth() == 0);
    c.edited("");
    CHECK(c.backspaceOnEmpty());
    CHECK_EQ(c.text(), std::string("stng"));
    CHECK(m.scope().empty());

    // A space in a plain search is typed.
    c.closed();
    c.opened();
    type("visual stu");
    CHECK_EQ(c.text(), std::string("visual stu"));
    CHECK_EQ(m.rows()[0].e->text, std::string("Visual Studio Code"));

    // Tab: the menu of the selected item; detail rows are skipped.
    c.closed();
    c.opened();
    c.takeActions();
    type("fire");
    c.tab();
    CHECK_EQ(c.contextRow(), 0);
    CHECK_EQ(c.contextIndex(), 0);
    c.down();
    CHECK_EQ(c.contextIndex(), 1);
    c.down();  // past the detail row, wrapping
    CHECK_EQ(c.contextIndex(), 0);
    c.up();
    c.enter();
    acts = c.takeActions();
    CHECK(!acts.empty() && acts[0].kind == stillwater::svc::PaletteAction::Activate && acts[0].c == "action:private:firefox");

    // Tab on an empty box: categories.
    c.closed();
    c.opened();
    c.tab();
    CHECK_EQ(c.text(), std::string("> "));
    CHECK_EQ(*m.rows()[0].group, std::string("Categories"));

    // A push that keeps the rows keeps the selection and the open menu.
    c.closed();
    c.opened();
    type("fire");
    c.tab();
    feedSample(m);
    c.modelChanged();
    CHECK_EQ(c.contextRow(), 0);

    // Escape peels: menu, then text, then close.
    c.escape();
    CHECK_EQ(c.contextRow(), -1);
    c.escape();
    CHECK(c.text().empty());
    c.takeActions();
    c.escape();
    acts = c.takeActions();
    CHECK(!acts.empty() && acts.back().kind == stillwater::svc::PaletteAction::Close);

    // The calculator: calc 2^10, Enter copies and closes.
    c.closed();
    c.opened();
    c.takeActions();
    type("calc 2^10");  // "calc" + Space locks to the calculator: the box holds the expression
    CHECK(c.calcMode());
    CHECK_EQ(m.scope(), std::string("Calculator"));
    CHECK(c.calcResult().ok && c.calcResult().text == "1024");
    c.edited("2^10 +");  // unfinished: the last answer stays, stale
    CHECK(c.calcStale() && c.calcShown() && c.calcShown()->text == "1024");
    c.edited("2^10");
    c.enter();
    acts = c.takeActions();
    CHECK(acts.size() == 2 && acts[0].kind == stillwater::svc::PaletteAction::Copy && acts[0].a == "1024");

    // Pasted whole, unlocked: "calc 3*4" is calc mode too.
    c.closed();
    c.opened();
    c.edited("calc 3*4");
    CHECK(c.calcMode() && c.calcResult().text == "12");
}

void testCalculator() {
    stillwater::svc::Calculator calc;
    auto v = [&](const char *e) { return calc.evaluate(e); };
    CHECK_EQ(v("2^10").text, std::string("1024"));
    CHECK_EQ(v("0.1 + 0.2").text, std::string("0.3"));
    CHECK_EQ(v("15% * 80").text, std::string("12"));
    CHECK_EQ(v("10 % 3").text, std::string("1"));
    CHECK_EQ(v("5!").text, std::string("120"));
    CHECK_EQ(v("0xff + 1").text, std::string("256"));
    CHECK_EQ(v("2pi").text, std::string("6.28318530718"));
    CHECK_EQ(v("sqrt 2").text, std::string("1.41421356237"));
    CHECK_EQ(v("3(4+1)").text, std::string("15"));
    CHECK_EQ(v("-2^2").text, std::string("-4"));
    CHECK_EQ(v("(1+2").text, std::string("3"));
    CHECK_EQ(v("2 × 3 ÷ 4").text, std::string("1.5"));
    CHECK_EQ(v("log(8, 2)").text, std::string("3"));
    CHECK(v("2 +").incomplete);
    CHECK_EQ(v("1/0").error, std::string("Division by zero"));
    CHECK_EQ(v("foo").error, std::string("Unknown name “foo”"));
    const auto big = v("123456789");
    CHECK_EQ(big.forms[0].text, std::string("123,456,789"));
    CHECK_EQ(big.forms[1].label, std::string("Plain"));
    const auto frac = v("3.75");
    bool fraction = false, sci = false;
    for (const auto &f : frac.forms) fraction |= f.label == "Fraction" && f.text == "15/4  =  3 3/4";
    for (const auto &f : big.forms) sci |= f.label == "Scientific" && f.text == "1.23456789 × 10⁸" && f.copy == "1.23456789e8";
    CHECK(fraction);
    CHECK(sci);
    const auto hex = v("255");
    bool hexForm = false;
    for (const auto &f : hex.forms) hexForm |= f.label == "Hex" && f.text == "0xFF" && f.copy == "0xFF";
    CHECK(hexForm);
    calc.remember(42);
    CHECK_EQ(v("ans + 1").text, std::string("43"));
}

void bench() {
    stillwater::svc::PaletteModel m;
    std::vector<E> apps;
    for (int i = 0; i < 600; ++i) apps.push_back({"app" + std::to_string(i), "Application number " + std::to_string(i), "Some description here", "icon", "a"});
    m.feed(provider("provider_1", "AppLauncher", apps));
    const char *queries[] = {"a", "ap", "app", "appl", "num", "n 4", "zzz"};
    const auto t0 = std::chrono::steady_clock::now();
    int n = 0;
    for (int k = 0; k < 200; ++k)
        for (const char *q : queries) m.search(q), ++n;
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / n;
    std::printf("search over 600 items: %.1f us per query\n", us);
}

}  // namespace

// A plugin's group isn't stashed (it is fetched again on the next opening): restored from the
// stash, the model holds no "Scratchpad" that would then count as the system's own.
void testStash() {
    stillwater::svc::PaletteModel m;
    m.clock = [] { return int64_t(1'000'000'000'000); };
    feedSample(m);
    stillwater::svc::PaletteModel back;
    for (const std::string &line : m.stash()) back.feed(line);
    CHECK_EQ(back.providerCount(), size_t(3));
    const auto titles = back.systemTitles();
    CHECK(std::find(titles.begin(), titles.end(), "Scratchpad") == titles.end());
    CHECK(std::find(titles.begin(), titles.end(), "Settings") != titles.end());
}

void testKeys() {
    using namespace stillwater::svc;
    const auto score = [](const char *q, const char *d) { return paletteKeysScore(paletteKeysOf(q), d); };
    CHECK_EQ(score("ctrl+shift+t", "Ctrl+Shift+T"), 1000);
    CHECK_EQ(score("Control Shift T", "button · Tabs · Ctrl+Shift+T"), 1000);
    CHECK_EQ(score("shift+ctrl+t", "Ctrl+Shift+T"), 1000);
    CHECK(score("ctrl+t", "Ctrl+T") > score("ctrl+t", "Ctrl+Shift+T"));
    CHECK(score("ctrl+t", "Ctrl+Shift+T") > 0);
    CHECK(score("ctrl+shi", "Ctrl+Shift+T") > 0);
    CHECK(score("ctrl+", "Ctrl+T") > 0);
    CHECK_EQ(score("ctrl+t", "Ctrl+S"), 0);
    CHECK_EQ(score("alt+t", "Ctrl+T"), 0);
    CHECK_EQ(score("f5", "F5"), 1000);
    CHECK_EQ(score("f1", "F11"), 490);
    CHECK_EQ(score("ctrl++", "Ctrl++"), 1000);
    CHECK_EQ(score("ctrl+plus", "Ctrl++"), 1000);
    CHECK_EQ(score("ctrl+,", "Ctrl+comma"), 1000);
    // Words are not keys.
    for (const char *q : {"t", "", " ", "+", "paste", "alt text here", "find tab", "t ctrl"}) CHECK(!paletteKeysOf(q));
    CHECK_EQ(score("ctrl+t", "button · Tab"), 0);
    CHECK(!paletteKeysOf("ctrl").complete);

    PaletteModel m;
    CHECK(m.feed(provider("p1", "This App", {{"file", "File", "", "", ""}, {"back", "Back", "button · Alt+Left", "", "atspi:x"}}, {},
                          {{"file", {{"new", "New window", "Ctrl+N", "", "menu:1"}, {"inc", "Private", "Ctrl+Shift+N", "", "menu:2"}}}})));
    m.feed(provider("p2", "AppLauncher", {{"n", "Nautilus", "Control things", "", "n"}}));
    m.search("ctrl+n");  // no prefix: the exact one first
    CHECK(m.rows().size() >= 2);
    CHECK_EQ(m.row(0)->e->id, std::string("new"));
    CHECK_EQ(m.row(1)->e->id, std::string("inc"));
    CHECK_EQ(m.row(0)->e->desc, std::string("File · Ctrl+N"));
    m.search("this ctrl shift n");
    CHECK_EQ(m.row(0)->e->id, std::string("inc"));
    m.search("alt+left");
    CHECK_EQ(m.row(0)->e->id, std::string("back"));
    // Its names are found by their words; bare modifiers stay behind the prefix.
    m.search("private");
    CHECK(m.rows().size() == 1 && m.row(0)->e->desc == "File · Ctrl+Shift+N");
    m.search("rivat");
    CHECK(m.rows().empty());
    m.search("ctrl");
    for (const PaletteRow &r : m.rows()) CHECK(*r.group != "This App");
    m.search("this ctrl");
    CHECK_EQ(m.rows().size(), size_t(2));
}

// Going into a branch filled in on demand says so; a plain one doesn't.
void testEntered() {
    using namespace stillwater::svc;
    PaletteModel m;
    PaletteController c(m);
    const auto feed = [&](const char *kid) {
        m.feed(provider("p1", "This App", {{"edit", "Edit", "", "", ""}, {"more", "More", "button", "", "fill:k"}}, {},
                        {{"edit", {{"p", "Paste", "", "", "menu:1"}}}, {"more", {{kid, kid, "", "", kid[0] == 'w' ? "" : "atspi:x"}}}}));
        c.modelChanged();
    };
    feed("wait");
    const auto entered = [&] {
        std::string out;
        for (const PaletteAction &a : c.takeActions())
            if (a.kind == PaletteAction::Entered) out += a.a + ' ' + a.b + ' ' + a.c;
        return out;
    };
    c.edited("this edit");
    c.enter();
    CHECK_EQ(m.treeDepth(), 1);
    CHECK_EQ(entered(), std::string());
    c.escape();
    c.edited("this more");
    c.enter();
    CHECK_EQ(entered(), std::string("p1 more fill:k"));
    feed("item");  // the menu's rows come while the level is shown
    CHECK_EQ(m.treeDepth(), 1);
    CHECK_EQ(m.rows().size(), size_t(1));
    CHECK_EQ(m.row(0)->e->id, std::string("item"));
    c.escape();
    CHECK_EQ(m.treeDepth(), 0);
    CHECK_EQ(entered(), std::string());
}

int main() {
    testEntered();
    testKeys();
    testMatcher();
    testStash();
    testSearch();
    testEveryday();
    testAsks();
    testTree();
    testController();
    testCalculator();
    bench();
    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("all passed\n");
    return failures ? 1 : 0;
}
