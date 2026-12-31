#include "shell_ui/popouts/media_popout.hpp"
#include "shell_ui/base/hero.hpp"

#include "ui/draw_util.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/state_glyph.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <chrono>
#include <set>
#include <sstream>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kMargin = 14, kHeaderH = 48, kGap = 12, kBodyTop = kHeaderH + kGap;
constexpr float kCardW = 340;
constexpr float kW = kMargin + kCardW + kMargin;
constexpr float kCardGap = 8, kCompactH = 60, kFullH = 164;
constexpr float kNextHead = 26, kNextRowH = 40;
constexpr size_t kNextRows = 4;
constexpr float kMinH = 120.f, kMaxH = 520.f;
constexpr uint32_t kEscape = 0xff1b;

bool playerPart(const std::string &id, size_t *index, std::string *part) {
    if (id.size() < 3 || id[0] != 'p') return false;
    const size_t slash = id.find('/');
    if (slash == std::string::npos) return false;
    *index = size_t(std::atoi(id.c_str() + 1));
    *part = id.substr(slash + 1);
    return true;
}
}  // namespace

MediaPopout::MediaPopout(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu), heroSheet_(host) {}

MediaPopout::~MediaPopout() {
    if (closeTimer_) host_.timerCancel(closeTimer_);
    if (tickTimer_) host_.timerCancel(tickTimer_);
    destroyNode();
}

void MediaPopout::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    placed_ = false;
    heroSheet_.reset();
}

void MediaPopout::dismiss() {
    open_ = false;
    boxH_ = 0.f;
    if (tickTimer_) host_.timerCancel(tickTimer_);
    tickTimer_ = 0;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = 0;
    destroyNode();
}

std::string MediaPopout::stash() const {
    std::ostringstream o;
    o << canvas_ << ' ' << (open_ ? 1 : 0);
    return o.str();
}

void MediaPopout::adopt(std::string_view s) {
    std::istringstream in{std::string(s)};
    ms_handle c = 0;
    int op = 0;
    if (in >> c >> op) {
        canvas_ = c;
        open_ = op != 0;
        adoptedOpen_ = open_;
    }
}

float MediaPopout::maxHeight() const {
    const float room = cfg_.screenHeight > 0 ? float(cfg_.screenHeight) - cfg_.top - 24.f : kMaxH;
    return std::max(kMinH, std::min(kMaxH, room));
}

float MediaPopout::contentHeight() const {
    if (cfg_.players.empty()) return kBodyTop + 100.f + kMargin;
    float total = 0.f;
    for (const PopoutPlayer &p : cfg_.players) {
        float t = p.playing ? 1.f : 0.f;
        if (auto it = cards_.find(p.bus); it != cards_.end()) t = it->second.fold.target();
        total += std::round(kCompactH + (fullHeight(p) - kCompactH) * t) + kCardGap;
    }
    total -= kCardGap;
    return kBodyTop + total + kMargin;
}

float MediaPopout::targetHeight() const {
    return std::clamp(contentHeight(), kMinH, maxHeight());
}

void MediaPopout::retarget() {
    const float h = targetHeight();
    if (std::fabs(h - boxH_) < 0.5f) return;
    boxH_ = h;
    if (heroSheet_.live()) heroSheet_.setBoxHeight(boxH_);
    damageAll();
}

MediaPopout::Geometry MediaPopout::geometry() const {
    // Under the top bar: centred. Beside the islands, or off a side / bottom bar (frame::sheetPlace).
    const float boxH = boxH_ > 0.f ? boxH_ : targetHeight();
    const frame::SheetPlace pl = frame::sheetPlace(cfg_, kW, maxHeight(), (float(cfg_.screenWidth) - kW) / 2.f, boxH);
    Geometry g;
    g.w = kW, g.h = pl.h, g.x = pl.x, g.y = pl.y, g.off = pl.off;
    return g;
}

float MediaPopout::cardRadius() const { return std::max(cfg_.radius - kMargin, 4.f); }

float MediaPopout::elementRadius(float h) const { return kit::shapeRadius(cardRadius(), h); }

float MediaPopout::fullHeight(const PopoutPlayer &p) {
    if (p.upNext.empty()) return kFullH;
    return kFullH + kNextHead + float(std::min(p.upNext.size(), kNextRows)) * kNextRowH + 6;
}

