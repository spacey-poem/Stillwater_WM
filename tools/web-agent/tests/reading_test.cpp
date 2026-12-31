// What is remembered of a page that scrolls, and words looked for in it (reading.hpp): against a page of the test's own, seen through a window.
#include "../reading.hpp"

#include <cmath>
#include <cstdio>
#include <map>

namespace json = stillwater::json;

namespace {

// 60 lines, 40 px each, seen through a window of 400 px, with a header of 40 px and a side column that stay. Names as the interface gives them: a
// line that comes back into view has another one.
struct Fake {
    int count = 60, at = 0, next = 1;
    std::map<std::string, std::string> ids;
    std::string answer(int asked, const char *title = "Log") {
        const int most = count * 40 - 360, was = at;
        at = std::max(0, std::min(at + asked, most));
        std::string items, fresh;
        std::map<std::string, std::string> now;
        const auto put = [&](const std::string &key, int x, int y, int h, const std::string &text) {
            const bool had = ids.count(key);
            now[key] = had ? ids[key] : "t" + std::to_string(next++);
            if (!had) fresh += (fresh.empty() ? "\"" : ",\"") + now[key] + "\"";
            items += (items.empty() ? "" : ",") + ("{\"id\":\"" + now[key]) + "\",\"kind\":\"line\",\"at\":[" + std::to_string(x) + "," + std::to_string(y) + ",200," + std::to_string(h) + "],\"text\":" + json::quote(text) + "}";
        };
        put("head", 0, 10, 14, "Harbour log, line 41");
        put("side", 600, 200, 14, "Contents");
        for (int i = 0; i < count; ++i)
            if (const int y = 40 + i * 40 - at; y >= 40 && y + 14 <= 400) put("l" + std::to_string(i), 20, y, i == 30 ? 36 : 14, "line " + std::to_string(i + 1) + (i == 30 ? " One Plus 15 on sale" : ""));
        ids = now;
        return "{\"title\":\"" + std::string(title) + "\",\"size\":[800,400],\"scrolled\":" + std::to_string(at - was) + ",\"new\":[" + fresh + "],\"items\":[" + items + "]}";
    }
};

}  // namespace

