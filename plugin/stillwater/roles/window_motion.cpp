// How windows come, go and fold away: the original's spawn and despawn
// animations, and its minimize hero (HeroBox's container transform).
//
//  - Launch splash (a new tiled window, the original's Window splash): from
//    its first commit, before it has drawn anything, a card with the app's
//    icon emerges at its tile's centre (a 24 px drop growing into the
//    128 px card) and follows the tile. When the window maps, the card grows
//    into it (CardHero: the original's HeroBox, card -> window): the box
//    springs from the card to the tile on the hero curve, the content shown
//    only inside it and zooming 0.92 -> 1 about its centre, the icon growing
//    with the box and gone by 30 % of the way. The original held the window
//    hidden for a second after it mapped first; this doesn't wait.
//  - Open (any other window, each time it maps): the core's open motion
//    (window_open, Window::beginSpawnAnimation): the window grows from
//    85 % at its centre into its box while it fades in. A server-side
//    frame rides the same springs. A player's controls window has none.
//  - Close: the window's last picture (the core's SNAPSHOT node) shrinks
//    to 85 % at its centre while it fades out (Server::DespawnAnimation).
//  - Minimize and restore with a plugin's bar that draws them (WIT window-motion): the bar's own
//    canvas, flightStart. Else:
//  - Minimize: one box that changes shape — the window's own item, through
//    item_reveal: its shadow, glass and rim go round the box — its content
//    covered in place by the box's edge. The box flies into the window's tile in the dock's tray
//    (SET_MINIMIZED_TILE: its rect, radius, icon size and fill, so the box
//    lands as the tile), the content covered, the window zooming down to
//    85 % about the tile's centre, the icon shrinking onto the tile from
//    twice its size as it fades in; then the window is hidden there.
//    Restore: the reverse (the icon growing as it fades out: a splash going
//    away). The box's glass and rim fade out once it has shrunk
//    (item_fx_opacity; at full size a translucent window would darken):
//    the tile it lands as has neither; the box itself (its fill, filled for
//    a glass window too, only round the content), its shadow and the icon
//    stay. Restore keeps them: on the small box nobody sees them; it
//    settles from the carried height to its own over its last part, so it
//    lands with the shadow and rim it has at rest (no step on landing).
//    The tile drag's pickup and drop are the same (tile_drag.cpp).
//
// Levels: an opening or closing window stays at window height; a flying
// one (minimize, restore, a tile drag) is carried at 1.4, over the windows
// and under PiP and the popouts.

#include "interface.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/palette.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/base/carry_icon.hpp"
#include "shell_ui/bar/water.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>

