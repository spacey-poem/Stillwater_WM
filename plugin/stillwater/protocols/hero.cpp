// zmyshell_hero_manager_v1 (protocols/myshell-hero-v1.xml, the original's
// hero_protocol.cpp): a popout opening out of its button, or out of a drop.
//
// Every hero is a morph: the popout's own item is cut to a box
// (item_reveal) that springs from the origin's rect and radius (the
// button; a drop's circle at its point) to the panel's, its shadow, glass
// and rim drawn round that box, the content uncovered in place as the box
// grows and covered as it shrinks. The container's edges travel; nothing
// fades, nothing is stretched, and the popout's live frames show
// throughout (set_reveal's behaviour, for every hero). An opaque fill
// fills the box under the content; a glass popout's glass is its own.
// A core without item_reveal gets a plain box in the fill instead, the
// popout hidden under it until it lands.
//
// In the compact top bar a hero from the strip whose panel starts at the
// strip's edge is a drop: no box appears over the button. The strip's edge
// sags under the button and becomes the panel: the box grows down out of
// the edge (zero height there) and out to the panel's width, its top
// corners square, its bottom corners and the fillets joining it to the
// strip (item_reveal_outline, the strip as a cut join) growing to the
// panel's radius. Closing draws it back into the edge. A drop opening while
// another drop's open sheet is collapsing takes over that sheet: it starts
// at its full shape and the other is gone at once (the shell closes one
// popout as it opens the next).
//
// It lands when the core says it settled, or after kHeroLandMs if sooner:
// the spring's last fraction of a pixel takes as long again, unseen.
// Held gestures (hold / set_progress / release) drive either. Not yet: the
// border, and duration_scale (the core's Hero spring runs at its own pace).

#include "interface.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace stillwater::iface {

namespace {
// Requests, in XML order.
enum : uint32_t {
    kDestroy = 0,
    kSetStyle,
    kSetOrigin,
    kSetPanel,
    kExpand,
    kCollapse,
    kSetDroplet,
    kSetReveal,
    kSetRevealArea,
    kHold,
    kSetProgress,
    kRelease,
};
constexpr uint32_t kEventDone = 0;
// Where the box has visibly arrived (and the landing if it never moves).
constexpr uint32_t kHeroLandMs = 500;
// A drop opening while another drop is still closing came from the same
// click (the shell closes one popout as it opens the next, and may load the
// new one first): it takes over the closing sheet. And how long that sheet
// waits for it to map.
constexpr int64_t kTakeoverWindowMs = 450;
constexpr uint32_t kTakeoverWaitMs = 400;
// The Hero spring, roughly (critically damped, time constant ms): how far a
// closing sheet has got after t ms, to hold it there.
constexpr float kHeroTauMs = 70.f;

int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

ms_rect lerp(const ms_rect &a, const ms_rect &b, float t) {
    auto mix = [t](int32_t x, int32_t y) { return static_cast<int32_t>(std::lround(x + (y - x) * t)); };
    return {mix(a.x, b.x), mix(a.y, b.y), mix(a.w, b.w), mix(a.h, b.h)};
}

// lerp() with fractions kept: a box the plugin moves itself (a sheet held to
// the finger) steps no whole pixels at scale 1.
ms_frect lerpF(const ms_rect &a, const ms_rect &b, float t) {
    auto mix = [t](int32_t x, int32_t y) { return float(x) + float(y - x) * t; };
    return {mix(a.x, b.x), mix(a.y, b.y), mix(a.w, b.w), mix(a.h, b.h)};
}

void argb(uint32_t v, float out[4]) {
    out[0] = ((v >> 16) & 0xff) / 255.0f;
    out[1] = ((v >> 8) & 0xff) / 255.0f;
    out[2] = (v & 0xff) / 255.0f;
    out[3] = ((v >> 24) & 0xff) / 255.0f;
}
}  // namespace

