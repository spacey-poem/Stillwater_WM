#include "frame.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/palette.hpp"
#include "util/account.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace swapp {

namespace plugins = stillwater::plugins;
using namespace stillwater::ui::kit;
using stillwater::ui::Rgba;

namespace {

constexpr float kRowH = 40, kRowStep = 44;
constexpr uint64_t kDoubleClickMs = 400;

std::string statePath() {
    const std::string home = stillwater::account::stateHome();
    return home.empty() ? std::string() : home + "/stillwater/app-frames";
}

// "<key>\t<folded 0|1>\t<page>" per line.
struct Kept {
    bool folded = false;
    std::string page;
};
bool readKept(const std::string &key, Kept &out) {
    std::ifstream in(statePath());
    for (std::string line; std::getline(in, line);) {
        std::istringstream f(line);
        std::string k, folded, page;
        if (!std::getline(f, k, '\t') || k != key || !std::getline(f, folded, '\t')) continue;
        std::getline(f, page);
        out.folded = folded == "1";
        out.page = page;
        return true;
    }
    return false;
}

}  // namespace

Frame::Frame(const plugins::FrameDecl &d, std::string key, bool popout) : d_(d), key_(std::move(key)), popout_(popout) {
    folded_ = d_.leftFolded;
    if (!d_.pages.empty()) page_ = d_.pages.front().id;
    Kept k;
    if (readKept(key_, k)) {
        folded_ = k.folded && d_.leftFold;
        if (pageDecl(k.page)) page_ = k.page;
    }
}

const plugins::FramePage *Frame::pageDecl(const std::string &id) const {
    for (const auto &p : d_.pages)
        if (p.id == id) return &p;
    return nullptr;
}

bool Frame::setPage(const std::string &id) {
    if (id.empty()) {  // none of them: the app shows something of its own (not remembered)
        page_.clear();
        return true;
    }
    if (!pageDecl(id)) return false;
    if (page_ != id) {
        page_ = id;
        save();
    }
    return true;
}

void Frame::save() const {
    const std::string path = statePath();
    if (path.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        for (std::string line; std::getline(in, line);)
            if (line.compare(0, key_.size() + 1, key_ + "\t") != 0 && lines.size() < 512) lines.push_back(line);
    }
    lines.push_back(key_ + "\t" + (folded_ ? "1" : "0") + "\t" + page_);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const auto &l : lines) out << l << '\n';
        if (!out) return;
    }
    std::filesystem::rename(tmp, path, ec);
}

void Frame::layout(Ui &ui, float W, float H, const Look &look) {
    W_ = W, H_ = H;
    const float B = d_.bottom ? std::min(d_.bottomHeight, std::floor(H / 2)) : 0.f;
    // Narrow: the right pane goes first, then the left folds to a rail.
    const float leftOpen = d_.left ? ((folded_ ? kRail : d_.leftWidth)) : 0.f;
    const bool rightShown = d_.right && W >= leftOpen + d_.rightWidth + 360;
    narrow_ = d_.left && d_.leftFold && W < d_.leftWidth + 360;
    const float leftTarget = d_.left ? ((folded_ || narrow_) ? kRail : d_.leftWidth) : 0.f;
    const float rightTarget = rightShown ? d_.rightWidth : 0.f;
    L_ = d_.left ? std::round(ui.ease("frame/left", leftTarget, "emphasized", true)) : 0.f;
    R_ = d_.right ? std::round(ui.ease("frame/right", rightTarget, "emphasized", true)) : 0.f;
    animating_ = std::fabs(L_ - leftTarget) > 0.5f || std::fabs(R_ - rightTarget) > 0.5f;

    const bool top = d_.top || d_.sheet;
    sideTop_ = top ? kHeader : 0.f;
    top_ = top ? Box{0, 0, W, kHeader} : Box{};
    bottom_ = d_.bottom ? Box{0, H - B, W, B} : Box{};
    left_ = d_.left ? Box{0, sideTop_, L_, H - B - sideTop_} : Box{};
    right_ = R_ > 0.5f ? Box{W - R_, sideTop_, R_, H - B - sideTop_} : Box{};
    content_ = {L_, kHeader, std::max(0.f, W - L_ - R_), std::max(0.f, H - B - kHeader)};
    back_ = {L_, sideTop_, content_.w, std::max(0.f, H - B - sideTop_)};  // the opaque part
    // Opaque panes join it (they stand beside it, so it stays one box).
    opaque_ = back_;
    if (d_.left && d_.leftOpaque) opaque_.x = 0, opaque_.w += L_;
    if (R_ > 0.5f && d_.rightOpaque) opaque_.w += R_;

    // The header row's free part: between the title and the buttons.
    const std::string shown = title_.empty() ? (pageDecl(page_) ? pageDecl(page_)->title : look.title) : title_;
    const Font f = d_.left ? type::titleLarge : type::titleMedium;
    const auto &th = ui.theme();
    const float lead = windowButtonsEnd(th, true, popout_), trail = windowButtonsEnd(th, false, popout_);
    if (d_.left && d_.leftFold) {
        slots_ = barSlots(th, W, L_, (L_ - kRail) / std::max(1.f, d_.leftWidth - kRail), true, popout_);
        titleX_ = slots_.mainX + 6;
    } else {
        slots_ = {};
        titleX_ = d_.left ? L_ + 20 : (look.appIcon.empty() ? 16.f : 44.f);
        if (lead > 0) titleX_ = std::max(titleX_, lead + (d_.left || look.appIcon.empty() ? 12 : 42));
    }
    shownTitle_ = shown;
    const float buttonsLeft = W - (trail > 0 ? trail : 4);
    const float titleMax = std::max(0.f, std::min((W - titleX_) * 0.45f, buttonsLeft - 8 - titleX_));
    titleW_ = std::min(textWidth(ui, shown, f), titleMax);
    const float freeX = titleX_ + titleW_ + 16;
    headerFree_ = {freeX, 0, std::max(0.f, buttonsLeft - 8 - freeX), kHeader};

    // The left pane's free part: below its pages (below its top row when there's no top bar).
    const float navTop = sideTop_ + (top ? 8.f : kHeader + 4);
    const float step = d_.leftFold ? kRowStep : std::min(kRowH, L_ - 8) + 4;  // a strip's pages are icons
    const float navEnd = navTop + step * float(d_.pages.size());
    const float freeTop = d_.pages.empty() ? (top ? sideTop_ : kHeader) : navEnd + 8;
    leftFree_ = d_.left ? Box{0, freeTop, L_, std::max(0.f, left_.y + left_.h - freeTop)} : Box{};
}

