#include "app.hpp"
#include "ui/kit/window_chrome.hpp"
#include "util/i18n.hpp"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkRRect.h"
#include "include/effects/SkImageFilters.h"
#include <cmath>
namespace settings {
using namespace kit;
namespace {
constexpr float kContentTop = 64.f;
}
void App::card(Box b) {
    const auto &P = ui_.pal();
    rect(ui_, b, radiusMd, P.windowCard, 1, fade(P.outlineVariant, P.dark ? .35f : .65f));
}
void App::section(const std::string &id, const std::string &title, float x, float &y, float w) {
    sectionY_[id] = y - kContentTop;
    ui_.nextIsHeading();
    const std::string shown = page_ ? stillwater::i18n::tr("settings.section." + page_->id + "." + id, title) : title;
    label(ui_, shown, {x + 4, y, w - 8, 32}, type::titleMedium, ui_.pal().primary); y += 40;
}
void App::row(const std::string &id, const std::string &title, const std::string &subtitle, const std::string &icon, float x, float &y, float w, const std::string &trailing) {
    const float h = subtitle.empty() ? 40 : 56;
    listRow(ui_, id, {x + 4, y, w - 8, h}, {.icon = icon, .text = title, .supportingText = subtitle, .trailingText = trailing, .flags = kNoHover});
    y += h;
}
void App::content() {
    const Ui::Group told(ui_, "content", kit::Role::Panel, stillwater::i18n::tr("settings.page." + page_->id, page_->title));
    const float paneW = std::max(1.f, wl_.width - contentLeft_);
    fill(ui_, {contentLeft_, kTitlebarH, paneW, float(wl_.height) - kTitlebarH}, 0, ui_.pal().windowBody);
    ui_.hit("content", {contentLeft_, kTitlebarH, paneW, float(wl_.height) - kTitlebarH}, 0, kWheel);
    const float available = std::max(1.f, wl_.height - kContentTop - bottom_);
    maxScroll_ = std::max(0.f, contentH_ - available);
    scrollTarget_ = std::clamp(scrollTarget_, 0.f, maxScroll_);
    scrollValue_ = std::clamp(ui_.ease("scroll", scrollTarget_, "standard", true), 0.f, maxScroll_);
    float y = kContentTop; const float w = std::min(720.f, paneW - 64); const float x = contentLeft_ + (paneW - w) / 2;
    {
        Ui::Scope scope(ui_, {contentLeft_, kTitlebarH, paneW, float(wl_.height) - kTitlebarH}, 0, -pixelOffset(ui_, scrollValue_));  // whole device px: no text jitter
        passwordBox_ = {};
        if (auto *plg = plugins_.findByPageId(page_->id)) plg->render(ui_, x, y, w);
        else if (page_->id == "wifi") wifi(x, y, w);
        else if (page_->id == "appearance") appearance(x, y, w);
        else if (page_->id == "cursor") cursorPage(x, y, w);
        else if (page_->id == "windows") windows(x, y, w);
        else if (page_->id == "bluetooth") bluetooth(x, y, w);
        else if (page_->id == "battery") battery(x, y, w);
        else if (page_->id == "sound") sound(x, y, w);
        else if (page_->id == "notifications") notificationsPage(x, y, w);
        else if (page_->id == "player") player(x, y, w);
        else if (page_->id == "location") location(x, y, w);
        else if (page_->id == "display") display(x, y, w);
        else if (page_->id == "experiments") experiments(x, y, w);
        else if (page_->id == "timers") timers(x, y, w);
        else if (page_->id == "time") timePage(x, y, w);
        else if (page_->id == "language") languagePage(x, y, w);
        else if (page_->id == "ime") ime(x, y, w);
        else if (page_->id == "pointer") pointer(x, y, w);
        else if (page_->id == "keys") keys(x, y, w);
        else if (page_->id == "desktop") desktop(x, y, w);
        else if (page_->id == "startup") startup(x, y, w);
        else if (page_->id == "lock") lockPage(x, y, w);
        else if (page_->id == "signin") signinPage(x, y, w);
        else if (page_->id == "options") options(x, y, w);
        else if (page_->id == "calendars") calendars(x, y, w);
        else if (page_->id == "capture") capturePage(x, y, w);
        else if (page_->id == "system_network") systemNetworkPage(x, y, w);
        else if (page_->id == "permissions") permissionsPage(x, y, w);
        else if (page_->id == "screen_time") screenTime(x, y, w);
        else if (page_->id == "disk_cleanup") diskCleanup(x, y, w);
        else if (page_->id == "app_menus") appMenusPage(x, y, w);
        else if (page_->id == "agent") agentPage(x, y, w);
        else if (page_->id == "speech") speechPage(x, y, w);
        else if (page_->id == "accessibility") accessibilityPage(x, y, w);
        else if (page_->id == "assign_workspaces") assignWorkspaces(x, y, w);
        else if (page_->id == "plugins") pluginsPage(x, y, w);
        else if (page_->id.rfind("pkg-", 0) == 0) pkgSchemaPage(x, y, w);
        else {
            const auto intro = wrap(ui_, stillwater::i18n::tr("settings.unported.title", "Still in the Qt Settings"), type::headlineSmall, w - 32, 2);
            y = lines(ui_, intro, x + 4, y + 28, 30, type::headlineSmall, ui_.pal().colorOnSurface) + 12;
            for (const auto &s : page_->sections) {
                section(s.id, s.title, x, y, w);
                card({x, y, w, 80});
                row("unported/" + s.id, s.title, stillwater::i18n::tr("settings.unported.detail", "This section has not been ported yet."), "construction", x, y, w);
                y += 36;
            }
        }
    }
    y += std::clamp(termDock_.h, 44.f, 420.f) + 16;  // the end of the page can be scrolled clear of the terminal (44: folded, before its first frame)
    contentH_ = y - kContentTop;
    const float maximum = std::max(0.f, contentH_ - available);
    if (std::fabs(maximum - maxScroll_) > .1f) { maxScroll_ = maximum; ui_.wake(); }
    if (!pendingSection_.empty()) { const auto s = pendingSection_; pendingSection_.clear(); jump(s); ui_.wake(); }
    if (scrollTarget_ > maxScroll_) { scrollTarget_ = maxScroll_; ui_.wake(); }
    const float opacity = ui_.ease("scrollbar/alpha", (lastScroll_ || ui_.pressed("scrollbar") || ui_.hovered("scrollbar")) && maxScroll_ > 0 ? 1.f : 0.f, "fade", true);
    if (maxScroll_ > 0) {
        const float track = available, thumb = std::max(32.f, track * available / std::max(available, contentH_));
        const float pos = kContentTop + (track - thumb) * scrollValue_ / maxScroll_;
        const Box bar{float(wl_.width - 12), kContentTop, 12, track};
        ui_.hit("scrollbar", bar, 0, kDrag);
        if (ui_.access())
            ui_.describe("scrollbar", bar, {.role = kit::Role::ScrollBar, .name = "Scroll", .range = {0, maxScroll_, available * 0.8f, scrollValue_, 0, true}});
        fill(ui_, {float(wl_.width - 9), pos, 6, thumb}, 3, fade(ui_.pal().colorOnSurfaceVariant, .65f * opacity));
    }
}
void App::floating(Box b, stillwater::ui::Rgba fillColor, float a, float fillAlpha) {
    if (b.w <= 0.f || b.h <= 0.f || a <= 0.001f) return;
    auto *c = ui_.canvas();
    const SkRRect rr = SkRRect::MakeRectXY(b.sk(), radiusLg, radiusLg);
    const std::string rimKey = "f" + std::to_string(floatingN_++);
    rim_.gather(c, rimKey, rr);  // before the glass covers what's behind
    {
        // Tight drop shadow on the lines of the sidebar shade, slightly smaller,
        // cut outside the card so the translucent blurred backdrop never darkens.
        SkPaint sp;
        sp.setAntiAlias(true);
        sp.setColor4f({0, 0, 0, (ui_.pal().dark ? 0.14f : 0.08f) * a});
        sp.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 2.5f));
        c->save();
        c->clipRRect(rr, SkClipOp::kDifference, true);
        c->drawRRect(SkRRect::MakeRectXY(b.moved(0.f, 1.f).sk(), radiusLg, radiusLg), sp);
        c->restore();
    }
    const float bgA = std::clamp(fillAlpha, 0.f, 1.f) * a;
    if (bgA < 0.999f) {
        c->save();
        c->clipRRect(rr, true);
        auto bounds = b.sk(); auto blur = SkImageFilters::Blur(24, 24, SkTileMode::kClamp, nullptr);
        SkCanvas::SaveLayerRec layer;
        layer.fBounds = &bounds; layer.fBackdrop = blur.get();
        c->saveLayer(layer);
        fill(ui_, b, radiusLg, fade(fillColor, bgA));
        c->restore(); c->restore();
    } else {
        fill(ui_, b, radiusLg, fade(fillColor, bgA));
    }
    EdgeRim::Params rp;
    rp.bloomStrength = float(appearCfg_.isDarkMode ? appearCfg_.bloomStrengthDarkPct : appearCfg_.bloomStrengthLightPct) / 100.f;
    rp.bloomPx = float(appearCfg_.bloomSizePx);
    rp.bloomTail = float(appearCfg_.bloomTailPct) / 100.f;
    rp.bloomBack = float(appearCfg_.isDarkMode ? appearCfg_.bloomBackDarkPct : appearCfg_.bloomBackLightPct) / 100.f;
    rp.bloomReflect = float(appearCfg_.isDarkMode ? appearCfg_.bloomReflectDarkPct : appearCfg_.bloomReflectLightPct) / 100.f;
    rp.bloomAllSides = appearCfg_.bloomAllSides;
    rp.lensBandPx = float(appearCfg_.lensBandPx);
    rp.lensBendPx = float(appearCfg_.lensBendPx);
    rp.lensCurve = float(appearCfg_.lensCurveTenths) / 10.f;
    rp.lensRgbSplit = appearCfg_.lensRgbSplit;
    rim_.ring(c, rimKey, rr, a, rp);
}
void App::titlebar() {
    const Ui::Group told(ui_, "titlebar", kit::Role::ToolBar, "Title bar");
    const Box b{0, 0, float(wl_.width), kTitlebarH};
    const float barOpacity = float(effectiveSurfaceOpacity(appearCfg_, "bar"));
    const float defaultBarA = theme_.sheetOpacity >= 0 ? theme_.sheetOpacity : 0.65f;
    const float barA = glass() ? (barOpacity < 0.999f ? barOpacity : defaultBarA) : 1.f;
    const float dockedT = std::clamp((contentLeft_ - kSidebarRail) / (kSidebarFull - kSidebarRail), 0.f, 1.f);
    const kit::BarSlots slots = kit::barSlots(theme_, b.w, contentLeft_, dockedT);
    kit::barGround(ui_, {.W = b.w, .contentLeft = contentLeft_, .docked = dockedT, .bar = kit::barMaterial(ui_, wl_.activated, barA),
                         .side = fade(ui_.pal().surface, glass() ? sideOpacity() : 1.f), .seam = kit::barSeam(ui_, .45f)});

    Ui::Scope titleScope(ui_, b);
    ui_.hit("titlebar", b, 0, kClick | kNoHover | kGrab);

    // The sidebar's header: the app's name and the fold button
    iconButton(ui_, "sidebar/close", slots.toggleX, 8, {.icon = sidebarOpen_ ? "left_panel_close" : "left_panel_open", .size = 36, .zoomHover = true,
               .tip = sidebarOpen_ ? stillwater::i18n::tr("settings.sidebar.collapse", "Collapse sidebar")
                                   : stillwater::i18n::tr("settings.sidebar.expand", "Expand sidebar")});

    if (dockedT > 0.05f && slots.titleW > 20.f) {
        if (slots.titleIcon) glyph(ui_, "settings", 24, 26, 20, fade(ui_.pal().primary, dockedT));
        label(ui_, stillwater::i18n::tr("settings.title", "Settings"), {slots.titleX, 0, slots.titleW, kTitlebarH}, type::titleMedium, fade(ui_.pal().colorOnSurface, dockedT));
    }

    // Page navigation (at the content's left edge):
    kit::ToolGroup nav(ui_, slots.mainX, 2);
    nav.add("back", {.icon = "arrow_back", .enabled = historyIndex_ > 0, .tip = stillwater::i18n::tr("common.back", "Back")});
    nav.add("forward", {.icon = "arrow_forward", .enabled = historyIndex_ + 1 < history_.size(), .tip = stillwater::i18n::tr("common.forward", "Forward")});

    const float titleX = slots.mainX + kit::ToolGroup::width(2) + 12.f, end = slots.mainRight;
    const float titleW = std::min(200.f, std::max(80.f, end - titleX - 8.f));
    label(ui_, stillwater::i18n::tr("settings.page." + page_->id, page_->title), {titleX, 0, titleW, kTitlebarH}, type::titleLarge, ui_.pal().colorOnSurface);
    float x = titleX + 8.f + titleW;
    if (page_->sections.size() > 1) for (const auto &s : page_->sections) {
        ChipSpec chipSpec{.text = stillwater::i18n::tr("settings.section." + page_->id + "." + s.id, s.title), .zoomHover = true}; const float cw = chipWidth(ui_, chipSpec);
        if (x + cw > end - 4) break;
        chip(ui_, "section/" + s.id, x, 10, chipSpec); x += cw + 6;
    }
    kit::windowButtons(ui_, b.w, {.maximized = wl_.maximized, .focused = wl_.activated, .minimizeTip = stillwater::i18n::tr("common.minimize", "Minimize"),
                                  .maximizeTip = stillwater::i18n::tr("common.maximize", "Maximize"), .restoreTip = stillwater::i18n::tr("common.restore", "Restore"),
                                  .closeTip = stillwater::i18n::tr("common.close", "Close")});
}
}