float MediaPopout::cardHeight(const PopoutPlayer &p, uint64_t now) const {
    float t = 0;
    if (auto it = cards_.find(p.bus); it != cards_.end()) t = clamp01(it->second.fold.at(now));
    return std::round(kCompactH + (fullHeight(p) - kCompactH) * t);
}

float MediaPopout::mediaMaxScroll(uint64_t now) const {
    if (cfg_.players.empty()) return 0.f;
    float total = 0.f;
    for (const PopoutPlayer &p : cfg_.players) total += cardHeight(p, now) + kCardGap;
    total -= kCardGap;
    const float viewH = std::max(0.f, boxH_ - kBodyTop - kMargin);
    return std::max(0.f, total - viewH);
}

double MediaPopout::positionOf(const PopoutPlayer &p, uint64_t now) const {
    double pos = p.positionSec;
    if (p.playing && p.canSeek) pos += double(now > p.positionStampMs ? now - p.positionStampMs : 0) / 1000.0 * p.rate;
    return p.lengthSec > 0 ? std::min(pos, p.lengthSec) : pos;
}

void MediaPopout::syncCards(uint64_t now, bool animate) {
    std::set<std::string> live;
    for (const PopoutPlayer &p : cfg_.players) {
        live.insert(p.bus);
        const bool fresh = !cards_.count(p.bus);
        Card &c = cards_[p.bus];
        if (p.playing) {
            c.warm = false;
        } else if (c.wasPlaying) {
            c.warm = cfg_.cooldownSec > 0;
            c.warmUntil = now + uint64_t(cfg_.cooldownSec) * 1000;
        }
        if (c.warm && cfg_.cooldownSec > 0 && now >= c.warmUntil && !p.playing) c.warm = false;
        c.wasPlaying = p.playing;
        const float full = (p.playing || c.warm) ? 1.f : 0.f;
        if (animate && !fresh) c.fold.set(full, cfg_.theme.curve("emphasized"), true, now);
        else c.fold = Anim(full);
    }
    std::erase_if(cards_, [&](auto &kv) { return !live.count(kv.first); });
}

void MediaPopout::seekTo(size_t index, float ratio) {
    if (index >= cfg_.players.size()) return;
    const PopoutPlayer &p = cfg_.players[index];
    if (p.canSeek && p.lengthSec > 0) act({"seek", p.bus, double(clamp01(ratio)) * p.lengthSec, 0, {}});
}

void MediaPopout::open() {
    if (open_) return;
    open_ = true;
    landed_ = false;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = 0;
    mediaScroll_ = 0;
    const uint64_t now = host_.timeMs();
    cards_.clear();
    syncCards(now, false);
    boxH_ = targetHeight();
    ui_.reset();
    { const Geometry pg = geometry(); ui_.pointerMove(px_ - pg.x, py_ - pg.y - pg.off); }
    if (!tickTimer_) tickTimer_ = host_.timerStart(500, true);
    place();
    const hero::Launch l = launch_;
    launch_ = {};
    heroSheet_.open(canvas_, heroSpec(), l);
}

void MediaPopout::close() {
    if (!open_) return;
    open_ = false;
    ui_.pointerLeave();
    if (adoptedOpen_) {
        adoptedOpen_ = false;
        if (!placed_) return dismiss();
        heroSheet_.adopt(canvas_, heroSpec());
    }
    heroSheet_.close();
    if (tickTimer_) host_.timerCancel(tickTimer_);
    tickTimer_ = 0;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = host_.timerStart(uint32_t(cfg_.theme.curve("standard").firmDuration + 600), false);
    damageAll();
}

void MediaPopout::update(const MediaConfig &cfg) {
    const bool geomChanged = cfg.movedFrom(cfg_);
    const bool changed = !(cfg == cfg_);
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (themed && heroSheet_.live()) heroSheet_.setFill(heroSpec().fill);
    std::set<std::string> urls;
    for (const PopoutPlayer &p : cfg_.players) {
        if (!p.artUrl.empty()) urls.insert(p.artUrl);
        for (size_t i = 0; i < p.upNext.size() && i < kNextRows; ++i)
            if (!p.upNext[i].artUrl.empty()) urls.insert(p.upNext[i].artUrl);
    }
    std::erase_if(art_, [&](auto &kv) { return !urls.count(kv.first); });
    for (const std::string &u : urls)
        if (!art_.count(u)) art_[u] = loadArt(u, 128);
    if (!open_ || !changed) return;
    syncCards(host_.timeMs(), landed_);
    retarget();
    if (geomChanged) placed_ = false;
    place();
}