namespace stillwater::iface {

namespace {
constexpr uint32_t kLandMs = 650;   // a minimize lands by this even if the spring's tail is still going
// A restore lands on its reveal's `settled` (its box's tail over the whole
// window takes ~0.7 s to come within a quarter pixel; landing earlier snaps
// the rest): this only if that never comes.
constexpr uint32_t kRestoreLandMs = 1200;
// A minimize's box and icon stay on the tile this long after landing: the
// dock shows its own tile on MINIMIZE_LANDED, a shell frame or two later.
constexpr uint32_t kLingerMs = 120;
constexpr uint32_t kBreakMs = 4000;  // a minimize or restore out of / into the bar lands by then
constexpr float kWindowDropPace = 1.7f;  // a window's drop out of / into the bar: its eases this much slower than a card's
constexpr float kCarried = 1.4f;    // level::kCarried
constexpr float kCloseTo = 0.85f;   // Server::kDespawnEndScale
constexpr float kTileZoom = 0.85f;  // the window's zoom at its tray tile
constexpr float kTileIconZoom = 2.f;  // the tile's icon at the window's end: this big, faded out
constexpr uint32_t kFxFadeAfterMs = 120;  // a minimize's glass and rim fade from here (the box ~2/3 of the way)
constexpr uint32_t kLowerAfterMs = 150;   // a restore settles to its resting height from here: its shadow
                                          // and rim are as at rest when it lands

ms_rect centred(const ms_rect &r, int w, int h) { return {r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h}; }
int px(float v) { return static_cast<int>(std::lround(v)); }
constexpr uint32_t kFlightTickMs = 8;  // a plugin bar's flight (drawn once a frame however often it ticks)
constexpr uint32_t kCarryMs = 500, kCarryTickMs = 16;  // the Skia minimize's flight (ui/carry_icon's progress)
double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
float easeOut(float t) {
    const float u = 1.f - std::clamp(t, 0.f, 1.f);
    return 1.f - u * u * u;  // carry_icon.cpp's ease
}

// The window (`box`, screen) zoomed to kTileZoom about the tray tile's
// centre: `zoomed` is where its item is drawn (configure kept at the box's
// size: the client isn't resized, its picture is stretched), `tile` the
// tile in that item's own px (the reveal is item-local).
void tileZoom(const ms_rect &box, const ms_rect &tileRect, ms_rect &zoomed, ms_rect &tile) {
    zoomed = scaled(box, tileRect.x + tileRect.w / 2.f, tileRect.y + tileRect.h / 2.f, kTileZoom);
    tile = {px((tileRect.x - zoomed.x) / kTileZoom), px((tileRect.y - zoomed.y) / kTileZoom), px(tileRect.w / kTileZoom), px(tileRect.h / kTileZoom)};
}
}  // namespace

float Interface::windowRadius() const { return look_.windowRadius >= 0 ? look_.windowRadius : 12.f; }
float Interface::carriedZ() const { return heights_.zFor(kCarried); }

bool Interface::inMotion(uint64_t id) const {
    if (auto s = splashes_.find(id); s != splashes_.end() && s->second.heroing) return true;
    return motions_.count(id) || (drag_.win == id && drag_.phase != Drag::Idle && drag_.phase != Drag::Armed);
}

// The box a window is drawn in: where the plugin last laid it out (its item
// rect), else where the core has it. (onScreen(): roles/overview.cpp.)

ms_rect Interface::windowBox(const Window &w) const {
    // A floating window isn't laid out: any box kept for it is a tile's from
    // before it floated (a fixed-size dialog the core floats at its first
    // commit), so a close or minimize from it would stretch to that tile.
    if (w.floating() && !w.maximized() && !w.fullscreen()) return w.rect;
    auto it = layoutBoxes_.find(w.id);
    return it != layoutBoxes_.end() ? it->second : w.rect;
}

// What fills the box while it isn't the whole window: the window's own glass
// if it has one, else the desktop picture under the shell's glass fill — the card the
// original's splash draws.
// `filled`: the shell's fill under a window's own glass too (a box whose
// glass fades out keeps its body).
void Interface::motionBody(const Window &w, uint32_t &material, float fill[4], bool filled) const {
    material = windowGlass(w);
    if (material != MS_MATERIAL_NONE && !filled) {
        std::fill(fill, fill + 4, 0.f);
        return;
    }
    // The desktop picture, as the tiled windows' glass: live blur would cut
    // into it round a full-sized box, and the small card doesn't need it.
    // Targeting a floating workspace: its shared top-of-stack picture instead.
    if (material == MS_MATERIAL_NONE) {
        const uint32_t tws = tiledWorkspaceOf(w.id);
        material = (freeMode() && floatsOn(tws != kNoWorkspace ? tws : w.workspace) && !viewAimedOut())
                       ? uint32_t{MS_MATERIAL_STACK}
                       : uint32_t{MS_MATERIAL_DESKTOP};
    }
    // The theme's window colour (Palette::windowBar), glass-translucent; the shell's own
    // "myshell-glass" hero overrides it when it is registered.
    static int64_t stamp = -1;
    static float def[4] = {0.95f, 0.94f, 0.97f, 0.72f};
    if (const int64_t now = ui::themeStamp(); now != stamp) {
        stamp = now;
        ui::Theme t;
        if (ui::loadTheme(t)) {
            const ui::Rgba c = ui::kit::Palette::from(t).windowBar;
            def[0] = c.r, def[1] = c.g, def[2] = c.b, def[3] = 0.72f;
        }
    }
    const float *src = def;
    if (auto g = heroes_.find("myshell-glass"); g != heroes_.end()) src = g->second.fill;
    std::copy(src, src + 4, fill);
}

void Interface::revealWindow(const Window &w, const ms_rect &box, float radius, const ms_rect &content, float contentRadius,
                             uint32_t curve, bool filled) {
    uint32_t material;
    ms_reveal r{};
    motionBody(w, material, r.fill, filled);
    r.box = box;
    r.radius = radius;
    r.content = content;
    r.content_radius = contentRadius;
    // A window with a titlebar of ours: the whole of it is the two, the bar cut as its content is.
    if (decorated(w)) {
        const ms_rect b = windowBox(w);
        auto both = [&](ms_rect &q) {
            if (q.x == 0 && q.y == 0 && q.w == b.w && q.h == b.h) q = decorationOuter(q);
        };
        both(r.box), both(r.content);
        decorationRide(w, r.content, r.content_radius, curve);
    }
    r.curve = curve;
    r.flags = MS_REVEAL_CONTENT;
    host.itemReveal(w.surface, &r);
}

// ---- events ---------------------------------------------------------------
void Interface::motionWindow(uint32_t what, const Window &w) {
    if (what == MS_REMOVED || w.minimized()) growthStop(w.id);
    if (what == MS_REMOVED) {
#ifdef MYSHELL_HAVE_SKIA
        if (water_) water_->stop(w.surface);  // (a run going under plays out from its picture)
#endif
        if (auto it = motions_.find(w.id); it != motions_.end()) {
            if (it->second.sheet) it->second.sheet->reset();
            if (it->second.snap) host.nodeDestroy(it->second.snap);
            barFlightClose(it->second.flight);
            dragIconDestroy(it->second.icon);
            if (it->second.timer) host.timerCancel(it->second.timer);
            if (it->second.fxTimer) host.timerCancel(it->second.fxTimer);
            if (it->second.tick) host.timerCancel(it->second.tick);
            motions_.erase(it);
        }
        appMorphDrop(w.id);
        seenMapped_.erase(w.id);
        seenMinimized_.erase(w.id);
        layoutBoxes_.erase(w.id);
        minTiles_.erase(w.id);
        splashDrop(w.id);
        return;
    }
    if (!host.canReveal()) return;
    const bool wasMapped = seenMapped_.count(w.id), wasMinimized = seenMinimized_.count(w.id);
    // Unmapped by the client: it opens again when it maps again.
    if (w.mapped()) seenMapped_.insert(w.id);
    else seenMapped_.erase(w.id);
    if (w.minimized()) seenMinimized_.insert(w.id);
    else seenMinimized_.erase(w.id);

    if (what == MS_ADDED && w.mapped()) {
        // Already on screen (a reload's replay): as it is, nothing half-run.
        host.itemReveal(w.surface, nullptr);
        host.itemEdgeOutline(w.surface, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);  // (a break-out cut short)
        host.itemFxOpacity(w.surface, -1.f, MS_CURVE_INSTANT);
        if (w.minimized()) host.item(w.surface, Item().opacity(0.f).passthrough(true).instant());
        else host.item(w.surface, Item().reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
        return;
    }

    // Unmapped (not yet, or again): hidden, so a frame drawn between the
    // core mapping it and this hearing of it can't show it whole.
    if (!w.mapped()) {
        if (what == MS_ADDED || wasMapped) host.item(w.surface, Item().opacity(0.f).instant());
        // Its launch card, from the first commit (not for one unmapped again).
        if (wasMapped) splashDrop(w.id);
        else splashShow(w, what == MS_ADDED);
        return;
    }
    auto it = motions_.find(w.id);
    // Mapped: it opens (the controls over a video come and go with the
    // pointer: no entrance).
    if (!wasMapped) {
        if (w.minimized()) {
            splashDrop(w.id);
            return;
        }
        // A plugin app's window out of the bar button that started it.
        if (appMorphOpen(w)) return;
        // Its launch card grows into it.
        if (splashMap(w)) return;
        host.item(w.surface, Item().reset(MS_ITEM_OPACITY));
        if (!pipVideoFor(w)) {
            host.windowOpen(w.id);
            applyDecoration(w, MS_CURVE_WINDOW_OPEN);
        }
        return;
    }

    // Minimized: the box flies into its tray tile.
    if (!wasMinimized && w.minimized() && w.mapped()) {
        if (it != motions_.end()) motionLand(w.id);
        if (minimizeInPlace_.erase(w.id)) {
            host.item(w.surface, Item().opacity(0.f).passthrough(true).instant());
            return;
        }
        // In screen space (the original's overlay HeroBox): the camera can
        // leave the workspace under it (it goes, emptied) mid-flight.
        ms_rect box = onScreen(w.workspace, windowBox(w));
        ms_rect whole = onScreen(w.workspace, decorated(w) ? decorationOuter(windowBox(w)) : windowBox(w));  // with its titlebar
        // Off an extra monitor: from there, in over the main one's edge.
        if (const OutputInfo *o = w.output ? world.extraOutput(w.output) : nullptr) {
            box = windowBox(w);
            box.x += o->rect.x, box.y += o->rect.y;
            whole = decorated(w) ? decorationOuter(box) : box;
        }
        barSummon(700);  // a floating bar shows where it lands
        const MinTile t = predictTile(w);
        host.debug("minimize: window " + std::to_string(w.id) + " (" + w.appId + ") flies to " + std::to_string(t.rect.x) + "," +
                   std::to_string(t.rect.y) + " " + std::to_string(t.rect.w) + "x" + std::to_string(t.rect.h));
        if (flightStart(w, box, t, true)) return;
        if (minimizeWater(w, box, t)) return;
        if (minimizeBreak(w, box, t)) return;
        if (minimizeCarry(w, whole, t)) return;
        ms_rect zoomed, to;
        tileZoom(box, t.rect, zoomed, to);
        const ms_rect dot = centred(to, 0, 0);
        WinMotion m;
        m.kind = WinMotion::Minimize;
        m.phase = WinMotion::Run;
        m.icon = host.nodeCreate(MS_NODE_ICON);
        m.timer = host.timerStart(kLandMs, false);
        m.screenBox = box;
        motions_[w.id] = m;
        Item minItem = Item().screen().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).z(carriedZ()).passthrough(true).instant();
        if (const uint32_t g = windowGlass(w); g != MS_MATERIAL_NONE)
            minItem.material(g == MS_MATERIAL_STACK ? uint32_t{MS_MATERIAL_STACK} : uint32_t{MS_MATERIAL_LIVE});
        host.item(w.surface, minItem);
        host.item(w.surface, Item().rect(zoomed.x, zoomed.y, zoomed.w, zoomed.h).configure(box.w, box.h).curve(MS_CURVE_MINIMIZE, true));
        const ms_rect full{0, 0, box.w, box.h};
        revealWindow(w, full, windowRadius(), full, windowRadius(), MS_CURVE_INSTANT, true);
        revealWindow(w, to, t.radius / kTileZoom, dot, 0.f, MS_CURVE_MINIMIZE, true);
        host.itemFxOpacity(w.surface, 1.f, MS_CURVE_INSTANT);
        motions_[w.id].fxTimer = host.timerStart(kFxFadeAfterMs, false);
        const int big = px(t.iconPx * kTileIconZoom);
        const ms_rect from = centred(t.rect, big, big), icon = centred(t.rect, t.iconPx, t.iconPx);
        host.nodeSet(m.icon, Node().rect(from.x, from.y, from.w, from.h).opacity(0.f).z(carriedZ() + 0.01f).icon(rideRoot(w).appId).shadow(false).screen().instant());
        host.nodeSet(m.icon, Node().rect(icon.x, icon.y, icon.w, icon.h).opacity(1.f).curve(MS_CURVE_MINIMIZE, true));
        return;
    }
    // Restored: out of its tile, back into its box.
    if (wasMinimized && !w.minimized() && w.mapped()) {
        if (it != motions_.end()) motionLand(w.id);
        host.item(w.surface, Item().reset(MS_ITEM_INPUT));
        // Onto a numbered monitor (roles/output_workspaces.cpp): it opens there. The flight is the
        // main screen's, and lands in a workspace.
        if (outputOf(w.id)) {
            host.item(w.surface, Item().reset(MS_ITEM_OPACITY));
            applyWindowLook(w);
            decorationLand(w);
            host.windowOpen(w.id);
            return;
        }
        // In screen space too, to where its box is once the camera is on
        // its workspace (it may be going there now).
        const ms_rect box = windowBox(w);
        const MinTile t = predictTile(w);
        if (flightStart(w, box, t, false)) return;
        if (restoreWater(w, box, t)) return;
        if (restoreBreak(w, box, t)) return;
        ms_rect zoomed, from;
        tileZoom(box, t.rect, zoomed, from);
        const ms_rect full{0, 0, box.w, box.h};
        WinMotion m;
        m.kind = WinMotion::Restore;
        m.phase = WinMotion::Run;
        m.icon = host.nodeCreate(MS_NODE_ICON);
        m.timer = host.timerStart(kRestoreLandMs, false);
        m.screenBox = box;
        motions_[w.id] = m;
        applyWindowLook(w);  // its look in flight (minimized, it had the unframed one)
        host.item(w.surface, Item().screen().rect(zoomed.x, zoomed.y, zoomed.w, zoomed.h).configure(box.w, box.h).z(carriedZ()).instant());
        host.item(w.surface, Item().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).curve(MS_CURVE_MINIMIZE, true));
        revealWindow(w, from, t.radius / kTileZoom, centred(from, 0, 0), 0.f, MS_CURVE_INSTANT, true);
        host.item(w.surface, Item().reset(MS_ITEM_OPACITY));
        revealWindow(w, full, windowRadius(), full, windowRadius(), MS_CURVE_MINIMIZE, true);
        const int big = px(t.iconPx * kTileIconZoom);
        const ms_rect icon = centred(t.rect, t.iconPx, t.iconPx), to = centred(t.rect, big, big);
        host.nodeSet(m.icon, Node().rect(icon.x, icon.y, icon.w, icon.h).opacity(1.f).z(carriedZ() + 0.01f).icon(rideRoot(w).appId).shadow(false).screen().instant());
        host.nodeSet(m.icon, Node().rect(to.x, to.y, to.w, to.h).opacity(0.f).curve(MS_CURVE_MINIMIZE, true));
        motions_[w.id].fxTimer = host.timerStart(kLowerAfterMs, false);
        growthStart(w, MS_SPACE_SCREEN, t.rect, float(t.radius), zoomed, box, true, MS_CURVE_MINIMIZE);
        host.glassView(motions_[w.id].icon, MS_GLASS_UNSEEN);
    }
}

// Drawn by the bar in force, a plugin's that asked for it (WIT window-motion): its canvas shows the window's
// picture on its way, the window itself hidden where it belongs until it lands. False: the flights here.
bool Interface::flightStart(const Window &w, const ms_rect &box, const MinTile &t, bool minimizing) {
#ifdef MYSHELL_HAVE_SKIA
    const ms_handle flight = barFlight(w, box, t, minimizing);
    if (!flight) return false;
    WinMotion m;
    m.kind = minimizing ? WinMotion::Minimize : WinMotion::Restore;
    m.phase = WinMotion::Run;
    m.flight = flight;
    m.flightMs = barFlightMs(minimizing);
    m.screenBox = box;
    m.target = t.rect;
    m.start = nowMs();
    m.tick = host.timerStart(kFlightTickMs, true);
    m.timer = host.timerStart(m.flightMs + 150, false);  // lands by then whatever the ticks did
    motions_[w.id] = m;
    if (!minimizing) {
        applyWindowLook(w);  // its look again (minimized, it had the unframed one)
        host.item(w.surface, Item().screen().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).instant());
    }
    host.item(w.surface, Item().opacity(0.f).passthrough(true).instant());
    const ms_rect dot{box.w / 2, box.h / 2, 0, 0};
    revealWindow(w, dot, 0.f, dot, 0.f, MS_CURVE_INSTANT);
    host.info(std::string(minimizing ? "minimize: " : "restore: ") + w.appId + " drawn by the bar");
    return true;