std::optional<Box> Frame::area(std::string_view name) const {
    if (name == "content") return content_;
    if (name == "header") return headerFree_;
    if ((name == "left" || name == "sidebar") && d_.left) return leftFree_;
    if (name == "right" && R_ > 0.5f) return right_;
    if (name == "bottom" && d_.bottom) return bottom_;
    return std::nullopt;
}

void Frame::tellAreas(Ui &ui) const {
    // The header row is one part, whichever pieces it runs over
    const auto below = [](Box b) { const float y = std::max(b.y, kHeader); return Box{b.x, y, b.w, std::max(0.f, b.y + b.h - y)}; };
    ui.area("frame/top", "Title bar", {0, 0, W_, kHeader});
    if (d_.left) ui.area("frame/left", "Side pane", below(left_));
    ui.area("frame/content", "Content", content_);
    if (R_ > 0.5f) ui.area("frame/right", "Right pane", below(right_));
    if (d_.bottom) ui.area("frame/bottom", "Bottom bar", bottom_);
}

// A page in the left pane.
static void describePage(Ui &ui, const std::string &id, const Box &b, const std::string &title, bool shown) {
    if (ui.access())
        ui.describe(id, b, {.role = Role::ListItem, .name = title, .states = kAccSelectable | accIf(shown, kAccSelected)});
}

Box Frame::opaque() const { return d_.sheet ? Box{} : opaque_; }

// The header row (the top bar, or the content's top row and the panes' beside it).
bool Frame::movesAt(float x, float y) const { return y >= 0 && y < kHeader && x >= 0 && x < W_; }

void Frame::paintBack(Ui &ui, const Look &look) {
    const Palette &P = ui.pal();
    const float shelfA = ui.theme().sheetOpacity >= 0 ? ui.theme().sheetOpacity : 0.5f;
    const Rgba bar = barMaterial(ui, look.focused, look.glass ? 0.65f : 1.f);
    const Rgba shelf = fade(P.surface, look.glass ? shelfA : 1.f);
    const Rgba seam = fade(P.outlineVariant, look.glass ? 0.45f : 0.8f);
    const Rgba solid = fade(P.windowBar, 1.f);  // an opaque pane: the bar's material without the glass
    const float W = W_, H = H_;
    if (d_.sheet) {
        fill(ui, {0, 0, W, H}, 0, shelf);
        fill(ui, top_, 0, bar);
        fill(ui, {0, kHeader - 1, W, 1}, 0, seam);
        return;
    }
    fill(ui, back_, 0, P.windowBody);
    if (d_.left) fill(ui, left_, 0, d_.leftOpaque ? solid : shelf);
    if (R_ > 0.5f) fill(ui, right_, 0, d_.rightOpaque ? solid : shelf);
    if (d_.top)
        barGround(ui, {.W = W, .contentLeft = L_, .docked = (L_ - kRail) / std::max(1.f, d_.leftWidth - kRail), .split = d_.split,
                       .bar = bar, .side = shelf, .seam = barSeam(ui, look.glass ? 0.45f : 0.8f)});
    if (d_.bottom) fill(ui, bottom_, 0, bar);
    // The seams: each piece marked off from the content and from the pieces beside it.
    const float sideH = (H - bottom_.h) - sideTop_;
    if (d_.left) fill(ui, {L_ - 1, sideTop_, 1, sideH}, 0, seam);
    if (R_ > 0.5f) fill(ui, {W - R_, sideTop_, 1, sideH}, 0, seam);
    if (d_.bottom) fill(ui, {0, bottom_.y, W, 1}, 0, seam);
}

