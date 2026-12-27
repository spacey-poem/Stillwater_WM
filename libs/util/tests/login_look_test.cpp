// util/login_look.cpp: what comes back is what went in, and nothing that isn't a look gets anywhere.
#include "util/login_look.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>

namespace look = stillwater::look;
namespace fs = std::filesystem;

static int fails = 0;
static void check(const char *what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}
static std::string text(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

int main() {
    char dir[] = "/tmp/login-look-XXXXXX";
    if (!mkdtemp(dir)) return 2;
    const std::string d = dir, home = d + "/home/1001", file = d + "/look";
    const auto write = [&](const std::string &s) { std::ofstream(file, std::ios::binary) << s; };
    int dark = -1;

    const look::Parts all = {{"theme", "{\"a\":1}\n\n"}, {"conf", "[Time]\nformat=12h\n"}, {"dark", "0"}, {"lock", "screen=a.b/c\n"},
                             {"plugins", ""}, {"settings:dev.a-b.c", "{}"}, {"package.swplugin", std::string(700000, '\0') + "\n\nend"}};
    look::Parts back;
    const std::string good = look::pack(all);
    check("there and back", look::unpack(good, back) && back == all);
    write(good);
    check("laid out", look::layOut(file, home, dark) && dark == 0);
    check("the theme", text(home + "/.config/stillwater/app_theme.json") == all[0].second);
    check("the settings", text(home + "/.config/stillwater/plugins/dev.a-b.c.json") == "{}");
    check("the package", text(home + "/Plugins/look.swplugin") == all[6].second);
    write(look::pack({{"theme", "{}"}}));
    check("the next one has nothing of the last", look::layOut(file, home, dark) && dark == -1 && !fs::exists(home + "/Plugins"));

    const auto bad = [&](const char *what, const std::string &s) { check(what, !look::unpack(s, back)); };
    bad("nothing", "");
    bad("another file", "[Time]\n");
    bad("a name it doesn't know", look::pack({{"shell", "x"}}));
    bad("a path for a name", look::pack({{"settings:../../x", "x"}}));
    bad("a hidden name", look::pack({{"settings:.x", "x"}}));
    bad("a slash", look::pack({{"settings:a/b", "x"}}));
    bad("the same twice", look::pack({{"theme", "x"}, {"theme", "y"}}));
    bad("too much text", look::pack({{"theme", std::string(look::kMostText + 1, 'x')}}));
    bad("too much", look::pack({{"package.swapp", std::string(look::kMost, 'x')}}));
    bad("cut short", good.substr(0, good.size() - 1));
    bad("more than it says", good + "x");
    bad("a number that is none", "stillwater-look 1\ntheme 1x\n\nx");
    bad("a huge number", "stillwater-look 1\ntheme 99999999999999999999\n\nx");
    bad("a negative one", "stillwater-look 1\ntheme -1\n\nx");
    // Any byte of the head changed: read or refused, never more.
    std::mt19937 r(7);
    for (int i = 0; i < 20000; ++i) {
        std::string s = look::pack({{"theme", "abc"}, {"dark", "1"}});
        for (int k = 0; k < 3; ++k) s[r() % s.size()] = char(r());
        look::unpack(s, back);
    }
    check("noise", true);
    fs::remove_all(d);
    return fails != 0;
}