#else
    (void)w, (void)box, (void)t, (void)minimizing;
    return false;
#endif
}

void Interface::flightTick(uint64_t id) {
    auto it = motions_.find(id);
    if (it == motions_.end()) return;
    WinMotion &m = it->second;
    m.t = std::min(1.f, static_cast<float>((nowMs() - m.start) / std::max(1u, m.flightMs)));
#ifdef MYSHELL_HAVE_SKIA
    // Its plugin gone, failed or too slow: the window is where it was going at once.
    if (!barFlightStep(m.flight, m.t)) {
        host.info("window motion: the bar's flight ended early");
        m.t = 1.f;
    }
#endif
    if (m.t < 1.f) return;
    host.timerCancel(m.tick);
    m.tick = 0;
    if (m.phase == WinMotion::Run) motionArrive(id);
}

// Minimized with Skia, the tile drag's pickup aimed at the tray: one canvas the window's size
// carries the window's capture, zooming to 85 % about an anchor while its edges close onto the
// tile, under the symbolic fading in; the anchor slides from where it lay in the window onto the
// tile's centre. The live window is hidden at once. False: the core's flight instead.
bool Interface::minimizeCarry(const Window &w, const ms_rect &box, const MinTile &t) {
    if (t.rect.w <= 0 || t.rect.h <= 0) return false;
    // The anchor: the window's point nearest the tile, kept in far enough that the window at 85 %
    // still covers the tile on every side.
    const float tcx = t.rect.x + t.rect.w / 2.f, tcy = t.rect.y + t.rect.h / 2.f;
    auto anchor = [](float p, int len, int card) {
        const float m = card / (2.f * kTileZoom);
        if (len < 2 * m) return len / 2.f;
        return std::clamp(p, m, len - m);
    };
    const float gx = anchor(tcx - box.x, box.w, t.rect.w), gy = anchor(tcy - box.y, box.h, t.rect.h);
    float fill[4];
    if (t.fill[3] > 0.f) {
        std::copy(t.fill, t.fill + 4, fill);
    } else {
        uint32_t material;
        motionBody(w, material, fill, true);  // the theme's glass colour
    }
    const ms_handle node = carryCanvas(w, box, gx, gy, float(t.rect.w), float(t.rect.h), float(t.radius), float(t.iconPx), fill);
    if (!node) return false;
    WinMotion m;
    m.kind = WinMotion::Minimize;
    m.phase = WinMotion::Run;
    m.icon = node;
    m.carry = true;
    m.screenBox = box;
    m.g = {gx, gy};
    m.target = t.rect;
    m.start = nowMs();
    m.tick = host.timerStart(kCarryTickMs, true);
    m.timer = host.timerStart(kLandMs, false);  // lands by then whatever the ticks did
    motions_[w.id] = m;
    // Hidden where it is, closed to a dot so nothing can show it whole before it lands.
    host.item(w.surface, Item().opacity(0.f).passthrough(true).instant());
    const ms_rect dot{box.w / 2, box.h / 2, 0, 0};
    revealWindow(w, dot, 0.f, dot, 0.f, MS_CURVE_INSTANT);
    return true;
}

// The canvas's place: its anchor from where it lay in the window onto the tile's centre.
void Interface::minimizeCarryPlace(const Window &, const WinMotion &m) {
    const ms_rect &f = m.screenBox;
    const float e = easeOut(m.t);
    const double fx = f.x + m.g.first, fy = f.y + m.g.second;
    const double tx = m.target.x + m.target.w / 2.0, ty = m.target.y + m.target.h / 2.0;
    const double cx = fx + (tx - fx) * e, cy = fy + (ty - fy) * e;
    host.nodeSet(m.icon, Node().rect(px(float(cx - m.g.first)), px(float(cy - m.g.second)), f.w, f.h).instant());
}

void Interface::minimizeCarryTick(uint64_t id) {
    auto it = motions_.find(id);
    auto w = world.windows.find(id);
    if (it == motions_.end() || w == world.windows.end()) return;
    if (it->second.flight) return flightTick(id);
    WinMotion &m = it->second;
    m.t = std::min(1.f, static_cast<float>((nowMs() - m.start) / kCarryMs));
#ifdef MYSHELL_HAVE_SKIA
    if (carry_) carry_->setProgress(m.icon, m.t);
#endif
    minimizeCarryPlace(w->second, m);
    if (m.t >= 1.f) {
        host.timerCancel(m.tick);
        m.tick = 0;
        if (m.phase == WinMotion::Run) motionArrive(id);  // on the tile: the dock is told, it lingers
    }
}

// Minimized from a tile on the bar (a bar's dock): the window's picture goes back into the bar as
// the app morph's close does: it shrinks into a drop carrying the app's icon, flies to the tile and
// coalesces with the bar there. The live window is hidden at once. False: the other flights.
bool Interface::minimizeBreak(const Window &w, const ms_rect &box, const MinTile &t) {
    if (t.rect.w <= 0 || t.rect.h <= 0 || decorated(w) || w.fullscreen() || cameraZoom_ < 0.999f) return false;
    ui::hero::Spec s = appMorphSpec(w, t.rect, float(t.radius), box, false);
    if (!ui::hero::breaksOut(host, s)) return false;
    s.inPlace = true;  // the picture zooms to 85 % about the tile where it is, the drop taking it in
    s.straightIn = true;  // square to the bar in front of its tile, slowing; its icon on into the tile's
    s.shadowZ = carriedZ();
    if (!w.mapped()) return false;
    const ms_handle node = host.nodeCreate(MS_NODE_SNAPSHOT);
    host.nodeSnapshot(node, w.surface);
    host.nodeSet(node, Node().rect(box.x, box.y, box.w, box.h).radius(windowRadius()).material(barDropGlass()).rim(true).shadow(true)
                           .color(0.f, 0.f, 0.f, 0.f).z(carriedZ()).screen().catchPointer(false).instant());
    const ms_handle icon = host.nodeCreate(MS_NODE_ICON);
    if (icon) {
        // (Over the bar: it goes on into it, to the tile's own icon.)
        host.nodeSet(icon, Node().rect(box.x, box.y, 1, 1).opacity(0.f).z(heights_.zFor(2.f) + 0.05f).icon(rideRoot(w).appId).shadow(false).screen().instant());
        s.icon = icon, s.iconPx = float(t.iconPx);
    }
    auto sheet = std::make_shared<ui::hero::Sheet>(host);
    if (!sheet->breakClose(node, s)) {
        if (icon) host.nodeDestroy(icon);
        host.nodeDestroy(node);
        return false;
    }
    WinMotion m;
    m.kind = WinMotion::Minimize;
    m.phase = WinMotion::Run;
    m.icon = icon;
    m.snap = node;
    m.sheet = std::move(sheet);
    m.screenBox = box;
    m.target = t.rect;
    m.timer = host.timerStart(kBreakMs, false);
    motions_[w.id] = std::move(m);
    if (icon) skiaTileIconComing(w.id);
    host.item(w.surface, Item().opacity(0.f).passthrough(true).instant());
    host.info("minimize: " + w.appId + " goes back into the bar");
    return true;
}

// Restored to a tile on the bar: the window comes out of its tile as a drop carrying the app's icon,
// pulled off the bar (down out of a top bar, up out of a bottom one, sideways out of a side bar),
// pinching off, flying to its box and growing into the window. False: the core's flight.
bool Interface::restoreBreak(const Window &w, const ms_rect &box, const MinTile &t) {
    if (t.rect.w <= 0 || t.rect.h <= 0 || box.w <= 0 || box.h <= 0 || decorated(w) || w.fullscreen() || cameraZoom_ < 0.999f) return false;
    ui::hero::Spec s = appMorphSpec(w, t.rect, float(t.radius), box, true);
    if (!ui::hero::breaksOut(host, s)) return false;
    s.inPlace = true;  // the window where it goes, zoomed 85 % -> 100 % about the tile, the drop uncovering it
    s.shadowZ = carriedZ();
    float look = 1.f;
    windowGlass(w, &look);
    s.contentOpacity = look;  // the picture in as the drop grows into the window
    const ms_handle icon = host.nodeCreate(MS_NODE_ICON);
    if (icon) {
        host.nodeSet(icon, Node().rect(t.rect.x, t.rect.y, 1, 1).opacity(0.f).z(carriedZ() + 0.01f).icon(rideRoot(w).appId).shadow(false).screen().instant());
        s.icon = icon, s.iconPx = float(t.iconPx);
    }
    applyWindowLook(w);  // its look in flight (minimized, it had the unframed one)
    host.item(w.surface, Item().screen().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).z(carriedZ()).instant());
    auto sheet = std::make_shared<ui::hero::Sheet>(host);
    if (!sheet->open(w.surface, s, ui::hero::Launch{})) {
        if (icon) host.nodeDestroy(icon);
        host.item(w.surface, Item().reset(MS_ITEM_SPACE).rect(box.x, box.y, box.w, box.h).instant());
        return false;
    }
    WinMotion m;
    m.kind = WinMotion::Restore;
    m.phase = WinMotion::Run;
    m.icon = icon;
    m.sheet = std::move(sheet);
    m.spec = s;
    m.screenBox = box;
    m.target = t.rect;
    m.timer = host.timerStart(kBreakMs, false);
    motions_[w.id] = std::move(m);
    applyWindowLook(w);  // the bar's glass while it rides the drop
    host.info("restore: " + w.appId + " breaks out of the bar");
    return true;
}

