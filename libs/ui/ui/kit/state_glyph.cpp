#include "ui/kit/state_glyph.hpp"

#include "ui/draw_util.hpp"
#include "ui/kit/lottie_glyphs.hpp"
#include "ui/kit/paint.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkPaint.h"
#include "modules/skottie/include/Skottie.h"
#include "modules/skottie/include/SlotManager.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace stillwater::ui::kit {

namespace {

constexpr float kSpinMs = 1100, kPlayMs = 700;
// day-night.json's markers: day_to_night and night_to_day, in its 90 frames; between them it is night.
constexpr float kNightAt = 32.f / 90, kDawnAt = 46.f / 90, kTurn = 32.f / 90;

bool isButton(StateGlyph::Kind k) { return k == StateGlyph::Settings || k == StateGlyph::Lock || k == StateGlyph::Power || k == StateGlyph::SwitchUser; }

struct Loaded {
    sk_sp<skottie::Animation> anim;
    sk_sp<skottie::SlotManager> slots;
    std::vector<std::string> overlays;  // its scalar slots, but the spinner's angle
};

// One per kind for the whole process: every draw sets all the slots.
Loaded &load(StateGlyph::Kind k) {
    static std::array<Loaded, StateGlyph::SwitchUser + 1> all;
    static std::array<bool, StateGlyph::SwitchUser + 1> tried{};
    Loaded &l = all[k];
    if (tried[k]) return l;
    tried[k] = true;
    const char *json = nullptr;
    size_t len = 0;
    switch (k) {
    case StateGlyph::Audio: json = lottie::kAudioJson, len = lottie::kAudioLen; break;
    case StateGlyph::Battery: json = lottie::kBatteryJson, len = lottie::kBatteryLen; break;
    case StateGlyph::Network: json = lottie::kNetworkJson, len = lottie::kNetworkLen; break;
    case StateGlyph::Notification: json = lottie::kNotificationJson, len = lottie::kNotificationLen; break;
    case StateGlyph::Clipboard: json = lottie::kClipboardJson, len = lottie::kClipboardLen; break;
    case StateGlyph::Desktop: json = lottie::kDesktopJson, len = lottie::kDesktopLen; break;
    case StateGlyph::Bluetooth: json = lottie::kBluetoothJson, len = lottie::kBluetoothLen; break;
    case StateGlyph::DayNight: json = lottie::kDayNightJson, len = lottie::kDayNightLen; break;
    case StateGlyph::Settings: json = lottie::kGearJson, len = lottie::kGearLen; break;
    case StateGlyph::Lock: json = lottie::kLockJson, len = lottie::kLockLen; break;
    case StateGlyph::Power: json = lottie::kPowerJson, len = lottie::kPowerLen; break;
    case StateGlyph::SwitchUser: json = lottie::kSwitchUserJson, len = lottie::kSwitchUserLen; break;
    case StateGlyph::None: return l;
    }
    skottie::Animation::Builder b;
    l.anim = b.make(json, len);
    l.slots = b.getSlotManager();
    if (l.slots)
        for (const SkString &id : l.slots->getSlotInfo().fScalarSlotIDs)
            if (!id.equals("connectingAngle")) l.overlays.emplace_back(id.c_str());
    return l;
}

bool listed(const std::string &words, const std::string &w) {
    for (size_t at = 0; (at = words.find(w, at)) != std::string::npos; at += w.size())
        if ((at == 0 || words[at - 1] == ' ') && (at + w.size() == words.size() || words[at + w.size()] == ' ')) return true;
    return false;
}

}  // namespace

