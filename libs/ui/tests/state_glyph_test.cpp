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
    {StateGlyph::TileFloat, 0, "controlsRight", false, 0}, {StateGlyph::TileFloat, 100, "controlsRight", false, 0},
    {StateGlyph::TileFloat, 0, "controlsRight vertical", false, 0},
    {StateGlyph::TileFloat, 0, "controlsLeft", false, 0},  {StateGlyph::TileFloat, 100, "controlsLeft", false, 0},
    {StateGlyph::TileFloat, 0, "", false, 0},              {StateGlyph::TileFloat, 100, "", false, 0},
    {StateGlyph::Previous, 0, "", false, 0},               {StateGlyph::Next, 0, "", false, 0},
    {StateGlyph::Control, 0, "", false, 0},                {StateGlyph::Control, 100, "", false, 0},
    {StateGlyph::More, 0, "", false, 0},                   {StateGlyph::More, 100, "", false, 0},
    {StateGlyph::Notification, 100, "", false, 0},
    {StateGlyph::AppsClose, 0, "", false, 0},              {StateGlyph::AppsClose, 100, "", false, 0},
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

    // TileFloat: shows tiled/floating, previews the other mode on hover, commits on click, reverts on leave.
    const StateGlyph tiled{StateGlyph::TileFloat, 0, "controlsRight", false, 0};
    const StateGlyph floated{StateGlyph::TileFloat, 100, "controlsRight", false, 0};
    Player tf;
    const SkBitmap tiledBmp = tf.at(0, tiled, &moving);
    check(!moving, "tile-float tiled stands still");
    const SkBitmap floatedRef = Player().at(0, floated);
    check(!same(tiledBmp, floatedRef), "tile-float tiled and floating differ");
    tf.ui.pointerMove(32, 32);
    tf.at(16, tiled, &moving);
    check(moving, "tile-float previews on hover");
    tf.at(600, tiled);
    const SkBitmap previewEnd = tf.at(16, tiled, &moving);
    check(!moving && same(floatedRef, previewEnd), "tile-float hover stops once at floating");
    tf.ui.pointerLeave();
    tf.at(16, tiled, &moving);
    check(moving, "tile-float reverts on leave without click");
    tf.at(600, tiled);
    const SkBitmap returnEnd = tf.at(16, tiled, &moving);
    check(!moving && same(tiledBmp, returnEnd), "tile-float returns to tiled");
    // Hover, then click: stays on floating when pointer leaves.
    tf.ui.pointerMove(32, 32);
    tf.at(16, tiled);
    tf.at(600, tiled);
    tf.at(16, floated, &moving);
    check(!moving && same(floatedRef, tf.at(16, floated)), "tile-float click commits floating");
    tf.ui.pointerLeave();
    tf.at(16, floated, &moving);
    check(!moving && same(floatedRef, tf.at(16, floated)), "tile-float stays floating on leave after click");
    // Controls side helper: right only, left only, both (none).
    stillwater::winbuttons::Layout wl;
    check(std::string(tileFloatControls(wl)) == "controlsRight", "tile-float controls right");
    wl.toSide(true);
    check(std::string(tileFloatControls(wl)) == "controlsLeft", "tile-float controls left");
    wl.place(stillwater::winbuttons::Button::Close, false, 0);
    check(std::string(tileFloatControls(wl)).empty(), "tile-float controls none when split");
    check(!same(shot({StateGlyph::TileFloat, 0, "controlsRight", false, 0}, 64),
                shot({StateGlyph::TileFloat, 0, "controlsLeft", false, 0}, 64)), "tile-float right and left differ");
    check(tileFloatOn(stillwater::winbuttons::Layout{}, 1920, 1080) == "controlsRight", "tile-float landscape on");
    check(tileFloatOn(stillwater::winbuttons::Layout{}, 1080, 1920) == "controlsRight vertical", "tile-float portrait on");
    check(!same(shot({StateGlyph::TileFloat, 0, "controlsRight", false, 0}, 64),
                shot({StateGlyph::TileFloat, 0, "controlsRight vertical", false, 0}, 64)), "tile-float vertical differs");
    // Hover, leave mid-way, re-hover: smooth and settles at floating.
    Player mid;
    mid.at(0, tiled);
    mid.ui.pointerMove(32, 32);
    mid.at(16, tiled);
    mid.at(200, tiled);
    mid.ui.pointerLeave();
    mid.at(16, tiled, &moving);
    check(moving, "tile-float reverses mid-hover on leave");
    mid.ui.pointerMove(32, 32);
    mid.at(16, tiled);
    mid.at(600, tiled);
    const SkBitmap rehoverEnd = mid.at(16, tiled, &moving);
    check(!moving && same(floatedRef, rehoverEnd), "tile-float re-hover finishes at floating");

    // Previous and Next: charge [0, 0.5] on hover <-> static, fire [0.5, 1] on click once per mouseover,
    // subsequent clicks while hovering (or without hover) play direct mode; Previous latches restart.
    const StateGlyph prevNorm{StateGlyph::Previous, 0, "", false, 0};
    const StateGlyph prevRestart{StateGlyph::Previous, 0, "restart", false, 0};
    const StateGlyph nextG{StateGlyph::Next, 0, "", false, 0};
    for (const StateGlyph g : {prevNorm, prevRestart, nextG}) {
        const std::string n = g.kind == StateGlyph::Next ? "next: " : g.on.empty() ? "previous: " : "previous restart: ";
        Player p;
        const SkBitmap rest = p.at(0, g, &moving);
        check(!moving, (n + "stands still").c_str());
        // Hover charges and holds; leave uncharges back to rest.
        p.ui.pointerMove(32, 32);
        p.at(16, g, &moving);
        check(moving, (n + "charges on hover").c_str());
        p.at(600, g);
        const SkBitmap charged = p.at(16, g, &moving);
        check(!moving && !same(rest, charged), (n + "holds charge").c_str());
        p.ui.pointerLeave(), p.at(16, g, &moving);
        check(moving, (n + "uncharges on leave").c_str());
        p.at(600, g);
        const SkBitmap backRest = p.at(16, g, &moving);
        check(!moving && same(rest, backRest), (n + "returns to rest on leave").c_str());
        // Hover -> click fires once and returns to rest; does not re-charge while still hovering.
        p.ui.pointerMove(32, 32), p.at(16, g), p.at(600, g);
        p.ui.press(Ui::kLeftButton), p.at(16, g, &moving), p.ui.release(Ui::kLeftButton);
        check(moving, (n + "fires on click").c_str());
        p.at(600, g);
        const SkBitmap firedEnd = p.at(16, g, &moving);
        check(!moving && same(rest, firedEnd), (n + "returns to rest after fire").c_str());
        // Second click on same hover uses direct mode (matches unhovered click).
        Player ref;
        ref.at(0, g);
        StateGlyph refClick = g;
        refClick.plays = 1;
        ref.at(16, refClick);
        const SkBitmap refDirectMid = ref.at(180, refClick);
        p.ui.press(Ui::kLeftButton), p.at(16, g, &moving), p.ui.release(Ui::kLeftButton);
        check(moving && same(refDirectMid, p.at(180, g)), (n + "second click on same hover uses direct").c_str());
        p.at(700, g);
        const SkBitmap directEnd = p.at(16, g, &moving);
        check(!moving && same(rest, directEnd), (n + "direct returns to rest").c_str());
        // Leaving and re-entering re-arms charge.
        p.ui.pointerLeave(), p.at(16, g);
        p.ui.pointerMove(32, 32), p.at(16, g, &moving);
        check(moving, (n + "re-entering hover re-arms charge").c_str());
    }
    // Previous pass vs restart modes differ during fire, and switching to restart while charged latches pass mode.
    Player pn, pr;
    pn.at(0, prevNorm), pr.at(0, prevRestart);
    pn.ui.pointerMove(32, 32), pr.ui.pointerMove(32, 32);
    pn.at(16, prevNorm), pr.at(16, prevRestart);
    pn.at(600, prevNorm), pr.at(600, prevRestart);
    pn.ui.press(Ui::kLeftButton), pr.ui.press(Ui::kLeftButton);
    pn.at(16, prevRestart), pr.at(16, prevRestart);  // pn crossed 3s while charged -> must stay latched in pass mode
    pn.ui.release(Ui::kLeftButton), pr.ui.release(Ui::kLeftButton);
    const SkBitmap passFireMid = pn.at(150, prevRestart);
    const SkBitmap restartFireMid = pr.at(150, prevRestart);
    check(!same(passFireMid, restartFireMid), "previous restart mode differs and latches across 3s mark");

    // Control, More, AppsClose: static <-> charge -> fire <-> back-charge -> static, plus direct & direction.
    for (const auto k : {StateGlyph::Control, StateGlyph::More, StateGlyph::AppsClose}) {
        const std::string n = k == StateGlyph::Control ? "control: " : k == StateGlyph::More ? "more: " : "apps-close: ";
        const StateGlyph closed{k, 0, "", false, 0}, opened{k, 100, "", false, 0};
        Player p;
        const SkBitmap cBmp = p.at(0, closed, &moving);
        check(!moving, (n + "closed stands still").c_str());
        const SkBitmap oRef = Player().at(0, opened);
        check(!same(cBmp, oRef), (n + "closed and open differ").c_str());
        // Hover charges, leave uncharges back to closed.
        p.ui.pointerMove(32, 32);
        p.at(16, closed, &moving);
        check(moving, (n + "charges on hover").c_str());
        const SkBitmap charged = p.at(600, closed);
        const SkBitmap chargeEnd = p.at(16, closed, &moving);
        check(!moving && !same(cBmp, charged) && !same(oRef, chargeEnd), (n + "holds charge pose").c_str());
        p.ui.pointerLeave();
        p.at(16, closed, &moving);
        check(moving, (n + "uncharges on leave").c_str());
        p.at(600, closed);
        const SkBitmap backC = p.at(16, closed, &moving);
        check(!moving && same(cBmp, backC), (n + "returns to static closed").c_str());
        // Hover + click fires to open.
        p.ui.pointerMove(32, 32);
        p.at(16, closed), p.at(600, closed);
        p.at(16, opened, &moving);
        check(moving, (n + "fires on open").c_str());
        p.at(600, opened);
        const SkBitmap openEnd = p.at(16, opened, &moving);
        check(!moving && same(oRef, openEnd), (n + "lands on open").c_str());
        // Leave after fire -> back to resting open, re-hover reverse-charges, leave restores open, click resets.
        p.ui.pointerLeave(), p.at(16, opened);
        p.ui.pointerMove(32, 32);
        p.at(16, opened, &moving);
        check(moving, (n + "reverse-charges on hover while open").c_str());
        p.at(600, opened);
        const SkBitmap backCharged = p.at(16, opened, &moving);
        check(!moving && !same(oRef, backCharged), (n + "holds reverse-charge pose").c_str());
        p.ui.pointerLeave(), p.at(16, opened), p.at(600, opened);
        const SkBitmap restO = p.at(16, opened, &moving);
        check(!moving && same(oRef, restO), (n + "leave restores open").c_str());
        p.ui.pointerMove(32, 32), p.at(16, opened), p.at(600, opened);
        p.at(16, closed, &moving);
        check(moving, (n + "resets on close").c_str());
        p.at(600, closed);
        const SkBitmap resetC = p.at(16, closed, &moving);
        check(!moving && same(cBmp, resetC), (n + "returns to closed after reset").c_str());
        // Direct open / close (no hover).
        Player dp;
        dp.at(0, closed);
        dp.at(16, opened, &moving);
        check(moving, (n + "direct opens without hover").c_str());
        const SkBitmap directMid = dp.at(200, opened);
        dp.at(500, opened);
        const SkBitmap dirO = dp.at(16, opened, &moving);
        check(!moving && same(oRef, dirO), (n + "direct open lands on open").c_str());
        dp.at(16, closed, &moving);
        check(moving, (n + "direct closes without hover").c_str());
        dp.at(600, closed);
        const SkBitmap dirC = dp.at(16, closed, &moving);
        check(!moving && same(cBmp, dirC), (n + "direct close lands on closed").c_str());
        // Charge and fire plays only once per mouseover: subsequent clicks while still hovering use direct.
        Player sp, ref;
        ref.at(0, closed), ref.at(16, opened);
        const SkBitmap refDirOpenMid = ref.at(200, opened);
        ref.at(500, opened), ref.at(16, closed);
        const SkBitmap refDirCloseMid = ref.at(200, closed);
        sp.at(0, closed);
        sp.ui.pointerMove(32, 32), sp.at(16, closed), sp.at(600, closed);
        sp.at(16, opened), sp.at(600, opened);  // first click fired (spent=true)
        sp.at(16, closed);
        check(same(refDirCloseMid, sp.at(200, closed)), (n + "second click on same hover uses direct close").c_str());
        sp.at(500, closed), sp.at(16, opened);
        check(same(refDirOpenMid, sp.at(200, opened)), (n + "third click on same hover uses direct open").c_str());
        sp.at(500, opened), sp.ui.pointerLeave(), sp.at(16, opened);
        sp.ui.pointerMove(32, 32), sp.at(16, opened, &moving);
        check(moving, (n + "re-entering hover re-arms charge").c_str());
        // Direction changes charge pose (right vs down vs left vs up).
        Player dr, dd, dl, du;
        const StateGlyph gD{k, 0, "dirDown", false, 0}, gL{k, 0, "dirLeft", false, 0}, gU{k, 0, "dirUp", false, 0};
        dr.at(0, closed), dd.at(0, gD), dl.at(0, gL), du.at(0, gU);
        dr.ui.pointerMove(32, 32), dd.ui.pointerMove(32, 32), dl.ui.pointerMove(32, 32), du.ui.pointerMove(32, 32);
        dr.at(16, closed), dd.at(16, gD), dl.at(16, gL), du.at(16, gU);
        const SkBitmap cR = dr.at(600, closed), cD = dd.at(600, gD), cL = dl.at(600, gL), cU = du.at(600, gU);
        check(!same(cR, cD) && !same(cD, cL) && !same(cL, cU) && !same(cU, cR), (n + "all 4 directions differ").c_str());
        (void)directMid;
    }

    // AppsClose held by a gesture tracks g.level in direct mode and settles on release.
    {
        Player gp;
        const SkBitmap g0 = gp.at(0, {StateGlyph::AppsClose, 0, "direct", false, 0}, &moving);
        check(!moving, "apps-close gesture stands still");
        const SkBitmap g50 = gp.at(16, {StateGlyph::AppsClose, 50, "direct", false, 0}, &moving);
        check(!moving && !same(g0, g50), "apps-close gesture follows finger");
        gp.at(16, {StateGlyph::AppsClose, 100, "", false, 0}, &moving);
        check(moving, "apps-close gesture finishes on release");
        gp.at(600, {StateGlyph::AppsClose, 100, "", false, 0});
        const SkBitmap gEnd = gp.at(16, {StateGlyph::AppsClose, 100, "", false, 0}, &moving);
        check(!moving && same(Player().at(0, {StateGlyph::AppsClose, 100, "", false, 0}), gEnd),
              "apps-close gesture settles on open");
    }

    // Notification: rings when closed, charges/fires on hover+click, ignores ring while open, returns to bell.
    Player np;
    const StateGlyph bellClosed{StateGlyph::Notification, 0, "", false, 0};
    const StateGlyph bellRing{StateGlyph::Notification, 0, "", false, 1};
    const StateGlyph bellOpen{StateGlyph::Notification, 100, "", false, 1};
    const StateGlyph bellOpenRing{StateGlyph::Notification, 100, "", false, 2};
    const SkBitmap bellBmp = np.at(0, bellClosed, &moving);
    check(!moving, "notification closed stands still");
    const SkBitmap xRef = Player().at(0, bellOpen);
    check(!same(bellBmp, xRef), "notification bell and X differ");
    np.at(16, bellRing, &moving);
    check(moving && !same(bellBmp, np.at(200, bellRing)), "notification rings when closed");
    np.at(16, bellOpen, &moving);  // direct opens mid-ring
    check(moving, "notification opens from ring");
    np.at(600, bellOpen);
    const SkBitmap xEnd = np.at(16, bellOpen, &moving);
    check(!moving && same(xRef, xEnd), "notification lands on X");
    np.at(16, bellOpenRing, &moving);
    check(!moving && same(xRef, np.at(16, bellOpenRing)), "notification ignores ring while open");
    const StateGlyph bellClosed2{StateGlyph::Notification, 0, "", false, 2};
    np.at(16, bellClosed2, &moving);
    check(moving, "notification direct closes back to bell");
    np.at(600, bellClosed2);
    const SkBitmap bellEnd = np.at(16, bellClosed2, &moving);
    check(!moving && same(bellBmp, bellEnd), "notification returns to bell");
    // Hover charges notification bell with arrow.
    np.ui.pointerMove(32, 32);
    np.at(16, bellClosed2, &moving);
    check(moving, "notification charges on hover");
    np.at(600, bellClosed2);
    const SkBitmap bellChg = np.at(16, bellClosed2, &moving);
    check(!moving && !same(bellBmp, bellChg), "notification holds charge");
    np.ui.pointerLeave(), np.at(16, bellClosed2), np.at(600, bellClosed2);
    const SkBitmap bellChgEnd = np.at(16, bellClosed2, &moving);
    check(!moving && same(bellBmp, bellChgEnd), "notification returns to bell on leave");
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

