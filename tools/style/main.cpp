// stillwater-style: styles by hand (docs/styles.md): which there are, whether a file is one and what is wrong with it, what
// it looks like, and which is in force. What draws is the kit itself (ui/style.hpp), as in every program of ours.
#include "ui/kit/controls.hpp"
#include "ui/kit/window_chrome.hpp"
#include "ui/skia_gpu.hpp"
#include "ui/style.hpp"
#include "util/qsettings_ini.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/encode/SkPngEncoder.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

using namespace stillwater::ui;
using namespace stillwater::ui::kit;

namespace {
int usage() {
    std::fputs("stillwater-style --list                     the styles there are; * the one in force\n"
               "stillwater-style --use NAME                 that one from now on (stillwater: the built-in one)\n"
               "stillwater-style --check FILE               is it a style, and if not, what is wrong\n"
               "stillwater-style --draw FILE|NAME --to PNG  its controls at rest, as the pointer comes, hovered, pressed, left\n"
               "                 [--dark|--light] [--scale 2]\n", stderr);
    return 2;
}

// A file's style; the built-in one for its name.
bool read(const std::string &what, std::shared_ptr<const Style> &out) {
    const std::string path = style::pathOf(what).empty() ? what : style::pathOf(what);
    if (what == style::kBuiltin) return true;
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::fprintf(stderr, "%s: can't be read\n", path.c_str()), false;
    std::string why;
    out = style::parse(std::string(std::istreambuf_iterator<char>(in), {}), &why);
    if (!out) std::fprintf(stderr, "%s: %s\n", path.c_str(), why.c_str());
    return out != nullptr;
}

// Each control in five moments, each a small stage of its own with a pointer.
bool draw(const Theme &theme, const std::string &to, float scale) {
    struct Item { float w, h; std::function<void(Ui &, float, float)> paint; };
    const auto pill = [](PillVariant v, bool gone = false) {
        return Item{120, 32, [=](Ui &ui, float x, float y) { pillButton(ui, "c", x, y, {.text = gone ? "Delete" : "Button", .variant = v, .destructive = gone, .width = 120}); }};
    };
    const auto icon = [](Variant v, bool checked) {
        return Item{40, 40, [=](Ui &ui, float x, float y) { iconButton(ui, "c", x, y, {.icon = "favorite", .variant = v, .checkable = true, .checked = checked}); }};
    };
    const auto row = [](bool checked) {
        return Item{170, 40, [=](Ui &ui, float x, float y) { listRow(ui, "c", {x, y, 170, 40}, {.icon = "folder", .text = "A row", .checked = checked}); }};
    };
    const std::vector<Item> items = {
        pill(PillVariant::Filled), pill(PillVariant::Tonal), pill(PillVariant::Outlined), pill(PillVariant::Text), pill(PillVariant::Elevated), pill(PillVariant::Filled, true),
        icon(Variant::Standard, false), icon(Variant::Standard, true), icon(Variant::Filled, true), icon(Variant::Tonal, true), icon(Variant::Outlined, false),
        {90, 32, [](Ui &ui, float x, float y) { chip(ui, "c", x, y, {.text = "Chip", .checkable = true}); }},
        {90, 32, [](Ui &ui, float x, float y) { chip(ui, "c", x, y, {.text = "Chip", .checkable = true, .selected = true}); }},
        {kSwitchW, kSwitchH, [](Ui &ui, float x, float y) { toggleSwitch(ui, "c", x, y, false); }},
        {kSwitchW, kSwitchH, [](Ui &ui, float x, float y) { toggleSwitch(ui, "c", x, y, true); }},
        {170, 36, [](Ui &ui, float x, float y) { segmented(ui, "c", x, y, {{.value = "a", .label = "One"}, {.value = "b", .label = "Two"}}, "b"); }},
        row(false), row(true),
    };
    constexpr float kW = 210, kH = 56, kTop = 40;
    constexpr int kRows = 9;
    const char *const moments[] = {"At rest", "Coming", "Hovered", "Pressed", "Leaving"};
    const int cols = int(items.size() + kRows - 1) / kRows;
    const float W = float(cols) * 5 * kW * 0.9f, H = kTop + kRows * kH + 10;
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(int(W * scale), int(H * scale)));
    if (!surf) return false;
    SkCanvas *c = surf->getCanvas();
    c->scale(scale, scale);
    const Palette P = Palette::from(theme);
    c->clear(SkColor4f{P.surfaceContainer.r, P.surfaceContainer.g, P.surfaceContainer.b, 1});
    Gpu gpu(GpuEnv{[](const char *) -> void * { return nullptr; }, [](int, const std::string &) {}});
    // Its frames before the one that is kept go nowhere.
    auto away = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(int(kW), int(kH)));
    for (size_t i = 0; i < items.size(); ++i) {
        const Item &it = items[i];
        for (int m = 0; m < 5; ++m) {
            const float x0 = (float(int(i) / kRows) * 5 + float(m)) * kW * 0.9f, y0 = kTop + float(int(i) % kRows) * kH;
            const float x = 10, y = (kH - it.h) / 2;
            Ui ui;
            uint64_t now = 1000;
            const auto frame = [&](SkCanvas *on, uint64_t ms) {
                now += ms;
                ui.begin(on, gpu, theme, now, 18, kW, kH);
                it.paint(ui, x, y);
                ui.end();
            };
            const auto pass = [&](uint64_t ms) { for (uint64_t t = 0; t < ms; t += 20) frame(away->getCanvas(), 20); };
            pass(20);
            if (m > 0) ui.pointerMove(x + it.w * 0.3f, y + it.h * 0.5f);
            if (m == 1) pass(60);
            if (m >= 2) pass(1500);
            if (m == 3) ui.press(Ui::kLeftButton), pass(1500);
            if (m == 4) ui.pointerMove(x + it.w + 4, y + it.h * 0.5f), pass(80);
            c->save();
            c->translate(x0, y0);
            frame(c, 0);
            c->restore();
        }
    }
    Ui ui;
    ui.begin(c, gpu, theme, 1, 18, W, H);
    for (int i = 0; i < cols * 5; ++i) text(ui, moments[i % 5], float(i) * kW * 0.9f + 10, 26, type::labelMedium, P.colorOnSurfaceVariant);
    ui.end();
    SkFILEWStream out(to.c_str());
    SkPixmap px;
    return out.isValid() && surf->peekPixels(&px) && SkPngEncoder::Encode(&out, px, {});
}
}  // namespace