void Interface::heroRequest(ms_handle obj, uint32_t opcode, const Args &a) {
    if (opcode == kDestroy || opcode > kRelease) return;
    const std::string ns(a.s(0));
    if (ns.empty()) return;
    Hero &h = heroes_[ns];
    h.manager = obj;
    switch (opcode) {
    case kSetStyle:  // scope, fill, border, border_width, duration_scale
        argb(a.u(1), h.fill);
        h.durationScale = std::clamp<uint32_t>(a.u(4), 50, 5000) / 1000.0f;
        return;
    case kSetOrigin:  // scope, x, y, w, h, radius, shadow, image_scope
        h.hasOrigin = true;
        h.droplet = false;
        h.origin = {a.i(1), a.i(2), std::max(1, a.i(3)), std::max(1, a.i(4))};
        h.originRadius = static_cast<float>(std::min<uint32_t>(a.u(5), 4096));
        h.imageScope = std::string(a.s(7));
        return;
    case kSetPanel:  // scope, x, y, w, h, radius, shadow
        h.hasPanel = true;
        h.panel = {a.i(1), a.i(2), std::max(1, a.i(3)), std::max(1, a.i(4))};
        h.panelRadius = static_cast<float>(std::min<uint32_t>(a.u(5), 4096));
        return;
    case kSetDroplet: {  // scope, x, y, diameter, shadow, panel_image
        const int d = static_cast<int>(std::clamp<uint32_t>(a.u(3), 1, 4096));
        h.hasOrigin = true;
        h.droplet = true;
        h.origin = {a.i(1) - d / 2, a.i(2) - d / 2, d, d};
        h.originRadius = d / 2.0f;
        h.imageScope.clear();  // a drop has no picture
        return;
    }
    case kExpand:  // scope, serial
    case kHold: {  // scope, serial, opening
        const bool opening = opcode == kExpand || a.u(2) != 0;
        const bool held = opcode == kHold;
        if (!h.hasOrigin || !h.hasPanel) return;
        if (opening) heroHoldForTakeover(ns, h);
        const LayerSurface *l = heroSurface(ns);
        if (opening && !l) {
            // Starts on the popout's map (onLayer).
            h.pendingExpand = true;
            h.pendingHold = held;
            h.pendingSerial = a.u(1);
            h.progress = 0.f;
            return;
        }
        h.pendingExpand = h.pendingHold = false;
        if (!l) {
            heroDone(ns, h, a.u(1), false);
            return;
        }
        heroStart(ns, h, *l, opening, a.u(1), held);
        return;
    }
    case kCollapse: {
        h.pendingExpand = false;
        const LayerSurface *l = heroSurface(ns);
        if (!l || !h.hasOrigin || !h.hasPanel) {
            heroDone(ns, h, a.u(1), false);  // nothing on screen to shrink
            return;
        }
        heroStart(ns, h, *l, false, a.u(1), false);
        return;
    }
    case kSetProgress:  // scope, progress 0..1000
        h.progress = std::min<uint32_t>(a.u(1), 1000) / 1000.0f;
        if (h.holding) heroPlace(h, MS_CURVE_INSTANT);
        return;
    case kRelease: {  // scope, open, velocity
        const bool open = a.u(1) != 0;
        if (h.pendingHold) {
            // Let go before the popout mapped: opening, it opens as a plain
            // expand; otherwise it never opens.
            h.pendingHold = false;
            if (!open) {
                h.pendingExpand = false;
                heroDone(ns, h, h.pendingSerial, false);
            }
            return;
        }
        if (!h.holding || (!h.node && !h.morph)) return;
        h.holding = false;
        h.expanding = open;
        h.progress = open ? 1.f : 0.f;
        heroPlace(h, MS_CURVE_HERO);
        heroArm(ns, h);
        return;
    }
    default:
        return;  // set_reveal, set_reveal_area: a reveal runs as a plain hero here
    }
}

const LayerSurface *Interface::heroSurface(const std::string &ns) const {
    for (auto &[s, l] : world.layers)
        if (l.nameSpace == ns) return &l;
    return nullptr;
}

// The popout mapped: an expand waiting on it starts now.
void Interface::heroLayerMapped(const LayerSurface &l) {
    auto it = heroes_.find(l.nameSpace);
    if (it == heroes_.end() || !it->second.pendingExpand) return;
    Hero &h = it->second;
    h.pendingExpand = false;
    const bool held = h.pendingHold;
    h.pendingHold = false;
    heroStart(l.nameSpace, h, l, true, h.pendingSerial, held);
}

