#include "shell_ui/bar/water.hpp"

#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkImageFilters.h"
#include "include/effects/SkRuntimeEffect.h"

#include <cstdio>
#include <cstdlib>

namespace stillwater::ui::water {

float bezier(float t, float x1, float y1, float x2, float y2) {
    t = std::clamp(t, 0.0f, 1.0f);
    float lo = 0, hi = 1, s = t;
    for (int i = 0; i < 24; ++i) {
        s = (lo + hi) * 0.5f;
        const float x = 3 * (1 - s) * (1 - s) * s * x1 + 3 * (1 - s) * s * s * x2 + s * s * s;
        (x < t ? lo : hi) = s;
    }
    return 3 * (1 - s) * (1 - s) * s * y1 + 3 * (1 - s) * s * s * y2 + s * s * s;
}

void Reveal::place(Rect card, V2 origin) {
    card_ = card;
    origin_ = origin;
    const V2 c{card.x + card.w * 0.5f, card.y + card.h * 0.5f};
    const float len = std::hypot(c.x - origin.x, c.y - origin.y);
    dir_ = len > 1e-3f ? V2{(c.x - origin.x) / len, (c.y - origin.y) / len} : V2{0, 1};
    near_ = 1e9f, far_ = -1e9f;
    for (V2 q : {V2{card.x, card.y}, V2{card.r(), card.y}, V2{card.x, card.b()}, V2{card.r(), card.b()}}) {
        const float s = (q.x - origin.x) * dir_.x + (q.y - origin.y) * dir_.y;
        near_ = std::min(near_, s), far_ = std::max(far_, s);
    }
}

namespace {

// The lab's shader (tools/fusion-lab/main.cpp kRevealSkSL): the card's four blur levels, swept.
constexpr const char *kSkSL = R"(
uniform shader l0, l1, l2, l3;
uniform float2 org, dir, ctr, off;
uniform float front, clear, fade, band, residual, scale;
uniform float4 cardHalf;   // the card's half size, its corner radius, the haze
uniform half3 tint;        // the glass's tint (the water's colour)
uniform float2 line;       // the waterline: band, bend (0: none)
half4 main(float2 p) {
    float along = dot(p - org, dir);
    float d = front - along;
    float cov = smoothstep(0.0, fade, d);
    if (cov <= 0.0) return half4(0);
    float2 q = ctr + (p - ctr - off) / scale;
    float x = clear - along;
    if (line.y > 0.0) {
        float u = x / line.x;
        q -= dir * (line.y * u * exp(1.0 - u * u * 0.5) * 0.6 * step(0.0, u));
    }
    float w = residual * (1.0 - smoothstep(0.0, band, x));
    float k = 3.0 * w;
    half4 c;
    if (k <= 0.0) c = l0.eval(q);
    else if (k < 1.0) c = mix(l0.eval(q), l1.eval(q), k);
    else if (k < 2.0) c = mix(l1.eval(q), l2.eval(q), k - 1.0);
    else c = mix(l2.eval(q), l3.eval(q), k - 2.0);
    float2 e = abs(q - ctr) - cardHalf.xy + cardHalf.z;
    float sd = length(max(e, 0.0)) + min(max(e.x, e.y), 0.0) - cardHalf.z;
    float inCard = clamp(0.5 - sd, 0.0, 1.0);
    c.rgb = mix(c.rgb, tint * c.a, cardHalf.w * w * inCard);
    return c * cov;
}
)";

// STILLWATER_WATER_DEBUG: each run's start and rest in the plugin's debug log.
bool debugOn() {
    static const bool on = std::getenv("STILLWATER_WATER_DEBUG") != nullptr;
    return on;
}

// STILLWATER_WATER_HOLD=MS (tests): a landed run's overlay kept that long before the node shows,
// so the last frame can be held against the node's own.
constexpr uint64_t kHandUs = 50000, kHandMaxUs = 400000;
constexpr uint64_t kDrawWaitUs = 150000;  // a window coming up waits this long at most for its new size
constexpr uint32_t kSettleFrames = 8;     // after a new size (or a window's start), pictured anew each frame this long

uint64_t holdUs() {
    static const uint64_t us = [] {
        const char *v = std::getenv("STILLWATER_WATER_HOLD");
        return v ? uint64_t(std::max(0, std::atoi(v))) * 1000ull : 0ull;
    }();
    return us;
}

}  // namespace