void Frame::paintChrome(Ui &ui, const Look &look) {
    const Palette &P = ui.pal();
    const Rgba on = fade(P.colorOnSurface, look.focused ? 1.f : 0.7f);

    // The left pane: its fold button and the app's name (on the top bar, or the pane's top row),
    // then its pages.
    if (d_.left && !d_.leftFold) {
        // A tool strip: nothing of the frame's in it but its pages (as icons, with tips).
        float y = sideTop_ + (d_.top ? 8.f : kHeader + 4);
        const float s = std::min(kRowH, L_ - 8);
        for (const auto &pg : d_.pages) {
            const Box b{std::round((L_ - s) / 2), y, s, s};
            const bool sel = pg.id == page_;
            const std::string id = "frame/page/" + pg.id;
            const float r = ui.shapeRadius(s);
            centerFill(ui, id + "#sel", b, sel, P.secondaryContainer, r);
            stateLayer(ui, id, b, r, P.colorOnSurface, {.zoomHover = true});
            ui.tip(id, pg.title, Ui::TipSide::Right);
            describePage(ui, id, b, pg.title, sel);
            glyph(ui, pg.icon, b.cx(), b.cy(), 20, sel ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant, sel ? 1.f : 0.f);
            y += s + 4;
        }
    } else if (d_.left) {
        const float openT = std::clamp((L_ - kRail) / std::max(1.f, d_.leftWidth - kRail), 0.f, 1.f);
        iconButton(ui, "frame/fold", slots_.toggleX, kToolY,
                   {.icon = (folded_ || narrow_) ? "left_panel_open" : "left_panel_close", .size = kTool, .zoomHover = true,
                    .enabled = !narrow_, .tip = (folded_ || narrow_) ? "Open the side pane" : "Fold the side pane"});
        if (openT > 0.02f && !look.appTitle.empty() && slots_.titleW > 20) {
            const bool icon = slots_.titleIcon && !look.appIcon.empty();
            if (icon) glyph(ui, look.appIcon, 24, kHeader / 2, 20, fade(P.primary, openT));
            const float x = icon || !slots_.titleIcon ? slots_.titleX : 20;
            label(ui, look.appTitle, {x, 0, slots_.titleX + slots_.titleW - x, kHeader}, type::titleMedium, fade(on, openT));
        }
        const float itemW = L_ - 24;
        float y = sideTop_ + (d_.top ? 8.f : kHeader + 4);
        for (const auto &pg : d_.pages) {
            const Box b{12, y, itemW, kRowH};
            const bool sel = pg.id == page_;
            const std::string id = "frame/page/" + pg.id;
            // The theme's radius (not a pill); the selection fills from the click and empties the same way.
            const float r = ui.shapeRadius(kRowH);
            centerFill(ui, id + "#sel", b, sel, quietSelection(P), r);
            stateLayer(ui, id, b, r, P.colorOnSurface, {.zoomHover = true});
            if (openT < 0.5f) ui.tip(id, pg.title);
            describePage(ui, id, b, pg.title, sel);
            const Rgba ic = sel ? P.primary : P.colorOnSurfaceVariant;
            glyph(ui, pg.icon, 12 + 22, y + kRowH / 2, 20, ic, sel ? 1.f : 0.f);
            if (openT > 0.02f) {
                Ui::Scope clip(ui, b);
                label(ui, pg.title, {56, y, d_.leftWidth - 80, kRowH}, type::labelLarge,
                      fade(P.colorOnSurface, openT));
            }
            y += kRowStep;
        }
    } else if (!look.appIcon.empty()) {
        glyph(ui, look.appIcon, titleX_ - 18, kHeader / 2, 20, fade(P.primary, look.focused ? 1.f : 0.7f));
    }

    // The title.
    if (titleW_ > 1) {
        const Font f = d_.left ? type::titleLarge : type::titleMedium;
        text(ui, elided(ui, shownTitle_, f, titleW_ + 1), titleX_, midBaseline(ui, f, 0, kHeader), f, on);
    }

    windowButtons(ui, W_, {.minimize = "frame/min", .maximize = "frame/max", .close = "frame/close", .maximized = look.maximized,
                           .focused = look.focused, .closeOnly = popout_});
}

Frame::Act Frame::event(const Event &e, uint64_t) {
    // Only clicks: a press goes on to the release.
    if (e.kind != Event::Click) return Act::None;
    std::string rest;
    if (e.is("frame/min")) return Act::Minimize;
    if (e.is("frame/max")) return Act::Maximize;
    if (e.is("frame/close")) return Act::Close;
    if (e.is("frame/fold")) {
        if (narrow_ || !d_.leftFold) return Act::None;
        folded_ = !folded_;
        save();
        return Act::Repaint;
    }
    if (e.under("frame/page/", &rest)) {
        if (rest == page_ || !pageDecl(rest)) return Act::None;
        setPage(rest);
        return Act::Page;
    }
    return Act::None;
}

bool Frame::movePress(uint64_t nowMs) {
    const bool twice = lastMovePress_ && nowMs - lastMovePress_ < kDoubleClickMs;
    lastMovePress_ = twice ? 0 : nowMs;
    return twice;
}

}  // namespace swapp
