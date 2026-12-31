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
bool isPlayback(StateGlyph::Kind k) { return k == StateGlyph::Previous || k == StateGlyph::Next; }

struct Loaded {
    sk_sp<skottie::Animation> anim;
    sk_sp<skottie::SlotManager> slots;
    std::vector<std::string> overlays;  // its scalar slots, but the spinner's angle
};

// Two-way marker morph with smooth mid-flight reversal: [0, openEnd] forward,
// [openEnd, closeStart] hold, [closeStart, closeEnd] back.
float turnTwoWay(Ui &ui, Ui::Memo &m, const std::string &key, int target, float fileMs, float openEnd, float closeStart, float closeEnd) {
    const float span = openEnd;
    const float turnMs = span * fileMs;
    if (!m.init) m.init = true, m.i[0] = m.i[1] = target;
    const float curAt = m.t ? m.f[1] + (m.f[2] - m.f[1]) * std::clamp(float(ui.now() - m.t) / std::max(1.f, m.f[3]), 0.f, 1.f)
                            : (m.i[1] ? openEnd : 0.f);
    if (m.i[1] != target) {
        const bool wasMoving = m.t != 0;
        const float wasFrom = m.f[1], wasTo = m.f[2];
        m.i[1] = target;
        if (wasMoving) {
            const bool inFirstHalf = wasFrom <= openEnd && wasTo <= openEnd;
            const float end = inFirstHalf ? (target ? openEnd : 0.f) : (target ? closeStart : closeEnd);
            const float remain = std::abs(end - curAt) / span;
            m.f[1] = curAt, m.f[2] = end, m.f[3] = std::max(1.f, turnMs * remain);
        } else {
            m.f[1] = target ? 0.f : closeStart;
            m.f[2] = target ? openEnd : closeEnd;
            m.f[3] = turnMs;
        }
        m.t = ui.now();
    }
    if (m.t) {
        const float u = float(ui.now() - m.t) / std::max(1.f, m.f[3]);
        if (u < 1) {
            ui.wakeFor("turn:" + key);
            return m.f[1] + (m.f[2] - m.f[1]) * u;
        }
        m.t = 0;
    }
    return m.i[1] ? openEnd : 0.f;
}

enum CfState : int { CfClosed = 0, CfCharge = 1, CfOpen = 2, CfBackCharge = 3, CfDirectOpen = 4, CfDirectClose = 5 };

bool isChargeFire(StateGlyph::Kind k) {
    return k == StateGlyph::Control || k == StateGlyph::More || k == StateGlyph::Notification || k == StateGlyph::AppsClose;
}

bool skipOverlay(StateGlyph::Kind k, const std::string &o) {
    if (k == StateGlyph::Previous && o == "restart") return true;
    if (isPlayback(k) && o == "direct") return true;
    if (isChargeFire(k))
        return o == "direct" || o == "dirDown" || o == "dirLeft" || o == "dirUp" || o == "arrowAngle" || o == "closeMode";
    if (k == StateGlyph::Agent && o == "waiting") return true;
    return false;
}

struct CfOut {
    float at = 0;
    bool direct = false;
    bool active = false;  // open, charging, or mid-animation
};