// Sends the run toward one end. A run that's already going (a reopen
// mid-close) turns round from where it is.
void Interface::heroStart(const std::string &ns, Hero &h, const LayerSurface &l, bool towardPanel, uint32_t serial, bool held) {
    const bool fresh = !h.surface || h.surface != l.surface || (!h.node && !h.morph);
    // Every hero is a morph (a drop's too: from a circle at its point); a
    // core without item_reveal gets the plain box below.
    h.morph = host.canReveal();
    h.surface = l.surface;
    h.surfaceAt = l.rect;
    h.expanding = towardPanel;
    h.serial = serial;
    h.holding = held;
    host.debug("hero: start " + ns + (towardPanel ? " open" : " close") + (fresh ? " fresh" : ""));
    if (h.morph) {
        // Surface-local: a button's box is on the output, a drop's on the popout.
        h.from = h.droplet ? h.origin : ms_rect{h.origin.x - l.rect.x, h.origin.y - l.rect.y, h.origin.w, h.origin.h};
        h.to = h.panel;
        h.drop = heroDropFor(h, l);
        h.ownButton = !h.droplet && h.origin.x >= l.rect.x && h.origin.y >= l.rect.y
                      && h.origin.x + h.origin.w <= l.rect.x + l.rect.w && h.origin.y + h.origin.h <= l.rect.y + l.rect.h;
        h.outputWidth = world.output.rect.w;
        if (h.drop) {
            // The body below the strip's edge, from nothing under the button.
            h.stripEdge = kCompactStrip - l.rect.y;
            const int top = h.stripEdge;
            h.to = {h.panel.x, top, h.panel.w, h.panel.y + h.panel.h - top};
            h.from = {h.from.x, top, h.from.w, 0};
            h.fromRound = 0.f;
            if (fresh && towardPanel) {
                // Another drop's sheet held at its full shape for this one
                // (heroHoldForTakeover): this one starts there, it goes.
                for (auto &[ons, o] : heroes_) {
                    if (&o == &h || !o.held || !o.morph || !o.surface) continue;
                    o.held = false;
                    const ms_rect at = lerp(o.from, o.to, o.progress);
                    h.from = {o.surfaceAt.x + at.x - l.rect.x, o.surfaceAt.y + at.y - l.rect.y, at.w, at.h};
                    h.fromRound = o.progress;
                    if (o.timer) {
                        heroTimers_.erase(o.timer);
                        host.timerCancel(o.timer);
                        o.timer = 0;
                    }
                    heroLand(ons, o);
                    break;
                }
            }
        }
        if (towardPanel && !h.drop) {
            // Not a drop after all: a sheet held for it goes on closing.
            for (auto &[ons, o] : heroes_) {
                if (&o == &h || !o.held) continue;
                o.held = false;
                o.progress = 0.f;
                heroPlace(o, MS_CURVE_HERO);
                heroArm(ons, o);
            }
        }
        if (towardPanel) h.openLanded = false;
        if (!towardPanel && h.drop) h.collapseAt = nowMs();
        h.held = false;
        // Shown and taking input as its rules say (a close that landed
        // earlier left it hidden).
        host.item(l.surface, Item().reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
        applyLayerRules(l);
        if (fresh) {
            h.progress = towardPanel ? 0.f : 1.f;
            heroPlace(h, MS_CURVE_INSTANT);
        }
    } else {
        h.from = h.droplet ? ms_rect{l.rect.x + h.origin.x, l.rect.y + h.origin.y, h.origin.w, h.origin.h} : h.origin;
        h.to = {l.rect.x + h.panel.x, l.rect.y + h.panel.y, h.panel.w, h.panel.h};
        host.item(l.surface, Item().opacity(0.f).passthrough(true).instant());
        if (!h.node) {
            h.node = host.nodeCreate(MS_NODE_RECT);
            host.nodeSet(h.node, Node().z(heroZ()).shadow(true).color(h.fill[0], h.fill[1], h.fill[2], h.fill[3]).screen().instant());
            h.progress = towardPanel ? 0.f : 1.f;
            heroPlace(h, MS_CURVE_INSTANT);
        }
    }
    if (held) {
        if (h.timer) host.timerCancel(h.timer);
        h.timer = 0;
        heroPlace(h, MS_CURVE_INSTANT);
        return;
    }
    h.progress = towardPanel ? 1.f : 0.f;
    heroPlace(h, MS_CURVE_HERO);
    heroArm(ns, h);
}

float Interface::heroZ() const { return heights_.zFor(2.f); }

// Where the run has it (progress 0 the origin, 1 the panel): the box and
// the content edge are one, the content in place. An opaque fill fills the
// box under the content (a glass popout's glass is its own material).
void Interface::heroPlace(Hero &h, uint32_t curve) {
    const ms_frect r = lerpF(h.from, h.to, h.progress);
    const float radius = h.originRadius + (h.panelRadius - h.originRadius) * h.progress;
    if (h.morph) {
        if (!h.surface) return;
        ms_freveal rv{};
        rv.box = r;
        rv.radius = radius;
        if (h.fill[3] >= 0.99f) std::copy(h.fill, h.fill + 4, rv.fill);
        rv.curve = curve;
        if (h.drop) {
            // The sheet's fill is the strip's tint, translucent or not: the
            // core paints it over the whole outline, fillets included, and
            // over a box that reaches past this popout's own surface (one
            // taken over from another drop). The popout paints none itself.
            // None at all parked in the strip (closed, no height): a sheet
            // of nothing would still draw its edge along the strip.
            const bool parked = curve == MS_CURVE_INSTANT && r.h <= 0.f;
            if (h.fill[3] > 0.f && !parked) std::copy(h.fill, h.fill + 4, rv.fill);
            // Square at the strip; the bottom corners and the fillets grow
            // with the sheet (from where the sheet it took over had got).
            const float k = h.fromRound + (1.f - h.fromRound) * h.progress;
            const float round = h.panelRadius * k;
            ms_foutline o{};
            o.corners[2] = o.corners[3] = round;
            o.fillet = round;
            o.flags = MS_OUTLINE_JOIN | MS_OUTLINE_CUT;
            // The strip over the sheet's width and its fillets' reach (all of
            // it for a segment's own panel: its row is the surface's content
            // over the strip).
            const int reach = static_cast<int>(std::ceil(h.panelRadius)) + 2;
            int x0 = std::min(h.from.x, h.to.x) - reach;
            int x1 = std::max(h.from.x + h.from.w, h.to.x + h.to.w) + reach;
            if (h.ownButton && h.outputWidth > 0) {
                x0 = std::min(x0, -h.surfaceAt.x);
                x1 = std::max(x1, h.outputWidth - h.surfaceAt.x);
            }
            o.join = fractional(ms_rect{x0, h.stripEdge - kCompactStrip, x1 - x0, kCompactStrip});
            rv.radius = round;
            host.itemRevealF(h.surface, &rv, &o);
            return;
        }
        host.itemRevealF(h.surface, &rv);
        return;
    }
    if (h.node) host.nodeSet(h.node, Node().rectF(r.x, r.y, r.w, r.h).radius(radius).curve(curve, true));
}

void Interface::heroArm(const std::string &ns, Hero &h) {
    if (h.timer) {
        heroTimers_.erase(h.timer);
        host.timerCancel(h.timer);
    }
    h.timer = host.timerStart(kHeroLandMs, false);
    heroTimers_[h.timer] = ns;
}

// Landed. Opened: the popout takes over from the box. Closed: the popout
// stays hidden until the shell unmaps it.
bool Interface::heroTimer(ms_handle t) {
    auto it = heroTimers_.find(t);
    if (it == heroTimers_.end()) return false;
    const std::string ns = it->second;
    heroTimers_.erase(it);
    auto hit = heroes_.find(ns);
    if (hit == heroes_.end()) return true;
    Hero &h = hit->second;
    h.timer = 0;
    if (h.held) {
        // Nothing took the sheet over: on with its close.
        h.held = false;
        h.progress = 0.f;
        heroPlace(h, MS_CURVE_HERO);
        heroArm(ns, h);
        return true;
    }
    heroLand(ns, h);
    return true;
}

// The box arrived (the core's settled): the run lands, unless a gesture
// still holds it.
bool Interface::heroSettled(ms_handle item) {
    for (auto &[ns, h] : heroes_) {
        if (h.morph ? h.surface != item : h.node != item) continue;
        if (h.holding || h.held || !h.timer) return true;
        heroTimers_.erase(h.timer);
        host.timerCancel(h.timer);
        h.timer = 0;
        heroLand(ns, h);
        return true;
    }
    return false;
}

void Interface::heroLand(const std::string &ns, Hero &h) {
    host.debug("hero: land " + ns + (h.expanding ? " open" : " closed") + (h.drop ? " drop" : ""));
    if (h.morph) {
        h.openLanded = h.expanding && h.drop;
        h.restSurface = h.openLanded ? h.surface : 0;
        if (h.surface) {
            // Closed onto the button: gone at once there (no fade) until
            // the shell unmaps it; the button is underneath. A segment's own
            // panel instead parks in the strip (the row is on this surface;
            // the panel stays cut away until the shell hides it).
            if (!h.expanding && h.drop && h.ownButton) {
                h.progress = 0.f;
                h.fromRound = 0.f;
                heroPlace(h, MS_CURVE_INSTANT);
            } else if (!h.expanding) host.item(h.surface, Item().opacity(0.f).passthrough(true).instant());
            // Opened: the popout as itself, but a drop keeps its outline
            // (the sheet stays joined to the strip).
            else if (!h.drop) host.itemReveal(h.surface, nullptr);
        }
        h.morph = false;
    } else if (h.expanding) {
        for (auto &[s, l] : world.layers)
            if (s == h.surface) {
                host.item(s, Item().reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
                applyLayerRules(l);
            }
    }
    if (h.node) host.nodeDestroy(h.node);
    h.node = 0;
    h.surface = 0;
    heroDone(ns, h, h.serial, h.expanding);
}

// A popout opening from the strip while a drop there is closing (the same
// click): that sheet is held where it has got to and waits for this one to
// map and take it over (heroStart), or kTakeoverWaitMs.
void Interface::heroHoldForTakeover(const std::string &ns, const Hero &h) {
    if (!compactTopBar() || h.droplet || h.origin.y + h.origin.h > kCompactStrip + 2) return;
    const int64_t now = nowMs();
    for (auto &[ons, o] : heroes_) {
        if (ons == ns || !o.drop || !o.morph || o.expanding || o.held || !o.openLanded || !o.surface) continue;
        const float t = static_cast<float>(now - o.collapseAt);
        if (t > kTakeoverWindowMs) continue;
        o.held = true;
        // Where the spring from 1 toward 0 has got to.
        o.progress = (1.f + t / kHeroTauMs) * std::exp(-t / kHeroTauMs);
        heroPlace(o, MS_CURVE_INSTANT);
        if (o.timer) {
            heroTimers_.erase(o.timer);
            host.timerCancel(o.timer);
        }
        o.timer = host.timerStart(kTakeoverWaitMs, false);
        heroTimers_[o.timer] = ons;
        return;
    }
}

// A drop that landed open follows the shape the shell declares for its
// surface (layer-shadow: the panel growing as a card opens in it): the
// sheet is that shape below the strip's edge, at once, frame by frame as
// the shell animates it.
void Interface::heroFollowShape(const LayerSurface &l, const ms_rect &shape) {
    for (auto &[ns, h] : heroes_) {
        if (!h.openLanded || h.morph || h.restSurface != l.surface) continue;
        const int bottom = shape.y + shape.h;
        const int top = h.stripEdge;
        if (bottom <= h.stripEdge) return;
        const ms_rect to{shape.x, top, shape.w, bottom - top};
        if (to.x == h.to.x && to.w == h.to.w && to.h == h.to.h) return;
        h.to = to;
        h.surface = l.surface;
        h.progress = 1.f;
        heroPlace(h, MS_CURVE_INSTANT);
        h.surface = 0;
        return;
    }
}

// A drop: the compact top bar, the button on the strip, and the panel
// starting at the strip's edge (the shell lays drops out from there; a
// panel reaching up over the strip is an ordinary hero), on a core that
// draws outlines.
bool Interface::heroDropFor(const Hero &h, const LayerSurface &l) const {
    if (h.droplet || !compactTopBar() || !host.canRevealOutline()) return false;
    if (h.origin.y + h.origin.h > kCompactStrip + 2) return false;
    return std::abs(l.rect.y + h.panel.y - kCompactStrip) <= 2;
}

void Interface::heroDone(const std::string &ns, const Hero &h, uint32_t serial, bool expanded) {
    if (h.manager) host.send(h.manager, kEventDone, {arg::s(ns), arg::u(serial), arg::u(expanded ? 1u : 0u)});
}

// Going away mid-run (a reload): land every run now, so no box is left
// behind in the core and no popout stays hidden.
void Interface::heroLandAll() {
    for (auto &[ns, h] : heroes_) {
        if (!h.node && !h.morph) continue;
        if (h.timer) host.timerCancel(h.timer);
        h.timer = 0;
        heroLand(ns, h);
    }
    heroTimers_.clear();
}

void Interface::heroLayerGone(const LayerSurface &l) {
    for (auto &[ns, h] : heroes_) {
        if (h.restSurface == l.surface) {
            h.restSurface = 0;
            h.openLanded = false;
        }
        if (h.surface == l.surface) {
            h.surface = 0;
            if (h.morph && h.node) {
                host.nodeDestroy(h.node);
                h.node = 0;
            }
        }
    }
}

}  // namespace stillwater::iface
