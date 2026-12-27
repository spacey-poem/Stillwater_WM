// A window growing out of the bar or out of a carried card is its own item from the start (heroFromCard,
// a restore's reveal): under the bars' glass it would be blurred again every frame it moves. While it
// grows the glass sees a stand-in instead, its picture blurred once and drawn along the same spring
// (ui/glass_still); when it is there the glass has the window itself, blurred once more, at rest.

#include "interface.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/base/glass_still.hpp"
#include "ui/skia_gpu.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>

namespace stillwater::iface {

#ifdef MYSHELL_HAVE_SKIA
namespace {
double nowMs() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
constexpr uint32_t kStillTickMs = 8;  // (drawn once a frame however often it ticks)
constexpr double kRenewMs = 50;       // its picture again at most this often: a video in it is no blur a frame

SkRect at(const ms_rect &r, const ms_rect &in) { return SkRect::MakeXYWH(float(r.x - in.x), float(r.y - in.y), float(r.w), float(r.h)); }
SkRect mix(const SkRect &a, const SkRect &b, float t) {
    auto m = [t](float x, float y) { return x + (y - x) * t; };
    return SkRect::MakeLTRB(m(a.fLeft, b.fLeft), m(a.fTop, b.fTop), m(a.fRight, b.fRight), m(a.fBottom, b.fBottom));
}
ms_rect both(const ms_rect &a, const ms_rect &b) {
    const int x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.x + a.w, b.x + b.w) - x, std::max(a.y + a.h, b.y + b.h) - y};
}
}  // namespace

struct GlassGrowth {
    std::unique_ptr<ui::GlassStill> still;
    ms_handle surface = 0, place = 0, snap = 0, tick = 0;  // place: an empty node where the whole way is
    ms_rect to{};
    ms_handle window = 0;  // whose picture it is (growthStart's)
    bool changed = false;  // it drew since
    double pictured = 0;
    SkRect clip0{}, clip1{}, content0{};  // in the picture's own full-size px, as a reveal's are
    SkRect pic0{}, pic1{};
    float r0 = 0, r1 = 0, fill[4] = {}, opacity = 1;
    uint32_t curve = 0;
    double start = 0;
};

// Its box from `clip` to `to` (`space`'s px), its picture from over `pic` to over `to`; `opens`: seen from
// the box's middle outward, the body round it (revealWindow's content), else all over the box.
void Interface::growthStart(const Window &w, uint32_t space, const ms_rect &clip, float radius, const ms_rect &pic, const ms_rect &to, bool opens, uint32_t curve) {
    if (!host.canGlassView() || !host.canNodeTexture() || !host.canCanvas() || to.w <= 0 || to.h <= 0) return growthStop(w.id);
    if (!gpu_) gpu_ = new ui::Gpu(host);
    auto g = std::make_shared<GlassGrowth>();
    g->snap = host.nodeCreate(MS_NODE_SNAPSHOT);
    ms_texture tx{};
    host.nodeSnapshot(g->snap, w.surface);
    const bool pictured = host.nodeTexture(g->snap, tx);  // (first of all: a question, see pictureOf)
    growthStop(w.id);
    if (!pictured) {
        if (g->snap) host.nodeDestroy(g->snap);
        return;
    }
    host.nodeSet(g->snap, Node().screen().rect(0, 0, 0, 0).opacity(0.f).shadow(false).rim(false).catchPointer(false).instant());
    const ms_rect way = both(both(clip, pic), to);
    g->place = host.nodeCreate(MS_NODE_RECT);
    Node n;
    n.rect(way.x, way.y, way.w, way.h).color(0, 0, 0, 0).z(carriedZ()).opacity(1.f).material(MS_MATERIAL_NONE).shadow(false).rim(false).catchPointer(false).instant();
    if (space == MS_SPACE_SCREEN) n.screen();
    else n.space(space);
    host.nodeSet(g->place, n);
    host.glassView(g->place, MS_GLASS_UNSEEN);
    g->still = std::make_unique<ui::GlassStill>(host, *gpu_);
    if (!g->place || !g->still->open(g->place, float(way.w), float(way.h), world.output.scale)) {
        g->still.reset();
        host.nodeDestroy(g->snap);
        if (g->place) host.nodeDestroy(g->place);
        return;
    }
    g->surface = w.surface, g->window = w.surface, g->to = to, g->curve = curve, g->start = g->pictured = nowMs();
    g->pic0 = at(pic, way), g->pic1 = at(to, way);
    // The clips spring in the item's own px while the item grows under them (item_reveal): not in a straight line.
    const float kx = float(to.w) / float(std::max(1, pic.w)), ky = float(to.h) / float(std::max(1, pic.h));
    g->clip0 = SkRect::MakeXYWH(float(clip.x - pic.x) * kx, float(clip.y - pic.y) * ky, float(clip.w) * kx, float(clip.h) * ky);
    g->clip1 = SkRect::MakeWH(float(to.w), float(to.h));
    g->content0 = opens ? SkRect::MakeXYWH(g->clip0.centerX(), g->clip0.centerY(), 0, 0) : g->clip0;
    g->r0 = radius * kx, g->r1 = windowRadius();
    uint32_t material;
    motionBody(w, material, g->fill, true);
    windowGlass(w, &g->opacity);
    host.glassView(w.surface, MS_GLASS_UNSEEN);
    g->still->damage();
    g->tick = host.timerStart(kStillTickMs, true);
    growths_[w.id] = std::move(g);
}