void drawStateGlyph(Ui &ui, const std::string &key, Box b, const StateGlyph &g, Rgba ground, float opacity, const Rgba *ink) {
    Loaded &l = load(g.kind);
    if (!l.anim || !l.slots) return;
    const Palette &P = ui.pal();
    auto color = [&](const char *slot, Rgba c) { l.slots->setColorSlot(SkString(slot), sk(c).toSkColor()); };
    const float alarm = ui.ease("alarm:" + key, g.alarm ? 1.f : 0.f, "fade");
    const Rgba body = ink ? *ink : P.colorOnSurface;
    color("bodyColor", body);
    color("chargeColor", mix(body, P.errorColor, alarm));
    color("badgeColor", g.kind == StateGlyph::Battery ? P.chargingColor : g.kind == StateGlyph::Notification ? P.errorColor : P.primary);
    color("badgeBgColor", ground);
    color("slashColor", P.errorColor);
    color("errorColor", P.errorColor);
    color("warnColor", P.warningOrange);
    color("connectingColor", P.primary);
    color("itemColor", P.primary);
    color("accentColor", P.primary);
    color("connectedColor", P.primary);
    color("scanningColor", P.primary);
    color("visibleColor", P.tertiary);
    if (g.kind == StateGlyph::DayNight) {
        const Rgba light = mix(body, P.warningOrange, ui.ease("warm:" + key, listed(g.on, "warm") ? 1.f : 0.f, "fade"));
        color("sunColor", light);
        color("moonColor", light);
    }
    for (const std::string &o : l.overlays) l.slots->setScalarSlot(SkString(o), 100.f * ui.ease(o + ":" + key, listed(g.on, o) ? 1.f : 0.f, "fade"));
    if (listed(g.on, "connecting")) {
        l.slots->setScalarSlot(SkString("connectingAngle"), 360.f * float(ui.now() % uint64_t(kSpinMs)) / kSpinMs);
        ui.wakeFor("spin:" + key);
    }
    const float fileMs = float(l.anim->duration()) * 1000;
    float at = 0;
    if (g.kind == StateGlyph::DayNight) {
        // A turn under way goes to its end; a change of mind turns it back from there.
        Ui::Memo &m = ui.memo("turn:" + key);
        const int night = g.level > 50;
        if (!m.init) m.init = true, m.i[0] = night;
        if (m.t && float(ui.now() - m.t) >= kTurn * fileMs) m.t = 0;
        if (!m.t && m.i[0] != night) m.i[0] = night, m.t = ui.now();
        at = m.i[0] ? kNightAt : 0;
        if (m.t) at = (m.i[0] ? 0 : kDawnAt) + float(ui.now() - m.t) / fileMs, ui.wakeFor("turn:" + key);
    } else if (g.kind == StateGlyph::Bluetooth) {
        // Its waves run for as long as any of them is seen.
        if (ui.ease("scanning:" + key, listed(g.on, "scanning") ? 1.f : 0.f, "fade") > 0.002f) at = std::fmod(float(ui.now() % 1000000), fileMs) / fileMs, ui.wakeFor("spin:" + key);
    } else {
        // The level, or once through when `plays` counts up or the pointer comes onto the button.
        at = ui.ease("level:" + key, std::clamp(g.level, 0.f, 100.f) / 100.f, "emphasized");
        Ui::Memo &m = ui.memo("plays:" + key);
        if (!m.init) m.init = true, m.i[0] = int(g.plays);
        const bool over = isButton(g.kind) && ui.hovered(key);
        if (m.i[0] != int(g.plays) || (over && !m.i[1] && !m.t)) m.i[0] = int(g.plays), m.t = ui.now();
        m.i[1] = over;
        if (m.t) {
            const float t = float(ui.now() - m.t) / (isButton(g.kind) ? fileMs : kPlayMs);
            if (t < 1) at = t, ui.wakeFor("play:" + key);
            else m.t = 0;
        }
    }
    l.anim->seek(at);
    if (g.kind == StateGlyph::Bluetooth) {
        const float off = ui.ease("off:" + key, listed(g.on, "off") ? 1.f : 0.f, "fade");
        if (off > 0.002f) glyph(ui, "bluetooth_disabled", b.cx(), b.cy(), b.w * 0.86f, fade(body, opacity * off));
        opacity *= 1 - off;
        if (opacity <= 0.002f) return;
    }
    SkCanvas *c = ui.canvas();
    const bool plain = g.kind == StateGlyph::Settings;  // the kit's gear: white, no slots, and it fills its box
    const SkRect dst = (plain ? b.inset(b.w * 0.07f) : b).sk();
    if (plain) {
        SkPaint tint;
        tint.setColorFilter(SkColorFilters::Blend(sk(fade(body, opacity)).toSkColor(), SkBlendMode::kSrcIn));
        c->saveLayer(&dst, &tint);
    } else if (opacity < 1) {
        c->saveLayerAlphaf(&dst, std::max(0.f, opacity));
    }
    l.anim->render(c, &dst);
    if (plain || opacity < 1) c->restore();
}

}  // namespace stillwater::ui::kit