// The tiler laid a restoring window out anew (restored, it takes its place again a moment after the
// restore began): the drop flies on to the new box, the window's item there.
bool Interface::restoreFollow(uint64_t id, const ms_rect &box) {
    auto it = motions_.find(id);
    auto wit = world.windows.find(id);
    if (it == motions_.end() || wit == world.windows.end()) return false;
    WinMotion &m = it->second;
#ifdef MYSHELL_HAVE_SKIA
    if (m.flight && m.kind == WinMotion::Restore && m.phase == WinMotion::Run) {
        if (box.w <= 0 || box.h <= 0 || (box.x == m.screenBox.x && box.y == m.screenBox.y && box.w == m.screenBox.w && box.h == m.screenBox.h)) return true;
        m.screenBox = box;
        host.item(wit->second.surface, Item().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).instant());
        barFlightAim(m.flight, box, m.target);
        return true;
    }
    if (m.water && m.kind == WinMotion::Restore && m.phase == WinMotion::Run) {
        if (box.w <= 0 || box.h <= 0) return true;
        m.screenBox = box;
        m.spec.panel = box;
        host.item(wit->second.surface, Item().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).instant());
        if (water_) water_->update(wit->second.surface, m.spec);
        return true;
    }
#endif
    if (!m.sheet || m.kind != WinMotion::Restore || m.phase != WinMotion::Run) return false;
    if (box.x == m.screenBox.x && box.y == m.screenBox.y && box.w == m.screenBox.w && box.h == m.screenBox.h) return true;
    if (box.w <= 0 || box.h <= 0) return true;
    m.screenBox = box;
    m.spec.panel = box;
    host.item(wit->second.surface, Item().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).instant());
    m.sheet->replace(wit->second.surface, m.spec);
    return true;
}

// The camera moved: windows held on the screen after a restore (motionLand) go back to their
// workspace's space once it is on theirs (there the two agree), or once it settles anywhere.
void Interface::restoreHeldCamera() {
    for (auto it = restoreHeld_.begin(); it != restoreHeld_.end();) {
        auto w = world.windows.find(*it);
        if (w == world.windows.end() || w->second.minimized() || inMotion(*it)) {
            it = restoreHeld_.erase(it);
            continue;
        }
        const bool there = std::fabs(cameraPos_ - float(w->second.workspace)) < 1e-3f;
        if (!there && cameraMoving_) {
            ++it;
            continue;
        }
        const ms_rect b = windowBox(w->second);
        host.item(w->second.surface, Item().reset(MS_ITEM_SPACE).rect(b.x, b.y, b.w, b.h).instant());
        it = restoreHeld_.erase(it);
    }
}

// Where a window minimizes to before the dock has said (the original's
// predictMinimizedTile): its own tile if known (the bar reports it as soon as
// it lays one out, and minimizeTileKnown retargets); the tray's open slot; else where the newest tile grows (the top-most one); else its
// app's dock icon; else beside the dock. The look copied from a tile.
MinTile Interface::predictTile(const Window &w) const {
    MinTile t;
    // A dialog held to its window (roles/dialogs.cpp: not in the tray on its own): where that
    // window goes or comes from, its tray tile or its app's icon.
    if (const Window &root = rideRoot(w); root.id != w.id) return predictTile(root);
    if (auto own = minTiles_.find(w.id); own != minTiles_.end()) return own->second;
    const MinTile *top = nullptr;
    for (auto &[id, o] : minTiles_) {
        auto ow = world.windows.find(id);
        if (id == w.id || ow == world.windows.end() || !ow->second.minimized()) continue;
        if (!top || o.rect.y < top->rect.y) top = &o;
    }
    if (minimizeDrop_.w > 0) {
        if (top) t = *top;
        t.rect = minimizeDrop_;
    } else if (top) {
        t = *top;
    } else if (auto icon = dockIcons_.find(w.appId); icon != dockIcons_.end()) {
        t.rect = icon->second;
    } else {
        // The usable area is empty until the output has been heard of (just after a reload):
        // the output's own rect then, never the screen's top-left corner.
        const ms_rect u = world.output.usable.w > 0 && world.output.usable.h > 0 ? world.output.usable : world.output.rect;
        const int s = 40;
        t.rect = {u.x + u.w - s - 8, u.y + u.h / 2 - s / 2, s, s};
    }
    if (!top) {
        t.radius = static_cast<int>(std::lround(t.rect.w * 0.28));
        t.iconPx = std::max(1, t.rect.w - 10);
    }
    return t;
}

// The dock said where the window's tile really is: a box on its way there
// (or out of it) heads for that instead, from where it is.
void Interface::minimizeTileKnown(uint64_t id, int depth) {
    // Its dialogs on their way down with it head there too (they have no tile of their own).
    if (depth < 8)
        for (const auto &[d, info] : dialogs_)
            if (info.owner == id && d != id && ridesOwner(d)) minimizeTileKnown(d, depth + 1);
    auto m = motions_.find(id);
    auto wit = world.windows.find(id);
    if (m == motions_.end() || wit == world.windows.end() || (m->second.kind != WinMotion::Minimize && !m->second.flight)) return;
    if (!minTiles_.count(id) && !ridesOwner(id)) return;
    const Window &w = wit->second;
    const MinTile t = predictTile(w);
    if (m->second.flight) {
        m->second.target = t.rect;
#ifdef MYSHELL_HAVE_SKIA
        barFlightAim(m->second.flight, m->second.screenBox, t.rect);
#endif
        return;
    }
    if (m->second.sheet) {
        // A drop on its way to the bar: it eases over to the tile, its icon to the tile's icon.
        m->second.target = t.rect;
        m->second.sheet->retarget(t.rect);
        return;
    }
    host.debug("minimize: window " + std::to_string(id) + " heads for its tile at " + std::to_string(t.rect.x) + "," + std::to_string(t.rect.y));
    if (m->second.carry) {
        // The canvas closes onto the real tile from where it is.
        m->second.target = t.rect;
#ifdef MYSHELL_HAVE_SKIA
        if (carry_) carry_->retarget(m->second.icon, float(t.rect.w), float(t.rect.h), float(t.radius), float(t.iconPx));
#endif
        minimizeCarryPlace(w, m->second);
        return;
    }
    const ms_rect box = m->second.screenBox;
    ms_rect zoomed, to;
    tileZoom(box, t.rect, zoomed, to);
    host.item(w.surface, Item().rect(zoomed.x, zoomed.y, zoomed.w, zoomed.h).configure(box.w, box.h).curve(MS_CURVE_MINIMIZE, true));
    revealWindow(w, to, t.radius / kTileZoom, centred(to, 0, 0), 0.f, MS_CURVE_MINIMIZE, true);
    const ms_rect icon = centred(t.rect, t.iconPx, t.iconPx);
    if (m->second.icon) host.nodeSet(m->second.icon, Node().rect(icon.x, icon.y, icon.w, icon.h).curve(MS_CURVE_MINIMIZE, true));
}

// A run has arrived. A minimize tells the dock, whose tile then shows, and
// lingers on that tile until it has (no gap with nothing there).
void Interface::motionArrive(uint64_t id) {
    auto it = motions_.find(id);
    if (it == motions_.end()) return;
    WinMotion &m = it->second;
    if (m.kind != WinMotion::Minimize) {
        motionLand(id);
        return;
    }
    if (m.timer) host.timerCancel(m.timer);
    m.phase = WinMotion::Linger;
    m.timer = host.timerStart(kLingerMs, false);
    minimizeLanded(id);
    skiaTileIcon(id);  // (a drop's icon is on the tile's now: the bar draws its own there; this one goes after the linger)
}