void MediaPopout::place() {
    if (!open_ && !canvas_) return;
    const Geometry g = geometry();
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    if (!placed_) {
        host_.nodeSet(canvas_, Node()
                                   .screen()
                                   .rect(int32_t(g.x), int32_t(g.y), int32_t(g.w), int32_t(g.h))
                                   .z(cfg_.z)
                                   .material(material_)
                                   .rim(true)
                                   .shadow(true)
                                   .catchPointer(true)
                                   .instant());
        texW_ = std::round(g.w * float(cfg_.scale));
        texH_ = std::round(g.h * float(cfg_.scale));
        host_.canvasSize(canvas_, int32_t(texW_), int32_t(texH_), false);
        placed_ = true;
        if (adoptedOpen_) heroSheet_.adopt(canvas_, heroSpec()), adoptedOpen_ = false;
        else if (open_ && heroSheet_.live()) heroSheet_.replace(canvas_, heroSpec());
    }
    damageAll();
}

hero::Spec MediaPopout::heroSpec() const {
    const Geometry g = geometry();
    return frame::sheetSpec(cfg_, {int32_t(g.x), int32_t(g.y), int32_t(g.w), int32_t(g.h)}, boxH_ > 0.f ? boxH_ : targetHeight());
}

ms_rect MediaPopout::box() const {
    if (!open_ && !canvas_) return {};
    const Geometry g = geometry();
    return {int32_t(g.x), int32_t(g.y + g.off), int32_t(g.w), int32_t(std::ceil(boxH_))};
}

void MediaPopout::setGlass(uint32_t material) {
    if (!cfg_.theme.glass && cfg_.sideRight < 0 && cfg_.sideLeft < 0) material = MS_MATERIAL_NONE;
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_ && placed_) host_.nodeSet(canvas_, Node().material(material_));
}

bool MediaPopout::settled(ms_handle node) {
    if (node != canvas_) return false;
    if (open_) {
        landed_ = true;
        heroSheet_.landed();
        syncCards(host_.timeMs(), true);
        damageAll();
    } else {
        destroyNode();
    }
    return true;
}

void MediaPopout::damageAll() {
    if (canvas_ && placed_) host_.canvasDamage(canvas_);
}

bool MediaPopout::animating(uint64_t now) const {
    if (ui_.moving()) return true;
    for (const auto &[bus, c] : cards_)
        if (c.fold.moving(now)) return true;
    if (std::fabs(targetHeight() - boxH_) >= 0.5f) return true;
    return false;
}

bool MediaPopout::timer(ms_handle t) {
    if (t && t == tickTimer_) {
        if (!open_ || !placed_) return true;
        const uint64_t now = host_.timeMs();
        bool repaint = false;
        bool before = false;
        for (const auto &[bus, c] : cards_) before = before || c.warm;
        syncCards(now, true);
        bool after = false;
        for (const auto &[bus, c] : cards_) after = after || c.warm;
        if (before != after) {
            repaint = true;
            retarget();
        }
        for (const PopoutPlayer &p : cfg_.players)
            if (p.playing && cards_[p.bus].fold.target() > 0.5f) repaint = true;
        if (repaint) damageAll();
        return true;
    }
    if (t && t == closeTimer_) {
        closeTimer_ = 0;
        if (!open_) destroyNode();
        return true;
    }
    return false;
}

bool MediaPopout::contains(double x, double y) const {
    if (!open_) return false;
    const Geometry g = geometry();
    return x >= g.x && x < g.x + g.w && y >= g.y + g.off && y < g.y + g.off + boxH_;
}

void MediaPopout::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    const Geometry g = geometry();
    ui_.pointerMove(x - g.x, y - g.y - g.off);
    if (ui_.takeDirty()) damageAll();
}