// static (0) <-> charge (0.25) -> fire (0.50) <-> reverse charge (0.75) -> reset (1.00),
// with direct open (0 -> 0.25) and direct close (0.75 -> 1.00) when toggled without hover.
CfOut stepChargeFire(Ui &ui, Ui::Memo &m, const std::string &key, int open, bool over, float fileMs) {
    const float segMs = 0.25f * fileMs;
    if (!m.init) {
        m.init = true;
        m.i[0] = open;
        m.i[1] = open ? CfOpen : CfClosed;
        m.f[0] = over ? 1.f : 0.f;
        m.f[1] = m.f[2] = open ? 0.50f : 0.f;
        m.f[3] = 0.f;
        m.t = 0;
    }
    const int flags = int(m.f[0]);
    const bool wasOver = (flags & 1) != 0;
    bool spent = over && (flags & 2) != 0;
    float curAt = m.t ? m.f[1] + (m.f[2] - m.f[1]) * std::clamp(float(ui.now() - m.t) / std::max(1.f, m.f[3]), 0.f, 1.f)
                      : m.f[2];
    if (m.t && float(ui.now() - m.t) >= m.f[3]) {
        m.t = 0;
        curAt = m.f[2];
        if (m.i[1] == CfDirectOpen) m.i[1] = CfOpen, m.f[1] = m.f[2] = curAt = 0.50f;
        else if (m.i[1] == CfDirectClose || m.i[1] == CfClosed) m.i[1] = CfClosed, m.f[1] = m.f[2] = curAt = 0.f;
        else if (m.i[1] == CfCharge && curAt <= 0.001f) m.i[1] = CfClosed, m.f[1] = m.f[2] = curAt = 0.f;
        else if (m.i[1] == CfBackCharge && curAt <= 0.501f) m.i[1] = CfOpen, m.f[1] = m.f[2] = curAt = 0.50f;
    }
    auto start = [&](int state, float from, float to, float ms) {
        m.i[1] = state, m.f[1] = from, m.f[2] = to, m.f[3] = std::max(1.f, ms), m.t = ui.now();
        curAt = from;
    };
    if ((m.i[1] == CfDirectOpen || m.i[1] == CfDirectClose) && !m.t) {
        // Released from a held gesture: finish smoothly in direct mode from curAt.
        m.i[0] = open;
        if (open) start(CfDirectOpen, curAt, 0.25f, segMs * std::max(0.f, 0.25f - curAt) / 0.25f);
        else start(CfDirectClose, curAt, 0.f, segMs * (curAt / 0.25f));
    } else if (m.i[0] != open) {
        m.i[0] = open;
        if (open) {
            if (!spent && m.i[1] == CfCharge) {
                start(CfOpen, curAt, 0.50f, segMs * (0.50f - curAt) / 0.25f);
                spent = true;
            } else if (!spent && over && m.i[1] == CfClosed && !m.t) {
                start(CfOpen, 0.f, 0.50f, 2.f * segMs);
                spent = true;
            } else if (m.i[1] == CfDirectClose && m.t) {
                start(CfDirectOpen, curAt, 0.75f, segMs * std::abs(curAt - 0.75f) / 0.25f);
            } else if (!spent && m.i[1] == CfBackCharge) {
                start(CfBackCharge, curAt, 0.50f, segMs * std::abs(curAt - 0.50f) / 0.25f);
            } else {
                start(CfDirectOpen, 0.f, 0.25f, segMs);
            }
        } else {
            if (!spent && m.i[1] == CfBackCharge) {
                start(CfClosed, curAt, 1.00f, segMs * (1.00f - curAt) / 0.25f);
                spent = true;
            } else if (!spent && over && m.i[1] == CfOpen && !m.t) {
                start(CfClosed, 0.50f, 1.00f, 2.f * segMs);
                spent = true;
            } else if (m.i[1] == CfDirectOpen && m.t) {
                start(CfDirectClose, curAt, 0.f, segMs * (curAt / 0.25f));
            } else if (!spent && m.i[1] == CfCharge) {
                start(CfCharge, curAt, 0.f, segMs * (curAt / 0.25f));
            } else {
                start(CfDirectClose, 0.75f, 1.00f, segMs);
            }
        }
    } else if (over && !wasOver) {
        if (!open && m.i[1] == CfClosed && !m.t) start(CfCharge, 0.f, 0.25f, segMs);
        else if (!open && m.i[1] == CfCharge) start(CfCharge, curAt, 0.25f, segMs * (0.25f - curAt) / 0.25f);
        else if (open && m.i[1] == CfOpen && !m.t) start(CfBackCharge, 0.50f, 0.75f, segMs);
        else if (open && m.i[1] == CfBackCharge) start(CfBackCharge, curAt, 0.75f, segMs * (0.75f - curAt) / 0.25f);
    } else if (!over && wasOver) {
        if (!open && m.i[1] == CfCharge) start(CfCharge, curAt, 0.f, segMs * (curAt / 0.25f));
        else if (open && m.i[1] == CfBackCharge) start(CfBackCharge, curAt, 0.50f, segMs * ((curAt - 0.50f) / 0.25f));
    }
    m.f[0] = float((over ? 1 : 0) | (spent ? 2 : 0));
    if (m.t) ui.wakeFor("turn:" + key);
    const bool direct = m.i[1] == CfDirectOpen || m.i[1] == CfDirectClose;
    const bool active = open != 0 || m.i[1] != CfClosed || m.t != 0;
    return {curAt, direct, active};
}

