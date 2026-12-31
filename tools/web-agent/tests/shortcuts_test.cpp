// What counts as a shortcut that stood on the window (shortcuts.hpp).
#include "../shortcuts.hpp"

#include <cstdio>

int main() {
    int failed = 0;
#define CHECK(c) ((c) ? void() : (void)(++failed, std::printf("FAIL %d %s\n", __LINE__, #c)))
    std::set<shortcuts::Row> seen;
    // A menu, its keys beside the entries as OCR has them; a shortcuts window with the keys drawn as keys, two columns.
    shortcuts::look(stillwater::json::parse(R"({"items":[
        {"id":"t1","at":[10,10,90,14],"text":"New Window"},{"id":"t2","at":[200,11,50,13],"text":"Ctri+N"},
        {"id":"t3","at":[10,40,90,14],"text":"Print…"},{"id":"t4","at":[200,40,50,14],"text":"Ctrl+P"},
        {"id":"t5","at":[10,100,30,14],"text":"Ctrl"},{"id":"t6","at":[50,100,30,14],"text":"Shift"},{"id":"t7","at":[90,100,10,14],"text":"T"},{"id":"t8","at":[120,102,140,14],"text":"Reopen closed tab"},
        {"id":"t9","at":[400,100,30,14],"text":"Ctrl + ,"},{"id":"t10","at":[450,102,140,14],"text":"Preferences"},
        {"id":"t11","at":[10,140,90,14],"text":"Find Ctrl+"},{"id":"t12","at":[10,170,30,14],"text":"Ctrl"},{"id":"t13","kind":"icon","at":[50,170,8,14],"text":""},{"id":"t14","at":[120,170,90,14],"text":"Go to line"},
        {"id":"t15","at":[10,200,40,14],"text":"Help"},{"id":"t16","kind":"icon","at":[200,200,14,14],"text":""},{"id":"t17","at":[10,230,70,14],"text":"Ctrl L"},{"id":"t18","at":[120,230,90,14],"text":"Select line"}]})"), seen);
    using shortcuts::Stood;
    const auto there = [&](const char *keys, const char *label) { return shortcuts::stood({keys, label, ""}, seen); };
    CHECK(there("Ctrl+N", "New Window") == Stood::Read && there("Ctrl+P", "Print…") == Stood::Read && there("Ctrl+Shift+T", "Reopen closed tab") == Stood::Read);
    CHECK(there("Ctrl+,", "Preferences") == Stood::Seen && there("Ctrl++", "Preferences") == Stood::Seen);
    // Known by heart, of another row, or with a modifier that isn't there.
    CHECK(there("Ctrl+S", "Save") == Stood::No && there("Alt+P", "New Window") == Stood::No && there("Ctrl+Shift+N", "New Window") == Stood::No && there("F5", "Print…") == Stood::No);
    CHECK(there("", "Print…") == Stood::No && there("Ctrl+P", "") == Stood::No);
    // The key itself lost to OCR; the l of Ctrl is no L.
    CHECK(there("Ctrl+F", "Find") == Stood::Seen && there("F1", "Help") == Stood::Seen && there("Ctrl+L", "Go to line") == Stood::Seen && there("Ctrl+L", "Select line") == Stood::Read);
    CHECK(shortcuts::spelled("Alt+←") == "Alt+Left");
    // Seen and read clash: the one that was read stays, whichever came first.
    std::vector<std::pair<shortcuts::Pair, Stood>> found;
    CHECK(shortcuts::keep({"Ctrl+L", "Go to line", ""}, Stood::Seen, found) && shortcuts::keep({"Ctrl+l", "Select line", ""}, Stood::Read, found));
    CHECK(found.size() == 1 && found[0].first.label == "Select line" && !shortcuts::keep({"Ctrl+L", "Go to line", ""}, Stood::Seen, found) && found.size() == 1);
    std::printf(failed ? "%d failed\n" : "shortcuts_test ok\n", failed);
    return failed != 0;
}