// A run is over: the window as it is at rest (or hidden in the tray).
void Interface::motionLand(uint64_t id) {
    auto it = motions_.find(id);
    if (it == motions_.end()) return;
    const WinMotion m = it->second;
    motions_.erase(it);
    if (m.sheet) m.sheet->reset();  // (the bar its own shape again)
    if (m.snap) host.nodeDestroy(m.snap);
    barFlightClose(m.flight);
    dragIconDestroy(m.icon);
    if (m.timer) host.timerCancel(m.timer);
    if (m.fxTimer) host.timerCancel(m.fxTimer);
    if (m.tick) host.timerCancel(m.tick);
    auto wit = world.windows.find(id);
    if (wit == world.windows.end()) return;
    const Window &w = wit->second;
    if (m.sheet && m.kind == WinMotion::Restore) host.itemEdgeOutline(w.surface, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
    host.itemReveal(w.surface, nullptr);
    host.itemFxOpacity(w.surface, -1.f, MS_CURVE_INSTANT);
    if (m.kind == WinMotion::Minimize) {
        skiaTileIcon(id);  // (cut short: the tile's icon not held back any longer)
        // Hidden; back in its workspace's space (the core's placement).
        host.item(w.surface, Item().reset(MS_ITEM_SPACE | MS_ITEM_RECT | MS_ITEM_CONFIGURE).opacity(0.f).passthrough(true).instant());
        scheduleCleanup();  // landed: it leaves its workspace now
    } else if (m.kind == WinMotion::Restore) {
        // Back in its workspace's space, at its box there.
        const ms_rect b = windowBox(w);
        // Out of the bar it flew in screen space to where its box is with the camera on its
        // workspace; a camera still on its way keeps it there on the screen until it arrives.
        const bool cameraThere = !cameraMoving_ && std::fabs(cameraPos_ - float(w.workspace)) < 1e-3f;
        const bool hold = (m.sheet || m.flight) && !cameraThere && w.output == 0;
        if (hold) restoreHeld_.insert(w.id);
        Item back = Item().reset(hold ? MS_ITEM_OPACITY | MS_ITEM_INPUT : MS_ITEM_SPACE | MS_ITEM_OPACITY | MS_ITEM_INPUT)
                        .rect(b.x, b.y, b.w, b.h).configure(b.w, b.h).instant();
        host.item(w.surface, back);
        // Carried out of the bar, it settles to its resting height now (the core's flight lowers
        // it on the way).
        if (m.sheet) host.item(w.surface, Item().z(restZ(w)).curve(MS_CURVE_MINIMIZE, true));
    } else {
        host.item(w.surface, Item().reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
    }
    applyWindowLook(w);
    decorationLand(w);
    // The picture that flew had no glass or rim: they come in now, not all at once.
    if (m.flight && m.kind == WinMotion::Restore) {
        host.itemFxOpacity(w.surface, 0.f, MS_CURVE_INSTANT);
        host.itemFxOpacity(w.surface, 1.f, MS_CURVE_WINDOW_FADE);
    }
}

bool Interface::motionSettled(ms_handle item) {
    if (splashSettled(item)) return true;
    if (soloFlightSettled(item)) return true;
    for (auto &[id, m] : motions_) {
        if (!m.sheet || m.phase != WinMotion::Run) continue;
        auto w = world.windows.find(id);
        if (w == world.windows.end() || (item != m.snap && item != w->second.surface)) continue;
        // (The core's settles before the sheet's own end are its instant steps.)
        if (m.sheet->breakDone()) motionArrive(id);
        return true;
    }
    for (auto &[id, m] : motions_) {
        auto w = world.windows.find(id);
        if (w == world.windows.end() || w->second.surface != item || m.phase != WinMotion::Run) continue;
        if (m.carry || m.flight) return true;  // the hidden window's own settle: the canvas's ticks say when it lands
        motionArrive(id);
        return true;
    }
    if (closings_.count(item)) {
        closingDone(item);
        return true;
    }
    return false;
}

bool Interface::motionTimer(ms_handle t) {
    if (splashTimer(t)) return true;
    if (soloFlightTimer(t)) return true;
    for (auto &[id, m] : motions_)
        if (t && m.tick == t) {
            minimizeCarryTick(id);
            return true;
        }
    for (auto &[id, m] : motions_) {
        if (m.fxTimer == t) {
            m.fxTimer = 0;
            auto w = world.windows.find(id);
            if (w == world.windows.end()) return true;
            if (m.kind == WinMotion::Minimize) {
                host.itemFxOpacity(w->second.surface, 0.f);
            } else {
                m.lowered = true;
                host.item(w->second.surface, Item().z(restZ(w->second)).curve(MS_CURVE_MINIMIZE, true));
            }
            return true;
        }
        if (m.timer != t) continue;
        m.timer = 0;
        if (m.phase == WinMotion::Run) motionArrive(id);
        else if (m.phase == WinMotion::Linger) motionLand(id);
        return true;
    }
    for (auto &[node, c] : closings_)
        if (c.timer == t) {
            c.timer = 0;
            closingDone(node);
            return true;
        }
    return false;
}

// ---- close ----------------------------------------------------------------
bool Interface::onClosing(uint64_t window, ms_handle node) {
    auto wit = world.windows.find(window);
    if (wit == world.windows.end() || !host.canReveal()) return false;
    const Window &w = wit->second;
    // A player's controls window hiding (its skin has faded them out):
    // gone at once, no close motion.
    if (pipVideoFor(w)) {
        host.nodeDestroy(node);
        return true;
    }
    if (auto m = motions_.find(window); m != motions_.end()) {
#ifdef MYSHELL_HAVE_SKIA
        if (m->second.water && water_) water_->stop(w.surface);
#endif
        if (m->second.sheet) {
            m->second.sheet->reset();
            host.itemEdgeOutline(w.surface, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
        }
        if (m->second.snap) host.nodeDestroy(m->second.snap);
        barFlightClose(m->second.flight);
        dragIconDestroy(m->second.icon);
        if (m->second.timer) host.timerCancel(m->second.timer);
        if (m->second.fxTimer) host.timerCancel(m->second.fxTimer);
        if (m->second.tick) host.timerCancel(m->second.tick);
        motions_.erase(m);
    }
    if (appMorphClose(w, node)) return true;
    const bool pip = pips_.count(window) && pipRects_.count(window);
    // On screen where it was, as the original's ghost: closing the last
    // window of a workspace takes the camera away (it goes, emptied). In
    // the overview the strip is zoomed: there it stays in its space.
    const bool screen = pip || cameraZoom_ >= 0.999f;
    auto place = [&](const ms_rect &r) { return screen && !pip ? onScreen(w.workspace, r) : r; };
    WinClosing c;
    // A server-side frame: the picture is the content inside it; the
    // frame's nodes go the same way.
    c.frame = takeDecoration(window);
    const bool framed = c.frame.bar != 0;
    const ms_rect box = place(pip ? pipRects_[window] : framed ? w.rect : windowBox(w));
    // Over the window's own glass (none: the picture alone), as it was.
    const float r = w.maximized() || w.fullscreen() ? 0.f : windowRadius();
    Node at = Node().rect(box.x, box.y, box.w, box.h).radius(r).material(framed ? uint32_t{MS_MATERIAL_NONE} : windowGlass(w)).rim(!framed)
                  .shadow(!framed).instant();
    if (screen) at.screen();
    // Its frame and it over the windows that grow into its place, as one.
    const float over = look_.heightsSet ? restZ(w) : 1.f;
    if (framed) at.z(over + 0.003f);
    host.nodeSet(node, at);
    if (framed) {  // square where its titlebar carries on
        host.nodeRevealSize(node, float(box.w), float(box.h));
        ms_freveal rv{};
        rv.box = {0.f, 0.f, float(box.w), float(box.h)};
        rv.radius = r;
        rv.curve = MS_CURVE_INSTANT;
        ms_foutline o{};
        o.corners[2] = o.corners[3] = r;
        host.itemRevealF(node, &rv, &o);
    }
    const float cx = box.x + box.w / 2.f, cy = box.y + box.h / 2.f;
    const ms_rect to = scaled(box, cx, cy, kCloseTo);
    host.nodeSet(node, Node().rect(to.x, to.y, to.w, to.h).opacity(0.f).curve(MS_CURVE_WINDOW_OPEN, true));
    if (framed) {
        const ms_rect outer = place(decorationOuter(w.rect));
        const std::pair<ms_handle, ms_rect> parts[] = {{c.frame.slab, outer}, {c.frame.bar, {outer.x, outer.y, outer.w, outer.h - box.h}}};
        for (auto &[part, from] : parts) {
            const ms_rect f = scaled(from, cx, cy, kCloseTo);
            Node n = Node().rect(from.x, from.y, from.w, from.h).z(over + (part == c.frame.bar ? 0.004f : 0.002f)).catchPointer(false).instant();
            if (screen) n.screen();
            host.nodeSet(part, n);
            host.nodeSet(part, Node().rect(f.x, f.y, f.w, f.h).opacity(0.f).curve(MS_CURVE_WINDOW_OPEN, true));
        }
    }
    c.timer = host.timerStart(kLandMs, false);
    closings_[node] = c;
    return true;
}

// Faded out (or its time is up): gone.
void Interface::closingDone(ms_handle node) {
    auto it = closings_.find(node);
    if (it == closings_.end()) return;
    if (it->second.timer) host.timerCancel(it->second.timer);
    appMorphShut_.erase(node);  // (its bar its own shape again)
    host.nodeDestroy(node);
    decorationDestroy(it->second.frame);
    closings_.erase(it);
}

// ---- the popout morph (a plugin app's window and its bar button) ----------
// The hero's container transform (protocols/hero.cpp) for a plugin app's window started from a bar
// button (docs/plugins.md, "Apps"): opening, the window's own item is cut to a box that springs from
// the button's rect and corners to the window's, its glass, rim and shadow round the box and the
// content uncovered in place by its edge; closing, its last picture is held where it was while the
// box (and the picture's clip) springs back onto the button. Nothing fades or stretches. Not in the
// overview (a PiP folds then) nor fullscreen.
namespace {
constexpr uint32_t kAppMorphLandMs = 1200;   // the reveal goes by then if `settled` never came
constexpr uint32_t kAppMorphBreakMs = 4000;  // a break-out's (it pulls, flies and grows)
}

// The hero sheet's spec for a window breaking out of the bar its button is on (screen px): a card
// of the window's corners; no bar under the button: attach.node 0 (breaksOut() says no).
namespace {
// A drop out of the bar is the bar's material (ui::hero::barFill, as every popout and card leaving it).
uint32_t barGlassNow = MS_MATERIAL_NONE;
void barTint(float fill[4]) {
    static int64_t stamp = -1;
    static float tint[4] = {0.15f, 0.15f, 0.17f, 1.f};
    if (const int64_t now = ui::themeStamp(); now != stamp) {
        stamp = now;
        ui::Theme t;
        if (ui::loadTheme(t)) {
            const ui::Rgba c = ui::hero::barFill(t);
            barGlassNow = ui::hero::barGlass(t);
            // Never quite opaque: the core takes a whole fill as hiding what's under it, and its
            // damage then misses where the box was a frame ago while the window rides in the drop
            // (a hole of nothing below the box). 0.998 looks the same.
            tint[0] = c.r, tint[1] = c.g, tint[2] = c.b, tint[3] = std::min(c.a, 0.998f);
        }
    }
    std::copy(tint, tint + 4, fill);
}
}  // namespace

uint32_t Interface::barDropGlass() const {
    float fill[4];
    barTint(fill);  // (reads the theme when it changed)
    return barGlassNow;
}

bool Interface::ridesBarDrop(uint64_t id) const {
    if (auto m = motions_.find(id); m != motions_.end() && m->second.kind == WinMotion::Restore && m->second.sheet) return true;
    auto a = appMorphs_.find(id);
    return a != appMorphs_.end() && a->second.opening && a->second.sheet;
}

ui::hero::Spec Interface::appMorphSpec(const Window &, const ms_rect &origin, float originRadius, const ms_rect &box, bool item) const {
    ui::hero::Spec s;
    barTint(s.fill);
    s.panel = box;
    s.origin = origin;
    s.originRadius = originRadius >= 0 ? originRadius : windowRadius();
    s.radius = windowRadius();
    s.detached = true;
    s.item = item;
    s.screen = {0, 0, world.output.rect.w, world.output.rect.h};  // flying, it keeps on the screen
    s.pace = kWindowDropPace;
    if (!barAttachAt(origin, s.attach)) s.attach = {};  // (not on a bar: no break-out)
    return s;
}

void Interface::appMorphNote(const Window &w, const ext::AppPlace &a) {
    if (!a.hasOrigin || a.origin.w <= 0 || a.origin.h <= 0 || appMorphs_.count(w.id)) return;
    AppMorph m;
    m.origin = a.origin;
    m.radius = a.originRadius;
    m.box = a.rect;
    m.motion = a.motion;
    appMorphs_[w.id] = std::move(m);
}

bool Interface::appMorphOpen(const Window &w) {
    auto it = appMorphs_.find(w.id);
    if (it == appMorphs_.end() || !it->second.pending) return false;
    AppMorph &m = it->second;
    m.pending = false;
    if (!host.canReveal() || viewAimedOut() || w.fullscreen() || w.maximized()) return false;
    splashDrop(w.id);
    // Where it is: a PiP's box, else the floating box it was given (its workspace is the screen at 1:1).
    const ms_rect box = pips_.count(w.id) && pipRects_.count(w.id) ? pipRects_[w.id] : m.box;
    if (box.w <= 0 || box.h <= 0) return false;
    const ms_rect from{m.origin.x - box.x, m.origin.y - box.y, m.origin.w, m.origin.h}, full{0, 0, box.w, box.h};
    const float r0 = m.radius >= 0 ? m.radius : windowRadius();
    // Its opener's own way: there at once (it animates what it shows).
    if (m.motion == "none") {
        host.item(w.surface, Item().reset(MS_ITEM_OPACITY));
        return true;
    }
    // Poured out of its button by the bar in force, as the bar's popouts are.
    if (appPour(w, m, box, 0)) {
        host.info("app morph: " + w.appId + " poured out by the bar");
        return true;
    }
    host.item(w.surface, Item().reset(MS_ITEM_OPACITY));
#ifdef MYSHELL_HAVE_SKIA
    // Islands mode: up out of water where it opens, away from its button.
    if (ui::hero::Spec s; water_ && waterSpec(w, box, m.origin, s) && water_->runItem(w.surface, s, true)) {
        m.opening = true;
        m.water = true;
        m.timer = host.timerStart(kAppMorphBreakMs, false);
        host.info("app morph: " + w.appId + " comes up out of water");
        return true;
    }
#endif
    // Out of the bar as a drop that pinches off and grows into the window (not a framed one: its
    // frame's pieces would have to ride along).
    if (!decorated(w)) {
        const ui::hero::Spec s = appMorphSpec(w, m.origin, m.radius, box, true);
        if (ui::hero::breaksOut(host, s)) {
            m.sheet = std::make_unique<ui::hero::Sheet>(host);
            if (m.sheet->open(w.surface, s, ui::hero::Launch{})) {
                m.opening = true;
                m.timer = host.timerStart(kAppMorphBreakMs, false);
                applyWindowLook(w);  // the bar's glass while it rides the drop
                host.info("app morph: " + w.appId + " breaks out of the bar");
                return true;
            }
            m.sheet.reset();
        }
    }
    revealWindow(w, from, r0, from, r0, MS_CURVE_INSTANT, true);
    revealWindow(w, full, windowRadius(), full, windowRadius(), MS_CURVE_HERO, true);
    m.opening = true;
    m.timer = host.timerStart(kAppMorphLandMs, false);
    host.info("app morph: " + w.appId + " opens out of its button");
    return true;
}

bool Interface::appPour(const Window &w, const AppMorph &m, const ms_rect &box, ms_handle closing) {
    if (!ext_ || m.motion != "bar" || decorated(w) || !ext_->pourMs(closing != 0)) return false;
    ext::PourSource s;
    s.origin = m.origin;
    s.box = [box] { return box; };
    s.radius = windowRadius();
    const uint32_t g = windowGlass(w);
    s.glass = g != MS_MATERIAL_NONE ? (g == MS_MATERIAL_STACK ? uint32_t{MS_MATERIAL_STACK} : uint32_t{MS_MATERIAL_LIVE}) : uint32_t{MS_MATERIAL_NONE};
    s.z = carriedZ(), s.order = heights_.zFor(2.f) + 0.01f;
    const uint64_t key = uint64_t(1) << 62 | w.id, id = w.id;
    if (closing) {
        s.snapshot = closing;
        s.done = [this, closing] { closingDone(closing); };
        if (!ext_->pour(key, s, false)) return false;
        host.nodeSet(closing, Node().opacity(0.f).catchPointer(false).instant());  // (the bar draws its picture)
        WinClosing c;
        c.timer = host.timerStart(ext_->pourMs(true) + 600, false);  // gone by then whatever the bar did
        closings_[closing] = c;
        return true;
    }
    s.surface = w.surface;
    s.there = [this, id] {
        auto it = world.windows.find(id);
        return it != world.windows.end() && it->second.mapped();
    };
    s.landed = [this, id] {
        auto it = world.windows.find(id);
        if (it == world.windows.end()) return;
        host.item(it->second.surface, Item().reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
        host.itemReveal(it->second.surface, nullptr);
    };
    host.item(w.surface, Item().opacity(0.f).passthrough(true).instant());  // hidden where it is until it lands
    if (ext_->pour(key, s, true)) return true;
    host.item(w.surface, Item().reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
    return false;
}

bool Interface::appMorphSettled(ms_handle item) {
    // Drawn back into the bar: gone once the sheet says it's shut (the core's settles before that
    // are the sheet's own instant steps).
    if (auto s = appMorphShut_.find(item); s != appMorphShut_.end()) {
        if (s->second->breakDone()) closingDone(item);
        return true;
    }
    for (auto &[id, m] : appMorphs_) {
        if (!m.opening) continue;
        auto w = world.windows.find(id);
        if (w == world.windows.end() || w->second.surface != item) continue;
        if (m.sheet && !m.sheet->breakDone()) return true;
        appMorphLand(item, m);
        return true;
    }
    return false;
}

bool Interface::appMorphTimer(ms_handle t) {
    for (auto &[id, m] : appMorphs_) {
        if (!t || m.timer != t) continue;
        m.timer = 0;
        auto w = world.windows.find(id);
        if (w != world.windows.end() && m.opening) appMorphLand(w->second.surface, m);
        return true;
    }
    return false;
}

// Landed: the reveal goes, the window is its own box again.
void Interface::appMorphLand(ms_handle surface, AppMorph &m) {
    if (m.timer) host.timerCancel(m.timer);
    m.timer = 0;
    m.opening = false;
    if (m.sheet) {
        host.itemEdgeOutline(surface, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
        m.sheet.reset();  // (the bar its own shape again)
        for (const auto &[id, w] : world.windows)
            if (w.surface == surface) {
                applyWindowLook(w);  // its own glass again
                if (pips_.count(id)) applyPip(w);  // where it belongs now (roles/pip.cpp left that to the sheet)
            }
    }
    host.itemReveal(surface, nullptr);
}

void Interface::appMorphDrop(uint64_t id) {
    auto it = appMorphs_.find(id);
    if (it == appMorphs_.end()) return;
    if (it->second.timer) host.timerCancel(it->second.timer);
    appMorphs_.erase(it);
}

bool Interface::appMorphClose(const Window &w, ms_handle node) {
    auto it = appMorphs_.find(w.id);
    if (it == appMorphs_.end()) return false;
    const bool pip = pips_.count(w.id) && pipRects_.count(w.id);
    if (w.fullscreen() || w.maximized() || pipFolded_.count(w.id) || (!pip && cameraZoom_ < 0.999f)) return false;
    const ms_rect box = pip ? pipRects_[w.id] : onScreen(w.workspace, windowBox(w));
    const ms_rect to = it->second.origin;
    const float r0 = it->second.radius >= 0 ? it->second.radius : windowRadius();
    if (it->second.motion == "none") {
        host.nodeDestroy(node);
        appMorphDrop(w.id);
        return true;
    }
    if (appPour(w, it->second, box, node)) {
        host.info("app morph: " + w.appId + " poured back by the bar");
        appMorphDrop(w.id);
        return true;
    }
    uint32_t material;
    float fill[4];
    motionBody(w, material, fill, true);
#ifdef MYSHELL_HAVE_SKIA
    // Islands mode: its last picture goes under where it was, toward its button.
    if (ui::hero::Spec s; water_ && waterSpec(w, box, to, s)) {
        host.nodeSet(node, Node().rect(box.x, box.y, box.w, box.h).radius(windowRadius()).screen().catchPointer(false).shadow(false).instant());
        if (water_->runSnapshot(node, s)) {
            WinClosing c;
            c.timer = host.timerStart(kAppMorphBreakMs, false);
            closings_[node] = c;
            appMorphDrop(w.id);
            host.info("app morph: " + w.appId + " goes under water");
            return true;
        }
    }
#endif
    // Back into the bar: its last picture (over the node's box, riding with it) shrinks into a drop
    // that flies to the button and coalesces with the bar.
    if (!decorated(w)) {
        const ui::hero::Spec s = appMorphSpec(w, to, it->second.radius, box, false);
        if (ui::hero::breaksOut(host, s)) {
            // (No colour: a node's fill covers its whole rect; the picture and the glass are cut to the drop.)
            host.nodeSet(node, Node().rect(box.x, box.y, box.w, box.h).radius(windowRadius()).material(barDropGlass()).rim(true).shadow(true)
                                   .color(0.f, 0.f, 0.f, 0.f).screen().catchPointer(false).instant());
            auto sheet = std::make_unique<ui::hero::Sheet>(host);
            if (sheet->breakClose(node, s)) {
                WinClosing c;
                c.timer = host.timerStart(kAppMorphBreakMs, false);
                closings_[node] = c;
                appMorphShut_[node] = std::move(sheet);
                appMorphDrop(w.id);
                host.info("app morph: " + w.appId + " goes back into the bar");
                return true;
            }
        }
    }
    if (!host.canNodePicture()) return false;
    host.nodePicture(node, &box, &box, windowRadius(), MS_CURVE_INSTANT);
    host.nodeSet(node, Node().rect(box.x, box.y, box.w, box.h).radius(windowRadius()).material(windowGlass(w)).rim(true).shadow(true)
                           .color(fill[0], fill[1], fill[2], fill[3]).screen().instant());
    host.nodePicture(node, &box, &to, r0, MS_CURVE_HERO);
    host.nodeSet(node, Node().rect(to.x, to.y, to.w, to.h).radius(r0).curve(MS_CURVE_HERO, true));
    WinClosing c;
    c.timer = host.timerStart(kLandMs, false);
    closings_[node] = c;
    appMorphDrop(w.id);
    host.info("app morph: " + w.appId + " closes into its button");
    return true;
}

// ---- the card -> window hero (CardHero) -----------------------------------
namespace {
constexpr int kCardPx = 128, kCardIconPx = 64;  // the tile drag's card (tile_drag.cpp)
constexpr int kDropPx = 24;                     // the splash's drop it emerges from (Window::kSplashDropPx)
constexpr float kHeroZoomFrom = 0.92f;          // HeroBox::kRevealZoomFrom
constexpr float kIconOutT = 0.3f;               // HeroBox::kOriginOutT: the icon gone by here
constexpr uint32_t kHeroTickMs = 16;
float ramp(float v, float a, float b) { return std::clamp((v - a) / (b - a), 0.f, 1.f); }
}  // namespace

// The style's rate (motion_styles.hpp, firm) for the curves the heroes ride.
static double omegaOf(uint32_t curve, uint32_t style) {
    const uint32_t st = style < 3 ? style : 0;
    switch (curve) {
    case MS_CURVE_OVERVIEW: return (const double[]){14.142136, 20.0, 15.0}[st];
    case MS_CURVE_MINIMIZE: return (const double[]){14.142136, 19.0, 14.0}[st];  // (the last one bounces a little)
    case MS_CURVE_HERO:
    default: return (const double[]){14.142136, 17.3, 14.142136}[st];
    }
}

double Interface::springAt(uint32_t curve, double ms) const {
    const double wt = omegaOf(curve, look_.motionStyle) * std::max(0.0, ms) / 1000.0;
    return 1.0 - (1.0 + wt) * std::exp(-wt);
}

double Interface::springTimeTo(uint32_t curve, double fraction) const {
    if (fraction <= 0.0) return 0.0;
    double lo = 0.0, hi = 3000.0;
    for (int i = 0; i < 40; ++i) {
        const double mid = (lo + hi) / 2;
        (springAt(curve, mid) < fraction ? lo : hi) = mid;
    }
    return hi;
}

// The window put on the card (`card`, its workspace's px) and sent growing into `to`: its item
// zoomed to 0.92 about the tile's centre (configured at the tile's size: the client isn't
// resized) springing to the tile, its box (the card's body round the content, shown only inside
// it) from the card to the whole window, both on the hero curve.
void Interface::heroFromCard(const Window &w, const ms_rect &to, const ms_rect &card, float cardRadius, const ms_rect *picture) {
    const float z = picture ? float(picture->w) / float(std::max(1, to.w)) : kHeroZoomFrom;
    const ms_rect &about = picture ? *picture : to;
    const float cx = about.x + about.w / 2.f, cy = about.y + about.h / 2.f;
    const ms_rect from{px(cx - to.w * z / 2), px(cy - to.h * z / 2), std::max(1, px(to.w * z)), std::max(1, px(to.h * z))};
    // The reveal is item-local: the card in the zoomed item's own px.
    const ms_rect local{px((card.x - from.x) / z), px((card.y - from.y) / z), std::max(1, px(card.w / z)), std::max(1, px(card.h / z))};
    host.item(w.surface, Item().rect(from.x, from.y, from.w, from.h).configure(to.w, to.h).instant());
    revealWindow(w, local, cardRadius / z, local, cardRadius / z, MS_CURVE_INSTANT, true);
    host.item(w.surface, Item().opacity(1.f).instant());
    host.item(w.surface, Item().rect(to.x, to.y, to.w, to.h).configure(to.w, to.h).curve(MS_CURVE_HERO, true));
    const ms_rect full{0, 0, to.w, to.h};
    revealWindow(w, full, windowRadius(), full, windowRadius(), MS_CURVE_HERO, true);
}

// The icon over the growing box: the card's icon size times how much the box has grown, centred
// in it, fading out by kIconOutT of the way (the box being the same spring, worked out here).
bool Interface::heroIconTick(CardHero &h) {
    if (!h.icon) return false;
    const float s = static_cast<float>(springAt(MS_CURVE_HERO, nowMs() - h.start));
    auto lerp = [s](float a, float b) { return a + (b - a) * s; };
    const float bx = lerp(h.from.x, h.to.x), by = lerp(h.from.y, h.to.y), bw = lerp(h.from.w, h.to.w), bh = lerp(h.from.h, h.to.h);
    const float k = std::min(bw, bh) / std::max(1.f, static_cast<float>(std::min(h.from.w, h.from.h)));
    const int ip = std::max(1, px(h.iconPx * k));
    const float alpha = 1.f - ramp(h.had + (1.f - h.had) * s, 0.f, kIconOutT);
    host.nodeSet(h.icon, Node().rect(px(bx + bw / 2) - ip / 2, px(by + bh / 2) - ip / 2, ip, ip).opacity(alpha).instant());
    return alpha > 0.f;
}

// ---- the launch splash ------------------------------------------------------
// Made at the window's first commit (create) or kept up to date until it maps (its app id, its
// tile): a new tiled window only.
void Interface::splashShow(const Window &w, bool create) {
    auto it = splashes_.find(w.id);
    if (it == splashes_.end()) {
        if (!create || !host.canReveal() || !tiles(w) || w.workspace == 0 || tiledWorkspaceOf(w.id) == kNoWorkspace) return;
        const ms_rect box = windowBox(w);
        if (box.w <= 0 || box.h <= 0) return;
        CardHero h;
        h.ws = w.workspace;
        h.from = centred(box, kCardPx, kCardPx);
        h.to = box;
        h.iconPx = kCardIconPx;
        uint32_t material;
        float fill[4];
        motionBody(w, material, fill, true);
        const float z = restZ(w);
        // The drop it emerges from: a dot at the tile's centre, growing into the card.
        const ms_rect drop = centred(box, kDropPx, kDropPx);
        h.card = host.nodeCreate(MS_NODE_RECT);
        host.nodeSet(h.card, Node().rect(drop.x, drop.y, drop.w, drop.h).radius(kDropPx / 2.f).z(z).color(fill[0], fill[1], fill[2], fill[3])
                                 .material(material).rim(true).shadow(true).opacity(0.f).space(h.ws).catchPointer(false).instant());
        host.nodeSet(h.card, Node().rect(h.from.x, h.from.y, h.from.w, h.from.h).radius(windowRadius()).opacity(1.f).curve(MS_CURVE_HERO));
        h.start = nowMs();
        it = splashes_.emplace(w.id, std::move(h)).first;
    }
    CardHero &h = it->second;
    if (h.heroing) return;
    // Its icon, once the app id is known (and again if it changes before it maps).
    if (!w.appId.empty() && w.appId != h.app) {
        if (h.icon) dragIconDestroy(h.icon);
        h.app = w.appId;
        h.icon = carryIcon(w.appId);
        const bool canvas = h.icon != 0;
        if (!canvas) h.icon = host.nodeCreate(MS_NODE_ICON);
        const int small = kCardIconPx * kDropPx / kCardPx;
        const ms_rect a = centred(h.to, small, small), b = centred(h.to, kCardIconPx, kCardIconPx);
        host.nodeSet(h.icon, Node().rect(a.x, a.y, a.w, a.h).opacity(0.f).z(restZ(w) + 0.01f).shadow(false).space(h.ws).catchPointer(false).instant());
        if (!canvas) host.nodeSet(h.icon, Node().icon(w.appId));
        host.nodeSet(h.icon, Node().rect(b.x, b.y, b.w, b.h).opacity(1.f).curve(MS_CURVE_HERO));
    }
}

// Mapped: the card grows into it — once the card has finished emerging (the original waited for
// that too; it also held the window back a second more, which this doesn't).
bool Interface::splashMap(const Window &w) {
    auto it = splashes_.find(w.id);
    if (it == splashes_.end()) return false;
    CardHero &h = it->second;
    if (h.heroing || h.mapped) return true;
    // Floated as it mapped (fixed size: a splash screen, a non-resizable
    // dialog): its card stood in a tile it never takes. It opens where the
    // core floats it (centred), not grown into that tile.
    if (!tiles(w)) {
        splashDrop(w.id);
        return false;
    }
    const double left = springTimeTo(MS_CURVE_HERO, 0.99) - (nowMs() - h.start);
    if (left > kHeroTickMs) {
        h.mapped = true;  // still hidden (opacity 0 since its first commit)
        h.timer = host.timerStart(static_cast<uint32_t>(left), false);
        return true;
    }
    splashHero(w.id);
    return true;
}

void Interface::splashHero(uint64_t id) {
    auto it = splashes_.find(id);
    auto wit = world.windows.find(id);
    if (it == splashes_.end()) return;
    if (wit == world.windows.end() || !wit->second.mapped()) {
        splashDrop(id);
        return;
    }
    const Window &w = wit->second;
    CardHero &h = it->second;
    if (h.timer) host.timerCancel(h.timer);
    h.timer = 0;
    h.to = windowBox(w);
    h.from = centred(h.to, kCardPx, kCardPx);
    h.ws = w.workspace;
    h.heroing = true;  // in motion from here: the layout leaves its item to this
    host.item(w.surface, Item().reset(MS_ITEM_INPUT));
    heroFromCard(w, h.to, h.from, windowRadius());
    if (h.card) host.nodeDestroy(h.card);
    h.card = 0;
    h.start = nowMs();
    if (h.icon) {
        heroIconTick(h);
        h.tick = host.timerStart(kHeroTickMs, true);
    }
    h.timer = host.timerStart(static_cast<uint32_t>(springTimeTo(MS_CURVE_HERO, 0.995)), false);
}

// Grown into the window: it is the window's own from here.
void Interface::splashLand(uint64_t id) {
    auto it = splashes_.find(id);
    if (it == splashes_.end()) return;
    const bool heroing = it->second.heroing;
    splashDrop(id);
    auto w = world.windows.find(id);
    if (!heroing || w == world.windows.end()) return;
    host.itemReveal(w->second.surface, nullptr);
    const ms_rect r = windowBox(w->second);
    host.item(w->second.surface, Item().rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
    applyWindowLook(w->second);
    decorationLand(w->second);
}

// Its nodes and timers gone (the window as it is: splashLand() for one growing into it).
void Interface::splashDrop(uint64_t id) {
    auto it = splashes_.find(id);
    if (it == splashes_.end()) return;
    CardHero &h = it->second;
    if (h.card) host.nodeDestroy(h.card);
    if (h.icon) dragIconDestroy(h.icon);
    if (h.tick) host.timerCancel(h.tick);
    if (h.timer) host.timerCancel(h.timer);
    splashes_.erase(it);
}

// Floated before its card had grown into it (a dialog whose parent came
// late: xdg-foreign): the card goes now and the window shows as it is,
// where the core floats it, not in the tile the card stood for.
void Interface::splashAbandon(uint64_t id) {
    auto it = splashes_.find(id);
    if (it == splashes_.end()) return;
    const bool heroing = it->second.heroing;
    splashDrop(id);
    auto w = world.windows.find(id);
    if (w == world.windows.end()) return;
    if (heroing) {
        host.itemReveal(w->second.surface, nullptr);
        host.itemFxOpacity(w->second.surface, -1.f, MS_CURVE_INSTANT);
    }
    // Not mapped yet: still hidden; it opens as any floating window when it maps.
    if (!w->second.mapped()) return;
    host.item(w->second.surface, Item().reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
    applyWindowLook(w->second);
    decorationLand(w->second);
}

// The layout moved its tile: the card follows (the layout places the unmapped window as usual);
// growing into it already, the box retargets there. True: the layout leaves the item alone.
bool Interface::splashFollow(uint64_t id, const ms_rect &box) {
    auto it = splashes_.find(id);
    if (it == splashes_.end()) return false;
    CardHero &h = it->second;
    if (box.x == h.to.x && box.y == h.to.y && box.w == h.to.w && box.h == h.to.h) return h.heroing;
    if (h.heroing) {
        auto w = world.windows.find(id);
        if (w == world.windows.end()) return true;
        h.to = box;
        host.item(w->second.surface, Item().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).curve(MS_CURVE_HERO, true));
        const ms_rect full{0, 0, box.w, box.h};
        revealWindow(w->second, full, windowRadius(), full, windowRadius(), MS_CURVE_HERO, true);
        return true;
    }
    h.to = box;
    h.from = centred(box, kCardPx, kCardPx);
    if (h.card) host.nodeSet(h.card, Node().rect(h.from.x, h.from.y, h.from.w, h.from.h).curve(MS_CURVE_HERO));
    const ms_rect b = centred(box, kCardIconPx, kCardIconPx);
    if (h.icon) host.nodeSet(h.icon, Node().rect(b.x, b.y, b.w, b.h).curve(MS_CURVE_HERO));
    return false;
}

bool Interface::splashTimer(ms_handle t) {
    if (!t) return false;
    for (auto &[id, h] : splashes_) {
        if (h.tick == t) {
            if (!heroIconTick(h)) {
                host.timerCancel(h.tick);
                h.tick = 0;
                dragIconDestroy(h.icon);
                h.icon = 0;
            }
            return true;
        }
        if (h.timer == t) {
            h.timer = 0;
            const uint64_t win = id;
            if (h.heroing) splashLand(win);
            else splashHero(win);  // the card has emerged: on into the window
            return true;
        }
    }
    return false;
}

bool Interface::splashSettled(ms_handle item) {
    for (auto &[id, h] : splashes_) {
        if (!h.heroing) continue;
        auto w = world.windows.find(id);
        if (w == world.windows.end() || w->second.surface != item) continue;
        splashLand(id);
        return true;
    }
    return false;
}

// A reload: every splash ends where it is (a window growing out of its card shown whole).
void Interface::splashUnload() {
    std::vector<uint64_t> ids;
    for (auto &[id, h] : splashes_) ids.push_back(id);
    for (uint64_t id : ids) splashLand(id);
}

// ---- islands mode: under water and up out of it (shell_ui/bar/water.hpp) -----------------------------------
// As the popouts beside the islands: the window goes under where it is, its front sweeping away
// toward where it goes (its tile on the islands, its button), or comes up out of water in place.
// The stage draws it (its picture, the core's glass, shadow, lens and rim) in an overlay while the
// item is hidden, and hands back to the item in one frame when it lands.
#ifdef MYSHELL_HAVE_SKIA
bool Interface::waterSpec(const Window &w, const ms_rect &box, const ms_rect &from, ui::hero::Spec &s) const {
    if (!water_ || !waterIslands_.on || viewAimedOut() || cameraZoom_ < 0.999f) return false;
    if (w.fullscreen() || decorated(w) || box.w <= 0 || box.h <= 0) return false;
    s = {};
    s.panel = box;
    s.radius = w.maximized() ? 0.f : windowRadius();
    s.detached = true;
    if (from.w > 0 && from.h > 0) s.origin = from;
    s.water.on = true;
    s.water.scale = waterIslands_.scale;
    s.water.z = restZ(w);
    std::copy(waterIslands_.tint, waterIslands_.tint + 3, s.water.tint);
    const uint32_t mat = windowGlass(w);
    s.water.material = int(mat);
    s.water.glass = mat != MS_MATERIAL_NONE;
    s.water.clipSide = waterIslands_.left ? 2 : 1;
    s.water.clipX = waterIslands_.edge;
    s.water.picFit = !w.floating();  // drawn as the core draws it at rest (Wm::window_screen_rect)
    return true;
}

bool Interface::minimizeWater(const Window &w, const ms_rect &box, const MinTile &t) {
    ui::hero::Spec s;
    if (!waterSpec(w, box, t.rect, s)) return false;
    // (Where it is on the screen: the camera may leave its workspace mid-run.)
    host.item(w.surface, Item().screen().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).z(carriedZ()).passthrough(true).instant());
    if (!water_->runItem(w.surface, s, false)) {
        host.item(w.surface, Item().reset(MS_ITEM_SPACE | MS_ITEM_RECT | MS_ITEM_CONFIGURE | MS_ITEM_INPUT).instant());
        return false;
    }
    WinMotion m;
    m.kind = WinMotion::Minimize;
    m.phase = WinMotion::Run;
    m.water = true;
    m.screenBox = box;
    m.target = t.rect;
    m.spec = s;
    m.timer = host.timerStart(kBreakMs, false);  // lands by then whatever the stage did
    motions_[w.id] = std::move(m);
    host.info("minimize: " + w.appId + " goes under water");
    return true;
}

bool Interface::restoreWater(const Window &w, const ms_rect &box, const MinTile &t) {
    ui::hero::Spec s;
    if (!waterSpec(w, box, t.rect, s)) return false;
    applyWindowLook(w);  // its look (minimized, it had the unframed one)
    host.item(w.surface, Item().screen().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).z(carriedZ()).instant());
    if (!water_->runItem(w.surface, s, true)) {
        host.item(w.surface, Item().reset(MS_ITEM_SPACE).rect(box.x, box.y, box.w, box.h).instant());
        return false;
    }
    WinMotion m;
    m.kind = WinMotion::Restore;
    m.phase = WinMotion::Run;
    m.water = true;
    m.screenBox = box;
    m.target = t.rect;
    m.spec = s;
    m.timer = host.timerStart(kBreakMs, false);
    motions_[w.id] = std::move(m);
    host.info("restore: " + w.appId + " comes up out of water");
    return true;
}

void Interface::waterLanded(ms_handle h, int state) {
    for (auto &[id, m] : motions_) {
        if (!m.water || m.phase != WinMotion::Run) continue;
        auto w = world.windows.find(id);
        if (w == world.windows.end() || w->second.surface != h) continue;
        if ((m.kind == WinMotion::Minimize) != (state == 2)) return;  // (turned round: the other run's)
        if (m.kind == WinMotion::Restore) {
            const ms_rect &r = w->second.rect, &b = m.screenBox;
            host.info("restore: " + w->second.appId + " landed: box " + std::to_string(b.w) + "x" + std::to_string(b.h) + " at " +
                      std::to_string(b.x) + "," + std::to_string(b.y) + ", its slot " + std::to_string(r.w) + "x" + std::to_string(r.h) +
                      " at " + std::to_string(r.x) + "," + std::to_string(r.y));
        }
        motionArrive(id);
        return;
    }
    for (auto &[id, m] : appMorphs_) {
        if (!m.water || !m.opening) continue;
        auto w = world.windows.find(id);
        if (w == world.windows.end() || w->second.surface != h) continue;
        appMorphLand(h, m);
        return;
    }
    if (closings_.count(h)) closingDone(h);
}
#else
bool Interface::waterSpec(const Window &, const ms_rect &, const ms_rect &, ui::hero::Spec &) const { return false; }
bool Interface::minimizeWater(const Window &, const ms_rect &, const MinTile &) { return false; }
bool Interface::restoreWater(const Window &, const ms_rect &, const MinTile &) { return false; }
void Interface::waterLanded(ms_handle, int) {}
#endif

}  // namespace stillwater::iface
