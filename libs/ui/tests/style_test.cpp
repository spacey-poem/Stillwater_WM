// The style (ui/style.hpp): the shipped files, what is refused, what is drawn with one.
#include "ui/kit/controls.hpp"
#include "ui/kit/window_chrome.hpp"
#include "ui/skia_gpu.hpp"
#include "ui/style.hpp"
#include "util/qsettings_ini.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <unistd.h>

using namespace stillwater::ui;
using namespace stillwater::ui::kit;
namespace fs = std::filesystem;

namespace {
int failed = 0;
void check(bool ok, const std::string &what) {
    if (!ok) std::cerr << "FAIL " << what << '\n', ++failed;
}
std::string bytes(const fs::path &p) {
    std::ifstream in(p);
    return {std::istreambuf_iterator<char>(in), {}};
}
std::string with(const std::string &body) { return "{\"format\": 1, \"name\": \"t\"" + (body.empty() ? "" : ", " + body) + "}"; }

void refused(const std::string &text, const std::string &says) {
    std::string why;
    check(!style::parse(text, &why), "taken: " + text.substr(0, 90));
    check(why.find(says) != std::string::npos, "\"" + why + "\" doesn't say \"" + says + "\"");
}

void files() {
    std::string why;
    const auto all = style::parse(bytes(fs::path(SW_STYLES) / "stillwater.json"), &why);
    check(all && *all == Style::builtin(), "stillwater.json says the built-in style " + why);
    for (const auto &e : fs::directory_iterator(SW_STYLES)) check(bool(style::parse(bytes(e.path()), &why)), e.path().filename().string() + ": " + why);

    refused("", "isn't JSON");
    refused(std::string(100000, ' ') + "{}", "too large");
    refused("{\"format\": 2, \"name\": \"t\"}", "format");
    refused("{\"format\": 1}", "name");
    refused(with("\"script\": \"x\""), "script");
    refused(with("\"hover\": {\"efect\": \"fade\"}"), "hover.efect");
    refused(with("\"hover\": {\"effect\": \"explode\"}"), "hover.effect");
    refused(with("\"hover\": {\"scale\": 3}"), "hover.scale");
    refused(with("\"hover\": {\"time\": 1e999}"), "hover.time");
    refused(with("\"hover\": {\"curve\": \"mine\"}"), "hover.curve");
    refused(with("\"states\": {\"focus\": 0}"), "states.focus");
    refused(with("\"switch\": {\"handle\": 40}"), "switch.handle");
    refused(with("\"row\": {\"chosen\": {\"line\": \"primary\"}}"), "row.chosen.line");
    refused(with("\"button\": {\"filled\": {\"ground\": \"/etc/passwd\"}}"), "button.filled.ground");
    refused(with("\"button\": {\"filled\": {\"ink\": \"none\"}}"), "can't be none");
    refused(with("\"menu\": {\"effect\": \"genie\"}"), "menu.effect");
    refused(with("\"menu\": {\"corner\": 90}"), "menu.corner");
    refused(with("\"menu\": {\"open\": {\"curve\": \"mine\"}}"), "menu.open.curve");
    refused(with("\"menu\": {\"glass\": {\"tint\": 0}}"), "menu.glass.tint");
    refused(with("\"menu\": {\"glass\": {\"from\": {\"setting\": \"x\"}}}"), "menu.glass.from.setting");
    refused(with("\"hover\": {\"curve\": \"hero\"}"), "hover.curve");
    if (const auto m = style::parse(with(R"("motion": {"drop": {"bounce": 0.2}}, "menu": {"effect": "pop", "corner": 12, "open": {"curve": "drop"},
            "glass": {"bend": 20, "blur": 0.5, "setting": "glass-menus", "from": {"bend": 36}}})"), &why); check(bool(m), "a glass menu: " + why), m) {
        const Style::Menu &x = m->menu;
        check(x.effect == Style::Menu::Pop && x.corner == 12 && x.open == "drop" && x.close == "hero" && x.setting == "glass-menus", "a menu's words");
        check(x.glass && x.from && x.from->blur == 0.5f && x.from->towards(*x.glass, 0.5f).bend == 28, "its start is its rest but for what it says");
    }
    refused(with("\"button\": {\"filled\": {\"ground\": {\"light\": \"primary\"}}}"), "both");
    refused(with("\"icon-button\": {\"tonal\": {\"off\": {\"off\": {}}}}"), "icon-button.tonal.off.off");
    refused(with("\"motion\": {\"a\": {\"curve\": [0.5, 0, 0.5, 1], \"time\": 60000}}"), "motion.a.time");
    refused(with("\"motion\": {\"a\": {\"curve\": [1.5, 0, 0.5, 1]}}"), "back in time");
    refused(with("\"motion\": {\"a\": {\"curve\": [0.5, 9, 0.5, 1]}}"), "goes further");
    refused(with("\"motion\": {\"a\": {\"curve\": [0, 0, 0.5, 0.5, 0.9, 1]}}"), "end at 1, 1");
    refused(with("\"motion\": {\"a\": {\"curve\": []}}"), "4 numbers");
    refused(with("\"motion\": {\"a\": {\"bounce\": 1}}"), "motion.a.bounce");
    std::string deep = with("\"hover\": ");
    deep.pop_back();
    refused(deep + std::string(30000, '['), "isn't JSON");
}

void curves() {
    const auto s = style::parse(with("\"motion\": {\"b\": {\"bounce\": 0.5, \"time\": 400}, \"o\": {\"curve\": [0.3, 1.6, 0.6, 1]}}, \"hover\": {\"curve\": \"b\"}"));
    check(bool(s), "a bounce");
    if (!s) return;
    const Motion &b = s->motion.at("b");
    float most = 0, last = 0, firmMost = 0;
    for (int i = 0; i <= 200; ++i) {
        const float x = float(i) / 200, y = bezierSpline(b.curve, x), f = bezierSpline(b.firmCurve, x);
        most = std::max(most, y), firmMost = std::max(firmMost, f);
        check(f >= last - 1e-4f, "the firm one never turns back"), last = f;
        // The spring itself, from its formula.
        const float w = 13.8f, d = w * std::sqrt(0.75f), want = 1 - std::exp(-6.9f * x) * (std::cos(d * x) + 6.9f / d * std::sin(d * x));
        check(std::fabs(y - want) < 0.004f, "the curve is the spring at " + std::to_string(x));
    }
    check(most > 1.1f && firmMost <= 1.0001f, "it bounces, firm it doesn't");
    check(bezierSpline(s->motion.at("o").curve, 0.5f) > 1 && bezierSpline(s->motion.at("o").firmCurve, 0.5f) <= 1, "firm is held at its end");
    Theme t;
    t.style = s;
    check(t.curve("b").duration == 400 && t.plain().curve("b").duration == 250, "the style's curve by name, and none without it");
}

// Window buttons and title bars: what a style doesn't say, or says so that nobody could read it, is as built in.
void windows() {
    Theme t;
    const Palette p = Palette::from(t);
    check(windowButtonsEnd(t, false) == 12 + 3 * 28 + 2 * 8 && Style::builtin().barGround(p, true) == p.windowBar, "the built-in ones");
    std::string why;
    t.style = style::parse(with(R"("window-buttons": {"size": 14, "pitch": 23, "marks": "hover", "close": {"ground": "#ff5f57", "ink": "#4c0002"}},
        "title-bar": {"ground": {"light": "#f0f0f0", "dark": "#303030"}, "unfocused": {"light": "#101010", "dark": "#f0f0f0"}})"), &why);
    check(bool(t.style), "traffic lights: " + why);
    if (!t.style) return;
    const Style &s = *t.style;
    check(!s.windowButtons && s.buttons.look[int(stillwater::winbuttons::Button::Close)] && !s.buttons.look[0] && !s.buttons.away, "only close has a look of its own, and nothing moves");
    check(windowButtonsEnd(t, false) == 12 + 3 * 23, "closer together");
    const Rgba g = s.barGround(p, true);
    check(std::fabs(g.r - (p.dark ? 0x30 : 0xf0) / 255.f) < .01f, "the bar's colour");
    check(s.barGround(p, false) == p.windowBar, "one its title couldn't be read on isn't used");
}

struct Stage {
    Gpu gpu{GpuEnv{[](const char *) -> void * { return nullptr; }, [](int, const std::string &) {}}};
    Ui ui;
    Theme theme;
    uint64_t now = 1000;
    sk_sp<SkSurface> surf = SkSurfaces::Raster(SkImageInfo::Make(300, 100, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
    explicit Stage(const std::string &body) {
        std::string why;
        theme.style = style::parse(with(body), &why);
        check(bool(theme.style), body + ": " + why);
    }
    void frame(uint64_t ms, const std::function<void(Ui &)> &draw) {
        now += ms;
        surf->getCanvas()->clear(SK_ColorTRANSPARENT);
        ui.begin(surf->getCanvas(), gpu, theme, now, 18, 300, 100);
        draw(ui);
        ui.end();
    }
    void rest(const std::function<void(Ui &)> &draw) {
        for (int i = 0; i < 40; ++i) frame(50, draw);
    }
    SkColor4f at(int x, int y) {
        uint32_t px = 0;
        surf->readPixels(SkImageInfo::Make(1, 1, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType), &px, 4, x, y);
        return {float(px & 255) / 255, float(px >> 8 & 255) / 255, float(px >> 16 & 255) / 255, float(px >> 24) / 255};
    }
    float a(int x, int y) { return at(x, y).fA; }
};
const Box kBox{20, 20, 260, 60};
void layer(Ui &ui) { stateLayer(ui, "b", kBox, 8, {1, 1, 1, 1}); }

void hovers() {
    {
        Stage s("\"hover\": {\"effect\": \"fade\"}, \"states\": {\"hover\": 0.4}");
        s.frame(0, layer);
        s.ui.pointerMove(30, 50);
        s.frame(10, layer), s.frame(40, layer);
        check(s.a(30, 50) > 0 && s.a(30, 50) == s.a(270, 50), "a fade is the same all over");
        s.rest(layer);
        check(std::fabs(s.a(150, 50) - 0.4f) < 0.01f, "as strong as said");
        s.ui.pointerLeave();
        s.rest(layer);
        check(s.a(150, 50) == 0, "and gone");
    }
    {
        Stage s("\"hover\": {\"spot\": 40, \"soft\": 1}, \"states\": {\"hover\": 0.5}");
        s.frame(0, layer);
        s.ui.pointerMove(60, 50);
        s.rest(layer);
        check(s.a(60, 50) > 0.45f && s.a(85, 50) < 0.3f && s.a(200, 50) == 0, "a spot thins out");
        check(!s.ui.moving(), "at rest it asks for no frames");
        check(s.ui.pointerMove(200, 50), "a move paints again");
        s.frame(16, layer);
        check(s.a(200, 50) > 0.45f && s.a(60, 50) == 0, "and the light is there");
    }
    {
        Stage s("\"hover\": {\"soft\": 1}, \"states\": {\"hover\": 0.5}");
        s.frame(0, layer);
        s.ui.pointerMove(30, 30);
        s.rest(layer);
        check(std::fabs(s.a(275, 70) - 0.5f) < 0.02f, "a soft ripple fills to the corner");
    }
    {
        Stage s("\"hover\": {\"effect\": \"none\"}");
        s.frame(0, layer);
        s.ui.pointerMove(150, 50);
        s.rest(layer);
        check(s.a(150, 50) == 0, "none is none");
    }
    {
        Stage s("\"hover\": {\"leave\": \"back\"}, \"states\": {\"hover\": 0.5}");
        s.frame(0, layer);
        s.ui.pointerMove(150, 50);
        s.rest(layer);
        s.ui.pointerMove(290, 50);
        s.frame(10, layer), s.frame(110, layer);
        check(s.a(276, 50) > s.a(24, 50), "it goes where the pointer went out");
        s.rest(layer);
        check(s.a(276, 50) == 0, "all of it");
    }
}

void buttons() {
    const auto draw = [](Ui &ui) { pillButton(ui, "p", 40, 30, {.text = "", .variant = PillVariant::Filled, .width = 200}); };
    {
        Stage s("\"button\": {\"filled\": {\"ground\": \"#00ff00\"}}, \"corners\": {\"button\": 0}");
        s.frame(0, draw);
        check(s.at(41, 31).fG > 0.98f && s.at(41, 31).fR < 0.02f, "its colour, up to its corner");
        // Pressed: what is drawn is smaller, what takes the pointer isn't.
        Stage p("\"press\": {\"scale\": 0.9}");
        p.frame(0, draw);
        p.ui.pointerMove(140, 45);
        p.frame(10, draw);
        p.ui.press(Ui::kLeftButton);
        p.rest(draw);
        check(p.a(45, 45) == 0 && p.a(60, 45) > 0.5f, "it gives");
        p.ui.pointerMove(43, 45);
        check(p.ui.release(Ui::kLeftButton).kind == Event::Click, "and is as large to the pointer");
    }
    // An ink that couldn't be read isn't used; the built-in look's always is.
    for (const bool dark : {false, true}) {
        Theme t;
        t.dark = dark;
        const Palette P = Palette::from(t);
        const auto s = style::parse(with("\"button\": {\"filled\": {\"ground\": \"surface\", \"ink\": \"surface-dim\"}, \"text\": {\"ink\": \"#808080\", \"ground\": \"#808080\"}, \"tonal\": {\"ground\": \"surface-high\", \"ink\": \"on-surface\"}}"));
        for (const int i : {int(Style::PillFilled), int(Style::PillText)}) {
            const auto c = Style::colours(s->pill[i], P);
            check(!(c.ink == s->pill[i].ink.of(P)), "an ink like its ground is replaced");
        }
        const auto plain = Style::colours(s->pill[Style::PillTonal], P), gone = Style::colours(s->pill[Style::PillTonal], P, true);
        check(!(plain.ink == gone.ink), "a button that deletes looks it");
        const Style &b = Style::builtin();
        check(Style::colours(b.pill[Style::PillFilled], P, true).ground == P.errorColor && Style::colours(b.pill[Style::PillTonal], P, true).ink == P.colorOnErrorContainer, "destructive is error's");
    }
}

// A person's own file: chosen, changed, broken, gone.
const fs::path home = fs::temp_directory_path() / ("style-test-" + std::to_string(::getpid()));  // (found once a program: one for all)

void choice() {
    fs::create_directories(home / "data/stillwater/styles"), fs::create_directories(home / "conf/stillwater"), fs::create_directories(home / "conf/MyShell");
    std::ofstream(home / "conf/stillwater/app_theme.json") << "{\"isDarkMode\": true}";
    std::ofstream(home / "conf/MyShell/TelemetryService.conf") << "[Style]\nname=mine\n";
    const fs::path mine = home / "data/stillwater/styles/mine.json";
    const auto write = [&](const std::string &t) {
        std::ofstream(mine) << t;
        static int n = 0;
        fs::last_write_time(mine, fs::file_time_type::clock::now() + std::chrono::seconds(++n));
    };
    Theme t;
    check(loadTheme(t) && !t.style, "chosen and not there: the built-in one");
    int64_t stamp = themeStamp();
    write(with("\"hover\": {\"effect\": \"fade\"}"));
    check(themeStamp() != stamp, "written: told");
    check(loadTheme(t) && t.style && t.style->hover.effect == Style::Hover::Fade, "and used");
    Theme again;
    check(loadTheme(again) && again == t, "the same again");
    check(loadTheme(again, false) && !again.style, "the lock has none");
    check(style::all().size() >= 1 && style::pathOf("../../x").empty(), "listed; a path is no name");
    loadTheme(t);
    stamp = themeStamp();
    write("{\"format\": 1, ");
    check(themeStamp() != stamp && loadTheme(t) && !t.style, "broken: the built-in one");
    const auto there = style::all();
    check(!there.empty() && there.back().id == "mine" && !there.back().style && !there.back().why.empty(), "listed with what is wrong");
    fs::remove(mine), fs::create_directory(mine);
    check(loadTheme(t) && !t.style, "a folder of that name");
    fs::remove_all(home);
}
// Where a style wants the windows' buttons, and what is left when it goes.
void windowButtons() {
    refused(with("\"window-buttons\": \"minimize,maximize:\""), "window-buttons");
    refused(with("\"window-buttons\": \"close,close:\""), "window-buttons");
    refused(with("\"window-buttons\": 3"), "window-buttons");
    refused(with("\"window-buttons\": {\"size\": 28, \"pitch\": 22}"), "window-buttons.pitch");
    refused(with("\"window-buttons\": {\"close\": {\"ink\": \"#ffffff\"}}"), "window-buttons.close.ground");
    refused(with("\"window-buttons\": {\"marks\": \"never\"}"), "window-buttons.marks");
    refused(with("\"window-buttons\": {\"place\": \"minimize:\"}"), "window-buttons");
    refused(with("\"title-bar\": {\"text\": \"#ffffff\"}"), "title-bar.text");
    fs::create_directories(home / "conf/MyShell"), fs::create_directories(home / "conf/stillwater"), fs::create_directories(home / "data/stillwater/styles");
    std::ofstream(home / "conf/stillwater/app_theme.json") << "{}";
    const std::string id = style::packageId("dev.example.mac-x", "a_b");
    check(id == "ext-dev.example.mac-x_a_b" && style::isPackageId(id) && style::pathOf(id).empty() && style::packageFile("ext-../x").empty(), "a package's id");
    const fs::path packaged = style::packageFile(id);
    fs::create_directories(packaged.parent_path());
    std::ofstream(packaged) << with("\"window-buttons\": \"close,minimize,maximize:\"");
    std::ofstream(home / "data/stillwater/styles/plain.json") << with("");
    std::ofstream(home / "data/stillwater/styles" / (id + ".json")) << "{}";  // nobody's: a package's name isn't for one's own
    const auto now = [] { Theme t; loadTheme(t); return stillwater::winbuttons::text(t.windowButtons); };
    const std::string first = now(), left = "close,minimize,maximize:";
    check(!style::choose("nowhere") && now() == first, "one that isn't there");
    check(style::choose(id) && now() == left, "a style's buttons");
    check(style::choose(id) && now() == left, "twice");
    check(style::choose("plain") && now() == first, "the next one puts them back");
    check(style::choose(id) && style::choose("") && now() == first, "so does the built-in one");
    style::choose(id);
    stillwater::qs::setRaw(stillwater::qs::shellConfPath(), "WindowButtons", "layout", "\":close\"");
    check(style::choose("plain") && now() == ":close", "moved by hand meanwhile: they stay");
    check(style::choose(id) && now() == left && style::choose("plain") && now() == ":close", "and are what the next one comes back to");
    size_t packs = 0;
    for (const auto &f : style::all()) packs += f.packaged;
    check(packs == 1, "listed as a package's");
    fs::remove_all(home);
}
}  // namespace

int main() {
    for (const auto &[v, d] : {std::pair{"XDG_CONFIG_HOME", "conf"}, {"XDG_DATA_HOME", "data"}, {"XDG_STATE_HOME", "state"}}) ::setenv(v, (home / d).c_str(), 1);
    files(), windows(), curves(), hovers(), buttons(), choice(), windowButtons();
    std::cout << (failed ? "style_test: failed\n" : "style_test: passed\n");
    return failed ? 1 : 0;
}