// One per kind for the whole process: every draw sets all the slots.
Loaded &load(StateGlyph::Kind k) {
    static std::array<Loaded, StateGlyph::Agent + 1> all;
    static std::array<bool, StateGlyph::Agent + 1> tried{};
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
    case StateGlyph::TileFloat: json = lottie::kTileFloatJson, len = lottie::kTileFloatLen; break;
    case StateGlyph::Previous: json = lottie::kPreviousJson, len = lottie::kPreviousLen; break;
    case StateGlyph::Next: json = lottie::kNextJson, len = lottie::kNextLen; break;
    case StateGlyph::Control: json = lottie::kSettingsJson, len = lottie::kSettingsLen; break;
    case StateGlyph::More: json = lottie::kMoreJson, len = lottie::kMoreLen; break;
    case StateGlyph::AppsClose: json = lottie::kAppsCloseStateJson, len = lottie::kAppsCloseStateLen; break;
    case StateGlyph::Agent: json = lottie::kAgentJson, len = lottie::kAgentLen; break;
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
    for (const std::string &o : l.overlays)
        if (!skipOverlay(g.kind, o))
            l.slots->setScalarSlot(SkString(o), 100.f * ui.ease(o + ":" + key, listed(g.on, o) ? 1.f : 0.f, "fade"));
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
    } else if (isChargeFire(g.kind)) {
        const bool over = ui.hovered(key);
        const int open = g.level > 50 ? 1 : 0;
        Ui::Memo &m = ui.memo("cf:" + key);
        if (g.kind == StateGlyph::AppsClose) {
            const float angle = listed(g.on, "dirDown") ? 90.f : listed(g.on, "dirLeft") ? 180.f : listed(g.on, "dirUp") ? 270.f : 0.f;
            l.slots->setScalarSlot(SkString("arrowAngle"), angle);
        } else {
            l.slots->setScalarSlot(SkString("dirDown"), listed(g.on, "dirDown") ? 100.f : 0.f);
            l.slots->setScalarSlot(SkString("dirLeft"), listed(g.on, "dirLeft") ? 100.f : 0.f);
            l.slots->setScalarSlot(SkString("dirUp"), listed(g.on, "dirUp") ? 100.f : 0.f);
        }
        if (g.kind == StateGlyph::AppsClose && listed(g.on, "direct")) {
            // Held by a gesture: track 0..0.25 of direct mode straight from g.level.
            at = 0.25f * std::clamp(g.level / 100.f, 0.f, 1.f);
            m.init = true, m.i[0] = open, m.i[1] = CfDirectOpen, m.f[0] = over ? 1.f : 0.f;
            m.f[1] = m.f[2] = at, m.f[3] = 0.f, m.t = 0;
            l.slots->setScalarSlot(SkString("direct"), 100.f);
        } else {
            Ui::Memo &ring = ui.memo("plays:" + key);
            if (g.kind == StateGlyph::Notification && !ring.init) ring.init = true, ring.i[0] = int(g.plays);
            const bool rang = g.kind == StateGlyph::Notification && ring.i[0] != int(g.plays);
            if (g.kind == StateGlyph::Notification) ring.i[0] = int(g.plays);
            const CfOut out = stepChargeFire(ui, m, key, open, over, fileMs);
            l.slots->setScalarSlot(SkString("direct"), out.direct ? 100.f : 0.f);
            if (g.kind == StateGlyph::Notification) {
                if (out.active) {
                    ring.t = 0;
                    at = out.at;
                    l.slots->setScalarSlot(SkString("closeMode"), 100.f);
                } else {
                    if (rang) ring.t = ui.now();
                    if (ring.t) {
                        const float t = float(ui.now() - ring.t) / kPlayMs;
                        if (t < 1) at = t, ui.wakeFor("play:" + key);
                        else ring.t = 0;
                    }
                    l.slots->setScalarSlot(SkString("closeMode"), 0.f);
                }
            } else {
                at = out.at;
            }
        }
    } else if (g.kind == StateGlyph::TileFloat) {
        // tile-float.json markers: tile_to_float [0, 28], hold_float [28, 45], float_to_tile [45, 73], hold_tile [73, 90].
        Ui::Memo &m = ui.memo("tilefloat:" + key);
        const int cur = g.level > 50 ? 1 : 0;
        const bool over = ui.hovered(key);
        if (!m.init) m.init = true, m.i[0] = m.i[1] = cur, m.f[0] = over ? 1.f : 0.f;
        const bool wasOver = m.f[0] > 0.5f;
        m.f[0] = over ? 1.f : 0.f;
        int target = m.i[1];
        if (m.i[0] != cur) m.i[0] = cur, target = cur;
        else if (over && !wasOver) target = !cur;
        else if (!over && wasOver && m.i[1] != cur) target = cur;
        at = turnTwoWay(ui, m, key, target, fileMs, 28.f / 90, 45.f / 90, 73.f / 90);
    } else if (isPlayback(g.kind)) {
        // previous.json / next.json: charge [0, 0.50] on hover <-> static, fire [0.50, 1.00] on click (once per mouseover);
        // subsequent clicks while hovering (or without hover) play direct mode.
        enum PbState : int { PbRest = 0, PbCharge = 1, PbFire = 2, PbDirect = 3 };
        const float segMs = 0.5f * fileMs;
        Ui::Memo &m = ui.memo("plays:" + key);
        const bool over = ui.hovered(key);
        const bool down = ui.pressed(key);
        const bool restartNow = g.kind == StateGlyph::Previous && listed(g.on, "restart");
        if (!m.init) {
            m.init = true;
            m.i[0] = int(g.plays);
            m.i[1] = PbRest;
            m.f[0] = float((over ? 1 : 0) | (down ? 2 : 0) | (restartNow ? 8 : 0));
            m.f[1] = m.f[2] = m.f[3] = 0.f;
            m.t = 0;
        }
        const int flags = int(m.f[0]);
        const bool wasOver = (flags & 1) != 0, wasDown = (flags & 2) != 0;
        bool spent = over && (flags & 4) != 0;
        bool latchedRestart = (flags & 8) != 0;
        const bool triggerClick = (down && !wasDown) || (m.i[0] != int(g.plays));
        m.i[0] = int(g.plays);
        float curAt = m.t ? m.f[1] + (m.f[2] - m.f[1]) * std::clamp(float(ui.now() - m.t) / std::max(1.f, m.f[3]), 0.f, 1.f)
                          : m.f[2];
        if (m.t && float(ui.now() - m.t) >= m.f[3]) {
            m.t = 0;
            curAt = m.f[2];
            if (m.i[1] == PbFire || m.i[1] == PbDirect || (m.i[1] == PbCharge && curAt <= 0.001f))
                m.i[1] = PbRest, m.f[1] = m.f[2] = curAt = 0.f;
        }
        auto start = [&](int state, float from, float to, float ms) {
            m.i[1] = state, m.f[1] = from, m.f[2] = to, m.f[3] = std::max(1.f, ms), m.t = ui.now();
            curAt = from;
        };
        if (triggerClick) {
            if (!spent && m.i[1] == PbCharge) {
                start(PbFire, curAt, 1.0f, segMs * (1.0f - curAt) / 0.5f);
                spent = true;
            } else if (!spent && over && m.i[1] == PbRest && !m.t) {
                latchedRestart = restartNow;
                start(PbFire, 0.f, 1.0f, fileMs);
                spent = true;
            } else if (!m.t) {
                latchedRestart = restartNow;
                const float end = latchedRestart ? (40.f / 60.f) : 0.5f;
                start(PbDirect, 0.f, end, end * fileMs);
            }
        } else if (over && !wasOver) {
            if (m.i[1] == PbRest && !m.t) {
                latchedRestart = restartNow;
                start(PbCharge, 0.f, 0.5f, segMs);
            } else if (m.i[1] == PbCharge) {
                start(PbCharge, curAt, 0.5f, segMs * (0.5f - curAt) / 0.5f);
            }
        } else if (!over && wasOver && m.i[1] == PbCharge) {
            start(PbCharge, curAt, 0.f, segMs * (curAt / 0.5f));
        }
        if (m.t) ui.wakeFor("play:" + key);
        const bool direct = m.i[1] == PbDirect;
        const bool useRestart = (m.i[1] != PbRest || m.t) ? latchedRestart : restartNow;
        m.f[0] = float((over ? 1 : 0) | (down ? 2 : 0) | (spent ? 4 : 0) | (useRestart ? 8 : 0));
        at = curAt;
        l.slots->setScalarSlot(SkString("direct"), direct ? 100.f : 0.f);
        if (g.kind == StateGlyph::Previous)
            l.slots->setScalarSlot(SkString("restart"), useRestart ? 100.f : 0.f);
    } else if (g.kind == StateGlyph::Agent) {
        // agent.json (102 frames @ 60 fps = 1.7 s): working plays once when shown or `plays` bumps;
        // "waiting" (needs input) plays immediately and cycles every 5 s.
        constexpr float kWaitCycleMs = 5000.f;
        const bool wait = listed(g.on, "waiting");
        l.slots->setScalarSlot(SkString("waiting"), wait ? 100.f : 0.f);
        Ui::Memo &m = ui.memo("agent:" + key);
        if (!m.init) m.init = true, m.i[0] = int(g.plays), m.i[1] = wait ? 1 : 0, m.t = ui.now();
        if (wait) {
            if (!m.i[1] || m.i[0] != int(g.plays)) m.i[1] = 1, m.i[0] = int(g.plays), m.t = ui.now();
            const uint64_t elapsed = ui.now() - m.t;
            if (elapsed >= uint64_t(kWaitCycleMs)) {
                m.t = ui.now();
                at = 0.f;
                ui.wakeFor("play:" + key);
            } else if (float(elapsed) < fileMs) {
                at = float(elapsed) / fileMs;
                ui.wakeFor("play:" + key);
            }
        } else {
            if (m.i[1] || m.i[0] != int(g.plays)) m.i[1] = 0, m.i[0] = int(g.plays), m.t = ui.now();
            if (m.t) {
                const float t = float(ui.now() - m.t) / fileMs;
                if (t < 1.f) at = t, ui.wakeFor("play:" + key);
                else m.t = 0;
            }
        }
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