Stage::Stage(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {
    auto r = SkRuntimeEffect::MakeForShader(SkString(kSkSL));
    if (!r.effect) host_.debug(std::string("water: shader: ") + r.errorText.c_str());
    fx_ = r.effect;
}

Stage::~Stage() {
    for (auto &r : runs_) {
        if (r->phase != RestShut) showReal(*r, true);
        overlayDown(*r);
    }
}

void Stage::configure(const Theme &theme, float glassSigma, const ms_shadow_params &shadow) {
    theme_ = theme;
    glassSigma_ = glassSigma;
    shadow_ = shadow;
}

namespace {
// The core's shadow of a thing at z over the desktop (crates/compositor/src/shadow.rs cast() and
// occlude(), drawn at sigma blur/2): logical px.
struct Cast {
    float dropSigma, dropY, dropAlpha, aoSigma, aoAlpha;
};
Cast castOver(const ms_shadow_params &p, float z) {
    const float dz = std::max(0.f, z);
    Cast c{};
    c.dropSigma = std::max(1.f, std::round(p.blur_per_z * dz)) * 0.5f;
    c.dropY = std::round(p.offset_per_z * dz);
    c.dropAlpha = p.alpha * std::clamp(dz / 0.25f, 0.f, 1.f);
    c.aoSigma = std::max(1.f, std::round(8.f + 12.f * dz)) * 0.5f;
    c.aoAlpha = p.ambient > 0.f ? p.ambient * std::exp(-dz / 0.6f) * std::clamp(dz / 0.05f, 0.f, 1.f) : 0.f;
    return c;
}
}  // namespace

// A let-go run fading off its node is found too: closing again turns it round.
Stage::Run *Stage::find(ms_handle canvas) {
    for (auto &r : runs_)
        if (r->canvas == canvas && (!r->orphan || r->phase == Fading)) return r.get();
    return nullptr;
}

const Stage::Run *Stage::find(ms_handle canvas) const {
    for (auto &r : runs_)
        if (r->canvas == canvas && !r->orphan) return r.get();
    return nullptr;
}

bool Stage::owns(ms_handle node) const {
    if (!node) return false;
    for (auto &r : runs_)
        if (r->overlay == node) return true;
    return false;
}

// The card (the box at rest), the overlay round it, the model in the overlay's px.
void Stage::layout(Run &r) {
    const hero::Spec &sp = r.spec;
    r.s = std::max(0.5f, sp.water.scale);
    const float s = r.s;
    const float boxH = sp.boxH > 0 ? sp.boxH : float(sp.panel.h);
    const Rect card{float(sp.panel.x), float(sp.panel.y), float(sp.panel.w), boxH};
    // The shadow as the core casts it: the overlay reaches past it.
    Params q = params_;
    const Cast sh = castOver(shadow_, sp.water.z);
    q.shadowReach = 3.f * std::max(sh.dropSigma, sh.aoSigma);
    q.shadowDrop = sh.dropY;
    const float m = std::ceil(reach(q));
    r.at = {int32_t(std::floor(card.x - m)), int32_t(std::floor(card.y - m)), int32_t(std::ceil(card.w + 2 * m)), int32_t(std::ceil(card.h + 2 * m))};
    r.tw = int32_t(std::lround(float(r.at.w) * s));
    r.th = int32_t(std::lround(float(r.at.h) * s));
    // The button it came from; none: the island's centre; neither: the card's own side toward the islands.
    V2 o{card.x + card.w * 0.5f, card.y + card.h * 0.5f};
    if (sp.origin.w > 0 && sp.origin.h > 0) o = {float(sp.origin.x) + float(sp.origin.w) * 0.5f, float(sp.origin.y) + float(sp.origin.h) * 0.5f};
    else if (sp.water.from[0] >= 0) o = {sp.water.from[0], sp.water.from[1]};
    else if (sp.water.clipSide == 1) o.x = card.r() + card.w;
    else if (sp.water.clipSide == 2) o.x = card.x - card.w;
    else o.y = card.y - card.h;
    auto px = [&](float x, float y) { return V2{(x - float(r.at.x)) * s, (y - float(r.at.y)) * s}; };
    const V2 c0 = px(card.x, card.y);
    const float t = r.rev.t();
    const bool open = r.rev.isOpen();
    r.rev.p = q.scaled(s);
    r.rev.place({c0.x, c0.y, card.w * s, card.h * s}, px(o.x, o.y));
    r.rev.scrub(t);
    r.rev.open(open);
    r.dirty = true;
}

void Stage::overlayUp(Run &r) {
    if (!r.overlay) r.overlay = host_.nodeCreate(MS_NODE_CANVAS);
    if (!r.overlay) return;
    const float z = r.spec.water.z;
    uint32_t mat = MS_MATERIAL_NONE;
    if (r.spec.water.material >= 0) mat = uint32_t(r.spec.water.material);
    else if (r.spec.water.glass && glassOf_) mat = glassOf_(r.spec.panel);
    // Its glass with the core's lens, ring and bloom (rim): faded with the card (glassStep). The
    // core's shadow too, cast by that box: lit as the node is (no shadow, the core would light its
    // ring as on the ground), the same at the hand-off.
    host_.nodeSet(r.overlay, Node().screen().rect(r.at.x, r.at.y, r.at.w, r.at.h).z(z).order(z + 0.01f).shadow(true)
                                 .rim(mat != MS_MATERIAL_NONE).material(mat).catchPointer(false).opacity(1.f).instant());
    host_.canvasSize(r.overlay, r.tw, r.th, false);
    host_.canvasBackdrop(r.overlay, ms_rect{0, 0, r.tw, r.th}, 0);
    glassStep(r);
    host_.canvasDamage(r.overlay);
}

// The overlay's glass: the core's own (cached, as the popout's at rest), in the card's box as it
// is now, faded in as the card comes up; none once the node is under the last frame.
void Stage::glassStep(Run &r) {
    if (!r.overlay) return;
    const Reveal &rv = r.rev;
    const Rect card = rv.card();
    const float s = r.s, k = rv.scale();
    const float cx = card.x + card.w * 0.5f + rv.offset().x, cy = card.y + card.h * 0.5f + rv.offset().y;
    // The card's box as drawn, cut where the card is whole behind the water's front, along the
    // front's main axis: no glass ahead of the card.
    float x0 = cx - card.w * k * 0.5f, x1 = cx + card.w * k * 0.5f, y0 = cy - card.h * k * 0.5f, y1 = cy + card.h * k * 0.5f;
    // The side the water cuts is no edge (no lens, ring or bloom along it): the card goes on there.
    uint32_t cutSide = 0;
    if (r.phase != Fading) {
        const V2 o = rv.origin(), d = rv.dir();
        const float f = rv.front() - rv.p.fade;
        if (std::fabs(d.x) >= std::fabs(d.y)) {
            const float cut = o.x + (f - (cy - o.y) * d.y) / d.x;
            if (d.x > 0 && cut < x1 - 0.5f) x1 = cut, cutSide = MS_SIDE_RIGHT;
            else if (d.x <= 0 && cut > x0 + 0.5f) x0 = cut, cutSide = MS_SIDE_LEFT;
        } else {
            const float cut = o.y + (f - (cx - o.x) * d.x) / d.y;
            if (d.y > 0 && cut < y1 - 0.5f) y1 = cut, cutSide = MS_SIDE_BOTTOM;
            else if (d.y <= 0 && cut > y0 + 0.5f) y0 = cut, cutSide = MS_SIDE_TOP;
        }
    }
    const float w = std::max(0.f, x1 - x0), h = std::max(0.f, y1 - y0);
    const ms_fshape sh{{x0 / s, y0 / s, w / s, h / s}, std::min(r.spec.radius * k, std::min(w, h) / s * 0.5f), 0};
    host_.nodeSet(r.overlay, Node().shapesF(&sh, 1).instant());
    if (cutSide != r.cutSide) {
        const ms_fused_span span{cutSide, -1.0e5f, 1.0e5f, 0.f};
        host_.nodeFusedEdges(r.overlay, &span, cutSide ? 1u : 0u);
        r.cutSide = cutSide;
    }
    host_.itemFxOpacity(r.overlay, rv.motion(), MS_CURVE_INSTANT);
}

void Stage::overlayDown(Run &r) {
    nodeFx(r, true);
    if (!r.overlay) return;
    gpu_.forget(r.overlay);
    host_.nodeDestroy(r.overlay);
    r.overlay = 0;
    r.cutSide = 0;
    for (auto &l : r.levels) l.reset();
    if (r.snap) host_.nodeDestroy(r.snap), r.snap = 0;
    if (r.src != Source::Canvas) r.pic = {};
}

// The node's own glass, rim and bloom: off while the overlay over it carries them (handing over).
void Stage::nodeFx(Run &r, bool on) {
    if (on == !r.fxOff) return;
    r.fxOff = !on;
    host_.itemFxOpacity(r.canvas, on ? -1.f : 0.f, MS_CURVE_INSTANT);
}

void Stage::showReal(Run &r, bool on) {
    if (r.src == Source::Item) host_.item(r.canvas, Item().opacity(on ? 1.f : 0.f).instant());
    else host_.nodeSet(r.canvas, Node().opacity(on ? 1.f : 0.f).instant());
}

const Stage::Tex *Stage::pictureOf(const Run &r) const {
    if (r.src != Source::Canvas) return r.pic.texture ? &r.pic : nullptr;
    auto it = textures_.find(r.canvas);
    return it != textures_.end() ? &it->second : nullptr;
}

void Stage::landed(Run &r, int state) {
    if (r.src != Source::Canvas) landed_.push_back({r.canvas, state});
}

std::vector<std::pair<ms_handle, int>> Stage::takeLanded() {
    std::vector<std::pair<ms_handle, int>> out;
    out.swap(landed_);
    return out;
}

bool Stage::run(ms_handle canvas, const hero::Spec &spec, bool open) {
    if (!canvas || !fx_ || !host_.canCanvasCompose() || !gpu_.ready()) return false;
    Run *r = find(canvas);
    if (!r) {
        runs_.push_back(std::make_unique<Run>());
        r = runs_.back().get();
        r->canvas = canvas;
        r->rev.scrub(open ? 0.f : 1.f);
    }
    // Its own node painted in place from now (its texture read here), hidden while the overlay draws it.
    kept_.insert(canvas);
    gpu_.keepInPlace(canvas);
    if (!textures_.count(canvas)) host_.canvasDamage(canvas);
    return start(r, canvas, spec, open);
}

// A window's picture is its own geometry at the output's scale (the core's node_snapshot): drawn at
// that size from the box's top-left (no larger than the box for a tiled window), as the core draws
// the window in its box. Stretched to the box it
// was bigger than the window whenever the client hadn't drawn at the box's size yet (a restore's).
static hero::Spec ownSize(const hero::Spec &spec, const ms_texture &t) {
    hero::Spec sp = spec;
    const float s = std::max(0.5f, spec.water.scale);
    sp.water.picW = float(t.width) / s;
    sp.water.picH = float(t.height) / s;
    // At rest the core draws a tiled window at min(its own size, its box) on each axis, the picture
    // scaled into that (Wm::window_screen_rect): one bigger than its tile (a minimum size) is squeezed.
    if (spec.water.picFit) {
        sp.water.picW = std::min(sp.water.picW, float(spec.panel.w));
        sp.water.picH = std::min(sp.water.picH, float(spec.panel.h));
    }
    return sp;
}

bool Stage::runItem(ms_handle surface, const hero::Spec &spec, bool open) {
    if (!surface || !fx_ || !host_.canCanvasCompose() || !gpu_.ready()) return false;
    Run *r = find(surface);
    const bool fresh = !r;
    if (fresh) {
        runs_.push_back(std::make_unique<Run>());
        r = runs_.back().get();
        r->canvas = surface;
        r->src = Source::Item;
        r->rev.scrub(open ? 0.f : 1.f);
    }
    // The window as it is now, in a node never shown (its texture sampled here).
    if (!r->snap) {
        r->snap = host_.nodeCreate(MS_NODE_SNAPSHOT);
        if (r->snap) host_.nodeSet(r->snap, Node().opacity(0.f).catchPointer(false).instant());
    }
    ms_texture t{};
    if (r->snap) host_.nodeSnapshot(r->snap, surface);
    if (!r->snap || !host_.nodeTexture(r->snap, t) || !t.texture) {
        if (fresh) {
            overlayDown(*r);
            if (r->snap) host_.nodeDestroy(r->snap);
            runs_.pop_back();
        }
        return false;
    }
    r->pic = {t.texture, t.format, t.width, t.height, ++serial_};
    // Coming up from its start: it waits a moment for the window to draw at its box's size.
    // (Only a picture well off its box: a terminal is a few px short of it for good.)
    {
        const float sc = std::max(0.5f, spec.water.scale);
        const float fw = float(t.width) / (float(spec.panel.w) * sc), fh = float(t.height) / (float(spec.panel.h) * sc);
        r->waiting = open && r->rev.t() <= 0.f && (std::abs(fw - 1.f) > 0.05f || std::abs(fh - 1.f) > 0.05f);
    }
    r->waitSince = 0;
    r->settle = open ? kSettleFrames : 0;  // (its picture now may be a stretched frame too)
    // (info, not debug: the one line that tells a picture's size from its box in a live session's log)
    host_.info("water: window picture " + std::to_string(t.width) + "x" + std::to_string(t.height) + " px, box " + std::to_string(spec.panel.w) + "x" +
                    std::to_string(spec.panel.h));
    return start(r, surface, ownSize(spec, t), open);
}

// A window in a run, pictured again: what the client has drawn since (a restored window redraws at
// its box's size a few frames in; the picture taken at the start is its old, smaller buffer). A new
// size makes new levels; the same size only swaps the texture (the old one is gone with the new
// snapshot), the levels kept.
void Stage::repicture(Run &r) {
    ms_texture t{};
    if (!r.snap) return;
    host_.nodeSnapshot(r.snap, r.canvas);
    if (!host_.nodeTexture(r.snap, t) || !t.texture) return;
    if (t.width == r.pic.w && t.height == r.pic.h) {
        r.pic.texture = t.texture, r.pic.format = t.format;
        // Settling after a new size: new levels too. A client's first frame at its new size can
        // be its old, smaller buffer stretched to it (the window magnified, 1/0.85 on a restore);
        // levels kept from that frame showed it for the whole flight.
        if (r.settle > 0) {
            --r.settle;
            r.pic.serial = ++serial_;
            r.dirty = true;
            if (r.overlay) host_.canvasDamage(r.overlay);
        }
        return;
    }
    r.settle = kSettleFrames;
    r.pic = {t.texture, t.format, t.width, t.height, ++serial_};
    const hero::Spec sp = ownSize(r.spec, t);
    r.spec.water.picW = sp.water.picW, r.spec.water.picH = sp.water.picH;
    r.dirty = true;
    if (r.overlay) host_.canvasDamage(r.overlay);
    host_.info("water: window drew anew, " + std::to_string(t.width) + "x" + std::to_string(t.height) + " px");
}

bool Stage::runSnapshot(ms_handle node, const hero::Spec &spec) {
    if (!node || !fx_ || !host_.canCanvasCompose() || !gpu_.ready()) return false;
    ms_texture t{};
    if (!host_.nodeTexture(node, t) || !t.texture) return false;
    Run *r = find(node);
    if (!r) {
        runs_.push_back(std::make_unique<Run>());
        r = runs_.back().get();
        r->canvas = node;
        r->src = Source::Snapshot;
        r->rev.scrub(1.f);
    }
    r->pic = {t.texture, t.format, t.width, t.height, ++serial_};
    return start(r, node, ownSize(spec, t), false);
}

bool Stage::start(Run *r, ms_handle key, const hero::Spec &spec, bool open) {
    if (r->phase == RestOpen || r->phase == Fading) r->rev.scrub(1.f);
    else if (r->phase == RestShut) r->rev.scrub(0.f);
    r->phase = Running;
    r->alpha = 1.f;
    r->orphan = false;
    r->spec = spec;
    layout(*r);
    r->rev.open(open);
    overlayUp(*r);
    showReal(*r, false);
    if (debugOn()) host_.debug("water: " + std::string(open ? "open " : "close ") + std::to_string(key) + " at t " + std::to_string(r->rev.t()));
    host_.frameRequest();
    return true;
}

void Stage::update(ms_handle canvas, const hero::Spec &spec) {
    Run *r = find(canvas);
    if (!r) return;
    const float pw = r->spec.water.picW, ph = r->spec.water.picH;
    r->spec = spec;
    if (r->src != Source::Canvas) r->spec.water.picW = pw, r->spec.water.picH = ph;  // (its picture's own size)
    if (r->phase != Running) return;  // (fading: the last frame as it was)
    layout(*r);
    overlayUp(*r);
}

int Stage::state(ms_handle canvas) const {
    const Run *r = find(canvas);
    if (!r) return -1;
    return r->phase == RestOpen || r->phase == Fading ? 1 : r->phase == RestShut ? 2 : 0;
}

void Stage::stop(ms_handle canvas) {
    for (auto it = runs_.begin(); it != runs_.end(); ++it) {
        Run &r = **it;
        if (r.canvas != canvas || r.orphan) continue;
        const bool closing = r.phase == Running && !r.rev.isOpen();
        if ((closing || r.phase == Fading) && r.overlay && r.levels[3]) {
            r.orphan = true;
            if (closing) kept_.erase(canvas), textures_.erase(canvas);  // (its node goes now)
            return;
        }
        const bool shut = r.phase == RestShut || closing;
        if (!shut) showReal(r, true);
        overlayDown(r);
        if (shut) kept_.erase(canvas), textures_.erase(canvas);
        runs_.erase(it);
        return;
    }
}

void Stage::step(uint64_t nowUs) {
    bool any = false;
    const float dt = lastUs_ ? std::clamp(float(nowUs - lastUs_) * 1e-6f, 0.f, 0.05f) : 1.f / 60.f;
    for (auto &rp : runs_) {
        Run &r = *rp;
        if (r.phase == Fading) {
            any = true;
            // The overlay whole over the node (lens, ring, bloom and all) until the node has surely
            // painted and its owner has let it go (released its reveal box: stop() makes the run
            // an orphan); then in one frame the overlay goes and the node's own glass, ring and
            // bloom come on. No fade: two layers of glass and a card never fade into each other
            // cleanly (the card dimmed, or its fill doubled, or its lens went missing).
            const uint64_t since = nowUs - r.fadeAt;
            const bool owner = r.src == Source::Canvas;  // (a window's run has no owner to let go of it)
            if (r.overlay && (since < kHandUs || (owner && !r.orphan && since < kHandMaxUs))) continue;
            r.phase = RestOpen;
            overlayDown(r);
            landed(r, 1);
            if (debugOn()) host_.debug("water: rest open " + std::to_string(r.canvas));
            continue;
        }
        if (r.phase != Running) continue;
        any = true;
        // Not on its way until the popout's picture is here (its first paint in place).
        if (!r.orphan && !pictureOf(r)) continue;
        if (r.waiting) {
            if (!r.waitSince) r.waitSince = nowUs;
            const int32_t w0 = r.pic.w, h0 = r.pic.h;
            repicture(r);
            const bool drew = r.pic.w != w0 || r.pic.h != h0;  // (any new size: it has answered its box)
            if (!drew && nowUs - r.waitSince < kDrawWaitUs) continue;
            r.waiting = false;
        }
        r.rev.step(dt);
        if (r.src == Source::Item && !r.orphan && (r.settle > 0 || ++r.ticks % 4 == 0)) repicture(r);
        glassStep(r);
        if (r.rev.moving()) {
            if (r.overlay) host_.canvasDamage(r.overlay);
            continue;
        }
        if (r.rev.isOpen() && holdUs() && !r.heldAt) r.heldAt = nowUs;
        if (r.rev.isOpen() && r.heldAt && nowUs - r.heldAt < holdUs()) {
            if (r.overlay) host_.canvasDamage(r.overlay);
            continue;
        }
        r.heldAt = 0;
        if (r.rev.isOpen() && r.src == Source::Item) {
            // Its last picture as the window is now (a new size: new levels first, a frame later).
            repicture(r);
            if (r.dirty) {
                if (r.overlay) host_.canvasDamage(r.overlay);
                continue;
            }
        }
        if (r.rev.isOpen()) {
            // The node shows under the last frame, which then goes in one frame (step, Fading).
            r.phase = Fading;
            r.fadeAt = nowUs;
            r.alpha = 1.f;
            // The node whole under it (never half see-through: its glass would let the sharp
            // desktop through), without its glass, ring and bloom: the overlay's carry on over it.
            // The shadow is the node's from now (the same: the core's, at the same height).
            nodeFx(r, false);
            showReal(r, true);
            if (r.overlay) host_.nodeSet(r.overlay, Node().shadow(false).instant());
            glassStep(r);
            if (r.overlay) host_.canvasDamage(r.overlay);
            continue;
        }
        r.phase = RestShut;
        overlayDown(r);
        landed(r, 2);
        if (debugOn()) host_.debug("water: rest " + std::string(r.phase == RestOpen ? "open " : "shut ") + std::to_string(r.canvas));
    }
    // Let-go runs that have played out.
    runs_.erase(std::remove_if(runs_.begin(), runs_.end(),
                               [&](const std::unique_ptr<Run> &r) {
                                   if (r->src != Source::Canvas && (r->phase == RestOpen || r->phase == RestShut)) return true;  // (overlay gone)
                                   if (!r->orphan || r->phase == Running || r->phase == Fading) return false;
                                   overlayDown(*r);
                                   return true;
                               }),
                runs_.end());
    lastUs_ = any ? nowUs : 0;
    if (any) host_.frameRequest();
}

void Stage::painted(ms_handle node, const ms_canvas_target &t) {
    if (!kept_.count(node) || (t.reserved & (MS_CANVAS_ASYNC | MS_CANVAS_RECORD)) || !t.texture) return;
    textures_[node] = {t.texture, t.format, t.width, t.height, ++serial_};
}

// The card as it rests (tint, rim, the popout's picture) and three blurred copies.
bool Stage::makeLevels(Run &r, SkSurface *target, const ms_canvas_backdrop &) {
    const Tex *tex = pictureOf(r);
    if (!tex) return false;
    const SkImageInfo info = SkImageInfo::MakeN32Premul(r.tw, r.th);
    sk_sp<SkSurface> surf = target->makeSurface(info);
    if (!surf) return false;
    SkCanvas *c = surf->getCanvas();
    c->clear(SK_ColorTRANSPARENT);
    const Params &q = r.rev.p;
    const float s = r.s;
    const Rect card = r.rev.card();
    const float radius = r.spec.radius * s;
    const SkRRect rr = SkRRect::MakeRectXY(SkRect::MakeXYWH(card.x, card.y, card.w, card.h), radius, radius);
    // (Its shadow is the overlay node's own, the core's, cast by its glass box: glassStep.)
    c->save();
    c->clipRRect(rr, true);
    // (The glass is the overlay node's own, the core's: glassStep.)
    if (r.spec.fill[3] > 0.f) c->drawColor(SkColor4f{r.spec.fill[0], r.spec.fill[1], r.spec.fill[2], r.spec.fill[3]});
    if (sk_sp<SkImage> img = gpu_.borrow(tex->texture, tex->format, tex->w, tex->h)) {
        const hero::Spec &sp = r.spec;
        // (A window's buffer at its own size in its box, as the core draws it, not stretched to the box.)
        const float pw = sp.water.picW > 0 ? sp.water.picW : float(sp.panel.w), ph = sp.water.picH > 0 ? sp.water.picH : float(sp.panel.h);
        const SkRect dst = SkRect::MakeXYWH((float(sp.panel.x) - float(r.at.x)) * s, (float(sp.panel.y) - float(r.at.y)) * s, pw * s, ph * s);
        c->drawImageRect(img, SkRect::MakeWH(float(tex->w), float(tex->h)), dst, SkSamplingOptions(SkFilterMode::kLinear), nullptr,
                         SkCanvas::kStrict_SrcRectConstraint);
    }
    c->restore();
    {
        SkPaint rim;
        rim.setAntiAlias(true);
        rim.setStyle(SkPaint::kStroke_Style);
        rim.setStrokeWidth(std::max(1.f, s));
        rim.setColor4f(theme_.dark ? SkColor4f{1, 1, 1, 0.12f} : SkColor4f{0, 0, 0, 0.10f});
        c->drawRRect(rr, rim);
    }
    r.levels[0] = surf->makeImageSnapshot();
    const float sig[3] = {q.sigma * 0.25f, q.sigma * 0.55f, q.sigma};
    for (int i = 0; i < 3; ++i) {
        sk_sp<SkSurface> bs = target->makeSurface(info);
        if (!bs) return false;
        bs->getCanvas()->clear(SK_ColorTRANSPARENT);
        SkPaint bp;
        bp.setImageFilter(SkImageFilters::Blur(sig[i], sig[i], SkTileMode::kDecal, nullptr));
        bs->getCanvas()->drawImage(r.levels[0], 0, 0, SkSamplingOptions(SkFilterMode::kLinear), &bp);
        r.levels[i + 1] = bs->makeImageSnapshot();
    }
    r.levelsSerial = tex->serial;
    r.dirty = false;
    return true;
}

bool Stage::compose(ms_handle node, const ms_canvas_target &t, const ms_canvas_backdrop &b) {
    Run *r = nullptr;
    for (auto &rp : runs_)
        if (rp->overlay == node) r = rp.get();
    if (!r) return false;
    SkSurface *surface = gpu_.begin(node, t);
    if (!surface) return false;
    SkCanvas *c = surface->getCanvas();
    c->clear(SK_ColorTRANSPARENT);
    const Tex *tex = pictureOf(*r);
    // Fading, the node is under it now: the last frame's levels as they were.
    const bool stale = r->phase != Fading && !r->orphan && (r->dirty || !r->levels[0] || (tex && tex->serial != r->levelsSerial));
    if ((tex || r->orphan) && fx_ && (stale ? makeLevels(*r, surface, b) : r->levels[3] != nullptr)) {
        const Reveal &rv = r->rev;
        SkRuntimeShaderBuilder sb(fx_);
        const char *names[4] = {"l0", "l1", "l2", "l3"};
        for (int i = 0; i < 4; ++i) sb.child(names[i]) = r->levels[i]->makeShader(SkTileMode::kDecal, SkTileMode::kDecal, SkSamplingOptions(SkFilterMode::kLinear));
        const Rect card = rv.card();
        sb.uniform("org") = SkV2{rv.origin().x, rv.origin().y};
        sb.uniform("dir") = SkV2{rv.dir().x, rv.dir().y};
        sb.uniform("ctr") = SkV2{card.x + card.w * 0.5f, card.y + card.h * 0.5f};
        sb.uniform("off") = SkV2{rv.offset().x, rv.offset().y};
        sb.uniform("scale") = rv.scale();
        sb.uniform("front") = rv.front();
        sb.uniform("fade") = rv.p.fade;
        sb.uniform("clear") = rv.clearFront();
        sb.uniform("band") = rv.p.band;
        sb.uniform("residual") = rv.residual();
        sb.uniform("cardHalf") = SkV4{card.w * 0.5f, card.h * 0.5f, r->spec.radius * r->s, rv.p.haze};
        sb.uniform("tint") = SkV3{r->spec.water.tint[0], r->spec.water.tint[1], r->spec.water.tint[2]};
        sb.uniform("line") = SkV2{rv.p.lineWidth, rv.bend()};
        SkPaint p;
        p.setShader(sb.makeShader());
        p.setAlphaf(r->alpha);
        if (r->phase == Fading) {
            // The card alone fading off the node (whose own shadow is under it now).
            c->clipRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(card.x, card.y, card.w, card.h), r->spec.radius * r->s, r->spec.radius * r->s), true);
        }
        // Nothing over the islands: the blur would spread the card's edge onto them.
        SkRect area = SkRect::MakeWH(float(r->tw), float(r->th));
        const float cx = (r->spec.water.clipX - float(r->at.x)) * r->s;
        if (r->spec.water.clipSide == 1) area.fRight = std::min(area.fRight, cx);
        else if (r->spec.water.clipSide == 2) area.fLeft = std::max(area.fLeft, cx);
        c->drawRect(area, p);
    }
    gpu_.end(surface);
    return true;
}

std::string Stage::status() const {
    std::string o = "water: " + std::to_string(runs_.size()) + " run(s)";
    for (auto &r : runs_) {
        char b[200];
        std::snprintf(b, sizeof b, "\n  canvas %llu overlay %llu %s t %.3f tex %d", (unsigned long long)r->canvas, (unsigned long long)r->overlay,
                      r->phase == Running ? (r->rev.isOpen() ? "opening" : r->orphan ? "closing (let go)" : "closing")
                      : r->phase == Fading ? (r->orphan ? "fading (let go)" : "fading") : r->phase == RestOpen ? "open" : "shut", r->rev.t(),
                      pictureOf(*r) ? 1 : 0);
        o += b;
    }
    return o;
}

}  // namespace stillwater::ui::water
