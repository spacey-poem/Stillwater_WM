#include "shell_ui/base/hero.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <unordered_map>

namespace stillwater::ui::hero {

namespace {
constexpr int64_t kTakeoverWindowMs = 450;  // protocols/hero.cpp: kTakeoverWindowMs
constexpr float kHeroTauMs = 70.f;          // ...and kHeroTauMs: the core's spring's pace
constexpr float kShadowBumpPx = 48.f;
constexpr float kDropShadowClearPx = 40.f;   // a drop this far off the bar casts its whole shadow (breakShadowZ)        // an emerging sheet lower than this casts no shadow (emergeShadow)

// Emerging: a strip's outline reaches this far past the screen (no edge there, nor a lens); the
// content keeps this clear of the edge (the ring, then a pixel of glass: the lens all round).
constexpr float kStripReach = 64.f;
constexpr float kContentGap = 2.2f;
constexpr float kStraightInS = 0.55f;  // Spec::straightIn: the way back to the bar (before Spec::pace)
constexpr float kTileZoom = 0.85f;  // Spec::inPlace: the picture's zoom at the button (window_motion.cpp's kTileZoom)

// Every sheet (frameAll), and which sheet's outline each bar node carries (one at a time: the
// sheet taking over another's place has it).
std::vector<Sheet *> &sheets() {
    static std::vector<Sheet *> v;
    return v;
}
Water *&waterSlot() {
    static Water *w = nullptr;
    return w;
}
std::unordered_map<ms_handle, const Sheet *> &barOwners() {
    static std::unordered_map<ms_handle, const Sheet *> m;
    return m;
}

ms_rect lerpBox(const ms_rect &a, const ms_rect &b, float t) {
    auto l = [&](int32_t x, int32_t y) { return int32_t(std::lround(float(x) + float(y - x) * t)); };
    return {l(a.x, b.x), l(a.y, b.y), l(a.w, b.w), l(a.h, b.h)};
}

// lerpBox() with fractions kept: the box the sheet is drawn as moves between pixels (scrubbed by
// a finger, or growing with its content) instead of a whole pixel at a time at scale 1.
ms_frect lerpBoxF(const ms_rect &a, const ms_frect &b, float t) {
    auto l = [&](float x, float y) { return x + (y - x) * t; };
    return {l(float(a.x), b.x), l(float(a.y), b.y), l(float(a.w), b.w), l(float(a.h), b.h)};
}
}  // namespace

ms_rect barPlace(const BarEdge &b, float w, float h, int32_t screenW, int32_t screenH) {
    // A pixel off every screen edge: the core drops the glass's lens on a side flush with the
    // screen, so a flush sheet would lose its edge there.
    constexpr float m = 1;
    const float maxY = std::max(m, float(screenH) - h - m), maxX = std::max(m, float(screenW) - w - m);
    float x = 0, y = 0;
    if (b.edge == kEdgeRight) x = b.line - w, y = std::clamp(b.along, m, maxY);
    else if (b.edge == kEdgeLeft) x = b.line, y = std::clamp(b.along, m, maxY);
    else if (b.edge == kEdgeBottom) {
        // The box is ceil(h) tall (Sheet::toBox, the canvas): its top that far above the line, so its
        // bottom is the bar's edge exactly. A rounded top over a ceiled height left it a pixel into
        // the bar, where the core keeps the bar's rim (a line along the join).
        const float hc = std::ceil(h);
        return {int32_t(std::lround(std::clamp(b.along - w / 2, m, maxX))), int32_t(std::lround(b.line)) - int32_t(hc), int32_t(std::lround(w)), int32_t(hc)};
    }
    return {int32_t(std::lround(x)), int32_t(std::lround(y)), int32_t(std::lround(w)), int32_t(std::lround(h))};
}

ms_rect barCard(const BarEdge &b, float gap, const ms_rect &origin, float w, float h, int32_t screenW, int32_t screenH) {
    BarEdge at = b;
    const bool has = origin.w > 0 && origin.h > 0;
    if (b.edge == kEdgeBottom) {
        at.line -= gap;
        at.along = has ? float(origin.x) + float(origin.w) / 2 : float(screenW) / 2;
    } else {
        at.line += b.edge == kEdgeRight ? -gap : gap;
        at.along = has ? float(origin.y) + float(origin.h) / 2 - h / 2 : (float(screenH) - h) / 2;
    }
    ms_rect r = barPlace(at, w, h, screenW, screenH);
    // Off the screen's own edges by the gap too.
    r.x = int32_t(std::clamp(float(r.x), gap, std::max(gap, float(screenW) - w - gap)));
    r.y = int32_t(std::clamp(float(r.y), gap, std::max(gap, float(screenH) - h - gap)));
    return r;
}

void fuse(Spec &s, const BarEdge &b) {
    if (b.edge == kEdgeNone) return;
    s.detached = false;
    s.edge = b.edge;
    s.strip = b.thickness;
}

Sheet::Sheet(const Host &host) : host_(host) { sheets().push_back(this); }

// ---- the bar first ------------------------------------------------------------------------------

namespace {
Gate &gate() {
    static Gate g;
    return g;
}
}  // namespace

void setGate(Gate g) { gate() = std::move(g); }

bool gated(const std::string &key, uint64_t sinceMs, uint64_t nowMs) {
    return !key.empty() && gate().out && nowMs < sinceMs + 1200 && !gate().out(key);
}

void gateReady() {
    if (gate().ready) gate().ready();
}

bool parked(ms_handle canvas) {
    return canvas && std::any_of(sheets().begin(), sheets().end(), [&](const Sheet *s) { return s->waiting_ && s->canvas_ == canvas; });
}

// Nothing of it: a box of no size.
void Sheet::park() {
    ms_freveal rv{};
    rv.curve = MS_CURVE_INSTANT;
    ms_foutline o{};
    host_.itemRevealF(canvas_, &rv, &o);
    host_.nodeFusedEdges(canvas_, nullptr, 0);
}

void Sheet::begin() {
    waiting_ = 0;
    state_ = Idle;
    host_.itemReveal(canvas_, nullptr);
    Launch l = launch_;
    l.key.clear();
    open(canvas_, Spec(spec_), l);
}

bool Sheet::canRide() const {
    float dx = 0, dy = 0;
    return !spec_.item && !spec_.inPlace && !spec_.water.on && host_.canNodeRevealSize() && (emerging() || breaking()) && gate().slid && gate().slid(dx, dy) &&
           gate().out && !gate().out(std::string());
}

emerge::V2 Sheet::ride() const {
    float dx = 0, dy = 0;
    // (A bar that never comes: not longer than one that is waited for.)
    if (!rides_ || !gate().slid || host_.timeMs() > rideTill_ || !gate().slid(dx, dy)) return {0.f, 0.f};
    return {dx, dy};
}

Sheet::~Sheet() {
    if (water_ && canvas_ && water()) water()->stop(canvas_);
    barClear();
    auto &v = sheets();
    v.erase(std::remove(v.begin(), v.end(), this), v.end());
}

void Sheet::reset() {
    if (water_ && canvas_ && water()) water()->stop(canvas_);
    water_ = false;
    waiting_ = 0;
    rides_ = false;
    shutUnseen_ = false;
    barClear();
    state_ = Idle;
    emerge_ = false;
    break_ = false;
    lastUs_ = 0;
}

// ---- emerging -----------------------------------------------------------------------------------

bool Sheet::emerging() const { return canvas_ && !spec_.detached && spec_.attach.node && spec_.attach.w > 0 && spec_.attach.h > 0 && host_.canEdgeOutline(); }

// The model's frame from the spec: which way the sheet goes from the bar, the bar in that frame, the
// popout at rest along it and the drop under its button.
void Sheet::emergeSetup() {
    const Attach &a = spec_.attach;
    using emerge::Side;
    const Side side = spec_.edge == kEdgeBottom ? Side::Up : spec_.edge == kEdgeRight ? Side::Left : spec_.edge == kEdgeLeft ? Side::Right : Side::Down;
    emerge::Rect bar{a.x, a.y, a.w, a.h};
    const float line = side == Side::Down ? bar.b() : side == Side::Up ? bar.y : side == Side::Left ? bar.x : bar.r();
    edge_ = {side, line};
    barModel_ = edge_.toModel(bar);
    if (a.radius <= 0) {
        // A strip along the screen's edge: on past the screen at its ends and its outer side.
        barModel_.x -= kStripReach, barModel_.w += 2 * kStripReach;
        barModel_.y -= kStripReach, barModel_.h += kStripReach;
    }
    bubble_.setBar(barModel_, std::max(0.f, a.radius));
    emerge::Params &p = bubble_.p;
    p.radius = spec_.radius;
    p.fillet = spec_.radius * (14.f / 22.f);
}

// One frame of it: the outline for the sheet's canvas (its cover, less the bar) and for the bar (its
// edge only), the box and the zoom under them.
void Sheet::emergeApply() {
    const ms_rect &pn = spec_.panel;
    // The popout at rest along the bar (the box at its springing rest height).
    const float h = boxH_.x > 0 ? boxH_.x : float(pn.h);
    ms_frect to{0.f, 0.f, float(pn.w), h};
    if (spec_.edge == kEdgeBottom) to.y = float(pn.h) - h;
    const emerge::Rect rest = edge_.toModel(emerge::Rect{pn.x + to.x, pn.y + to.y, to.w, to.h});
    float from = rest.x + rest.w * 0.5f;
    if (spec_.origin.w > 0 && spec_.origin.h > 0) {
        const emerge::Rect o = edge_.toModel(emerge::Rect{float(spec_.origin.x), float(spec_.origin.y), float(spec_.origin.w), float(spec_.origin.h)});
        from = o.x + o.w * 0.5f;
    }
    bubble_.p.height = std::max(1.f, rest.y + rest.h);
    bubble_.configure(rest.x, rest.r(), from);
    const emerge::Field f = bubble_.field();

    // The zoom (85% -> 100% with the far edge's growth) about the bar's line under the drop.
    const emerge::V2 pv = edge_.toScreen(emerge::V2{bubble_.dropCentre(), 0.f});
    const float z = zooms_ ? 0.85f + 0.15f * std::clamp(bubble_.grow(), 0.f, 1.f) : 1.f;
    const float nx = zooms_ ? pv.x + (float(pn.x) - pv.x) * z : float(pn.x);
    const float ny = zooms_ ? pv.y + (float(pn.y) - pv.y) * z : float(pn.y);
    if (zooms_) {
        Node n;
        rode_ = ride();
        n.rectF(nx + rode_.x, ny + rode_.y, std::max(1.f, pn.w * z), std::max(1.f, pn.h * z)).instant();
        host_.nodeSet(canvas_, n);
    }
    if (!f.hasBox) {
        emergePark();
        return;
    }
    // A low bump on the bar casts no shadow: the shadow is the popout's at its full height above the
    // desktop, so round a bump only kShadowBumpPx tall it stands off from it as a band of its own.
    emergeShadow(f.box.h >= kShadowBumpPx);
    auto node = [&](const emerge::Rect &r) { return ms_frect{(r.x - nx) / z, (r.y - ny) / z, r.w / z, r.h / z}; };
    const std::vector<emerge::Piece> outline = edge_.toScreen(f.outline);
    ms_outline_piece pieces[MS_OUTLINE_PIECES_MAX];
    const uint32_t n = emerge::pieces(outline, {nx, ny}, z, pieces, MS_OUTLINE_PIECES_MAX);

    // The box (the body; its corners and the bar's strip over the fillets as its outline: the
    // shadow's shape, and what the core draws the sheet over).
    ms_freveal rv{};
    rv.box = node(edge_.toScreen(f.box));
    rv.curve = MS_CURVE_INSTANT;
    if (spec_.fill[3] > 0.f) std::copy(spec_.fill, spec_.fill + 4, rv.fill);
    ms_foutline o{};
    edge_.cornersToScreen(f.corners, o.corners);
    float round = 0.f;
    for (float &c : o.corners) c /= z, round = std::max(round, c);
    rv.radius = round;
    const float lo = std::min(f.fillet[0].ta.x, f.fillet[1].ta.x), hi = std::max(f.fillet[0].ta.x, f.fillet[1].ta.x);
    const float strip = std::min(barModel_.h, std::max(f.fillet[0].f, f.fillet[1].f) + 2.f);
    o.join = node(edge_.toScreen(emerge::Rect{lo - 1.f, -strip, hi - lo + 2.f, strip}));
    o.fillet = std::max(f.fillet[0].f, f.fillet[1].f) / z;
    o.flags = MS_OUTLINE_JOIN | MS_OUTLINE_CUT;
    host_.itemRevealF(canvas_, &rv, &o);
    if (n == 0) {
        // More pieces than the core takes (it shouldn't): the box and its fillets, as before.
        host_.nodeEdgeOutline(canvas_, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
        barClear();
        return;
    }
    const emerge::Rect bound = edge_.toScreen(f.bound);
    const ms_fshape cut{node(edge_.toScreen(barModel_)), spec_.attach.radius / z, 0};
    host_.nodeEdgeOutline(canvas_, pieces, n, &cut, node(bound), kContentGap / z, MS_EDGE_COVER);
    // The bar: the same outline, in its node's px, as its edge.
    const Attach &a = spec_.attach;
    ms_outline_piece barPieces[MS_OUTLINE_PIECES_MAX];
    const uint32_t nb = emerge::pieces(outline, {a.nodeX, a.nodeY}, 1.f, barPieces, MS_OUTLINE_PIECES_MAX);
    const ms_frect bb{bound.x - a.nodeX, bound.y - a.nodeY, bound.w, bound.h};
    host_.nodeEdgeOutline(a.node, barPieces, nb, nullptr, bb, 0.f, 0);
    barOwners()[a.node] = this;
}

void Sheet::emergeShadow(bool on) {
    if (shadowOff_ == !on) return;
    shadowOff_ = !on;
    host_.nodeSet(canvas_, Node().shadow(on).instant());
}

// Nothing out: an empty box on the bar's line, no fill, the bar its own shape.
void Sheet::emergePark() {
    emergeShadow(true);  // (its own again for whatever shows it next)
    const ms_rect &pn = spec_.panel;
    const emerge::V2 pv = edge_.toScreen(emerge::V2{bubble_.dropCentre(), 0.f});
    ms_freveal rv{};
    rv.box = {pv.x - float(pn.x), pv.y - float(pn.y), 0.f, 0.f};
    rv.curve = MS_CURVE_INSTANT;
    host_.itemRevealF(canvas_, &rv, nullptr);
    host_.nodeEdgeOutline(canvas_, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
    barClear();
}

// The bar's own shape again, if this sheet's outline is the one it carries.
void Sheet::barClear() {
    const ms_handle node = spec_.attach.node;
    if (!node) return;
    auto &owners = barOwners();
    auto it = owners.find(node);
    if (it == owners.end() || it->second != this) return;
    owners.erase(it);
    host_.nodeEdgeOutline(node, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
}

// ---- breaking out -------------------------------------------------------------------------------

bool breaksOut(const Host &host, const Spec &spec) {
    if (!spec.detached || !spec.attach.node || spec.attach.w <= 0 || spec.attach.h <= 0) return false;
    if (spec.origin.w <= 0 || spec.origin.h <= 0 || !host.canEdgeOutline() || (spec.item && !host.canItemEdgeOutline())) return false;
    // The card must be off the bar on one side of it (the side it breaks out toward).
    const Attach &a = spec.attach;
    const ms_rect &pn = spec.panel;
    return pn.y >= a.y + a.h - 1 || pn.y + pn.h <= a.y + 1 || pn.x >= a.x + a.w - 1 || pn.x + pn.w <= a.x + 1;
}

bool Sheet::breaking() const { return canvas_ && breaksOut(host_, spec_); }

// The canvas's declared outline: a node's, or a window's item's.
void Sheet::edgeOutline(const ms_outline_piece *pieces, uint32_t n, const ms_fshape *cut, const ms_frect &bound, float gap, uint32_t flags) {
    // (A window's in its rect's px, as the bar's is: its surface may not be that size yet.)
    if (spec_.item) host_.itemEdgeOutline(canvas_, pieces, n, cut, bound, gap, n ? flags | MS_EDGE_RECT_PX : flags);
    else host_.nodeEdgeOutline(canvas_, pieces, n, cut, bound, gap, flags);
}

// The model's frame: the side of the bar the card is on, the bar, the card at rest and the button.
bool Sheet::breakSetup() {
    const Attach &a = spec_.attach;
    const ms_rect &pn = spec_.panel;
    using emerge::Side;
    Side side;
    if (pn.y >= a.y + a.h - 1) side = Side::Down;
    else if (pn.y + pn.h <= a.y + 1) side = Side::Up;
    else if (pn.x >= a.x + a.w - 1) side = Side::Right;
    else if (pn.x + pn.w <= a.x + 1) side = Side::Left;
    else return false;
    emerge::Rect bar{a.x, a.y, a.w, a.h};
    const float line = side == Side::Down ? bar.b() : side == Side::Up ? bar.y : side == Side::Left ? bar.x : bar.r();
    edge_ = {side, line};
    barModel_ = edge_.toModel(bar);
    const emerge::Rect real = barModel_;
    if (a.radius <= 0) {
        barModel_.x -= kStripReach, barModel_.w += 2 * kStripReach;
        barModel_.y -= kStripReach, barModel_.h += kStripReach;
    }
    brk_.setBar(barModel_, std::max(0.f, a.radius), real);
    brk_.p.radius = spec_.radius;
    brk_.p.straightIn = spec_.straightIn ? kStraightInS : 0.f;
    shadowShare_ = -1.f;
    const ms_frect to = toBoxF();
    const emerge::Rect card = edge_.toModel(emerge::Rect{pn.x + to.x, pn.y + to.y, to.w, to.h});
    const emerge::Rect o = edge_.toModel(emerge::Rect{float(spec_.origin.x), float(spec_.origin.y), float(spec_.origin.w), float(spec_.origin.h)});
    const ms_rect &sc = spec_.screen;
    brk_.setScreen(sc.w > 0 && sc.h > 0 ? edge_.toModel(emerge::Rect{float(sc.x), float(sc.y), float(sc.w), float(sc.h)}) : emerge::Rect{});
    brk_.configure(card, o.x + o.w * 0.5f);
    return true;
}

// One frame of it: the card's node (moved with the body while it closes: its picture rides in
// it), the box (the body) and the join over the neck or the stub and the tail, the outline for the
// card (its cover, less the bar) and for the bar (its edge).
void Sheet::breakApply() {
    const ms_rect &pn = spec_.panel;
    const emerge::Field f = brk_.field();
    float nx, ny, z = 1.f;
    // (A node zooms only where the core keeps its reveal in its own px: node_reveal_size.)
    if (spec_.inPlace && (spec_.item || zooms_)) {
        // Where it is, zoomed about the button's centre with the drop's growth.
        z = kTileZoom + (1.f - kTileZoom) * brk_.size();
        const float px = float(spec_.origin.x) + float(spec_.origin.w) * 0.5f, py = float(spec_.origin.y) + float(spec_.origin.h) * 0.5f;
        nx = px + (float(pn.x) - px) * z, ny = py + (float(pn.y) - py) * z;
    } else {
        // A card's picture rides in the body closing; a window rides in it both ways.
        const emerge::V2 sh = spec_.item ? brk_.rideShift() : brk_.contentShift();
        const emerge::V2 s0 = edge_.toScreen(emerge::V2{0.f, 0.f}), s1 = edge_.toScreen(sh);
        nx = float(pn.x) + (s1.x - s0.x), ny = float(pn.y) + (s1.y - s0.y);
    }
    const float iw = float(pn.w) * z, ih = float(pn.h) * z;
    // Screen px to the canvas's own: an item's are its rect's (MS_EDGE_RECT_PX), a node's its size
    // unzoomed.
    const float k = spec_.item ? 1.f : z;
    if (!spec_.item) {
        rode_ = ride();
        host_.nodeSet(canvas_, Node().rectF(nx + rode_.x, ny + rode_.y, iw, ih).instant());
    } else {
        Item it;
        // Nothing of a window shows while the drop is still in the bar (its first frame comes
        // before any box: drawn whole, it would flash).
        it.rectF(nx, ny, iw, ih).opacity(f.hasBox ? 1.f : 0.f).instant();
        if (spec_.contentOpacity >= 0.f) {
            // Hidden while a drop (the bar's colour and the icon), in as it grows into the window.
            const float t = std::clamp((brk_.size() - 0.2f) / 0.4f, 0.f, 1.f);
            it.contentOpacity(spec_.contentOpacity * t * t * (3.f - 2.f * t));
        }
        host_.item(canvas_, it);
    }
    if (!f.hasBox) {
        // In the bar: nothing out, the bar its own shape.
        const emerge::V2 pv = edge_.toScreen(emerge::V2{f.box.x + f.box.w * 0.5f, 0.f});
        ms_freveal rv{};
        rv.box = {(pv.x - nx) / k, (pv.y - ny) / k, 0.f, 0.f};
        // (A window's within its rect: a box past it drags its surface along.)
        if (spec_.item) rv.box.x = std::clamp(rv.box.x, 0.f, iw), rv.box.y = std::clamp(rv.box.y, 0.f, ih);
        rv.curve = MS_CURVE_INSTANT;
        host_.itemRevealF(canvas_, &rv, nullptr);
        edgeOutline(nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
        barClear();
        breakIcon(nullptr, 0.f, 0.f);
        breakShadowZ(0.f);
        return;
    }
    breakIcon(&f, nx, ny);
    {
        // The shadow settles into the bar with the drop: none while fused (its fillets would hold
        // a dark pool against the bar's edge), whole once clear of it or a window again.
        auto ss = [](float t) { t = std::clamp(t, 0.f, 1.f); return t * t * (3.f - 2.f * t); };
        using Ph = emerge::Breakout::Phase;
        const bool fused = brk_.phase() == Ph::Pulling || brk_.phase() == Ph::Joining;
        const float gap = f.box.y - barModel_.b();
        breakShadowZ(fused ? 0.f : std::max(ss(gap / kDropShadowClearPx), ss((brk_.size() - 0.4f) / 0.4f)));
    }
    auto node = [&](const emerge::Rect &r) { return ms_frect{(r.x - nx) / k, (r.y - ny) / k, r.w / k, r.h / k}; };
    const std::vector<std::vector<emerge::Piece>> loops = emerge::loopsToScreen(edge_, f);
    ms_outline_piece pieces[MS_OUTLINE_PIECES_MAX];
    const uint32_t n = emerge::pieces(loops, {nx, ny}, k, pieces, MS_OUTLINE_PIECES_MAX);

    ms_freveal rv{};
    rv.box = node(edge_.toScreen(f.box));
    if (spec_.item) {
        // A window's box stays within its rect (its picture ends there; past it, a box would drag
        // the surface along, and its edge's glow would be left behind).
        const float x0 = std::max(rv.box.x, 0.f), y0 = std::max(rv.box.y, 0.f);
        const float x1 = std::min(rv.box.x + rv.box.w, iw), y1 = std::min(rv.box.y + rv.box.h, ih);
        rv.box = {x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
    }
    rv.curve = MS_CURVE_INSTANT;
    rv.radius = f.corners[0] / k;
    if (spec_.fill[3] > 0.f) std::copy(spec_.fill, spec_.fill + 4, rv.fill);
    ms_foutline o{};
    for (float &c : o.corners) c = f.corners[0] / k;
    if (!f.join.empty()) {
        // Drawn over the neck (or the stub and the tail) from inside the bar to the body's near edge;
        // the plain shape (the shadow's) cuts it away: the card's own, or the drop's with its neck.
        const float in = std::min(barModel_.h, brk_.p.neck + 2.f);
        const emerge::Rect j{f.join.x - 1.f, -in, f.join.w + 2.f, f.join.b() + in};
        o.join = node(edge_.toScreen(j));
        o.fillet = brk_.phase() == emerge::Breakout::Phase::Pulling || brk_.phase() == emerge::Breakout::Phase::Joining
                       ? std::max(f.fillet[0].f, f.fillet[1].f) / k : 0.f;
        o.flags = MS_OUTLINE_JOIN | MS_OUTLINE_CUT;
    }
    // A window riding in the drop passes over the bar: its glass's picture mustn't count as hiding
    // what is under its rect (the core takes an uncut shape's whole box as opaque; cut, nothing).
    if (spec_.item) o.flags |= MS_OUTLINE_CUT;
    host_.itemRevealF(canvas_, &rv, &o);
    if (n == 0) {
        edgeOutline(nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
        barClear();
        return;
    }
    const emerge::Rect bound = edge_.toScreen(f.bound.unite(f.bound2));
    const ms_fshape cut{node(edge_.toScreen(barModel_)), spec_.attach.radius / k, 0};
    // The content keeps clear of the edge; closing, it draws back from it as the body shrinks.
    const float gap = kContentGap + (1.f - brk_.contentAlpha()) * 0.5f * float(std::min(pn.w, pn.h));
    edgeOutline(pieces, n, &cut, node(bound), gap / k, MS_EDGE_COVER);
    const Attach &a = spec_.attach;
    ms_outline_piece barPieces[MS_OUTLINE_PIECES_MAX];
    const uint32_t nb = emerge::pieces(loops, {a.nodeX, a.nodeY}, 1.f, barPieces, MS_OUTLINE_PIECES_MAX);
    const ms_frect bb{bound.x - a.nodeX, bound.y - a.nodeY, bound.w, bound.h};
    host_.nodeEdgeOutline(a.node, barPieces, nb, nullptr, bb, 0.f, 0);
    barOwners()[a.node] = this;
}

// The drop's icon: on the body's centre, as big as fits in it (up to iconPx), there while it is a
// drop and gone by the time it is a third of the way to the card. Straight in, it goes on with
// the drop draining into the bar, from where the drop touched to the button's own icon, growing
// to its size, and stays there (the owner takes it away).
void Sheet::breakIcon(const emerge::Field *f, float, float) {
    if (!spec_.icon) return;
    const float max = spec_.iconPx > 0 ? spec_.iconPx : 24.f;
    const float j = spec_.straightIn && state_ == Closing ? brk_.drained() : -1.f;
    if (j >= 0.f) {
        const emerge::V2 c0 = edge_.toScreen(brk_.touchedAt());
        const float p0 = std::min(max, 1.24f * brk_.touchedHalf());
        const float cx = float(spec_.origin.x) + float(spec_.origin.w) * 0.5f, cy = float(spec_.origin.y) + float(spec_.origin.h) * 0.5f;
        const float x = c0.x + (cx - c0.x) * j, y = c0.y + (cy - c0.y) * j, px = p0 + (max - p0) * j;
        host_.nodeSet(spec_.icon, Node().rectF(x - px * 0.5f, y - px * 0.5f, px, px).opacity(1.f).instant());
        return;
    }
    if (!f) {
        host_.nodeSet(spec_.icon, Node().opacity(0.f).instant());
        return;
    }
    emerge::Rect b = edge_.toScreen(f->box);
    b.x += rode_.x, b.y += rode_.y;
    const float px = std::min(max, 0.62f * std::min(b.w, b.h));
    const float t = std::clamp((brk_.size() - 0.12f) / 0.22f, 0.f, 1.f);
    const float a = 1.f - t * t * (3.f - 2.f * t);
    host_.nodeSet(spec_.icon, Node().rectF(b.x + (b.w - px) * 0.5f, b.y + (b.h - px) * 0.5f, std::max(1.f, px), std::max(1.f, px))
                                  .opacity(a).instant());
}

void Sheet::breakShadowZ(float share) {
    if (spec_.shadowZ <= 0.f || !canvas_) return;
    share = std::round(std::clamp(share, 0.f, 1.f) * 64.f) / 64.f;
    if (share == shadowShare_) return;
    const bool own = share >= 1.f;
    shadowShare_ = share;
    const float z = spec_.shadowZ * share;
    if (spec_.item) {
        Item it;
        it.z(z).instant();
        if (own) it.reset(MS_ITEM_ORDER);
        else it.order(spec_.shadowZ);
        host_.item(canvas_, it);
    } else {
        host_.nodeSet(canvas_, Node().z(z).order(own ? std::numeric_limits<float>::quiet_NaN() : spec_.shadowZ).instant());
    }
}

// Landed: a plain card where it goes (the box the core keeps), no outlines, the bar its own.
void Sheet::breakRest() {
    breakShadowZ(1.f);
    breakIcon(nullptr, 0.f, 0.f);
    edgeOutline(nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
    barClear();
    place(1.f, true);
    zoom(1.f, true);
    if (!zooms_ && !spec_.item) host_.nodeSet(canvas_, Node().rect(spec_.panel.x, spec_.panel.y, spec_.panel.w, spec_.panel.h).instant());
    if (spec_.item) {
        Item it;
        it.rect(spec_.panel.x, spec_.panel.y, spec_.panel.w, spec_.panel.h).opacity(1.f).instant();
        if (spec_.contentOpacity >= 0.f) it.contentOpacity(spec_.contentOpacity);
        host_.item(canvas_, it);
    }
}

bool Sheet::breakFrame(uint64_t nowUs) {
    const float dt = lastUs_ ? std::clamp(float(nowUs - lastUs_) * 1e-6f, 0.f, 0.05f) : 1.f / 60.f;
    lastUs_ = nowUs;
    brk_.step(dt / std::max(0.1f, spec_.pace));
    using Ph = emerge::Breakout::Phase;
    if (brk_.phase() == Ph::Landed) {
        lastUs_ = 0;
        const emerge::V2 off = ride();
        if (!breakRested_ || off.x != rode_.x || off.y != rode_.y) breakRest(), breakRested_ = true;
        if (off.x != 0.f || off.y != 0.f) {
            host_.frameRequest();
            return false;
        }
        rides_ = false;
        if (state_ == Opening && !breakReported_) {
            breakReported_ = true;
            openLanded_ = true;
            return true;
        }
        return false;
    }
    breakRested_ = false;
    breakApply();
    if (brk_.phase() == Ph::Hidden) {
        lastUs_ = 0;
        if (state_ == Closing && !breakReported_) {
            breakReported_ = true;
            return true;  // shut
        }
        return false;
    }
    host_.frameRequest();
    return false;
}

bool Sheet::frame(uint64_t nowUs) {
    if (shutUnseen_) {
        shutUnseen_ = false;
        return state_ == Closing;
    }
    if (waiting_) return false;
    if (water_ && state_ != Idle && canvas_) {
        if (waterReported_) return false;
        const int st = water() ? water()->state(canvas_) : -1;
        const bool rest = state_ == Opening ? (st == 1 || st < 0) : (st == 2 || st < 0);
        if (!rest) return false;
        waterReported_ = true;
        if (state_ == Opening) openLanded_ = true;
        return true;
    }
    if (break_ && state_ != Idle && canvas_) return breakFrame(nowUs);
    if (!emerge_ || state_ == Idle || !canvas_) return false;
    const float dt = lastUs_ ? std::clamp(float(nowUs - lastUs_) * 1e-6f, 0.f, 0.05f) : 1.f / 60.f;
    lastUs_ = nowUs;
    bubble_.step(dt);
    boxH_.step(dt, 300.f, 1.f);
    emergeApply();
    const bool riding = state_ == Opening && (rode_.x != 0.f || rode_.y != 0.f);
    if (bubble_.moving() || !boxH_.atRest() || riding) {
        host_.frameRequest();
        return false;
    }
    lastUs_ = 0;
    rides_ = false;
    if (state_ == Opening) {
        if (openLanded_) return false;
        openLanded_ = true;
        return true;
    }
    return true;  // shut
}

double slowdown() {
    static const double slow = [] {
        const char *v = std::getenv("STILLWATER_SHEET_SLOW");
        const double k = v ? std::atof(v) : 1.0;
        return k >= 1.0 ? k : 1.0;
    }();
    return slow;
}

std::vector<ms_handle> frameAll(uint64_t nowUs) {
    const double slow = slowdown();
    if (slow > 1.0) {
        static uint64_t first = nowUs;
        nowUs = first + uint64_t(double(nowUs - first) / slow);
    }
    if (Water *w = water()) w->step(nowUs);
    const auto due = [](const Sheet *s) { return s->waiting_ && !gated(s->launch_.key, s->waiting_, s->host_.timeMs()); };
    if (std::any_of(sheets().begin(), sheets().end(), due)) {
        gateReady();
        const std::vector<Sheet *> now = sheets();
        for (Sheet *s : now)
            if (due(s)) s->begin();
    }
    std::vector<ms_handle> rest;
    const std::vector<Sheet *> all = sheets();
    for (Sheet *s : all) {
        if (s->waiting_) s->host_.frameRequest();
        if (s->frame(nowUs)) rest.push_back(s->canvas_);
    }
    return rest;
}

ms_rect Sheet::toBox() const {
    const float h = spec_.boxH > 0 ? spec_.boxH : float(spec_.panel.h);
    // Over the bottom bar the box stands on the canvas's bottom (the bar's edge): a new height
    // springs its top edge, as the top bar's drop springs its bottom.
    if (!spec_.detached && spec_.edge == kEdgeBottom) return {0, spec_.panel.h - int32_t(std::ceil(h)), spec_.panel.w, int32_t(std::ceil(h))};
    return {0, 0, spec_.panel.w, int32_t(std::ceil(h))};
}

ms_frect Sheet::toBoxF() const {
    const float h = spec_.boxH > 0 ? spec_.boxH : float(spec_.panel.h);
    // Standing on the bottom bar's edge exactly, its top where the height has it.
    if (!spec_.detached && spec_.edge == kEdgeBottom) return {0.f, float(spec_.panel.h) - h, float(spec_.panel.w), h};
    return {0.f, 0.f, float(spec_.panel.w), h};
}

// Where the box is shut: the button's width at the strip's edge, no height
// (a drop); a detached card's: its button's rect.
ms_rect Sheet::fromBox() const {
    if (!spec_.detached && spec_.edge != kEdgeNone) {
        // Out of the sidebar's bar: the button's extent along the bar, nothing across it.
        const ms_rect to = toBox();
        const ms_rect &o = spec_.origin;
        if (spec_.edge == kEdgeBottom) {
            const bool has = o.w > 0;
            return {has ? o.x - spec_.panel.x : 0, to.y + to.h, has ? o.w : to.w, 0};
        }
        const bool has = o.h > 0;
        return {spec_.edge == kEdgeRight ? to.w : 0, has ? o.y - spec_.panel.y : 0, 0, has ? o.h : to.h};
    }
    if (!spec_.detached) {
        const bool has = spec_.origin.w > 0;
        return {has ? spec_.origin.x - spec_.panel.x : 0, 0, has ? spec_.origin.w : spec_.panel.w, 0};
    }
    if (spec_.origin.w > 0 && spec_.origin.h > 0)
        return {spec_.origin.x - spec_.panel.x, spec_.origin.y - spec_.panel.y, spec_.origin.w, spec_.origin.h};
    return {0, 0, spec_.panel.w, 0};
}

// The box at `progress` (0 the origin, 1 the panel), the way heroPlace puts it.
void Sheet::place(float progress, bool instant) {
    if (!canvas_ || !host_.canRevealOutline()) return;
    const ms_frect to = toBoxF();
    const ms_frect r = lerpBoxF(from_, to, progress);
    const float k = fromRound_ + (1.f - fromRound_) * progress;
    ms_freveal rv{};
    rv.box = r;
    rv.curve = instant ? MS_CURVE_INSTANT : MS_CURVE_HERO;
    // The sheet's tint over the whole outline, fillets included; none parked
    // (closed, no height): a sheet of nothing would still draw its edge along the strip.
    const bool parked = instant && r.h <= 0.f;
    if (spec_.fill[3] > 0.f && !parked) std::copy(spec_.fill, spec_.fill + 4, rv.fill);
    ms_foutline o{};
    if (spec_.detached) {
        // From the button's corners to the panel's: the same value for the sidebar's islands, so
        // the card keeps its rounding the whole way, the island morphing into the popout.
        const float from = spec_.originRadius >= 0 ? spec_.originRadius : spec_.radius;
        const float round = from + (spec_.radius - from) * progress;
        rv.radius = round;
        for (float &c : o.corners) c = round;
        host_.itemRevealF(canvas_, &rv, &o);
        host_.nodeFusedEdges(canvas_, nullptr, 0);  // a card: an edge all round
        return;
    }
    if (spec_.edge != kEdgeNone) {
        // Square at the bar's inner edge; the far corners and the fillets grow with the sheet, the
        // bar (a cut join beside the box) lending them.
        const float round = spec_.radius * k;
        rv.radius = round;
        o.fillet = round;
        o.flags = MS_OUTLINE_JOIN | MS_OUTLINE_CUT;
        const float reach = std::ceil(spec_.radius) + 2.f, strip = std::ceil(spec_.strip);
        if (spec_.edge == kEdgeBottom) {
            o.corners[0] = o.corners[1] = round;
            const float x0 = std::min(float(from_.x), to.x) - reach, x1 = std::max(float(from_.x + from_.w), to.x + to.w) + reach;
            o.join = {x0, to.y + to.h, x1 - x0, strip};
        } else {
            const float y0 = std::min(float(from_.y), to.y) - reach, y1 = std::max(float(from_.y + from_.h), to.y + to.h) + reach;
            if (spec_.edge == kEdgeRight) {
                o.corners[0] = o.corners[3] = round;
                o.join = {to.x + to.w, y0, strip, y1 - y0};
            } else {
                o.corners[1] = o.corners[2] = round;
                o.join = {to.x - strip, y0, strip, y1 - y0};
            }
        }
        host_.itemRevealF(canvas_, &rv, &o);
        fuseFoot(spec_.edge == kEdgeBottom ? MS_SIDE_BOTTOM : spec_.edge == kEdgeRight ? MS_SIDE_RIGHT : MS_SIDE_LEFT, round);
        return;
    }
    // Square at the strip; the bottom corners and the fillets grow with the sheet.
    const float round = spec_.radius * k;
    rv.radius = round;
    o.corners[2] = o.corners[3] = round;
    o.fillet = round;
    o.flags = MS_OUTLINE_JOIN | MS_OUTLINE_CUT;
    // The strip over the sheet's width and its fillets' reach.
    const float reach = std::ceil(spec_.radius) + 2.f;
    const float x0 = std::min(float(from_.x), to.x) - reach;
    const float x1 = std::max(float(from_.x + from_.w), to.x + to.w) + reach;
    const float strip = std::ceil(spec_.strip);
    o.join = {x0, -strip, x1 - x0, strip};
    host_.itemRevealF(canvas_, &rv, &o);
    fuseFoot(MS_SIDE_TOP, round);
}

// The sheet's foot is not an edge: the bar it drops out of carries on past it, the whole way
// along (the core joins the two through the fillets; the bar reports nothing for it, the core
// gives it the reverse of this). The lens bends round the fillets, never across the foot.
void Sheet::fuseFoot(uint32_t side, float fillet) {
    const ms_fused_span foot{side, -1.0e5f, 1.0e5f, fillet};
    host_.nodeFusedEdges(canvas_, &foot, 1);
}

// The zoom under the reveal, as a window spawns: the node's rect from 85% of the panel to all of
// it about the point the sheet grows from, on the same spring as the box. The core keeps the box
// in the texture's own px (node_reveal_size), so box, shadow and content scale together and the
// texture, painted once, is never re-rasterized: text doesn't crawl.
void Sheet::zoom(float progress, bool instant) {
    if (!canvas_ || !zooms_) return;
    const ms_rect &p = spec_.panel;
    const ms_rect f = fromBox();
    // The pivot (panel-local): on the bar's edge under the button for a drop, so the sheet stays
    // fused to the bar; a card's button (clamped into the card).
    float px = f.x + f.w / 2.f, py = f.y + f.h / 2.f;
    if (!spec_.detached) {
        if (spec_.edge == kEdgeRight) px = float(p.w);
        else if (spec_.edge == kEdgeLeft) px = 0.f;
        else if (spec_.edge == kEdgeBottom) py = float(p.h);
        else py = 0.f;  // the top bar's drop
    }
    px = std::clamp(px, 0.f, float(p.w));
    py = std::clamp(py, 0.f, float(p.h));
    const float z = 0.85f + 0.15f * std::clamp(progress, 0.f, 1.f);
    if (instant) rode_ = ride();
    const float x = p.x + px * (1.f - z) + (instant ? rode_.x : 0.f), y = p.y + py * (1.f - z) + (instant ? rode_.y : 0.f);
    Node n;
    n.rectF(x, y, std::max(1.f, p.w * z), std::max(1.f, p.h * z));
    if (instant) n.instant();
    else n.curve(MS_CURVE_HERO, true);  // the box's spring (reveals ride the firm hero curve)
    host_.nodeSet(canvas_, n);
}

void setWater(Water *w) { waterSlot() = w; }

// The node as it rests (its box: fill, corners, rim and glass), whether it shows yet or not.
void Sheet::waterRest() {
    if (!canvas_) return;
    host_.nodeRevealSize(canvas_, 0.f, 0.f);
    host_.nodeEdgeOutline(canvas_, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
    zooms_ = false;
    from_ = toBox();
    fromRound_ = 1.f;
    place(1.f, true);
}
Water *water() { return waterSlot(); }

// Beside the islands: up in place out of water (shell_ui/bar/water.hpp), the node at its rest from the start.
bool Sheet::waterStart(bool open) {
    Water *w = water();
    if (!spec_.water.on || !w || !canvas_) return false;
    if (!w->run(canvas_, spec_, open)) return false;
    waterRest();
    water_ = true;
    waterReported_ = false;
    return true;
}

bool Sheet::open(ms_handle canvas, const Spec &spec, const Launch &launch) {
    if (!canvas || !host_.canRevealOutline()) return false;
    const bool fresh = state_ == Idle || canvas != canvas_ || shutUnseen_;
    shutUnseen_ = false;
    canvas_ = canvas;
    const ms_rect prevOrigin = spec_.origin;
    spec_ = spec;
    const float prevRadius = spec_.originRadius;
    if (launch.hasOrigin) {
        spec_.origin = launch.origin;
        spec_.originRadius = launch.originRadius >= 0 ? launch.originRadius : spec_.radius;
    } else if (spec.origin.w <= 0 && state_ != Idle) {
        spec_.origin = prevOrigin;
        spec_.originRadius = prevRadius;
    }
    from_ = fromBox();
    fromRound_ = 0.f;
    if (fresh && launch.hasTaken) {
        // Another sheet's shape, where it had got to: this one starts there.
        from_ = {launch.taken.box.x - spec_.panel.x, launch.taken.box.y - spec_.panel.y, launch.taken.box.w, launch.taken.box.h};
        fromRound_ = launch.taken.k;
    }
    state_ = Opening;
    openLanded_ = false;
    progress_ = 1.f;
    scrubbing_ = false;
    if (!waiting_ && canRide()) rides_ = true, rideTill_ = host_.timeMs() + uint64_t(1500 * slowdown());
    if (waiting_ || (!rides_ && fresh && !launch.hasTaken && gated(launch.key, host_.timeMs(), host_.timeMs()))) {
        if (!waiting_) waiting_ = std::max<uint64_t>(1, host_.timeMs());
        launch_ = launch;
        emerge_ = break_ = water_ = false;
        park();
        host_.frameRequest();
        return true;
    }
    if (spec_.water.on) {
        if (waterStart(true)) {
            host_.frameRequest();
            return true;
        }
        spec_.water.on = false;  // (no GPU here: the card morphs out of its button as before)
    }
    if (water_) water()->stop(canvas_), water_ = false;
    zooms_ = host_.canNodeRevealSize();
    host_.nodeRevealSize(canvas_, float(spec_.panel.w), float(spec_.panel.h));
    if (spec_.island && !emerging()) spec_.detached = true, spec_.edge = kEdgeNone;  // an older core
    if (spec_.detached && fresh) {
        const Attach &a = spec_.attach;
        host_.debug("hero: card " + std::to_string(spec_.panel.x) + "," + std::to_string(spec_.panel.y) + " attach " +
                    std::to_string(a.node) + " " + std::to_string(int(a.x)) + "," + std::to_string(int(a.y)) + " " + std::to_string(int(a.w)) + "x" +
                    std::to_string(int(a.h)) + " origin " + std::to_string(spec_.origin.w) + "x" + std::to_string(spec_.origin.h) +
                    (breaking() ? " breaks out" : " morphs"));
    }
    if (breaking() && breakSetup()) {
        // Out of the bar as a drop (or on from where a closing run had got to).
        if (fresh || !break_) brk_.hold(false);
        break_ = true;
        breakRested_ = breakReported_ = false;
        brk_.open(true);
        host_.nodeFusedEdges(canvas_, nullptr, 0);
        breakApply();
        lastUs_ = 0;
        host_.frameRequest();
        return true;
    }
    if (break_) barClear(), break_ = false;
    const bool was = emerge_;
    emerge_ = emerging();
    if (emerge_) {
        emergeSetup();
        const float h = spec_.boxH > 0 ? spec_.boxH : float(spec_.panel.h);
        if (fresh || !was) {
            // From nothing out (or from where the sheet taken over had got to).
            bubble_.hold(fresh && launch.hasTaken ? std::clamp(launch.taken.k, 0.f, 1.f) : 0.f, true);
            boxH_ = {h, 0.f, h};
        }
        boxH_.target = h;
        bubble_.open(true);
        host_.nodeFusedEdges(canvas_, nullptr, 0);
        emergeApply();
        lastUs_ = 0;
        host_.frameRequest();
        return true;
    }
    if (fresh) place(0.f, true), zoom(0.f, true);
    place(1.f, false);
    zoom(1.f, false);
    return true;
}

void Sheet::close() {
    if (state_ != Opening) return;
    state_ = Closing;
    progress_ = 0.f;
    scrubbing_ = false;
    closeAt_ = int64_t(host_.timeMs());
    if (waiting_) {  // never seen: shut with the next frame
        waiting_ = 0;
        shutUnseen_ = true;
        host_.frameRequest();
        return;
    }
    if (water_) {
        // Back under: the clock run back (no stage any more: shut at once, frame() tells it).
        if (water()) water()->run(canvas_, spec_, false);
        waterReported_ = false;
        host_.frameRequest();
        return;
    }
    if (break_ && breakSetup()) {
        breakRested_ = breakReported_ = false;
        brk_.open(false);
        breakApply();
        lastUs_ = 0;
        host_.frameRequest();
        return;
    }
    if (emerge_) {
        bubble_.open(false);
        lastUs_ = 0;
        host_.frameRequest();
        return;
    }
    // Back into the edge: the shut box is the origin's again, not the shape it took over.
    from_ = fromBox();
    fromRound_ = 0.f;
    place(0.f, false);
    zoom(0.f, false);
}

void Sheet::retarget(const ms_rect &origin) {
    if (!break_ || state_ != Closing || origin.w <= 0 || origin.h <= 0) return;
    spec_.origin = origin;
    const emerge::Rect o = edge_.toModel(emerge::Rect{float(origin.x), float(origin.y), float(origin.w), float(origin.h)});
    brk_.reaim(o.x + o.w * 0.5f);
}

bool Sheet::breakClose(ms_handle canvas, const Spec &spec) {
    if (waiting_ && canvas == canvas_) {
        close();
        return true;
    }
    if (spec.water.on) {
        // Beside the islands: back under the water where it is (the run in flight turns round).
        if (state_ != Idle && water_ && canvas == canvas_) {
            close();
            return state_ == Closing;
        }
        if (!water()) return false;
        const ms_rect origin = spec.origin.w > 0 ? spec.origin : spec_.origin;
        canvas_ = canvas;
        spec_ = spec;
        spec_.origin = origin;
        // Its owner let the sheet go at rest (hero::release): the box's fill went with it, so the
        // card goes under as it shows now, without one.
        spec_.fill[3] = 0.f;
        state_ = Opening;
        openLanded_ = true;
        emerge_ = break_ = false;
        if (!waterStart(false)) {
            state_ = Idle;
            return false;
        }
        close();
        return true;
    }
    if (state_ != Idle && break_ && canvas == canvas_) {
        close();
        return state_ == Closing;
    }
    rides_ = false;
    const ms_rect origin = spec.origin.w > 0 ? spec.origin : spec_.origin;
    const float originRadius = spec.origin.w > 0 ? spec.originRadius : spec_.originRadius;
    canvas_ = canvas;
    spec_ = spec;
    spec_.origin = origin;
    spec_.originRadius = originRadius;
    zooms_ = host_.canNodeRevealSize();
    host_.nodeRevealSize(canvas_, float(spec_.panel.w), float(spec_.panel.h));
    if (!breaking() || !breakSetup()) {
        if (zooms_) host_.nodeRevealSize(canvas_, 0.f, 0.f);
        state_ = Idle;
        return false;
    }
    // Landed where it is, then back in.
    state_ = Opening;
    openLanded_ = true;
    emerge_ = false;
    break_ = true;
    brk_.hold(true);
    breakRested_ = true;
    breakReported_ = true;
    host_.nodeFusedEdges(canvas_, nullptr, 0);
    close();
    return true;
}

void Sheet::scrub(float progress) {
    if (state_ != Opening || water_) return;
    if (waiting_) begin();
    if (water_) return;
    progress_ = std::clamp(progress, 0.f, 1.f);
    scrubbing_ = true;
    if (break_) {
        // (Not along the run: a gesture holds it out or in.)
        brk_.hold(progress_ > 0.5f);
        breakRested_ = false;
        if (progress_ > 0.5f) breakRest(), breakRested_ = true;
        else breakApply();
        return;
    }
    if (emerge_) {
        bubble_.hold(progress_, true);
        emergeApply();
        return;
    }
    place(progress_, true);
    zoom(progress_, true);
}

void Sheet::settleOpen() {
    if (state_ == Opening && !waiting_) {
        progress_ = 1.f;
        scrubbing_ = false;
        if (water_) {
            if (water()) water()->run(canvas_, spec_, true);
            return;
        }
        if (break_) {
            breakReported_ = false;
            brk_.open(true);
            lastUs_ = 0;
            host_.frameRequest();
            return;
        }
        if (emerge_) {
            bubble_.open(true);
            lastUs_ = 0;
            host_.frameRequest();
            return;
        }
        place(1.f, false);
        zoom(1.f, false);
    }
}

void Sheet::setBoxHeight(float h) {
    if (state_ != Opening) return;
    spec_.boxH = h;
    if (waiting_) return;
    if (water_) {
        place(1.f, false);  // (a new height springs, as it did)
        if (water()) water()->update(canvas_, spec_);
        return;
    }
    if (break_) {
        breakSetup();
        if (breakRested_) place(1.f, false);
        else host_.frameRequest();
        return;
    }
    if (emerge_) {
        boxH_.target = h > 0 ? h : float(spec_.panel.h);
        host_.frameRequest();
        return;
    }
    place(1.f, false);
}

void Sheet::setFill(const float fill[4]) {
    std::copy(fill, fill + 4, spec_.fill);
    if (waiting_ || shutUnseen_) return;
    if (water_) {
        waterRest();
        if (water()) water()->update(canvas_, spec_);
        return;
    }
    if (break_ && state_ != Idle) {
        if (breakRested_) place(1.f, true);
        else breakApply();
        return;
    }
    if (emerge_ && state_ != Idle) emergeApply();
    else if (state_ == Opening) place(1.f, false);
    else if (state_ == Closing) place(0.f, false);
}

void Sheet::replace(ms_handle canvas, const Spec &spec) {
    if (state_ != Opening) return;
    const ms_handle prevCanvas = canvas_;
    canvas_ = canvas;
    const ms_rect origin = spec_.origin;
    const float originRadius = spec_.originRadius;
    const float boxH = spec_.boxH;
    spec_ = spec;
    spec_.origin = origin;
    spec_.originRadius = originRadius;
    if (boxH > 0) spec_.boxH = boxH;
    if (waiting_) return park();
    if (water_) {
        // Laid out anew: the run goes on at the new card (a new canvas: shown as it is).
        if (water() && spec_.water.on && canvas == prevCanvas) water()->update(canvas_, spec_), waterRest();
        else if (water()) water()->stop(prevCanvas), water_ = false;
        if (water_) return;
    }
    from_ = fromBox();
    fromRound_ = 0.f;
    zooms_ = host_.canNodeRevealSize();
    host_.nodeRevealSize(canvas_, float(spec_.panel.w), float(spec_.panel.h));
    if (spec_.island && !emerging()) spec_.detached = true, spec_.edge = kEdgeNone;
    if (break_ && breaking() && breakSetup()) {
        if (breakRested_) place(1.f, true), zoom(1.f, true);
        else breakApply();
        return;
    }
    if (break_) barClear(), break_ = false;
    if (emerging()) {
        if (!emerge_) bubble_.hold(1.f, true);
        emerge_ = true;
        emergeSetup();
        const float h = boxH > 0 ? boxH : float(spec_.panel.h);
        boxH_ = {h, 0.f, h};
        emergeApply();
        return;
    }
    if (emerge_) barClear(), emerge_ = false;
    place(1.f, true);
    zoom(1.f, true);
}

void Sheet::adopt(ms_handle canvas, const Spec &spec) {
    waiting_ = 0;
    canvas_ = canvas;
    spec_ = spec;
    from_ = fromBox();
    fromRound_ = 0.f;
    state_ = Opening;
    openLanded_ = true;
    if (spec_.water.on && water()) {
        // At rest, a plain card; it goes back under the water when it closes.
        water_ = true;
        waterReported_ = true;
        waterRest();
        return;
    }
    zooms_ = host_.canNodeRevealSize();
    host_.nodeRevealSize(canvas_, float(spec_.panel.w), float(spec_.panel.h));
    if (spec_.island && !emerging()) spec_.detached = true, spec_.edge = kEdgeNone;
    // A card kept open over a reload: at rest (a plain card); it breaks back in when it closes.
    break_ = breaking() && breakSetup();
    if (break_) {
        brk_.hold(true);
        breakRested_ = breakReported_ = true;
        emerge_ = false;
        place(1.f, true);
        zoom(1.f, true);
        return;
    }
    emerge_ = emerging();
    if (emerge_) {
        emergeSetup();
        bubble_.hold(1.f, true);
        const float h = spec_.boxH > 0 ? spec_.boxH : float(spec_.panel.h);
        boxH_ = {h, 0.f, h};
        host_.nodeFusedEdges(canvas_, nullptr, 0);
        emergeApply();
        return;
    }
    place(1.f, true);
    zoom(1.f, true);
}

bool Sheet::shape(Taken &out) const {
    if (state_ != Closing || !openLanded_ || spec_.detached) return false;
    const int64_t t = int64_t(host_.timeMs()) - closeAt_;
    if (t > kTakeoverWindowMs) return false;
    if (emerge_) {
        // Where it is (the springs are here): how far out, the body on the screen.
        const emerge::Rect b = edge_.toScreen(bubble_.field().box);
        out.box = {int32_t(std::lround(b.x)), int32_t(std::lround(b.y)), int32_t(std::lround(b.w)), int32_t(std::lround(b.h))};
        out.k = std::clamp(bubble_.grow(), 0.f, 1.f);
        return true;
    }
    // Where the spring from 1 toward 0 has got to (the core's, as heroHoldForTakeover estimates it).
    const float ft = float(t);
    const float p = (1.f + ft / kHeroTauMs) * std::exp(-ft / kHeroTauMs);
    const ms_rect at = lerpBox(fromBox(), toBox(), p);
    out.box = {spec_.panel.x + at.x, spec_.panel.y + at.y, at.w, at.h};
    out.k = p;
    return true;
}

void release(const Host &host, ms_handle canvas) {
    if (!canvas) return;
    host.itemReveal(canvas, nullptr), host.nodeRevealSize(canvas, 0.f, 0.f);
    host.nodeEdgeOutline(canvas, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
}

float cardAlpha(const Theme &theme) { return theme.glass && theme.islands ? theme.cardOpacity : 1.f; }

uint32_t backdropMaterial(const std::vector<ms_rect> &windows, const ms_rect &box, bool gestureActive) {
    if (gestureActive) return MS_MATERIAL_LIVE;
    for (const ms_rect &r : windows)
        if (r.w > 0 && r.h > 0 && r.x < box.x + box.w && r.x + r.w > box.x && r.y < box.y + box.h && r.y + r.h > box.y) return MS_MATERIAL_LIVE;
    return MS_MATERIAL_DESKTOP;
}

uint32_t glassMaterial(const Theme &theme, const std::vector<ms_rect> &windows, const ms_rect &box, bool gestureActive) {
    if (cardAlpha(theme) >= 0.999f) return MS_MATERIAL_NONE;
    return backdropMaterial(windows, box, gestureActive);
}

bool Fly::start(const End &from, const End &to, float z) {
    stop();
    if (!host_.canView() || !from.canvas || !to.canvas) return false;
    from_ = host_.nodeCreate(MS_NODE_VIEW);
    to_ = host_.nodeCreate(MS_NODE_VIEW);
    if (!from_ || !to_) {
        stop();
        return false;
    }
    host_.nodeView(from_, from.canvas, from.crop);
    host_.nodeView(to_, to.canvas, to.crop);
    // Both start where the element is: the old one whole, the new one clear.
    auto place = [&](ms_handle n, const End &e, float opacity) {
        host_.nodeSet(n, Node().screen().rect(e.screen.x, e.screen.y, e.screen.w, e.screen.h).radius(e.radius).z(z).opacity(opacity).instant());
    };
    place(from_, from, 1.f);
    place(to_, to, 0.f);
    host_.nodeSet(to_, Node().rect(from.screen.x, from.screen.y, from.screen.w, from.screen.h).radius(from.radius).instant());
    // Then both fly to where it lands, crossfading.
    host_.nodeSet(from_, Node().rect(to.screen.x, to.screen.y, to.screen.w, to.screen.h).radius(to.radius).opacity(0.f).curve(MS_CURVE_HERO, true));
    host_.nodeSet(to_, Node().rect(to.screen.x, to.screen.y, to.screen.w, to.screen.h).radius(to.radius).opacity(1.f).curve(MS_CURVE_HERO, true));
    return true;
}

void Fly::stop() {
    for (ms_handle *n : {&from_, &to_})
        if (*n) host_.nodeDestroy(*n), *n = 0;
}

bool Fly::settled(ms_handle node) {
    if (!node || node != to_) return false;
    stop();
    return true;
}

}  // namespace stillwater::ui::hero