bool MediaPopout::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    const bool inside = contains(px_, py_);
    if (pressed) {
        if (!inside) {
            close();
            return false;
        }
        onEvent(ui_.press(button));
    } else {
        onEvent(ui_.release(button));
    }
    retarget();
    if (ui_.takeDirty()) damageAll();
    return inside;
}

bool MediaPopout::axis(double dy, int32_t v120y, uint32_t source) {
    if (!open_ || !contains(px_, py_)) return false;
    const uint64_t now = host_.timeMs();
    const double px = kit::scrollDelta(dy, v120y, source);
    const std::string id = ui_.under(kWheel | kDrag);
    size_t i = 0;
    std::string part;
    if (playerPart(id, &i, &part) && part == "seek" && i < cfg_.players.size()) {
        const PopoutPlayer &p = cfg_.players[i];
        const float cur = p.lengthSec > 0 ? clamp01(float(positionOf(p, now) / p.lengthSec)) : 0.f;
        seekTo(i, cur + (px > 0 ? -0.05f : 0.05f));
        return true;
    }
    if (id == "media") mediaScroll_ = std::clamp(mediaScroll_ + float(px), 0.f, mediaMaxScroll(now));
    else return true;
    damageAll();
    return true;
}

bool MediaPopout::key(uint32_t sym, uint32_t mods) {
    (void)mods;
    if (!open_) return false;
    if (sym == kEscape) {
        close();
        damageAll();
        return true;
    }
    return false;
}

void MediaPopout::onEvent(const Event &e) {
    if (!e) return;
    size_t i = 0;
    std::string part;
    if (e.kind == Event::Release) {
        if (playerPart(e.id, &i, &part) && part == "seek") seekTo(i, e.ratio());
        damageAll();
        return;
    }
    if (e.kind != Event::Click) return;
    const uint64_t now = host_.timeMs();
    if (e.is("close")) {
        close();
    } else if (playerPart(e.id, &i, &part) && i < cfg_.players.size()) {
        const PopoutPlayer &p = cfg_.players[i];
        if (part == "play") act({"play", p.bus, 0, 0, {}});
        else if (part == "next") act({"next", p.bus, 0, 0, {}});
        else if (part == "prev") act({"previous", p.bus, 0, 0, {}});
        else if (part == "follow") act({"follow", p.bus, 0, 0, {}});
        else if (part == "switch") act({"switch", p.bus, 0, p.pid, p.title.empty() ? p.artist : p.title});
        else if (part.rfind("up", 0) == 0) {
            const size_t j = size_t(std::atoi(part.c_str() + 2));
            if (j < p.upNext.size()) act({"goto", p.bus, 0, 0, p.upNext[j].id});
        }
        else if (part == "row") {
            Card &c = cards_[p.bus];
            c.warm = true;
            c.warmUntil = now + uint64_t(std::max(1, cfg_.cooldownSec)) * 1000;
            c.fold.set(1, cfg_.theme.curve("emphasized"), true, now);
            retarget();
        }
    }
    damageAll();
}

void MediaPopout::drawHeader(const Geometry &g) {
    const Palette &P = ui_.pal();
    glyph(ui_, "music_note", kMargin + 12, (kHeaderH - 24) / 2 + 12, 22, P.primary);
    text(ui_, "Media", kMargin + 12 + 16, midBaseline(ui_, type::titleMedium, 0, kHeaderH), type::titleMedium.bold(), P.colorOnSurface);
    if (cfg_.players.size() > 1) {
        const float tw = textWidth(ui_, "Media", type::titleMedium.bold());
        label(ui_, std::to_string(cfg_.players.size()) + " players", {kMargin + 12 + 16 + tw + 8, 0, 100, kHeaderH}, type::bodySmall, P.colorOnSurfaceVariant);
    }
    IconButtonSpec cl;
    cl.icon = "close";
    cl.size = 32;
    cl.iconSize = 20;
    cl.radius = ui_.shapeRadius(32);
    cl.zoomHover = true;
    cl.iconColor = P.colorOnSurfaceVariant;
    iconButton(ui_, "close", g.w - kMargin - 32, (kHeaderH - 32) / 2, cl);
}

