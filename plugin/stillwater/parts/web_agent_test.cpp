// The web agent's rules: names that stay with their thing, what may be asked for, what the person is asked about first.
#include "parts/web_agent.hpp"

#include <cstdio>

using namespace stillwater::iface::webagent;

static int failed = 0;
#define CHECK(c) ((c) ? void() : (void)(++failed, std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c)))

int main() {
    Page p;
    Change c;
    CHECK(p.take("-1 line 10 10 100 12 95 Store\n-1 field 10 40 300 40 100 \n-1 button 10 100 80 14 96 Buy now\n", 3, 0, 800, 600, c));
    CHECK(c.fresh.size() == 3 && c.gone.empty() && p.items()[1].kind == Item::Field);
    const int store = p.items()[0].id, field = p.items()[1].id, buy = p.items()[2].id;
    CHECK(p.at(20, 60) && p.at(20, 60)->id == field);
    // Scrolled by 30: the first two went up, the button is gone, there is a new line where it was.
    CHECK(p.take("1 field 10 10 300 40 100 shoes\n-1 line 10 100 80 14 96 More\n-1 changed 0 90 200 40 100 \n", 3, 30, 800, 600, c));
    CHECK(c.scrolled == 30 && c.fresh.size() == 2 && c.gone.size() == 2 && c.parts.size() == 1);
    CHECK(p.find(field) && p.find(field)->words == "shoes" && !p.find(store) && !p.find(buy));
    const int more = p.items()[1].id;
    CHECK(more != store && more != field && more != buy);
    // A row's number may not be claimed twice, and nonsense changes nothing.
    CHECK(p.take("0 field 10 10 300 40 100 shoes\n0 field 10 60 300 40 100 shoes\n", 2, 0, 800, 600, c));
    CHECK(p.items()[0].id == field && p.items()[1].id != field);
    const std::string before = p.text();
    for (const char *bad : {"9 line 1 1 5 5 90 x\n", "-1 line 790 1 50 5 90 x\n", "-1 line 1 1 -5 5 90 x\n", "-1 wall 1 1 5 5 90 x\n", "rubbish\n", "", "-1 line 2147483647 1 5 5 90 x\n"})
        CHECK(!p.take(bad, 1, 0, 800, 600, c) && p.text() == before);
    CHECK(!p.take("", 0, 4000, 800, 600, c));
    p.clear();
    CHECK(p.take("-1 line 10 10 100 12 95 Store\n", 1, 0, 800, 600, c) && p.items()[0].id > more);

    std::string why;
    CHECK(parse(R"({"act":"click","id":"t4"})", why)->id == 4);
    CHECK(parse(R"({"act":"key","key":"Enter"})", why)->key == 0xff0d);
    CHECK(parse(R"({"act":"type","text":"node.js caf\u00e9"})", why)->text == "node.js café");
    CHECK(parse(R"({"act":"read","at":[1,2,30,40]})", why)->box->w == 30);
    for (const char *bad : {"", "[]", "{}", R"({"act":"run"})", R"({"act":"click"})", R"({"act":"click","id":4})", R"({"act":"click","id":"t4;x"})",
                            R"({"act":"click","at":[-1,4]})", R"({"act":"click","at":["a",4]})", R"({"act":"key","key":"ctrl+l"})", R"({"act":"key","key":"F12"})",
                            R"({"act":"type","text":""})", R"({"act":"type","text":"a\nb"})", R"({"act":"type","text":"a\u202eb"})", R"({"act":"scroll","pages":9})",
                            R"({"act":"read"})", R"({"act":"picture","at":[1,2]})"})
        CHECK(!parse(bad, why) && !why.empty());
    CHECK(!parse(R"({"act":"type","text":")" + std::string(300, 'a') + "\"}", why));

    const auto click = *parse(R"({"act":"click","id":"t1"})", why);
    const auto on = [&](const char *words, Item::Kind k = Item::Button) { return risky(click, p, new Item{1, k, {}, 90, words}); };
    CHECK(!on("Buy now").empty() && !on("Sign in").empty() && !on("ACCEPT ALL").empty() && !on("Delete").empty() && !on("I agree").empty());
    CHECK(on("Reject all").empty() && on("Google Search").empty() && on("Node.js Releases").empty() && on("Payment methods in Europe").empty());
    CHECK(on("How to delete a branch in git and send it on", Item::Line).empty());
    CHECK(p.take("-1 line 10 10 100 12 95 Password\n-1 field 10 40 300 40 100 \n", 2, 0, 800, 600, c) && p.secrets());
    CHECK(!risky(*parse(R"({"act":"type","text":"x"})", why), p, nullptr).empty());
    CHECK(!risky(*parse(R"({"act":"key","key":"enter"})", why), p, nullptr).empty());
    CHECK(risky(*parse(R"({"act":"key","key":"tab"})", why), p, nullptr).empty());

    // Signed in as the person: more is asked about, and Enter unless it searches.
    const auto act = [&](const char *j) { return *parse(j, why); };
    const Page plain;
    Hands hands;
    const auto own = [&](const char *words, Item::Kind k = Item::Line) { return risky(click, plain, new Item{1, k, {}, 90, words}, &hands); };
    CHECK(!own("Reply").empty() && !own("Like").empty() && !own("Save to list").empty() && !own("Download").empty() && on("Reply").empty());
    CHECK(own("Videos").empty() && own("Subscriptions").empty() && own("I would like to move to a small island").empty() && !risky(click, plain, nullptr, &hands).empty());
    const Item search{2, Item::Field, {}, 90, "Search"}, message{3, Item::Field, {}, 90, "Message Ana"};
    hands.did(click, &search), hands.did(act(R"({"act":"type","text":"mkbhd"})"), nullptr);
    CHECK(risky(act(R"({"act":"key","key":"enter"})"), plain, nullptr, &hands).empty());
    hands.did(act(R"({"act":"key","key":"tab"})"), nullptr);
    CHECK(!risky(act(R"({"act":"key","key":"enter"})"), plain, nullptr, &hands).empty() && !risky(act(R"({"act":"key","key":"space"})"), plain, nullptr, &hands).empty());
    hands.did(click, &message), hands.did(act(R"({"act":"type","text":"hello"})"), nullptr);
    CHECK(risky(act(R"({"act":"key","key":"enter"})"), plain, nullptr, &hands) == "press Enter after typing \"hello\"");
    CHECK(risky(act(R"({"act":"key","key":"enter"})"), plain, nullptr).empty());
    hands.did(act(R"({"act":"key","key":"back"})"), nullptr);
    CHECK(!hands.clicked && hands.typed.empty());

    CHECK(doing(click, &search) == "Clicking \"Search\"" && doing(act(R"({"act":"key","key":"page_down"})"), nullptr) == "Pressing page down" && doing(act(R"({"act":"key","key":"back"})"), nullptr) == "Going back");
    CHECK(fitOf("google-chrome.desktop", "Google Chrome", ";Network;WebBrowser;", "regular", false) == Fit::Browser);
    CHECK(googleChrome("google-chrome.desktop") && googleChrome("com.google.Chrome.desktop") && !googleChrome("brave-browser.desktop") && !googleChrome("chromium.desktop"));
    CHECK(fitOf("org.gnome.TextEditor.desktop", "Text Editor", ";GNOME;Utility;", "regular", false) == Fit::App && fitOf("chrome-abc-Default.desktop", "YouTube", "", "chrome-pwa", false) == Fit::App);
    CHECK(fitOf("firefox.desktop", "Firefox", ";Network;WebBrowser;", "regular", false) == Fit::No && fitOf("foot.desktop", "Foot", ";System;TerminalEmulator;", "regular", true) == Fit::No);
    CHECK(fitOf("org.gnome.Nautilus.desktop", "Files", ";Utility;FileManager;", "regular", false) == Fit::No && fitOf("com.bitwarden.desktop.desktop", "Bitwarden", ";Utility;", "regular", false) == Fit::No);
    CHECK(fitOf("x.desktop", "X", ";Settings;", "regular", false) == Fit::No && fitOf("x.desktop", "X", "", "plugin", false) == Fit::No && fitOf("", "", "", "", false) == Fit::No);
    CHECK(windowOf("chrome-www.youtube.com__@MKBHD_videos-Default", "https://www.youtube.com/@MKBHD/videos") && !windowOf("google-chrome", "https://www.youtube.com/"));
    CHECK(!windowOf("chrome-www.youtube.com.evil.org__-Default", "https://www.youtube.com/") && !windowOf("chrome-agimnkijcaahngcdmfeangaknmldooml-Default", "https://www.youtube.com/"));
    CHECK(publicUrl("https://www.youtube.com/@MKBHD/videos"));
    for (const char *bad : {"http://www.youtube.com/", "https://192.168.1.1/", "https://router/", "https://localhost/", "https://nas.local/", "https://127.1/", "https://a.b.0x7f/", "https://[::1]/", "https://box.home.arpa:8443/"}) CHECK(!publicUrl(bad));

    CHECK(startUrl("https://www.google.com/") && startUrl("http://127.0.0.1:8000/a?b=c") && startUrl("https://nodejs.org"));
    for (const char *bad : {"", "file:///etc/passwd", "javascript:alert(1)", "https://", "https://a b/", "https://a/'$(x)", "chrome://version", "https://user@host/", "--flag", "https://-x/"}) CHECK(!startUrl(bad));
    // Read aloud: two columns' heads a row, a sentence over two lines one, a poor guess left out.
    CHECK(aloud({{3, Item::Line, {10, 100, 300, 16}, 90, "The ferry leaves"}, {1, Item::Line, {400, 12, 60, 16}, 90, "Tides"}, {2, Item::Line, {10, 10, 90, 16}, 90, "Harbour"},
                 {4, Item::Line, {10, 122, 200, 16}, 90, "every hour."}, {5, Item::Button, {10, 144, 80, 16}, 90, "Book"}, {6, Item::Line, {10, 300, 80, 16}, 20, "#~x"}}) ==
          "Harbour\nTides\nThe ferry leaves every hour.\nBook");
    CHECK(aloud({}).empty());

    // Icons: the same one keeps its name however it is lit; what came up beside it as it was pointed at is what it is called.
    Page q;
    CHECK(q.take("-1 icon 700 10 16 16 100 \n-1 line 10 10 100 12 95 Untitled\n", 2, 0, 800, 600, c) && q.items()[0].kind == Item::Icon);
    const int menu = q.items()[0].id, title = q.items()[1].id;
    const auto press = [&](const char *j) { return *parse(j, why); };
    Hands mine;
    CHECK(risky(press(R"({"act":"click","id":"t1"})"), q, q.find(menu), &mine) == kNameless && risky(press(R"({"act":"click","id":"t1"})"), q, q.find(menu)).empty());
    CHECK(q.take("0 icon 700 10 16 16 100 \n1 line 10 10 100 12 95 Untitled\n-1 line 670 40 80 12 95 Main Menu\n-1 line 10 300 80 12 95 Far away\n", 4, 0, 800, 600, c) && c.fresh.size() == 2);
    q.pointed(menu, c.fresh, 1);
    CHECK(q.find(menu)->words == "Main Menu" && q.find(menu)->pointed && risky(press(R"({"act":"click","id":"t1"})"), q, q.find(menu), &mine).empty());
    CHECK(q.take("0 icon 700 10 16 16 100 \n1 line 10 10 100 12 95 Untitled\n", 2, 0, 800, 600, c) && q.find(menu)->words == "Main Menu" && c.fresh.empty() && c.gone.size() == 2);
    // A menu that reaches out of the window above it: the picture begins 50 px higher, all keeps its name.
    q.shift(20, 50, 900, 700);
    CHECK(q.find(menu)->at.x == 720 && q.find(menu)->at.y == 60 && q.text().rfind("0 icon 720 60 16 16 100", 0) == 0);
    CHECK(q.take("0 icon 720 60 16 16 100 \n1 line 30 60 100 12 95 Untitled\n", 2, 0, 900, 700, c) && q.find(menu) && q.find(title) && c.fresh.empty() && c.gone.empty());
    q.shift(-100, 0, 800, 700);
    CHECK(q.items().size() == 1 && q.find(menu) && q.text().rfind("0 icon 620 60", 0) == 0);
    CHECK(q.take("0 icon 620 60 16 16 100 \n", 1, 0, 800, 700, c) && q.find(menu) && c.gone.empty());
    CHECK(q.take("-1 icon 780 10 12 12 100 cross\n-1 icon 300 10 12 12 100 cross\n", 2, 0, 800, 700, c) && q.items()[0].shape == "cross" && q.items()[0].words.empty());
    CHECK(closes(q.items()[0], {0, 0, 800, 600}, 1) && !closes(q.items()[1], {0, 0, 800, 600}, 1));
    CHECK(q.take("-1 icon 700 50 12 12 100 three lines\n", 1, 0, 800, 700, c) && risky(press(R"({"act":"click","id":"t1"})"), q, q.find(q.items()[0].id), &mine).empty());
    CHECK(!press(R"({"act":"look"})").see && press(R"({"act":"look","see":true})").see);
    // What it may say to the person.
    const auto say = [&](const char *j) { return parseSay(j, why); };
    const auto ask = say(R"({"kind":"ask","text":"Which\nof them?","choices":["Red","Red"," ","Blue","c","d","e"]})");
    CHECK(ask && ask->kind == Say::Ask && ask->text == "Which of them?" && ask->choices == (std::vector<std::string>{"Red", "Blue", "c", "d"}));
    for (const char *no : {"What is your password?", "Your PIN, please", "Which verification code did you get?", "Card number?", "the CVV"}) CHECK(!say(("{\"kind\":\"ask\",\"text\":\"" + std::string(no) + "\"}").c_str()) && why.find("hand_over") != std::string::npos);
    CHECK(say(R"({"kind":"hand","text":"Please type your password."})") && !say(R"({"kind":"done","ok":false,"text":"No"})")->ok && !say(R"({"kind":"ask","text":" "})") && !say(R"({"kind":"x","text":"a"})") && !say("[]"));
    // Tabs that its clicks opened.
    Tabs t;
    t.seen("Laptops - Shop"), t.clicked("Laptops - Shop", "Laptops - Shop");
    CHECK(t.before.empty() && !t.own());
    t.back("Laptops - Shop", "Laptops - Shop", false);
    CHECK(!t.own());  // the person's own tab: it stays
    t.clicked("Laptops - Shop", "Aspen 14"), t.seen("Aspen 14");
    CHECK(!t.own());
    t.back("Aspen 14", "Laptops - Shop", true);
    CHECK(!t.own() && t.before.empty());
    t.clicked("Laptops - Shop", "Aspen 14"), t.back("Aspen 14", "Aspen 14", false);
    CHECK(t.own() && t.closed("(2) Laptops - Shop") && !t.own() && t.before.empty());
    t.clicked("Laptops - Shop", "Aspen 14"), t.back("Aspen 14", "Aspen 14", false);
    CHECK(t.own() && !t.closed("My bank"));
    CHECK(!Tabs{}.strange("x") && t.strange("My bank") && !t.strange("(1) Aspen 14"));
    CHECK(sameTitle("(3) Inbox") == "Inbox" && sameTitle("(a) x") == "(a) x" && privateTitle("News - Google Chrome (Incognito)") && !privateTitle("Incognito mode explained") && privateTitle("News — Mozilla Firefox Private Browsing") && !privateTitle("Private browsing - Wiki"));
    CHECK(act(R"({"act":"key","key":"close_tab"})").key == kCloseTab);
    // Other windows and apps.
    CHECK(act(R"({"act":"windows"})").moves() && !act(R"({"act":"wait"})").moves() && act(R"({"act":"switch","id":"w12"})").win == 12 && act(R"({"act":"close","id":"w3"})").what == Act::Close);
    CHECK(act(R"({"act":"launch","text":"Calculator"})").text == "Calculator" && act(R"({"act":"launch","text":"Chrome","url":"https://www.google.com/"})").url == "https://www.google.com/");
    for (const char *no : {R"({"act":"switch"})", R"({"act":"switch","id":"t2"})", R"({"act":"close","id":"3"})", R"({"act":"click","id":"w2"})", R"({"act":"launch"})", R"({"act":"launch","text":"Chrome","url":"file:///etc/passwd"})"}) CHECK(!parse(no, why));
    const std::vector<Named> apps{{"Text Editor", "Edit text files"}, {"Calculator", "Do sums"}, {"Image Viewer", ""}, {"Image Editor", ""}, {"Calc", "Spreadsheet"}};
    CHECK(appNamed(apps, "calculator", why) == 1 && appNamed(apps, "GNOME Calculator", why) == 1 && appNamed(apps, "text", why) == 0 && appNamed(apps, "Calc", why) == 4 && appNamed(apps, "spreadsheet", why) == 4);
    CHECK(appNamed(apps, "image", why) == -1 && why == "which one: Image Viewer, Image Editor" && appNamed(apps, "Terminal", why) == -1 && why.rfind("there is no app", 0) == 0 && appNamed(apps, "", why) == -1);
    CHECK(plainLine("a\nb\xe2\x80\xae" "c\x01", 10) == "a bc ");
    std::printf(failed ? "%d failed\n" : "web_agent_test ok\n", failed);
    return failed != 0;
}
