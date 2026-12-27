#include "app.hpp"
#include "util/i18n.hpp"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkStream.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkImageFilters.h"
#include "modules/svg/include/SkSVGDOM.h"
#include <cmath>
#include <unordered_map>
namespace settings {
using namespace kit;
namespace {
void drawPackedSvgIcon(Ui &ui, const std::string &id, const std::string &svg, float cx, float cy, float size, stillwater::ui::Rgba col) {
    static std::unordered_map<std::string, sk_sp<SkSVGDOM>> cache;
    auto it = cache.find(id);
    if (it == cache.end()) {
        auto stream = SkMemoryStream::MakeDirect(svg.data(), svg.size());
        auto dom = SkSVGDOM::MakeFromStream(*stream);
        it = cache.emplace(id, std::move(dom)).first;
    }
    if (!it->second) return;
    auto *c = ui.canvas();
    it->second->setContainerSize({size, size});
    SkPaint lp;
    lp.setColorFilter(SkColorFilters::Blend(SkColorSetARGB(
        uint8_t(std::clamp(col.a, 0.f, 1.f) * 255.f),
        uint8_t(std::clamp(col.r, 0.f, 1.f) * 255.f),
        uint8_t(std::clamp(col.g, 0.f, 1.f) * 255.f),
        uint8_t(std::clamp(col.b, 0.f, 1.f) * 255.f)), SkBlendMode::kSrcIn));
    c->saveLayer(SkRect::MakeXYWH(cx - size * 0.5f, cy - size * 0.5f, size, size), &lp);
    c->translate(cx - size * 0.5f, cy - size * 0.5f);
    it->second->render(c);
    c->restore();
}
} // namespace
void App::highlighted(const std::string &s, float x, float baseline, float maxW, Font f, stillwater::ui::Rgba base) {
    const auto shown = elided(ui_, s, f, maxW); const auto hay = lower(shown); const auto ws = words(query_.text);
    size_t at = 0;
    while (at < shown.size()) {
        size_t start = shown.size(), end = shown.size();
        for (const auto &w : ws) { const auto p = hay.find(w, at); if (p != std::string::npos && p < start) { start = p; end = p + w.size(); } }
        if (start > at) { const auto t = shown.substr(at, start - at); text(ui_, t, x, baseline, f, base); x += textWidth(ui_, t, f); }
        if (start == shown.size()) break;
        const auto t = shown.substr(start, end - start); text(ui_, t, x, baseline, f, ui_.pal().primary); x += textWidth(ui_, t, f); at = end;
    }
}
void App::sidebar() {
    const Ui::Group told(ui_, "sidebar", kit::Role::List, "Pages");
    const auto &p = ui_.pal();
    const float openT = std::clamp((sidebarW_ - kSidebarRail) / (kSidebarFull - kSidebarRail), 0.f, 1.f);
    const float dockedT = std::clamp((contentLeft_ - kSidebarRail) / (kSidebarFull - kSidebarRail), 0.f, 1.f);
    const float sheet = theme_.sheetOpacity >= 0 ? theme_.sheetOpacity : 0.6f;
    const float sideH = std::max(0.f, float(wl_.height) - kTitlebarH);

    // Sidebar sheet: when docked (dockedT > 0), blends to glass shelf (if glass() is enabled).
    // In collapsed/shade mode (dockedT == 0), the sidebar is an opaque surface sheet spanning 0..sidebarW_
    // under the titlebar with no internal seam at contentLeft_.
    const auto baseBg = (glass() && dockedT > 0.001f) ? mix(p.surface, fade(p.surface, sheet), dockedT) : p.surface;
    if (sidebarW_ > 0 && sideH > 0) fill(ui_, {0, kTitlebarH, sidebarW_, sideH}, 0, baseBg);
    const float over = sidebarW_ - contentLeft_;
    if (over > 0.5f && sideH > 0) {
        const float sa = std::clamp(over / 40.f, 0.f, 1.f);
        const SkRect sr = SkRect::MakeXYWH(sidebarW_, kTitlebarH, 10, sideH);
        const SkPoint pts[2] = {{sidebarW_, kTitlebarH}, {sidebarW_ + 10, kTitlebarH}};
        const SkColor4f cols[2] = {{0, 0, 0, 0.06f * sa}, {0, 0, 0, 0}};
        SkPaint sp;
        sp.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, SkTileMode::kClamp), {})));
        ui_.canvas()->drawRect(sr, sp);
    }
    if (dockedT > 0.001f && sideH > 0) {
        fill(ui_, {contentLeft_ - 1, kTitlebarH, 1, sideH}, 0, fade(p.outlineVariant, .6f * dockedT));
    }

    Ui::Scope sidebarScope(ui_, {0, kTitlebarH, sidebarW_, sideH});
    const float itemW = 44.f + 204.f * openT;
    auto displayed = query_;
    if (focus_ == 1 && !preedit_.empty()) displayed.text.insert(displayed.cursor, preedit_);
    const float searchY = kTitlebarH + 10.f;
    searchField(ui_, "search", {12, searchY, itemW, 40}, displayed,
                {.placeholder = stillwater::i18n::tr("settings.search.placeholder", "Search settings"), .hint = "Ctrl+F", .focused = focus_ == 1});
    if (focus_ == 1 && openT > 0.5f) preedit({52, searchY, 180, 40}, query_, false);
    const auto results = filter(query_.text);
    const auto *highlight = results.empty() ? nullptr : results[size_t(std::clamp(searchIndex_, 0, int(results.size()) - 1))];
    const bool searching = !words(query_.text).empty();
    const float listTop = kTitlebarH + 58.f;
    float y = listTop + 4.f;
    {
        const float listH = std::max(0.f, float(wl_.height) - listTop);
        Ui::Scope scope(ui_, {0, listTop, sidebarW_, listH}, 0, -pixelOffset(ui_, sideScroll_));
        ui_.hit("side/list", {0, listTop + sideScroll_, sidebarW_, listH}, 0, kWheel);
        for (const auto &g : groups()) {
            bool any = false; float children = 0;
            std::vector<float> visibility;
            for (const auto &pg : g.pages) {
                const bool match = std::find(results.begin(), results.end(), &pg) != results.end();
                any |= match;
                const float v = ui_.ease("row/show/" + pg.id, match ? 1.f : 0.f, "standard", true);
                visibility.push_back(v); children += 40 * v;
            }
            const bool open = searching ? any : expanded_[g.id];
            const float present = ui_.ease("group/show/" + g.id, !searching || any ? 1.f : 0.f, "standard", true);
            const float amount = ui_.ease("group/height/" + g.id, open ? children : 0.f, "emphasized", true);
            const float rotation = ui_.ease("group/rotate/" + g.id, open ? 90.f : 0.f, "standard", true);
            const float trunkX = 21.f + 5.f * openT;
            const float expandT = children > 0.5f ? std::clamp(amount / children, 0.f, 1.f) : 0.f;
            if (present > .001f) {
                Ui::Scope header(ui_, {12, y, itemW, 36 * present});
                stateLayer(ui_, "group/" + g.id, {12, y, itemW, 36}, radiusSm, p.colorOnSurface, {.zoomHover = true, .enabled = !searching});
                if (ui_.access())
                    ui_.describe("group/" + g.id, {12, y, itemW, 36},
                                 {.role = kit::Role::TreeItem, .name = stillwater::i18n::tr("settings.group." + g.id, g.title),
                                  .states = kit::kAccExpandable | kit::accIf(open, kit::kAccExpanded) | kit::accIf(searching, kit::kAccDisabled)});
                if (openT > 0.02f) {
                    glyph(ui_, "chevron_right", trunkX, y + 18, 18, fade(p.colorOnSurfaceVariant, openT), 0, 400, rotation);
                }
                const float shadeIconX = 34.f - 13.f * expandT;
                const float iconX = shadeIconX + (48.f - shadeIconX) * openT;
                glyph(ui_, g.icon, iconX, y + 18, 20, p.colorOnSurfaceVariant);
                if (openT > 0.02f) {
                    label(ui_, stillwater::i18n::tr("settings.group." + g.id, g.title), {66, y, 184, 36}, type::bodyMedium, fade(p.colorOnSurface, openT));
                }
            }
            y += 36 * present;
            const float rowX = 27.f + 12.f * openT;
            const float rowRight = 62.f + 198.f * openT;
            const float rowW = rowRight - rowX;
            if (amount > 0.5f && present > 0.01f) {
                float lineY = y, lastCy = -1.f;
                for (size_t i = 0; i < g.pages.size(); ++i) {
                    if (visibility[i] > 0.001f) {
                        lastCy = lineY + 20.f * visibility[i];
                        lineY += 40.f * visibility[i];
                    }
                }
                if (lastCy > y) {
                    const float trunkTop = y - 5.f - 4.f * openT;
                    const float endX = rowX - 1.5f, r = std::min(4.f + 3.f * openT, std::max(0.f, endX - trunkX));
                    const auto lineCol = mix(p.outlineVariant, p.colorOnSurfaceVariant, 0.25f);
                    const auto lc = [&](float a) {
                        const auto c = fade(lineCol, a);
                        return SkColor4f{c.r, c.g, c.b, c.a};
                    };
                    Ui::Scope treeScope(ui_, {12, trunkTop, rowRight - 12, amount + 5});
                    SkPaint lp;
                    lp.setAntiAlias(true);
                    lp.setStyle(SkPaint::kStroke_Style);
                    lp.setStrokeWidth(1.5f);
                    lp.setStrokeCap(SkPaint::kRound_Cap);
                    lp.setStrokeJoin(SkPaint::kRound_Join);
                    lp.setColor4f(lc(0.75f * present));
                    const float trunkEnd = std::max(trunkTop, lastCy - r);
                    ui_.canvas()->drawLine(trunkX, trunkTop, trunkX, trunkEnd, lp);
                    lineY = y;
                    for (size_t i = 0; i < g.pages.size(); ++i) {
                        const float show = visibility[i];
                        if (show <= 0.001f) continue;
                        const float cy = lineY + 20.f * show;
                        lp.setColor4f(lc(0.75f * present * show));
                        SkPathBuilder pb;
                        pb.moveTo(trunkX, std::max(trunkTop, cy - r));
                        pb.quadTo(trunkX, cy, trunkX + r, cy);
                        pb.lineTo(endX, cy);
                        ui_.canvas()->drawPath(pb.detach(), lp);
                        lineY += 40.f * show;
                    }
                }
            }
            {
                Ui::Scope childrenScope(ui_, {12, y, rowRight - 12, amount});
                float rowY = y;
                for (size_t i = 0; i < g.pages.size(); ++i) {
                    const auto &pg = g.pages[i]; const float show = visibility[i];
                    if (show > .001f && amount > .001f) {
                        Ui::Scope rowScope(ui_, {rowX, rowY, rowW, 40 * show});
                        const bool current = &pg == page_;
                        const bool selected = searching && &pg == highlight;
                        const float lp = 7.5f + 4.5f * openT;
                        listRow(ui_, "page/" + pg.id, {rowX, rowY, rowW, 40}, {.icon = pg.iconSvg.empty() ? pg.icon : "", .selected = selected, .checked = current, .zoomHover = true, .centerFill = true, .radius = ui_.shapeRadius(40), .leftPadding = lp});
                        if (ui_.access())  // the row has no text of its own, folded or not
                            ui_.describe("page/" + pg.id, {rowX, rowY, rowW, 40},
                                         {.role = kit::Role::ListItem, .name = stillwater::i18n::tr("settings.page." + pg.id, pg.title),
                                          .states = kit::kAccSelectable | kit::accIf(current, kit::kAccSelected)});
                        const float selT = ui_.ease("page/" + pg.id + "#cf#amount", current ? 1.f : 0.f, "standard", true);
                        const auto textCol = mix(p.colorOnSurface, p.colorOnSecondaryContainer, std::clamp(selT, 0.f, 1.f));
                        if (!pg.iconSvg.empty()) {
                            drawPackedSvgIcon(ui_, pg.id, pg.iconSvg, rowX + lp + 10.f, rowY + 20.f, 20.f, textCol);
                        }
                        if (openT > 0.02f) highlighted(stillwater::i18n::tr("settings.page." + pg.id, pg.title), rowX + 44, midBaseline(ui_, type::bodyMedium, rowY, 40), std::max(0.f, rowW - 56), type::bodyMedium, fade(textCol, openT));
                        if (revealSearch_ && &pg == highlight) {
                            const float screenY = rowY - sideScroll_;
                            if (screenY < listTop) { sideScroll_ = std::max(0.f, rowY - listTop); ui_.wake(); }
                            else if (screenY + 40 > wl_.height - 12) { sideScroll_ = std::max(0.f, rowY + 52 - wl_.height); ui_.wake(); }
                            revealSearch_ = false;
                        }
                    }
                    rowY += 40 * show;
                }
            }
            y += amount + 8 * present;
        }
        if (results.empty() && openT > 0.2f) label(ui_, stillwater::i18n::tr("settings.search.empty", "No matches"), {24, y, 224, 48}, type::bodyMedium, fade(p.colorOnSurfaceVariant, openT), Align::Center);
    }
    sideMax_ = std::max(0.f, y + 12 - wl_.height);
    if (sideScroll_ > sideMax_) { sideScroll_ = sideMax_; ui_.wake(); }
}
void App::preedit(Box b, const LineEdit &e, bool masked) {
    if (preedit_.empty()) return;
    std::string prefix = e.text.substr(0, e.cursor), pre = preedit_;
    if (masked) {
        prefix.clear(); pre.clear();
        for (size_t i = 0; i < e.cursor; ++i) if ((static_cast<unsigned char>(e.text[i]) & 0xc0) != 0x80) prefix += "•";
        for (unsigned char c : preedit_) if ((c & 0xc0) != 0x80) pre += "•";
    }
    Ui::Scope clip(ui_, b);
    const float x = b.x + textWidth(ui_, prefix, type::bodyMedium);
    const float baseline = midBaseline(ui_, type::bodyMedium, b.y, b.h);
    fill(ui_, {x, baseline + 3, textWidth(ui_, pre, type::bodyMedium), 1}, 0, ui_.pal().primary);
}
}