// The carried card on its way to the tile (`node`, r's size), until the window grows out of it.
void Interface::growthCard(uint64_t id, ms_handle node, const ms_rect &r, float radius, const float fill[4]) {
    growthStop(id);
    if (!host.canGlassView() || !host.canCanvas()) return;
    if (!gpu_) gpu_ = new ui::Gpu(host);
    auto g = std::make_shared<GlassGrowth>();
    g->still = std::make_unique<ui::GlassStill>(host, *gpu_);
    if (!g->still->open(node, float(r.w), float(r.h), world.output.scale)) return;
    g->surface = node, g->to = r, g->r0 = g->r1 = radius;
    g->clip0 = g->clip1 = SkRect::MakeWH(float(r.w), float(r.h));
    std::copy(fill, fill + 4, g->fill);
    host.glassView(node, MS_GLASS_UNSEEN);
    g->still->damage();
    growths_[id] = std::move(g);
}

void Interface::growthStop(uint64_t id) {
    auto it = growths_.find(id);
    if (it == growths_.end()) return;
    const std::shared_ptr<GlassGrowth> g = it->second;
    growths_.erase(it);
    host.glassView(g->surface, MS_GLASS_SEEN);
    if (g->tick) host.timerCancel(g->tick);
    g->still.reset();
    if (g->place) host.nodeDestroy(g->place);
    if (g->snap) host.nodeDestroy(g->snap);
}

bool Interface::growthTimer(ms_handle t) {
    for (auto &[id, g] : growths_) {
        if (g->tick != t || !t) continue;
        // There to within a pixel: the glass has the window from here.
        const double left = 1.0 - springAt(g->curve, nowMs() - g->start);
        if (left * std::max(g->to.w, g->to.h) < 0.75) growthStop(id);
        else {
            // It drew anew on the way (its program lays itself out again as it comes back): so does the glass.
            if (g->changed && g->snap && nowMs() - g->pictured >= kRenewMs) {
                g->changed = false, g->pictured = nowMs();
                host.nodeSnapshot(g->snap, g->window);
        g->still->renew();
            }
            g->still->damage();
        }
        return true;
    }
    return false;
}

void Interface::growthDrew(ms_handle surface) {
    for (auto &[id, g] : growths_)
        if (g->window && g->window == surface) g->changed = true;
}

bool Interface::growthPaint(ms_handle node, const ms_canvas_target &t) {
    for (auto &[id, g] : growths_) {
        if (g->still->node() != node) continue;
        const float s = float(springAt(g->curve, nowMs() - g->start));
        const auto picture = [&](SkCanvas *) -> sk_sp<SkImage> {
            ms_texture tx{};
            return g->snap && host.nodeTexture(g->snap, tx) && tx.width > 0 ? gpu_->borrow(tx.texture, tx.format, tx.width, tx.height) : nullptr;
        };
        g->still->paint(t, picture, float(g->to.w), float(g->to.h), [&](SkCanvas *c) {
            // (A glass window's body goes as its picture comes: what is behind it shows through it.)
            // Asked each time: hidden from captures meanwhile, it has no picture any more.
            ms_texture tx{};
            const float shown = g->snap && host.nodeTexture(g->snap, tx) ? 1.f : 0.f;
            const SkColor4f fill{g->fill[0], g->fill[1], g->fill[2], g->fill[3] * (g->opacity < 0.999f ? 1.f - s : 1.f)};
            const float r = g->r0 + (g->r1 - g->r0) * s;
            if (!g->window) return g->still->box(c, g->clip0, r, fill, g->clip0, 0.f);  // (a card)
            const SkRect pic = mix(g->pic0, g->pic1, s);
            const float kx = pic.width() / float(g->to.w), ky = pic.height() / float(g->to.h);
            const auto shownAt = [&](const SkRect &a) {
                const SkRect l = mix(a, g->clip1, s);
                return SkRect::MakeLTRB(pic.fLeft + l.fLeft * kx, pic.fTop + l.fTop * ky, pic.fLeft + l.fRight * kx, pic.fTop + l.fBottom * ky);
            };
            const SkRect content = shownAt(g->content0);
            g->still->box(c, shownAt(g->clip0), r * kx, fill, pic, shown * g->opacity, &content);
        });
        return true;
    }
    return false;
}

void Interface::growthUnload() {
    while (!growths_.empty()) growthStop(growths_.begin()->first);
}
#else
void Interface::growthCard(uint64_t, ms_handle, const ms_rect &, float, const float[4]) {}
void Interface::growthStart(const Window &, uint32_t, const ms_rect &, float, const ms_rect &, const ms_rect &, bool, uint32_t) {}
void Interface::growthStop(uint64_t) {}
bool Interface::growthTimer(ms_handle) { return false; }
void Interface::growthDrew(ms_handle) {}
bool Interface::growthPaint(ms_handle, const ms_canvas_target &) { return false; }
void Interface::growthUnload() {}
#endif

}  // namespace stillwater::iface