void chargeSheet(const char *file) {
    // 4 rows (Control, More, Notification, AppsClose) x 4 cols (right, down, left, up) at charged pose (t=600ms).
    constexpr int kCell = 72;
    const StateGlyph::Kind kinds[] = {StateGlyph::Control, StateGlyph::More, StateGlyph::Notification, StateGlyph::AppsClose};
    const char *dirs[] = {"", "dirDown", "dirLeft", "dirUp"};
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(4 * kCell, 4 * kCell));
    SkCanvas *c = surf->getCanvas();
    c->clear(0xFF1C1B1F);
    for (int r = 0; r < 4; ++r)
        for (int col = 0; col < 4; ++col) {
            Player p;
            const StateGlyph g{kinds[r], 0, dirs[col], false, 0};
            p.at(0, g);
            p.ui.pointerMove(32, 32);
            p.at(16, g);
            const SkBitmap bm = p.at(600, g);
            c->drawImage(bm.asImage(), float(col * kCell + 4), float(r * kCell + 4));
        }
    SkPixmap pm;
    surf->peekPixels(&pm);
    SkFILEWStream out(file);
    SkPngEncoder::Encode(&out, pm, {});
}

}  // namespace

int main() {
    if (const char *f = std::getenv("STATE_GLYPH_SHEET")) sheet(f);
    if (const char *f = std::getenv("STATE_GLYPH_CHARGE")) chargeSheet(f);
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
    {
        Player a;
        bool mv = false;
        const StateGlyph work{StateGlyph::Agent, 0, "", false, 0};
        const SkBitmap w0 = a.at(0, work, &mv);
        check(mv && inked(w0, 0, 0, 64, 64) > 50, "agent working draws and starts");
        a.at(2000, work, &mv);
        check(!mv, "agent working stops after one play");
        const StateGlyph wait{StateGlyph::Agent, 0, "waiting", false, 0};
        const SkBitmap wa = a.at(0, wait, &mv);
        check(mv && !same(w0, wa), "agent waiting differs and starts");
        a.at(2000, wait, &mv);
        check(!mv, "agent waiting rests after playing");
        a.at(3100, wait, &mv);
        check(mv, "agent waiting cycles after 5 s");
    }
    return fails != 0;
}