int main() {
    int failed = 0;
#define CHECK(c) ((c) ? void() : (void)(++failed, std::printf("FAIL %d %s\n", __LINE__, #c)))
    using reading::Page;
    CHECK(reading::fits("OnePlus 15", "One Plus 15 on sale") == 100 && reading::fits("oneplus 15", "OnePlus 15 | 12GB") == 100);
    CHECK(reading::fits("OnePlus 15", "OnePlus 150") < 80 && reading::fits("OnePlus 15", "OnePlus 13") == 0 && reading::fits("sale OnePlus", "OnePlus 15 on sale") == 80);
    CHECK(reading::fits("delivery tomorrow", "Free deliverv tomorrow") == 60 && reading::fits("", "x") == 0 && reading::fits("a", "") == 0);

    Fake f;
    Page p;
    const auto scroll = [&](int by) { p.take(json::parse(f.answer(by)), by); };
    p.take(json::parse(f.answer(0)));
    CHECK(p.lines().size() == 11 && p.below() == Page::Unknown && p.above() == Page::Unknown && !p.paneKnown());
    const std::string first = p.has("line 1")->name;
    scroll(120);
    CHECK(p.at() == 120 && p.above() == Page::More && p.below() == Page::Unknown && p.paneKnown());
    CHECK(p.paneTop() >= 20 && p.paneTop() <= 40 && p.pane() > 300);
    CHECK(p.find(first) && !p.find(first)->inView && p.has("line 1")->name == first);  // out of view, and known
    for (int i = 0; i < 3; ++i) scroll(240);
    int sure = 0;
    const reading::Line *sale = p.has("OnePlus 15", -1e9, 1e9, &sure);
    CHECK(!sale);
    for (int i = 0; i < 3; ++i) scroll(240);
    sale = p.has("OnePlus 15", -1e9, 1e9, &sure);
    CHECK(sale && sure == 100 && sale->y == 40 + 30 * 40 && p.large(*sale) && !p.large(*p.has("line 1")));
    // All of it, once each, in order, the header and the column once.
    while (p.below() != Page::End) scroll(240);
    CHECK(p.below() == Page::End && p.lines().size() == 62);
    int n = 0;
    for (const reading::Line &l : p.lines())
        if (!l.stays) CHECK(l.y == 40 + n++ * 40);
    CHECK(n == 60 && p.has("line 41", 0)->text == "line 41");  // the header has those words too
    // Back by what was measured: the line is what it was, by its first name, whatever the interface calls it now.
    while (p.above() != Page::End) scroll(-240);
    CHECK(p.at() == 0 && p.find(first) && p.find(first)->inView && p.find(first)->id != first && p.lines().size() == 62);
    // Nothing moved: an end. Too far to tell: neither an end nor another page.
    Page q;
    q.take(json::parse(R"({"title":"a","size":[800,400],"items":[{"id":"t1","kind":"line","at":[1,50,9,9],"text":"x"}]})"));
    q.take(json::parse(R"({"title":"a","size":[800,400],"items":[{"id":"t1","kind":"line","at":[1,50,9,9],"text":"x"}]})"), 200);
    CHECK(q.still() && q.below() == Page::End && q.pages() == 1);
    Fake g;
    Page r;
    r.take(json::parse(g.answer(0)));
    g.ids.clear();
    std::string far = g.answer(800);
    far.replace(far.find("\"scrolled\":800"), 14, "\"scrolled\":0");
    r.take(json::parse(far), 240);
    CHECK(r.lost() && r.pages() == 1 && r.above() == Page::More);
    // Back a little: what was read before is seen again, and it is one page.
    r.take(json::parse(g.answer(-600)), -600);
    CHECK(!r.lost() && r.at() == 200 && r.has("line 25") && r.has("line 25")->y == 40 + 24 * 40 && r.has("line 2")->y == 80 && r.above() == Page::More);
    // The picture alone couldn't tell how far: the lines do.
    g.ids.clear();
    std::string by = g.answer(160);
    by.replace(by.find("\"scrolled\":160"), 14, "\"scrolled\":0");
    r.take(json::parse(by), 160);
    CHECK(!r.lost() && r.at() == 360 && r.has("line 2")->y == 80);
    // A line cut off by the edge, read as something else for it, stays what it was.
    Page c;
    c.take(json::parse(R"({"title":"a","size":[800,400],"items":[{"id":"t1","kind":"line","at":[1,60,90,14],"text":"All of it"},{"id":"t2","kind":"line","at":[1,200,90,14],"text":"Below"}]})"));
    c.take(json::parse(R"({"title":"a","size":[800,400],"scrolled":60,"new":["t3"],"items":[{"id":"t3","kind":"line","at":[1,4,90,9],"text":"AJJ"},{"id":"t2","kind":"line","at":[1,140,90,14],"text":"Below"}]})"), 60);
    CHECK(c.find("t1") && c.find("t1")->text == "All of it" && c.find("t1")->id == "t3" && c.lines().size() == 2);
    // Another page: what was read of the last one goes.
    g.ids.clear();
    r.take(json::parse(g.answer(0, "Other")));
    CHECK(r.pages() == 2 && r.at() == 0 && !r.lost() && r.above() == Page::Unknown);
    // What is typed or opens in place isn't scrolling, and what it covered is gone.
    r.take(json::parse(R"({"title":"Other","size":[800,400],"new":[],"items":[]})"));
    CHECK(r.lines().empty());
    for (const int by : {90, -90}) r.take(json::parse(R"({"title":"Other","size":[800,400],"new":[],"items":[]})"), by);
    CHECK(r.above() == Page::End && r.below() == Page::End);
    std::puts(failed ? "failed" : "ok");
    return failed != 0;
}