void MediaPopout::drawCard(int index, float x, float y, float w) {
    const Palette &P = ui_.pal();
    const uint64_t now = ui_.now();
    const PopoutPlayer &p = cfg_.players[size_t(index)];
    Card &cd = cards_[p.bus];
    const float t = clamp01(cd.fold.at(now));
    auto mix = [&](float a, float b) { return a + (b - a) * t; };
    const float h = std::round(mix(kCompactH, fullHeight(p)));
    const float fullO = clamp01((t - 0.4f) / 0.6f), compactO = clamp01((0.6f - t) / 0.6f);
    const std::string k = "p" + std::to_string(index) + "/";
    SkCanvas *c = ui_.canvas();
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x, y, w, h), cardRadius(), cardRadius()), true);
    fill(ui_, {x, y, w, h}, cardRadius(), P.surfaceContainerLow);

    const std::string title = p.title.empty() ? (p.appName.empty() ? "Unknown title" : p.appName) : p.title;
    auto group = [&](float o) {
        const SkRect r = SkRect::MakeXYWH(x, y, w, h);
        c->saveLayerAlphaf(&r, o);
    };

    // ── Compact: the row ──
    if (compactO > 0) {
        group(compactO);
        const Box row{x + 8, y + 8, w - 64, 44};
        Layer layer;
        layer.zoomHover = true;
        stateLayer(ui_, k + "row", row, elementRadius(row.h), P.colorOnSurface, layer);
        const float l1 = lineHeight(ui_, type::titleSmall), l2 = lineHeight(ui_, type::bodySmall);
        const float top = row.y + (row.h - (l1 + 1 + l2)) / 2, tx = row.x + 56, tw = row.w - 56 - 4;
        label(ui_, title, {tx, top, tw, l1}, type::titleSmall, P.colorOnSurface);
        label(ui_, p.appName + " · " + (p.playing ? "Playing" : "Paused"), {tx, top + l1 + 1, tw, l2}, type::bodySmall, P.colorOnSurfaceVariant);
        c->restore();
    }
    // ── Full ──
    if (fullO > 0) {
        group(fullO);
        const Box src{x + 12, y + 12, w - 24, 24};
        glyph(ui_, p.appGlyph.empty() ? "music_note" : p.appGlyph, src.x + 8, src.cy(), 16, P.colorOnSurfaceVariant);
        const float sbx = src.right() + 6 - 32;
        // Its sound follows its window, or not: remembered for the app.
        using Follow = PopoutPlayer::Follow;
        const float fbx = p.follow == Follow::None ? sbx : sbx - 32;
        const std::string says = p.follow != Follow::None && ui_.hovered(k + "follow") ? p.followNote
                                                                                      : p.appName + (p.album.empty() ? "" : " · " + p.album) + (p.playing ? "" : " · Paused");
        label(ui_, says, {src.x + 16 + 6, src.y, fbx - 4 - (src.x + 16 + 6), src.h}, type::labelSmall, P.colorOnSurfaceVariant);
        if (p.follow != Follow::None) {
            IconButtonSpec fo;
            fo.icon = p.follow == Follow::On ? "spatial_audio" : "spatial_audio_off";
            fo.size = 32;
            fo.iconSize = 18;
            fo.zoomHover = p.follow != Follow::Cant;
            fo.swapIcon = true;
            fo.fill = p.follow == Follow::On ? 1.f : 0.f;
            fo.iconColor = p.follow == Follow::On ? P.primary : fade(P.colorOnSurfaceVariant, p.follow == Follow::Cant ? 0.38f : 1.f);
            iconButton(ui_, k + "follow", fbx, src.cy() - 16, fo);
        }
        IconButtonSpec sw;
        sw.icon = "open_in_new";
        sw.size = 32;
        sw.iconSize = 18;
        sw.zoomHover = true;
        iconButton(ui_, k + "switch", sbx, src.cy() - 16, sw);

        const float colW = w - 92;
        const auto ls = wrap(ui_, title, type::titleSmall, colW, 2);
        const float l2 = lineHeight(ui_, type::bodySmall);
        const float colH = float(ls.size()) * 19 + (p.artist.empty() ? 0.f : 2 + l2);
        const float colY = y + 46 + std::max(0.f, (56 - colH) / 2);
        for (size_t li = 0; li < ls.size(); ++li)
            label(ui_, ls[li], {x + 80, colY + float(li) * 19, colW, 19}, type::titleSmall, P.colorOnSurface);
        if (!p.artist.empty()) label(ui_, p.artist, {x + 80, colY + float(ls.size()) * 19 + 2, colW, l2}, type::bodySmall, P.colorOnSurfaceVariant);

        const Box rowB{x + 12, y + 112, w - 24, 40};
        const float prevX = rowB.x + rowB.w - 32 - 2 - 40 - 2 - 32, nextX = rowB.right() - 32;
        const bool haveLen = p.lengthSec > 0;
        const Font timeF{11, 500, true};
        float sx = rowB.x, ex = prevX - 8;
        const std::string seekId = k + "seek";
        if (haveLen) {
            const std::string elapsedW = clockSpan(positionOf(p, now)), total = clockSpan(p.lengthSec);
            sx = rowB.x + textWidth(ui_, elapsedW, timeF) + 8;
            const float totalW = textWidth(ui_, total, timeF);
            text(ui_, total, prevX - 8 - totalW, midBaseline(ui_, timeF, rowB.y, rowB.h), timeF, P.colorOnSurfaceVariant);
            ex = prevX - 8 - totalW - 8;
        }
        if (ex > sx) {
            const Box sl{sx, rowB.cy() - 8, ex - sx, 16};
            ThinSliderSpec ts;
            ts.value = haveLen ? clamp01(float(positionOf(p, now) / p.lengthSec)) : 0.f;
            ts.enabled = p.canSeek && haveLen;
            if (haveLen) ts.tipText = clockSpan(thinSliderPointer(ui_, seekId, sl) * p.lengthSec);
            thinSlider(ui_, seekId, sl, ts);
        }
        if (haveLen) {
            const float shown = ui_.pressed(seekId) && ui_.dragging(seekId) ? thinSliderPointer(ui_, seekId, {sx, 0, ex - sx, 0})
                                                                             : clamp01(float(positionOf(p, now) / p.lengthSec));
            text(ui_, clockSpan(shown * p.lengthSec), rowB.x, midBaseline(ui_, timeF, rowB.y, rowB.h), timeF, P.colorOnSurfaceVariant);
        }
        Layer navLayer;
        navLayer.zoomHover = true;
        navLayer.enabled = p.canPrevious;
        navLayer.flags = p.canPrevious ? kClick : 0;
        const Box prevBox{prevX, rowB.cy() - 16, 32, 32};
        stateLayer(ui_, k + "prev", prevBox, 16, P.colorOnSurface, navLayer);
        drawStateGlyph(ui_, k + "prev", prevBox.inset(5),
                       {StateGlyph::Previous, 0, positionOf(p, now) > 3.0 ? "restart" : "", false, 0},
                       P.surfaceContainerLow, p.canPrevious ? 1.f : 0.38f);
        navLayer.enabled = p.canNext;
        navLayer.flags = p.canNext ? kClick : 0;
        const Box nextBox{nextX, rowB.cy() - 16, 32, 32};
        stateLayer(ui_, k + "next", nextBox, 16, P.colorOnSurface, navLayer);
        drawStateGlyph(ui_, k + "next", nextBox.inset(5), {StateGlyph::Next, 0, "", false, 0},
                       P.surfaceContainerLow, p.canNext ? 1.f : 0.38f);
        // What plays next (the player's TrackList): a click plays it.
        if (!p.upNext.empty()) {
            const float uy = y + kFullH;
            label(ui_, "Up next", {x + 16, uy, w - 32, kNextHead - 6}, type::labelSmall, P.colorOnSurfaceVariant);
            const float lt = lineHeight(ui_, type::bodySmall), ls = lineHeight(ui_, type::labelSmall);
            for (size_t j = 0; j < p.upNext.size() && j < kNextRows; ++j) {
                const PopoutTrack &n = p.upNext[j];
                const Box row{x + 8, uy + kNextHead + float(j) * kNextRowH, w - 16, kNextRowH - 2};
                Layer layer;
                stateLayer(ui_, k + "up" + std::to_string(j), row, elementRadius(row.h), P.colorOnSurface, layer);
                const Box a{row.x + 4, row.y + (row.h - 28) / 2, 28, 28};
                auto it = art_.find(n.artUrl);
                if (it != art_.end() && it->second) {
                    c->save();
                    c->clipRRect(SkRRect::MakeRectXY(a.sk(), 5, 5), true);
                    c->drawImageRect(it->second, a.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
                    c->restore();
                } else {
                    fill(ui_, a, 5, P.surfaceContainerHighest);
                    glyph(ui_, "music_note", a.cx(), a.cy(), 14, fade(P.colorOnSurfaceVariant, 0.6f));
                }
                const float tx = a.right() + 10, tw = row.right() - 6 - tx;
                const float top = row.y + (row.h - (lt + ls)) / 2;
                label(ui_, n.title.empty() ? "Unknown title" : n.title, {tx, top, tw, lt}, type::bodySmall, P.colorOnSurface);
                if (!n.artist.empty()) label(ui_, n.artist, {tx, top + lt, tw, ls}, type::labelSmall, P.colorOnSurfaceVariant);
            }
        }
        c->restore();
    }
    // ── Shared: the artwork ──
    {
        const float s = mix(40, 56);
        const Box a{x + 12, y + mix(10, 46), s, s};
        const float r = elementRadius(s);
        auto it = art_.find(p.artUrl);
        if (it != art_.end() && it->second) {
            c->save();
            c->clipRRect(SkRRect::MakeRectXY(a.sk(), r, r), true);
            c->drawImageRect(it->second, a.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
            c->restore();
        } else {
            fill(ui_, a, r, P.surfaceContainerHighest);
            glyph(ui_, p.appGlyph == "movie" ? "smart_display" : "music_note", a.cx(), a.cy(), std::max(16.f, std::round(s * 0.32f)),
                  fade(P.colorOnSurfaceVariant, 0.6f));
        }
    }
    // ── Shared: play / pause ──
    PlaySpec play;
    play.size = 40;
    play.playing = p.playing;
    play.enabled = p.canToggle;
    playButton(ui_, k + "play", x + mix(w - 10 - 40, w - 12 - 32 - 2 - 40), y + mix(10, 112), play);
    c->restore();
}

void MediaPopout::drawMedia(const Box &view) {
    const uint64_t now = ui_.now();
    const Palette &P = ui_.pal();
    if (cfg_.players.empty()) {
        fill(ui_, view, cardRadius(), P.surfaceContainerLow);
        const float cy = view.cy();
        glyph(ui_, "music_note", view.cx(), cy - 20, 36, fade(P.colorOnSurfaceVariant, 0.4f));
        label(ui_, "No media playing", {view.x + 16, cy + 10, view.w - 32, 22}, type::titleSmall, fade(P.colorOnSurfaceVariant, 0.7f), Align::Center);
        return;
    }
    mediaScroll_ = std::clamp(mediaScroll_, 0.f, mediaMaxScroll(now));
    ui_.hit("media", view, 0, kWheel);
    float total = 0;
    {
        Ui::Scope scope(ui_, view, 0, -mediaScroll_);
        float y = view.y;
        for (size_t i = 0; i < cfg_.players.size(); ++i) {
            const float h = cardHeight(cfg_.players[i], now);
            if (y + h >= view.y + mediaScroll_ && y <= view.bottom() + mediaScroll_) drawCard(int(i), view.x, y, view.w);
            y += h + kCardGap;
        }
        total = y - kCardGap - view.y;
    }
    if (total > view.h) {
        const float bh = std::max(24.f, view.h * view.h / total), by = view.y + (view.h - bh) * (mediaScroll_ / (total - view.h));
        fill(ui_, {view.right() - 4, by, 3, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f));
    }
}

void MediaPopout::draw(const Geometry &g) {
    drawHeader(g);
    const Box view{kMargin, kBodyTop, g.w - 2 * kMargin, std::max(0.f, boxH_ - kBodyTop - kMargin)};
    drawMedia(view);
}

void MediaPopout::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const Geometry g = geometry();
    const uint64_t now = host_.timeMs();
    const float s = float(t.width) / g.w;
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i) clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    c->translate(0, g.off);  // over the bottom bar: at the canvas's bottom, where the box stands
    ui_.begin(c, gpu_, cfg_.theme, now, cfg_.radius, g.w, g.h);
    draw(g);
    ui_.end();
    c->restore();
    painting.done();
    if (open_) retarget();
    if (animating(now)) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
