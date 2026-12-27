// The state glyphs: every file loads with its slots, an overlay changes the picture, Wi-Fi's lowest
// step is a dot (a round cap on a line of no length: easily lost), and nothing keeps drawing at rest.
// STATE_GLYPH_SHEET=FILE.png saves them all, light and dark.
#include "ui/kit/state_glyph.hpp"
#include "ui/draw_util.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/encode/SkPngEncoder.h"

#include <cstdlib>
#include <cstring>
#include <iostream>

using namespace stillwater::ui;
using namespace stillwater::ui::kit;

namespace {

int fails = 0;
void check(bool ok, const char *what) {
    std::cout << (ok ? "PASS " : "FAIL ") << what << '\n';
    fails += !ok;
}

const StateGlyph kStates[] = {
    {StateGlyph::Audio, 0, "", false, 0},          {StateGlyph::Audio, 40, "laptop", false, 0},   {StateGlyph::Audio, 100, "headphones", false, 0},
    {StateGlyph::Audio, 100, "wireless", false, 0}, {StateGlyph::Audio, 70, "hdmi", false, 0},     {StateGlyph::Audio, 60, "muted", false, 0},
    {StateGlyph::Network, 0, "wifi", false, 0},     {StateGlyph::Network, 50, "wifi", false, 0},   {StateGlyph::Network, 100, "wifi", false, 0},
    {StateGlyph::Network, 100, "wifi connecting", false, 0}, {StateGlyph::Network, 100, "wifi noInternet", false, 0},
    {StateGlyph::Network, 100, "wifi error", false, 0}, {StateGlyph::Network, 100, "wifi disconnected", false, 0}, {StateGlyph::Network, 100, "lan", false, 0},
    {StateGlyph::Battery, 10, "", true, 0},         {StateGlyph::Battery, 60, "", false, 0},       {StateGlyph::Battery, 80, "charging", false, 0},
    {StateGlyph::Battery, 100, "plugged", false, 0}, {StateGlyph::Notification, 0, "", false, 0},  {StateGlyph::Notification, 0, "unread", false, 0},
    {StateGlyph::Clipboard, 0, "", false, 0},       {StateGlyph::Clipboard, 0, "warning", false, 0},
    {StateGlyph::Desktop, 0, "", false, 0},         {StateGlyph::Desktop, 0, "newItem", false, 0},
    {StateGlyph::Bluetooth, 0, "", false, 0},       {StateGlyph::Bluetooth, 0, "connected", false, 0}, {StateGlyph::Bluetooth, 0, "scanning", false, 0},
    {StateGlyph::Bluetooth, 0, "visible", false, 0}, {StateGlyph::Bluetooth, 0, "scanning visible", false, 0}, {StateGlyph::Bluetooth, 0, "off", false, 0},
    {StateGlyph::DayNight, 0, "", false, 0},        {StateGlyph::DayNight, 100, "", false, 0},     {StateGlyph::DayNight, 100, "warm", false, 0},
    {StateGlyph::Settings, 0, "", false, 0},        {StateGlyph::Lock, 0, "", false, 0},           {StateGlyph::Power, 0, "", false, 0},
    {StateGlyph::SwitchUser, 0, "", false, 0},
};

SkBitmap shot(const StateGlyph &g, int px, bool *moving = nullptr) {
    Gpu gpu(GpuEnv{});
    Ui ui;
    Theme t;
    t.dark = true;
    SkBitmap bm;
    bm.allocN32Pixels(px, px);
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas c(bm);
    ui.begin(&c, gpu, t, 1000, 12, float(px), float(px));
    drawStateGlyph(ui, "g", {0, 0, float(px), float(px)}, g, {0, 0, 0, 1});
    ui.end();
    if (moving) *moving = ui.moving();
    return bm;
}

bool same(const SkBitmap &a, const SkBitmap &b) { return std::memcmp(a.getPixels(), b.getPixels(), a.computeByteSize()) == 0; }

// One glyph over time, its button under the pointer or not.
struct Player {
    Gpu gpu{GpuEnv{}};
    Ui ui;
    Theme t;
    uint64_t now = 1000;
    SkBitmap at(uint64_t ms, const StateGlyph &g, bool *moving = nullptr) {
        now += ms;
        t.dark = true;
        SkBitmap bm;
        bm.allocN32Pixels(64, 64);
        bm.eraseColor(SK_ColorTRANSPARENT);
        SkCanvas c(bm);
        ui.begin(&c, gpu, t, now, 12, 64, 64);
        ui.hit("g", {0, 0, 64, 64});
        drawStateGlyph(ui, "g", {0, 0, 64, 64}, g, {0, 0, 0, 1});
        ui.end();
        if (moving) *moving = ui.moving();
        return bm;
    }
};

void playing() {
    for (const auto k : {StateGlyph::Settings, StateGlyph::Lock, StateGlyph::Power, StateGlyph::SwitchUser}) {
        const std::string n = "button " + std::to_string(int(k)) + ": ";
        const StateGlyph g{k, 0, "", false, 0};
        Player p;
        bool moving = false;
        const SkBitmap rest = p.at(0, g);
        p.ui.pointerMove(32, 32);
        p.at(16, g, &moving);
        check(moving && !same(rest, p.at(350, g)), (n + "plays as the pointer comes").c_str());
        p.at(3000, g);
        const SkBitmap end = p.at(16, g, &moving);
        check(!moving && same(rest, end), (n + "once, and ends as it began").c_str());
        p.ui.pointerLeave(), p.at(16, g), p.ui.pointerMove(32, 32), p.at(16, g, &moving);
        check(moving, (n + "again the next time").c_str());
    }
    Player p;
    const StateGlyph day{StateGlyph::DayNight, 0, "", false, 0}, night{StateGlyph::DayNight, 100, "", false, 0};
    bool moving = true;
    const SkBitmap sun = p.at(0, day, &moving);
    check(!moving, "day stands still");
    p.at(16, night, &moving);
    check(moving, "it turns");
    p.at(200, day);  // a change of mind on the way
    p.at(600, day), p.at(600, day);
    check(same(sun, p.at(16, day, &moving)) && !moving, "turned back on the way: day again");
    p.at(16, night), p.at(600, night);
    const SkBitmap moon = p.at(16, night, &moving);
    check(!moving && same(moon, Player().at(0, night)) && !same(sun, moon), "night: as one that began so");
    Player b;
    const SkBitmap plain = b.at(0, {StateGlyph::Bluetooth, 0, "", false, 0});
    b.at(16, {StateGlyph::Bluetooth, 0, "scanning", false, 0});
    const SkBitmap w1 = b.at(600, {StateGlyph::Bluetooth, 0, "scanning", false, 0}), w2 = b.at(300, {StateGlyph::Bluetooth, 0, "scanning", false, 0}, &moving);
    check(moving && !same(w1, w2), "scanning: its waves run");
    b.at(16, {StateGlyph::Bluetooth, 0, "", false, 0}), b.at(1000, {StateGlyph::Bluetooth, 0, "", false, 0});
    check(same(plain, b.at(16, {StateGlyph::Bluetooth, 0, "", false, 0}, &moving)) && !moving, "and stop");
}

int inked(const SkBitmap &b, int x0, int y0, int x1, int y1) {
    int n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) n += SkColorGetA(b.getColor(x, y)) > 128;
    return n;
}

