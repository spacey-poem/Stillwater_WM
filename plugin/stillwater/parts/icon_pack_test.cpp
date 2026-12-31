// A bar's icons for the apps (parts/icon_pack.hpp): found, on a tile, and never a gap or a broken picture. With a package's folder: its own list too.
#include "parts/icon_pack.hpp"
#include "ui/picture.hpp"
#include "util/icons.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using stillwater::iface::IconPack;

static int failed = 0;
static void check(bool ok, const std::string &what) {
    if (!ok) std::printf("FAIL %s\n", what.c_str()), ++failed;
}
static void put(const fs::path &p, const std::string &s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << s;
}
static SkColor at(const std::string &file, float x, float y) {
    const auto img = stillwater::ui::picture::ofFile(file);
    SkBitmap bm;
    if (!img || !bm.tryAllocN32Pixels(img->width(), img->height())) return 0;
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas(bm).drawImage(img, 0, 0);
    return bm.getColor(int(x * float(img->width())), int(y * float(img->height())));
}
static std::string svg(const std::string &body) { return "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"64\" height=\"64\">" + body + "</svg>"; }

int main(int argc, char **argv) {
    const fs::path dir = fs::temp_directory_path() / ("icon-pack-test-" + std::to_string(::getpid())), in = dir / "pkg/assets/icons";
    put(in / "fox.svg", svg("<rect width=\"64\" height=\"64\" fill=\"#ff8000\"/>"));
    put(in / "broken.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect");
    put(in / "blank.svg", svg(""));
    put(dir / "secret.svg", svg("<rect width=\"64\" height=\"64\"/>"));
    fs::create_symlink(dir / "secret.svg", in / "out.svg");
    const std::string icons = R"("icons": {"fox.svg": ["org.fox.Fox", "fox"], "broken.svg": ["broken"], "blank.svg": ["blank"], "gone.svg": ["gone"], "out.svg": ["out"], "../../../secret.svg": ["up"]})";
    put(in / "apps.json", R"({"format": 1, "tile": {"margin": 0.05, "icon": 0.6, "light": "#f0f0f0", "dark": "#202020"}, )" + icons + "}");
    put(in / "plain.json", "{\"format\": 1, " + icons + "}");
    put(in / "bad.json", "{\"icons\": [");

    std::string why;
    const std::string pkg = dir / "pkg", cache = dir / "cache";
    const auto pack = IconPack::load(pkg, "assets/icons/apps.json", cache, why);
    check(pack != nullptr, "a list: " + why);
    check(!IconPack::load(pkg, "assets/icons/bad.json", cache, why) && !why.empty(), "a broken list says why");
    check(!IconPack::load(pkg, "assets/icons/none.json", cache, why) && !why.empty(), "so does none");
    if (!pack) return 1;

    const std::string fox = in / "fox.svg";
    check(pack->pathFor("org.fox.Fox", "", "") == fox && pack->pathFor("ORG.FOX.fox", "", "") == fox && pack->pathFor("fox.desktop", "", "") == fox, "by its id, in any case");
    check(pack->pathFor("some.id", "fox", "") == fox && pack->pathFor("some.id", "/usr/share/pixmaps/fox.png", "") == fox, "by its icon's name");
    check(pack->pathFor("fox_fox", "", "") == fox, "a snap's window");

    const fs::path dot = dir / "dot.svg", pale = dir / "pale.svg", full = dir / "full.svg", junk = dir / "junk.svg";
    put(dot, svg("<circle cx=\"32\" cy=\"32\" r=\"20\" fill=\"#c00000\"/>"));
    put(pale, svg("<circle cx=\"32\" cy=\"32\" r=\"20\" fill=\"#ffffff\"/>"));
    put(full, svg("<rect x=\"4\" y=\"4\" width=\"56\" height=\"56\" rx=\"10\" fill=\"#0060c0\"/>"));
    put(junk, "not a picture");
    for (const char *name : {"broken", "blank", "gone", "out", "up", "stranger"}) {
        const std::string p = pack->pathFor(name, "", dot);
        check(p.rfind(cache, 0) == 0 && fs::exists(p), std::string(name) + ": its own icon on a tile, " + p);
        check(pack->pathFor(name, "", "").empty(), std::string(name) + " without one: left to who draws it");
    }
    const std::string tile = pack->pathFor("a", "", dot);
    check(SkColorGetA(at(tile, 0.02f, 0.02f)) == 0 && SkColorGetA(at(tile, 0.07f, 0.07f)) < 40, "round corners");
    check(at(tile, 0.12f, 0.5f) == SkColorSetRGB(0xf0, 0xf0, 0xf0), "the tile's ground");
    check(at(tile, 0.5f, 0.5f) == SkColorSetRGB(0xc0, 0, 0) && at(tile, 0.23f, 0.5f) != SkColorSetRGB(0xc0, 0, 0) && at(tile, 0.26f, 0.5f) == SkColorSetRGB(0xc0, 0, 0), "the icon in its middle, at its size");
    check(pack->pathFor("b", "", dot) == tile, "made once");
    check(at(pack->pathFor("a", "", pale), 0.12f, 0.5f) == SkColorSetRGB(0x20, 0x20, 0x20), "a white icon is on a dark one");
    check(at(pack->pathFor("a", "", full), 0.09f, 0.5f) == SkColorSetRGB(0, 0x60, 0xc0), "one that is a tile itself fills it");
    check(pack->pathFor("a", "", junk).empty() && pack->pathFor("a", "", dir / "nowhere.png").empty(), "an own icon that can't be read stays as it is");
    const auto plain = IconPack::load(pkg, "assets/icons/plain.json", cache, why);
    check(plain && plain->pathFor("fox", "", "") == fox && plain->pathFor("broken", "", dot).empty(), "without tiles: the app's own");

    // Through iconPathFor.
    ::setenv("XDG_DATA_HOME", (dir / "data").c_str(), 1);
    put(dir / "data/applications/org.test.App.desktop", "[Desktop Entry]\nType=Application\nName=T\nExec=t\nIcon=" + dot.string() + "\nStartupWMClass=TestClass\n");
    using namespace stillwater::iface;
    check(iconPathFor("org.test.App") == dot, "no pack: its own");
    setIconStandIn([pack](const std::string &a, const std::string &i, const std::string &o) { return pack->pathFor(a, i, o); });
    check(iconPathFor("org.test.App") == tile && iconPathFor("testclass") == tile && iconPathOwn("org.test.App") == dot, "with one: the tile, its own still there");
    check(iconPathFor("fox") == fox && iconPathFor("no.such.App").empty(), "one that isn't installed; and one nobody knows");
    setIconStandIn(nullptr);
    check(iconPathFor("org.test.App") == dot, "and back");

    if (argc > 1) {
        const auto real = IconPack::load(argv[1], "assets/icons/apps.json", cache, why);
        check(real && real->size() > 500, "the package's list: " + why);
        std::ifstream list(std::string(argv[1]) + "/assets/icons/apps.json");
        const std::string text((std::istreambuf_iterator<char>(list)), {});
        int n = 0;
        for (const auto &e : fs::directory_iterator(std::string(argv[1]) + "/assets/icons")) {
            if (e.path().extension() != ".svg") continue;
            const size_t q = text.find("\"" + e.path().filename().string() + "\": [\"");
            check(q != std::string::npos, e.path().filename().string() + " is in the list");
            if (q == std::string::npos || !real) continue;
            const size_t a = text.find("[\"", q) + 2;
            check(!real->pathFor(text.substr(a, text.find('"', a) - a), "", "").empty(), e.path().filename().string() + " shows something");
            ++n;
        }
        std::printf("%d pictures\n", n);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (!failed) std::puts("ok");
    return failed ? 1 : 0;
}