int main(int argc, char **argv) {
    std::string verb, what, to;
    int dark = -1;
    float scale = 2;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--list") verb = a;
        else if ((a == "--use" || a == "--check" || a == "--draw") && more) verb = a, what = argv[++i];
        else if (a == "--to" && more) to = argv[++i];
        else if (a == "--scale" && more) scale = std::clamp(float(std::atof(argv[++i])), 1.f, 4.f);
        else if (a == "--dark" || a == "--light") dark = a == "--dark";
        else return usage();
    }
    const std::string conf = stillwater::qs::shellConfPath();
    if (verb == "--list") {
        std::string now = stillwater::qs::textValue(conf, "Style", "name");
        if (style::pathOf(now).empty()) now = style::kBuiltin;
        for (const auto &s : style::all())
            std::printf("%s %-14s %s%s%s\n", s.id == now ? "*" : " ", s.id.c_str(), s.name.c_str(), s.why.empty() ? s.description.empty() ? "" : ": " : ": can't be used: ", s.why.empty() ? s.description.c_str() : s.why.c_str());
        return 0;
    }
    std::shared_ptr<const Style> s;
    if (verb.empty() || (verb == "--draw" && to.empty())) return usage();
    if (verb == "--use" && what != style::kBuiltin && style::pathOf(what).empty()) return std::fprintf(stderr, "there is no style \"%s\"\n", what.c_str()), 1;
    if (!read(what, s)) return 1;
    if (verb == "--use") return style::choose(what) ? 0 : (std::fprintf(stderr, "%s: can't be written\n", conf.c_str()), 1);
    if (verb == "--check") return std::printf("%s: a style, \"%s\"\n", what.c_str(), s ? s->name.c_str() : Style::builtin().name.c_str()), 0;
    if (dark >= 0) setDarkOverride(dark);
    Theme t;
    if (!loadTheme(t, false)) t.dark = dark == 1;
    t.style = s;
    if (dark >= 0) t.dark = dark == 1;
    if (!draw(t, to, scale)) return std::fprintf(stderr, "%s: can't be written\n", to.c_str()), 1;
    return 0;
}