void sheet(const char *file) {
    constexpr int kCell = 72, kPx = 20;
    const int n = int(std::size(kStates));
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(n * kCell, 4 * kCell));
    SkCanvas *c = surf->getCanvas();
    Gpu gpu(GpuEnv{});
    for (int dark = 0; dark < 2; ++dark) {
        Ui ui;
        Theme t;
        t.dark = dark;
        const Rgba ground = dark ? Rgba{0.11f, 0.106f, 0.122f, 1} : Rgba{0.94f, 0.94f, 0.95f, 1};
        SkPaint p;
        p.setColor4f(sk(ground));
        c->drawRect(SkRect::MakeXYWH(0, float(dark * 2 * kCell), float(n * kCell), float(2 * kCell)), p);
        ui.begin(c, gpu, t, 1000, 12, float(n * kCell), float(4 * kCell));
        for (int i = 0; i < n; ++i) {
            const float y = float(dark * 2 * kCell);
            drawStateGlyph(ui, "b" + std::to_string(i), {float(i * kCell + 6), y + 6, 60, 60}, kStates[i], ground);
            drawStateGlyph(ui, "s" + std::to_string(i), {float(i * kCell + (kCell - kPx) / 2), y + kCell + 26, kPx, kPx}, kStates[i], ground);
        }
        ui.end();
    }
    SkPixmap pm;
    surf->peekPixels(&pm);
    SkFILEWStream out(file);
    SkPngEncoder::Encode(&out, pm, {});
}

}  // namespace

int main() {
    if (const char *f = std::getenv("STATE_GLYPH_SHEET")) sheet(f);
    for (const StateGlyph &g : kStates) {
        const SkBitmap b = shot(g, 96);
        if (inked(b, 0, 0, 96, 96) < 100) check(false, ("draws: " + g.on).c_str());
        StateGlyph plain = g;
        plain.on = g.kind == StateGlyph::Network ? "wifi" : "";
        if (plain.on != g.on && same(b, shot(plain, 96))) check(false, ("an overlay shows: " + g.on).c_str());
    }
    check(fails == 0, "every glyph and overlay draws");
    // The dot, in the bottom middle, at the bar's size too.
    const SkBitmap low = shot({StateGlyph::Network, 0, "wifi", false, 0}, 96), small = shot({StateGlyph::Network, 0, "wifi", false, 0}, 20);
    check(inked(low, 38, 60, 58, 90) > 60, "Wi-Fi's lowest step has its dot");
    check(inked(small, 7, 12, 13, 19) >= 4, "and at 20 px");
    bool moving = true;
    shot({StateGlyph::Network, 100, "wifi", false, 0}, 32, &moving);
    check(!moving, "at rest nothing moves");
    shot({StateGlyph::Network, 100, "wifi connecting", false, 0}, 32, &moving);
    check(moving, "connecting spins");
    check(wifiLevel(80) == 100 && wifiLevel(50) == 50 && wifiLevel(5) == 0, "Wi-Fi's three steps");
    playing();
    return fails != 0;
}
