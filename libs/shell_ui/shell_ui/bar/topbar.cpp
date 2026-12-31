#include "shell_ui/bar/topbar.hpp"

#include "shell_ui/bar/dock_menu.hpp"
#include "ui/draw_util.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"
#include "shell_ui/bar/status_glyphs.hpp"
#include "shell_ui/bar/tray_icon.hpp"
#include "util/time_format.hpp"
#include "util/workspace_assignments.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"
#include "modules/skottie/include/Skottie.h"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <ctime>
#include <set>
#include <sstream>
#include <sys/time.h>

namespace stillwater::ui {

namespace {
// TopBar.qml's compact measures (logical px).
constexpr float kBarHeight = 34, kCell = 30, kPad = 2, kIcon = 22;
constexpr float kAwayPx = kBarHeight + 8;  // past the edge, its shadow too
constexpr double kFarOut = -1e4;            // where the pointer is once the last finger lifted
constexpr float kGroupGap = 6, kCellGap = 2, kTileGap = 4, kSeparator = 2;
constexpr float kDividerWidth = 2 * kGroupGap + kSeparator;
// A numbered workspace's number in its well (BarGroup::fixed): its column and size.
constexpr float kFixedLead = 11, kFixedFont = 10;
constexpr float kCellY = (kBarHeight - kCell) / 2;

// Skottie Lottie JSON: 8-tooth settings gear vector animation rotating 90 deg over frames 0..60.

// Skottie Lottie JSON: 9-dot launcher glyph morphing into X (Close) with 90 deg rotation.
constexpr char kAppsCloseLottieJson[] =
    R"json({"v":"5.5.7","fr":60,"ip":0,"op":60,"w":100,"h":100,"nm":"AppsClose","layers":[{"ty":4,"ip":0,"op":60,"ks":{"r":{"a":1,"k":[{"t":0,"s":[0],"e":[90]},{"t":60,"s":[90]}]},"p":{"k":[50,50]},"a":{"k":[50,50]}},"shapes":[{"ty":"gr","it":[{"ty":"gr","it":[{"ty":"rc","p":{"a":1,"k":[{"t":0,"s":[22,22],"e":[22,22]},{"t":60,"s":[22,22]}]},"s":{"a":1,"k":[{"t":0,"s":[14,14],"e":[24,14]},{"t":60,"s":[24,14]}]},"r":5},{"ty":"tr","p":{"k":[22,22]},"a":{"k":[22,22]},"r":{"a":1,"k":[{"t":0,"s":[0],"e":[45]},{"t":60,"s":[45]}]}}]},{"ty":"gr","it":[{"ty":"rc","p":{"a":1,"k":[{"t":0,"s":[50,22],"e":[36,36]},{"t":60,"s":[36,36]}]},"s":{"a":1,"k":[{"t":0,"s":[14,14],"e":[24,14]},{"t":60,"s":[24,14]}]},"r":5},{"ty":"tr","p":{"k":[36,36]},"a":{"k":[36,36]},"r":{"a":1,"k":[{"t":0,"s":[0],"e":[45]},{"t":60,"s":[45]}]}}]},{"ty":"gr","it":[{"ty":"rc","p":{"a":1,"k":[{"t":0,"s":[78,22],"e":[78,22]},{"t":60,"s":[78,22]}]},"s":{"a":1,"k":[{"t":0,"s":[14,14],"e":[24,14]},{"t":60,"s":[24,14]}]},"r":5},{"ty":"tr","p":{"k":[78,22]},"a":{"k":[78,22]},"r":{"a":1,"k":[{"t":0,"s":[0],"e":[-45]},{"t":60,"s":[-45]}]}}]},{"ty":"gr","it":[{"ty":"rc","p":{"a":1,"k":[{"t":0,"s":[22,50],"e":[36,64]},{"t":60,"s":[36,64]}]},"s":{"a":1,"k":[{"t":0,"s":[14,14],"e":[24,14]},{"t":60,"s":[24,14]}]},"r":5},{"ty":"tr","p":{"k":[36,64]},"a":{"k":[36,64]},"r":{"a":1,"k":[{"t":0,"s":[0],"e":[-45]},{"t":60,"s":[-45]}]}}]},{"ty":"gr","it":[{"ty":"rc","p":{"a":1,"k":[{"t":0,"s":[50,50],"e":[50,50]},{"t":60,"s":[50,50]}]},"s":{"a":1,"k":[{"t":0,"s":[14,14],"e":[18,18]},{"t":60,"s":[18,18]}]},"r":5},{"ty":"tr","p":{"k":[50,50]},"a":{"k":[50,50]},"r":{"a":1,"k":[{"t":0,"s":[0],"e":[45]},{"t":60,"s":[45]}]}}]},{"ty":"gr","it":[{"ty":"rc","p":{"a":1,"k":[{"t":0,"s":[78,50],"e":[64,36]},{"t":60,"s":[64,36]}]},"s":{"a":1,"k":[{"t":0,"s":[14,14],"e":[24,14]},{"t":60,"s":[24,14]}]},"r":5},{"ty":"tr","p":{"k":[64,36]},"a":{"k":[64,36]},"r":{"a":1,"k":[{"t":0,"s":[0],"e":[-45]},{"t":60,"s":[-45]}]}}]},{"ty":"gr","it":[{"ty":"rc","p":{"a":1,"k":[{"t":0,"s":[22,78],"e":[22,78]},{"t":60,"s":[22,78]}]},"s":{"a":1,"k":[{"t":0,"s":[14,14],"e":[24,14]},{"t":60,"s":[24,14]}]},"r":5},{"ty":"tr","p":{"k":[22,78]},"a":{"k":[22,78]},"r":{"a":1,"k":[{"t":0,"s":[0],"e":[-45]},{"t":60,"s":[-45]}]}}]},{"ty":"gr","it":[{"ty":"rc","p":{"a":1,"k":[{"t":0,"s":[50,78],"e":[64,64]},{"t":60,"s":[64,64]}]},"s":{"a":1,"k":[{"t":0,"s":[14,14],"e":[24,14]},{"t":60,"s":[24,14]}]},"r":5},{"ty":"tr","p":{"k":[64,64]},"a":{"k":[64,64]},"r":{"a":1,"k":[{"t":0,"s":[0],"e":[45]},{"t":60,"s":[45]}]}}]},{"ty":"gr","it":[{"ty":"rc","p":{"a":1,"k":[{"t":0,"s":[78,78],"e":[78,78]},{"t":60,"s":[78,78]}]},"s":{"a":1,"k":[{"t":0,"s":[14,14],"e":[24,14]},{"t":60,"s":[24,14]}]},"r":5},{"ty":"tr","p":{"k":[78,78]},"a":{"k":[78,78]},"r":{"a":1,"k":[{"t":0,"s":[0],"e":[45]},{"t":60,"s":[45]}]}}]},{"ty":"fl","c":{"k":[1,1,1,1]}},{"ty":"tr"}]}]}]})json";

std::string now(const char *fmt) {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    stillwater::timefmt::localTimeOf(t, tm);
    char buf[64];
    std::strftime(buf, sizeof buf, fmt, &tm);
    return buf;
}
}  // namespace

sk_sp<skottie::Animation> appsCloseAnimation(ColorObserver &observer) {
    return observer.makeAnimation(kAppsCloseLottieJson, sizeof(kAppsCloseLottieJson) - 1);
}

TopBar::TopBar(const Host &host, Gpu &gpu, AppIcons::IconPath iconPath) : host_(host), gpu_(gpu), icons_(host, gpu, std::move(iconPath)) {
    appsCloseObserver_ = std::make_unique<ColorObserver>();
    appsCloseAnim_ = appsCloseObserver_->makeAnimation(kAppsCloseLottieJson, sizeof(kAppsCloseLottieJson) - 1);
}

TopBar::~TopBar() {
    if (hideTimer_) host_.timerCancel(hideTimer_);
    if (canvas_) {
        gpu_.forget(canvas_);
        host_.nodeDestroy(canvas_);
    }
}

uint32_t TopBar::msToNextMinute() {
    timeval tv{};
    gettimeofday(&tv, nullptr);
    const uint64_t ms = uint64_t(tv.tv_sec % 60) * 1000 + tv.tv_usec / 1000;
    return uint32_t(60000 - ms + 20);  // a hair past, so the minute has turned
}

std::string TopBar::stash() const {
    std::ostringstream o;
    o << canvas_;
    return o.str();
}

void TopBar::adopt(std::string_view stash) {
    std::istringstream in{std::string(stash)};
    in >> canvas_;
    // An older version's icon nodes ("node=key"): the icons are drawn on the canvas now.
    std::string pair;
    while (in >> pair) {
        const size_t eq = pair.find('=');
        if (eq != std::string::npos) host_.nodeDestroy(std::stoull(pair.substr(0, eq)));
    }
    iconsSeen_ = false;
    placed_ = false;  // placed again (same rect: nothing moves) on the next update
    material_ = 0;
}

uint32_t TopBar::targetMaterial() const {
    if (!hero::translucentBar(theme_)) return MS_MATERIAL_NONE;
    // Live with a sheet out (the sheet is live glass and the bar is one surface with it), and
    // over a maximized or fullscreen window while revealed from its autohide, until its slide
    // away lands.
    if (model_.held) return MS_MATERIAL_LIVE;
    const bool cover = model_.fullscreenActive || model_.maximizedActive;
    if (cover) return revealed_ || sliding_ ? MS_MATERIAL_LIVE : MS_MATERIAL_DESKTOP;
    // A window moved up under the strip (a floating one) is behind it too: the rule every bar
    // style and popout shares (hero::backdropMaterial). Zoomed out the cached picture stays exact
    // (the core reads it back through the camera).
    return hero::backdropMaterial(model_.windows, {0, 0, model_.width, int32_t(kBarHeight)});
}

void TopBar::applyMaterial() {
    if (!canvas_ || !placed_) return;
    const uint32_t m = targetMaterial();
    if (m == material_) return;
    material_ = m;
    // Glass gets the rim like every popout (the core leaves it out along a
    // sheet hanging from the bar and on the screen's edges).
    host_.nodeSet(canvas_, Node().material(m).rim(m != MS_MATERIAL_NONE));
    damageAll();
}

void TopBar::setGlass(const World &) {
    applyMaterial();
}

namespace {
// A baseline centring a font's cap height on the bar.
float baseline(const SkFont &f) {
    SkFontMetrics fm;
    f.getMetrics(&fm);
    const float cap = fm.fCapHeight > 0 ? fm.fCapHeight : -fm.fAscent * 0.7f;
    return std::round(kBarHeight / 2 + cap / 2);
}

}  // namespace

// The media button's track: the title and artist elided as drawn, their widths, and the
// button's width (the art, the gaps and the text).
TopBar::TrackInfo TopBar::measureTrack(const BarMedia &m) const {
    TrackInfo tr;
    tr.artUrl = m.artUrl;
    tr.playing = m.playing;
    SkFont titleFont(gpu_.ui(SkFontStyle::kMedium_Weight), 13), artistFont(gpu_.ui(SkFontStyle::kNormal_Weight), 13);
    for (SkFont *f : {&titleFont, &artistFont}) f->setSubpixel(true), f->setHinting(SkFontHinting::kSlight);
    tr.title = gpu_.elide(m.title, titleFont, 180);
    tr.titleW = gpu_.shapeText(tr.title, titleFont).advance;
    if (!m.artist.empty()) {
        tr.artist = gpu_.elide(m.artist, artistFont, 120);
        tr.artistW = gpu_.shapeText(tr.artist, artistFont).advance;
    }
    tr.w = std::min(28.f, kCell - 4) + 8 + tr.titleW + (tr.artist.empty() ? 0 : 8 + tr.artistW) + 12;
    return tr;
}

// TopBar.qml's middle segment: a Row (spacing 6) of the clock button (time
// and date, 24 of padding), and while a player exists a divider, the media
// button (art, title up to 180, artist up to 120, 12 of padding) and play;
// the segment (2 of padding) centred on the screen.
std::vector<TopBar::Prim> TopBar::middlePrims(const BarModel &m, std::vector<Target> &targets) const {
    const Theme &t = theme_;
    const Rgba on = t.role("colorOnSurface"), onVar = t.role("colorOnSurfaceVariant");
    const float cellR = std::min(m.windowRadius, kCell / 3);
    const std::string time = stillwater::timefmt::formatTimeNow(), date = now("%a %-d %b");
    SkFont timeFont(gpu_.ui(SkFontStyle::kBold_Weight), 15), dateFont(gpu_.ui(SkFontStyle::kNormal_Weight), 13);
    SkFont titleFont(gpu_.ui(SkFontStyle::kMedium_Weight), 13), artistFont(gpu_.ui(SkFontStyle::kNormal_Weight), 13);
    for (SkFont *f : {&timeFont, &dateFont, &titleFont, &artistFont}) f->setSubpixel(true), f->setHinting(SkFontHinting::kSlight);
    auto width = [this](const SkFont &f, const std::string &s) { return gpu_.shapeText(s, f).advance; };
    auto text = [](float x, float y, float w, Rgba c, const std::string &s, float size, int weight) {
        Prim p;
        p.kind = Prim::Text;
        p.x = x, p.y = y, p.w = w, p.color = c, p.text = s, p.size = size, p.weight = weight;
        return p;
    };
    const float tw = width(timeFont, time), dw = width(dateFont, date);
    const float clockW = tw + 8 + dw + 24;
    // The media button's row.
    const float art = std::min(28.f, kCell - 4);
    const bool media = m.full && m.media.shown;
    const TrackInfo tr = media ? measureTrack(m.media) : TrackInfo{};
    const float mediaW = media ? tr.w : 0;
    const float rowW = clockW + (media ? 6 + 1 + 6 + mediaW + 6 + kCell : 0);
    float x = std::round((m.width - (rowW + 2 * kPad)) / 2) + kPad;
    std::vector<Prim> out;
    out.push_back(text(x + 12, baseline(timeFont), tw, on, time, 15, SkFontStyle::kBold_Weight));
    out.push_back(text(x + 12 + tw + 8, baseline(dateFont), dw, onVar, date, 13, SkFontStyle::kNormal_Weight));
    targets.push_back({"clock", x, kCellY, clockW, kCell, cellR, on});
    x += clockW;
    if (media) {
        x += 6;
        Prim div;
        div.x = x, div.y = kCellY + (kCell - 20) / 2, div.w = 1, div.h = 20, div.color = t.role("outlineVariant");
        out.push_back(div);
        x += 1 + 6;
        const float mx = x;
        Prim a;
        a.kind = Prim::Image;
        a.x = mx + 4, a.y = (kBarHeight - art) / 2, a.w = art, a.h = art, a.radius = cellR, a.text = m.media.artUrl;
        a.color = t.role("secondaryContainer");  // the tile while there's no art
        out.push_back(a);
        float tx = mx + 4 + art + 8;
        out.push_back(text(tx, baseline(titleFont), tr.titleW, on, tr.title, 13, SkFontStyle::kMedium_Weight));
        if (!tr.artist.empty()) out.push_back(text(tx + tr.titleW + 8, baseline(artistFont), tr.artistW, onVar, tr.artist, 13, SkFontStyle::kNormal_Weight));
        targets.push_back({"media", mx, kCellY, mediaW, kCell, cellR, on});
        x += mediaW + 6;
        Prim play;
        play.kind = Prim::Lottie;
        play.x = x, play.y = kCellY, play.w = kCell, play.h = kCell, play.color = on;
        play.text = "play_pause";
        play.rotation = m.media.playing ? 1.0f : 0.0f;
        play.fadeKey = "media_play_pause";
        play.size = 20;
        out.push_back(play);
        targets.push_back({"play", x, kCellY, kCell, kCell, cellR, on});
    }
    return out;
}

const TopBar::Target *TopBar::find(const std::string &key) const {
    for (const auto *list : {&layout_.targets, &layout_.middleTargets})
        for (const Target &t : *list)
            if (t.key == key) return &t;
    return nullptr;
}

TopBar::Layout TopBar::layOut(const BarModel &m) const {
    const Theme &t = theme_;
    Layout L;
    auto shapeRadius = [&](float h) { return std::min(m.windowRadius, h / 3); };
    const float cellR = shapeRadius(kCell), tileR = shapeRadius(kIcon);
    const Rgba card = hero::translucentBar(t) ? alpha(t.windowShelf(), hero::barOpacity(t)) : t.windowCard();
    const Rgba onSurface = t.role("colorOnSurface");
    const Rgba activeWell = t.role("primaryContainer");
    const Rgba neutralWell = alpha(t.role("colorOnSecondaryContainer"), 0.09f);
    const Rgba onSecCont = t.role("colorOnSecondaryContainer"), secCont = t.role("secondaryContainer");
    // `key`: this shape is the same one from layout to layout (it glides, stretches and fades
    // rather than cutting).
    auto rect = [&](float x, float y, float w, float h, float r, Rgba c, std::string key = {}) {
        Prim p;
        p.x = x, p.y = y, p.w = w, p.h = h, p.radius = r, p.color = c;
        p.fadeKey = std::move(key);
        L.left.push_back(p);
    };
    auto glyph = [&](const char *name, float x, float y, float box, float size, float fill, int wght, Rgba c) {
        Prim p;
        p.kind = Prim::Glyph;
        p.x = x, p.y = y, p.w = box, p.h = box, p.color = c, p.text = name, p.size = size, p.fill = fill, p.weight = wght;
        L.left.push_back(p);
    };
    auto target = [&](std::string key, float x, Rgba wash) {
        // The icon whose menu is up is marked (over the wells, under the icon).
        if (key == m.iconMenu) rect(x, kCellY, kCell, kCell, cellR, alpha(t.role("primary"), 0.3f));
        L.targets.push_back({std::move(key), x, kCellY, kCell, kCell, cellR, wash});
    };
    const float inset = (kCell - kIcon) / 2;

    float x = kPad;
    // The start tile: a tonal tile with the first four quick-access apps in
    // a 2x2 (QuickPreviewTile.qml), the apps glyph while there are none.
    rect(x, kCellY, kCell, kCell, cellR, secCont);
    // The start tile (launcher): AppsClose glyph (charge/fire on hover+click, direct on gesture/shortcut).
    constexpr float kStartPx = 20;
    const bool startHeld = m.startProgress >= 0.f;
    Prim startIcon;
    startIcon.kind = Prim::State;
    startIcon.x = x + (kCell - kStartPx) / 2, startIcon.y = kCellY + (kCell - kStartPx) / 2, startIcon.w = startIcon.h = kStartPx;
    startIcon.color = secCont;
    startIcon.ink = onSecCont;
    startIcon.state = {kit::StateGlyph::AppsClose, (startHeld ? m.startProgress : (m.startOpen ? 1.f : 0.f)) * 100.f,
                       startHeld ? "dirDown direct" : "dirDown", false, 0};
    startIcon.fadeKey = "start";
    startIcon.size = 1.f;
    startIcon.over = true;  // drawn after stateLayer so ui_.hovered("start") is current
    L.left.push_back(startIcon);
    target("start", x, onSecCont);
    x += kCell + kGroupGap;

    // The dock's pins with nothing running, edge to edge, then a divider.
    for (const std::string &pin : m.pins) {
        L.icons["pin:" + pin] = {pin, x + inset, kCellY + inset, kIcon};
        target("pin:" + pin, x, onSurface);
        x += kCell;
    }
    if (!m.pins.empty()) {
        rect(x + kGroupGap, kCellY + (kCell - (kIcon - 4)) / 2, kSeparator, kIcon - 4, kSeparator / 2, t.role("outlineVariant"));
        x += kDividerWidth;
    }

    // Full UI mode: the workspace in view, tiled or floating.
    if (m.arrange) {
        constexpr float kArrangePx = 22;
        Prim p;
        p.kind = Prim::State;
        p.x = x + (kCell - kArrangePx) / 2, p.y = (kBarHeight - kArrangePx) / 2, p.w = p.h = kArrangePx;
        p.state = {kit::StateGlyph::TileFloat, m.arrange == BarModel::Floating ? 100.f : 0.f,
                   kit::tileFloatOn(t.windowButtons, m.width, m.height), false, 0};
        p.fadeKey = "arrange", p.color = card, p.size = m.arrangeFixed ? 0.38f : 1.f;
        p.over = true;  // drawn after stateLayer so ui_.hovered("arrange") is current
        L.left.push_back(p);
        if (!m.arrangeFixed) target("arrange", x, onSurface);
        x += kCell;
    }

    // Home: the desktop's tile, on the active well while it's up.
    if (m.homeActive) rect(x, kCellY, kCell, kCell, cellR, activeWell);
    rect(x + inset, kCellY + inset, kIcon, kIcon, tileR, secCont);
    glyph("home", x + inset, kCellY + inset, kIcon, std::round(kIcon * 0.62f), 1, 500, onSecCont);
    target("home", x, onSurface);
    x += kCell;

    // A window's mark: a dot in the cell's bottom-left corner, a pill for
    // keyboard focus, cut out of the ground under it (DockDot.qml).
    auto dot = [&](uint64_t win, float cx, bool focus, bool inWell, Rgba ground) {
        const std::string id = std::to_string(win);
        const float w = focus ? 14 : 6, h = focus ? 5 : 6;
        const float dx = cx + 4, dy = kCellY + kCell - 4 - h;
        rect(dx - 2, dy - 2, w + 4, h + 4, (h + 4) / 2, ground, "dg:" + id);
        L.left.back().over = true;
        const Rgba c = focus ? (inWell ? t.role("colorOnPrimaryContainer") : t.role("primary"))
                             : (inWell ? alpha(t.role("colorOnPrimaryContainer"), 0.6f) : t.role("outline"));
        rect(dx, dy, w, h, h / 2, c, "d:" + id);
        L.left.back().over = true;
    };
    const bool several = m.groups.size() > 1;
    for (const BarGroup &g : m.groups) {
        x += kGroupGap;
        const float n = float(g.cells.size());
        // A numbered workspace: always in a well, its number in a narrow column at the well's
        // start (an empty one, being visited: a cell's width with the number alone).
        const float lead = !g.fixed ? 0.f : n > 0 ? kFixedLead : kCell;
        const float width = lead + (n > 0 ? n * kCell + (n - 1) * kCellGap : 0.f);
        const bool welled = !g.active && (several || g.fixed);
        const Rgba ground = g.active ? activeWell : welled ? tint(card, neutralWell) : card;
        if (g.active || welled) rect(x, kCellY, width, kCell, cellR, ground, "well:" + std::to_string(g.uid));
        if (g.fixed >= stillwater::util::kGameWorkspace) {
            // The game workspace: a gamepad where a number would be; the agent's: its icon.
            const float box = n > 0 ? lead : kCell, size = n > 0 ? kFixedLead : 14.f;
            glyph(g.fixed == stillwater::util::kAgentWorkspace ? "smart_toy" : "sports_esports", x + (box - size) / 2 + (n > 0 ? 1.f : 0.f), kCellY + (kCell - size) / 2, size, size, 1.f, 600,
                  g.active ? t.role("colorOnPrimaryContainer") : t.role("colorOnSurfaceVariant"));
        } else if (g.fixed) {
            const std::string num = std::to_string(g.fixed);
            const SkFont f(gpu_.ui(SkFontStyle::kBold_Weight), kFixedFont);
            const float nw = gpu_.shapeText(num, f).advance;
            const float nx = x + (n > 0 ? std::max(2.f, lead - nw) / 2 + 1 : (lead - nw) / 2);
            Prim p;
            p.kind = Prim::Text;
            p.x = std::round(nx), p.y = baseline(f), p.w = nw, p.text = num, p.size = kFixedFont, p.weight = SkFontStyle::kBold_Weight;
            p.color = g.active ? t.role("colorOnPrimaryContainer") : t.role("colorOnSurfaceVariant");
            L.left.push_back(p);
        }
        x += lead;
        for (size_t i = 0; i < g.cells.size(); ++i) {
            const float cx = x + float(i) * (kCell + kCellGap);
            L.icons["w:" + std::to_string(g.cells[i].window)] = {g.cells[i].appId, cx + inset, kCellY + inset, kIcon, false};
            dot(g.cells[i].window, cx, g.cells[i].focused, g.active, ground);
            L.badges["w:" + std::to_string(g.cells[i].window)] = {g.cells[i].hung, ground};
            target("win:" + std::to_string(g.cells[i].window), cx, onSurface);
        }
        x += width - lead;
    }

    // Floating containers, past a divider: an open one with its window's dot, a hidden one with
    // the hollow ring (plugin roles/float_containers.cpp). The divider goes with the last of them.
    if (!m.containers.empty()) {
        rect(x + kGroupGap, kCellY + (kCell - (kIcon - 4)) / 2, kSeparator, kIcon - 4, kSeparator / 2, t.role("outlineVariant"));
        x += kDividerWidth;
        for (const BarCell &c : m.containers) {
            const std::string id = std::to_string(c.window);
            L.icons["w:" + id] = {c.appId, x + inset, kCellY + inset, kIcon, c.hidden};
            if (c.hidden) {
                const std::string mk = "ft:" + id;
                const float dx = x + 4, dy = kCellY + kCell - 4 - 7;
                rect(dx - 2, dy - 2, 11, 11, 5.5f, card, mk + ":a");
                rect(dx, dy, 7, 7, 3.5f, t.role("outline"), mk + ":b");
                rect(dx + 1.5f, dy + 1.5f, 4, 4, 2, card, mk + ":c");
                for (size_t k = L.left.size() - 3; k < L.left.size(); ++k) L.left[k].over = true;
            } else {
                dot(c.window, x, c.focused, false, card);
            }
            L.badges["w:" + id] = {c.hung, card};
            target("flt:" + id, x, onSurface);
            x += kCell + kTileGap;
        }
    }

    // Minimized windows, past a divider, each with a hollow ring (no well: on no workspace).
    if (!m.minimized.empty()) {
        rect(x + kGroupGap, kCellY + (kCell - (kIcon - 4)) / 2, kSeparator, kIcon - 4, kSeparator / 2, t.role("outlineVariant"));
        x += kDividerWidth;
        for (const BarCell &c : m.minimized) {
            const std::string mk = "mt:" + std::to_string(c.window);
            L.icons["w:" + std::to_string(c.window)] = {c.appId, x + inset, kCellY + inset, kIcon, true};
            const float dx = x + 4, dy = kCellY + kCell - 4 - 7;
            rect(dx - 2, dy - 2, 11, 11, 5.5f, card, mk + ":a");
            rect(dx, dy, 7, 7, 3.5f, t.role("outline"), mk + ":b");
            rect(dx + 1.5f, dy + 1.5f, 4, 4, 2, card, mk + ":c");
            for (size_t k = L.left.size() - 3; k < L.left.size(); ++k) L.left[k].over = true;
            target("min:" + std::to_string(c.window), x, onSurface);
            x += kCell + kTileGap;
        }
    }
    L.leftRight = x + kPad;
    L.middle = middlePrims(m, L.middleTargets);
    if (!m.full) return L;

    constexpr float glyphPx = 18, statePx = 22;
    auto put = [&](Prim p) { L.right.push_back(std::move(p)); };
    auto glyphAt = [&](const std::string &name, float x, float y, float box, float size, Rgba c, float rot = 0.f, const std::string &fadeKey = "") {
        Prim p;
        p.kind = Prim::Glyph;
        p.x = x, p.y = y, p.w = box, p.h = box, p.color = c, p.text = name, p.size = size, p.fill = 0, p.weight = 400;
        p.rotation = rot;
        p.fadeKey = fadeKey;
        put(p);
    };
    auto well = [&](float x, float w, Rgba c) {
        Prim p;
        p.x = x, p.y = kCellY, p.w = w, p.h = kCell, p.radius = cellR, p.color = c;
        put(p);
    };
    auto stateAt = [&](const kit::StateGlyph &g, float cx, const std::string &key, Rgba ground) {
        Prim p;
        p.kind = Prim::State;
        p.x = cx - statePx / 2, p.y = (kBarHeight - statePx) / 2, p.w = p.h = statePx;
        p.state = g, p.fadeKey = key, p.color = ground;
        put(p);
    };

    // The right end, from the screen's edge inwards: the bell, the status group (its icons and the
    // control menu's button on one ground), what stands beside it (tray icons, the privacy pill, a
    // recording), then the shortcuts: the pinned ones and the button of them all.
    // A pill (the privacy monitor's) is as wide as its glyphs: 16 px each, 3 apart, 9 each side.
    constexpr float pillGlyph = 16, pillGap = 3, pillPad = 9, pillH = 22;
    SkFont badgeFont(gpu_.ui(SkFontStyle::kSemiBold_Weight), 11.f);
    badgeFont.setSubpixel(true);
    badgeFont.setHinting(SkFontHinting::kSlight);
    SkFontMetrics bfm;
    badgeFont.getMetrics(&bfm);
    auto cellWidth = [&](const BarStatus &st) {
        const float words = st.textLabel.empty() ? 0.f : std::ceil(gpu_.shapeText(st.textLabel, badgeFont).advance);
        if (!st.glyphs.empty()) {
            const float n = float(st.glyphs.size());
            return std::max(32.f, 2 * pillPad + n * pillGlyph + (n - 1) * pillGap + (words > 0 ? words + 4 : 0) + 6);
        }
        if (words > 0) return std::max(32.f, words + 14.f);
        return 32.f + (st.label.empty() ? 0.f : std::ceil(gpu_.shapeText(st.label, badgeFont).advance) + 3.f);
    };
    // Where everything goes, left to right.
    float inGroup = kCell, beside = 0;
    for (const BarStatus &st : m.status) (st.outside ? beside : inGroup) += cellWidth(st);
    const float bellX = m.width - kPad - kCell;
    const float groupX = bellX - kGroupGap - inGroup;
    float outX = groupX - (beside > 0 ? kGroupGap + beside : 0);
    float qx = outX - kGroupGap - kCell - float(m.shortcuts.size()) * (kCell + kCellGap);
    const Rgba quiet = t.role("colorOnSurfaceVariant");
    for (size_t i = 0; i < m.shortcuts.size(); ++i) {
        const std::string key = "quick:" + std::to_string(i);
        if (m.shortcuts[i].id == "clipboard") stateAt({kit::StateGlyph::Clipboard, 0, "", false, m.clips}, qx + kCell / 2, key, card);
        else if (const kit::StateGlyph g = shortcutGlyph(m.shortcuts[i].id)) stateAt(g, qx + kCell / 2, key, card);
        else glyphAt(m.shortcuts[i].glyph, qx, kCellY, kCell, 20, quiet);
        L.targets.push_back({key, qx, kCellY, kCell, kCell, cellR, onSurface});
        qx += kCell + kCellGap;
    }
    if (m.moreOpen) well(qx, kCell, activeWell);
    stateAt({kit::StateGlyph::More, m.moreOpen ? 100.f : 0.f, "dirDown", false, 0}, qx + kCell / 2, "more", m.moreOpen ? activeWell : card);
    L.targets.push_back({"more", qx, kCellY, kCell, kCell, cellR, onSurface});
    const Rgba groupGround = tint(card, neutralWell);
    well(groupX, inGroup, neutralWell);
    if (m.bellOpen) well(bellX, kCell, activeWell);
    if (m.bellOff) glyphAt("notifications_off", bellX, kCellY, kCell, 20, m.bellOpen ? onSurface : quiet);
    else {
        kit::StateGlyph bg = m.bell;
        bg.on = bg.on.empty() ? "dirDown" : bg.on + " dirDown";
        stateAt(bg, bellX + kCell / 2, "bell", m.bellOpen ? activeWell : card);
    }
    L.targets.push_back({"bell", bellX, kCellY, kCell, kCell, cellR, onSurface});
    float inX = groupX;
    // The glyph's Text box (the badges sit on its corners): an em wide, the
    // font's ascent plus descent tall, centred in the cell.
    SkFontMetrics fm;
    SkFont(gpu_.icons(0, 400), glyphPx).getMetrics(&fm);
    const float boxH = fm.fDescent - fm.fAscent > 0 ? fm.fDescent - fm.fAscent : glyphPx;
    for (const BarStatus &st : m.status) {
        const float cellW = cellWidth(st);
        float &sx = st.outside ? outX : inX;
        const float bx = sx + (cellW - glyphPx) / 2, by = (kBarHeight - glyphPx) / 2;
        // The control sheet open on this icon's tab: the active well (the badges' discs take its colour).
        const bool open = m.quickOpen && st.key == m.statusOpen;
        const Rgba ground = open ? activeWell : st.outside ? card : groupGround;
        if (open) well(sx, cellW, ground);
        const float boxY = (kBarHeight - boxH) / 2;
        if (!st.glyphs.empty()) {
            const float pw = cellW - 6;
            Prim pill;
            pill.x = sx + (cellW - pw) / 2, pill.y = (kBarHeight - pillH) / 2, pill.w = pw, pill.h = pillH, pill.radius = pillH / 2;
            pill.color = st.pill;
            put(pill);
            float gx = pill.x + pillPad;
            for (const std::string &g : st.glyphs) {
                glyphAt(g, gx, (kBarHeight - pillGlyph) / 2, pillGlyph, pillGlyph, st.color);
                gx += pillGlyph + pillGap;
            }
            if (!st.textLabel.empty()) {
                Prim txt;
                txt.kind = Prim::Text;
                txt.text = st.textLabel, txt.size = 11.f, txt.weight = SkFontStyle::kSemiBold_Weight, txt.color = st.color;
                txt.x = std::round(gx + 1), txt.w = pill.x + pw - gx;
                txt.y = std::round((kBarHeight + (bfm.fCapHeight > 0 ? bfm.fCapHeight : -bfm.fAscent * 0.7f)) / 2);
                put(std::move(txt));
            }
        } else if (st.state) {
            stateAt(st.state, sx + 16, "status:" + st.key, ground);
            if (!st.label.empty()) {
                Prim txt;
                txt.kind = Prim::Text;
                txt.text = st.label, txt.size = 11.f, txt.weight = SkFontStyle::kSemiBold_Weight, txt.color = st.labelColor;
                txt.x = std::round(sx + 29), txt.w = cellW - 29;
                txt.y = std::round((kBarHeight + (bfm.fCapHeight > 0 ? bfm.fCapHeight : -bfm.fAscent * 0.7f)) / 2);
                put(std::move(txt));
            }
        } else if (!st.textLabel.empty()) {
            const float tw = gpu_.shapeText(st.textLabel, badgeFont).advance;
            const float pw = std::max(24.f, std::ceil(tw) + 10.f);
            Prim pill;
            pill.x = sx + (cellW - pw) / 2, pill.y = (kBarHeight - pillH) / 2, pill.w = pw, pill.h = pillH, pill.radius = pillH / 2;
            pill.color = st.pill;
            put(pill);
            Prim txt;
            txt.kind = Prim::Text;
            txt.text = st.textLabel;
            txt.size = 11.f;
            txt.weight = SkFontStyle::kSemiBold_Weight;
            txt.color = st.color;
            txt.w = tw;
            txt.x = std::round(sx + (cellW - tw) / 2);
            const float cap = bfm.fCapHeight > 0 ? bfm.fCapHeight : -bfm.fAscent * 0.7f;
            txt.y = std::round((kBarHeight + cap) / 2);
            put(std::move(txt));
        } else if (st.dots) {
            // TailscaleIcon.qml at 15: a 3x3 of dots, the middle row and the
            // bottom middle solid, the rest faint.
            constexpr float size = 15, dot = size * 0.24f, gap = (size - 3 * dot) / 2;
            static const bool solid[9] = {false, false, false, true, true, true, false, true, false};
            const float ox = sx + (cellW - size) / 2, oy = (kBarHeight - size) / 2;
            for (int k = 0; k < 9; ++k) {
                Prim d;
                d.x = ox + float(k % 3) * (dot + gap), d.y = oy + float(k / 3) * (dot + gap), d.w = dot, d.h = dot, d.radius = dot / 2;
                d.color = alpha(st.color, st.color.a * st.faceOpacity * (solid[k] ? 1.f : 0.3f));
                put(d);
            }
        } else if (st.isTray) {
            Prim p;
            p.kind = Prim::TrayIcon;
            p.x = bx, p.y = by, p.w = glyphPx, p.h = glyphPx;
            p.color = st.color;
            p.text = st.trayIcon;
            p.fadeKey = st.trayThemePath;
            p.pixmap = st.trayPixmap;
            put(std::move(p));
        } else {
            glyphAt(st.icon, bx, by, glyphPx, glyphPx, st.color);
        }
        auto corner = [&](const std::string &g, float x, float y, Rgba c) {
            if (g.empty() || !st.outside) return;
            Prim d;
            d.x = x, d.y = y, d.w = 12, d.h = 12, d.radius = 6, d.color = ground;
            put(d);
            glyphAt(g, x, y, 12, 10, c);
        };
        corner(st.badge, bx + glyphPx - 8, boxY + boxH - 10, st.badgeColor);
        corner(st.badgeLeft, bx - 4, boxY - 2, st.badgeLeftColor);
        L.targets.push_back({"status:" + st.key, sx, kCellY, cellW, kCell, cellR, onSurface, t.dark ? 0.14f : 0.10f});
        sx += cellW;
    }
    // The control menu's own button, at the group's end.
    const bool lit = m.controlLit();
    if (lit) well(inX, kCell, activeWell);
    stateAt({kit::StateGlyph::Control, lit ? 100.f : 0.f, "dirDown", false, 0}, inX + kCell / 2, "square", lit ? activeWell : groupGround);
    L.targets.push_back({"square", inX, kCellY, kCell, kCell, cellR, onSurface});
    return L;
}

void TopBar::update(const BarModel &model, const Theme &theme) {
    const bool themeChanged = !(theme == theme_);
    const bool geometry = !placed_ || model.width != model_.width || model.scale != model_.scale || model.z != model_.z || model.order != model_.order || model.catchInput != model_.catchInput;
    const bool clearMoved = model.clearFrom != model_.clearFrom || model.full != model_.full;
    const bool catchChanged = !placed_ || model.catchInput != model_.catchInput;
    const float oldClear = model_.clearFrom;
    const bool mediaWas = model_.full && model_.media.shown;
    const BarMedia oldMedia = model_.media;
    // Opaque while nothing of the Qt bar shows through it.
    const bool translucent = hero::translucentBar(theme);
    const bool opaque = !translucent && (model.full || model.clearFrom >= model.width);
    theme_ = theme;
    gpu_.setUiFamily(theme.font);
    model_ = model;
    if (model.width <= 0) return;
    const Layout next = layOut(model);
    const std::vector<Prim> prevLeft = layout_.left;
    const std::map<std::string, IconPlace> prevIcons = layout_.icons;
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    if (geometry) {
        // The shell told to drop its strip (catchInput is the SHELL_FLAG it gets) leaves the
        // bar's shadow to this canvas, at its z (a popout's height: one shadow with the sheets);
        // an older shell keeps its strip, which casts it.
        Node n = Node().screen().rectF(0, -slidPx_, float(model.width), kBarHeight).z(model.z).shadow(model.catchInput).instant();
        if (model.order >= 0) n.order(model.order);
        material_ = targetMaterial();
        n.material(material_).rim(material_ != MS_MATERIAL_NONE);
        host_.nodeSet(canvas_, n);
        texW_ = int32_t(std::lround(model.width * model.scale));
        texH_ = int32_t(std::lround(kBarHeight * model.scale));
        host_.canvasSize(canvas_, texW_, texH_, opaque);
        placed_ = true;
        layout_ = next;
        damageAll();
    } else if (themeChanged) {
        applyMaterial();
        host_.canvasSize(canvas_, texW_, texH_, opaque);
        layout_ = next;
        damageAll();
    } else if (clearMoved) {
        applyMaterial();
        host_.canvasSize(canvas_, texW_, texH_, opaque);
        layout_ = next;
        damageBox(std::max(0.f, std::min({oldClear, model.clearFrom, next.leftRight}) - 2), float(model.width));
    } else {
        applyMaterial();
        if (!(next.left == layout_.left) || !(next.targets == layout_.targets)) damage(layout_.left, next.left);
        if (!(next.middle == layout_.middle) || !(next.middleTargets == layout_.middleTargets)) damageMiddle(next.middle, next.middleTargets);
        if (!(next.right == layout_.right)) damage(layout_.right, next.right);
        layout_ = next;
    }
    // The pointer: caught on the targets only, or through to the Qt bar
    // (whatever else changed in this update).
    syncCatch(catchChanged);
    updateReveal();
    // The media block's motion (drawMiddle): a track change pushes the old info out to the
    // right; the player leaving keeps the last track while the block closes. The first
    // placement (or a reload's) doesn't animate. The art isn't part of the track's identity:
    // a web player's resolves seconds late ("" then file://), and that swap stays in place.
    const bool mediaIs = model_.full && model_.media.shown;
    if (iconsSeen_) {
        if (mediaIs && !mediaWas) {
            trackOut_.reset();
        } else if (mediaIs && mediaWas && (oldMedia.title != model_.media.title || oldMedia.artist != model_.media.artist)) {
            trackOut_ = measureTrack(oldMedia);
            ui_.snap("mid:slide", 0.f);
        } else if (!mediaIs && mediaWas) {
            trackOut_ = measureTrack(oldMedia);
        }
    }
    // Album art: decoded once per URL, dropped when no longer shown (the track on its way
    // out keeps its art until the push is done).
    std::set<std::string> urls;
    for (const Prim &p : layout_.middle)
        if (p.kind == Prim::Image && !p.text.empty()) urls.insert(p.text);
    if (trackOut_ && !trackOut_->artUrl.empty()) urls.insert(trackOut_->artUrl);
    std::erase_if(art_, [&](auto &kv) { return !urls.count(kv.first); });
    for (const std::string &u : urls)
        if (!art_.count(u)) art_[u] = loadArt(u, 96);
    // A target that went away takes its hover with it.
    std::set<std::string> keys;
    for (const auto *list : {&layout_.targets, &layout_.middleTargets})
        for (const Target &t : *list) keys.insert(t.key);
    if (!keys.count(hovered_)) hovered_.clear();
    // A shape that wasn't there starts clear and eases in; one that has gone stays, easing out.
    auto has = [](const std::vector<Prim> &v, const std::string &k) {
        return std::any_of(v.begin(), v.end(), [&](const Prim &q) { return q.fadeKey == k; });
    };
    if (iconsSeen_) {
        for (const Prim &p : next.left)
            if (!p.fadeKey.empty() && !has(prevLeft, p.fadeKey) && !ghosts_.count(p.fadeKey)) ui_.snap("o:" + p.fadeKey, 0.f);
        for (const Prim &p : prevLeft)
            if (!p.fadeKey.empty() && !has(next.left, p.fadeKey)) ghosts_[p.fadeKey] = p;
    }
    for (const Prim &p : next.left) ghosts_.erase(p.fadeKey);
    if (!iconsSeen_) ghosts_.clear();
    syncIcons(prevIcons);
    reportTiles();
}

// Every window's dock cell and minimized tile where the layout puts it (as the sidebar's
// reportTiles): a minimize lands on its "min:" tile the moment the bar lays one out, not on the
// cell it had when it started. Home is window 0.
void TopBar::reportTiles() {
    if (!tiles_ || !placed_) return;
    std::map<uint64_t, DockTile> now;
    for (const Target &tg : layout_.targets) {
        DockTile t;
        if (tg.key == "home") t.window = 0;
        else if (tg.key.rfind("win:", 0) == 0 || tg.key.rfind("min:", 0) == 0 || tg.key.rfind("flt:", 0) == 0)
            t.window = std::stoull(tg.key.substr(4)), t.tray = tg.key[0] != 'w';
        else continue;
        t.rect = {int32_t(std::lround(tg.x)), int32_t(std::lround(tg.y)), int32_t(std::lround(tg.w)), int32_t(std::lround(tg.h))};
        t.radius = int(std::lround(tg.radius));
        t.iconPx = int(std::lround(kIcon));
        now[t.window] = t;
    }
    for (auto &[id, t] : now) {
        auto it = reported_.find(id);
        if (it != reported_.end() && std::memcmp(&it->second.rect, &t.rect, sizeof t.rect) == 0 && it->second.tray == t.tray) continue;
        tiles_(t);
    }
    if (!now.count(0) && reported_.count(0)) tiles_(DockTile{});  // home went: none
    reported_ = std::move(now);
}

bool TopBar::graceOver(ms_handle t) {
    if (!t || t != hideTimer_) return false;
    hideTimer_ = 0;
    updateReveal();
    return true;
}

void TopBar::tick() {
    if (!canvas_ || model_.width <= 0) return;
    updateReveal();
    std::vector<Target> targets;
    std::vector<Prim> next = middlePrims(model_, targets);
    if (next == layout_.middle) return;
    damageMiddle(next, targets);
    layout_.middle = std::move(next);
    layout_.middleTargets = std::move(targets);
    syncCatch(false);
}

// The canvas takes the pointer where something is drawn; the gaps between the islands and
// the clear stretch of a half-drawn bar are transparent to it.
void TopBar::syncCatch(bool force) {
    if (!canvas_) return;
    std::vector<std::array<int, 4>> now;
    if (model_.catchInput && revealed_) {
        const float limit = model_.full ? float(model_.width) : model_.clearFrom;
        auto add = [&](float x, float y, float w, float h) {
            if (x >= limit || w <= 0 || h <= 0) return;
            const std::array<int, 4> r{int(std::floor(x)), int(std::floor(y)), int(std::ceil(w)) + 1, int(std::ceil(h)) + 1};
            if (std::find(now.begin(), now.end(), r) == now.end()) now.push_back(r);
        };
        // What is drawn takes the click (a fill, a picture), so nothing under it sees the
        // pointer; the targets are inside their fills or stand alone.
        for (const auto *list : {&layout_.left, &layout_.middle, &layout_.right})
            for (const Prim &p : *list)
                if ((p.kind == Prim::Rect && p.color.a > 0.01f) || p.kind == Prim::Image) add(p.x, p.y, p.w, p.h);
        for (const auto *list : {&layout_.targets, &layout_.middleTargets})
            for (const Target &t : *list) add(t.x, t.y, t.w, t.h);
    }
    if (!force && now == catch_) return;
    catch_ = now;
    std::vector<ms_rect> rs;
    for (const auto &r : catch_) rs.push_back({r[0], r[1], r[2], r[3]});
    if (!model_.catchInput || !revealed_) {
        host_.nodeSet(canvas_, Node().catchPointer(false));
        return;
    }
    host_.nodeSet(canvas_, Node().catchRects(rs.data(), uint32_t(rs.size())));
}

void TopBar::pointer(double x, double y) {
    ui_.pointerMove(x, y);
    std::string key;
    if (revealed_ && y >= 0 && y < kBarHeight && x >= 0 && x < (model_.full ? float(model_.width) : model_.clearFrom)) key = ui_.over();
    const std::string oldHovered = hovered_;
    hovered_ = key;
    if (ui_.takeDirty()) {
        bool damaged = false;
        if (!oldHovered.empty()) {
            if (const Target *t = find(oldHovered)) {
                damageBox(t->x - 4.f, t->x + t->w + 4.f);
                damaged = true;
            }
        }
        if (!key.empty()) {
            if (const Target *t = find(key)) {
                damageBox(t->x - 4.f, t->x + t->w + 4.f);
                damaged = true;
            }
        }
        if (!damaged) damageAll();
    }
    // A finger lifted off the bar (the pointer is far out then): it stays until something else is touched.
    if (y > -9000) pinned_ = pinned_ && y >= 0 && y < kBarHeight;
    else if (revealed_ && covered() && py_ >= 0 && py_ < kBarHeight) pinned_ = true;
    py_ = y;
    updateReveal();
}

// TopBar.qml's revealed: away over a maximized or fullscreen window (not while a sheet or the
// menu is out); back for the pointer at the top edge or on the bar, or drawn out by a finger (not
// over fullscreen). It leaves after a short grace, so a pointer that strays off is not punished.
void TopBar::updateReveal() {
    const bool hide = covered() && !model_.held && !menuOpen();
    if (!covered() || model_.fullscreenActive) pinned_ = false;
    if (slide_.held()) {
        if (hide) return;  // the finger's
        show(true);        // a sheet opens: all the way out, from where the finger had it
    }
    const bool want = !hide || (!model_.fullscreenActive && (pinned_ || (py_ > -9000 && (py_ <= 1 || (revealed_ && py_ >= 0 && py_ < kBarHeight)))));
    const uint64_t now = host_.timeMs();
    if (want) hideAt_ = 0;
    if (hideTimer_ && (want || !revealed_)) host_.timerCancel(hideTimer_), hideTimer_ = 0;
    else if (revealed_ && hide) {
        if (!hideAt_) hideAt_ = now + 400;
        if (now < hideAt_) {
            if (!hideTimer_) hideTimer_ = host_.timerStart(uint32_t(hideAt_ - now) + 10, false);  // (the pointer may lie still)
            return;
        }
    }
    if (want == revealed_ || !canvas_) return;
    show(want);
}

void TopBar::show(bool on) {
    revealed_ = on;
    hideAt_ = 0;
    if (!on) hovered_.clear();
    slide_.go(on, host_.timeMs(), hero::slowdown());
    sliding_ = true;
    applyMaterial();
    syncCatch(true);
    host_.frameRequest();
}

void TopBar::slideFrame() {
    if (!canvas_ || !placed_ || !sliding_) return;
    const uint64_t now = host_.timeMs();
    const float px = slide_.share(now) * kAwayPx;
    if (px != slidPx_) {
        slidPx_ = px;
        host_.nodeSet(canvas_, Node().rectF(0, -px, float(model_.width), kBarHeight).instant());
    }
    if (slide_.busy(now)) {
        if (!slide_.held()) host_.frameRequest();
        return;
    }
    sliding_ = false;
    applyMaterial();
}

void TopBar::touchDrag(uint32_t phase, float inward) {
    const uint64_t now = host_.timeMs();
    if (phase == MS_GESTURE_BEGIN) {
        if (!touchEdge()) return;
        slide_.hold(kAwayPx, now);
        revealed_ = sliding_ = true;
        applyMaterial();
        syncCatch(true);
        return;
    }
    if (!slide_.held()) return;
    if (phase == MS_GESTURE_UPDATE) {
        slide_.pull(inward, now);
        host_.frameRequest();
        return;
    }
    pinned_ = phase == MS_GESTURE_END && slide_.stays(now);
    py_ = kFarOut;  // (the finger was on the bar's place)
    show(pinned_);
}

PopoutAnchor TopBar::anchor(const char *, float) const {
    PopoutAnchor a;
    a.top = kBarHeight;
    if (canvas_ && model_.width > 0) {  // where it is when it is out: a sheet goes with it (slid)
        // The strip, square, across the screen (its outline reaches past the screen's edges).
        a.attach.node = canvas_;
        a.attach.w = float(model_.width), a.attach.h = kBarHeight;
    }
    return a;
}

// The press only washes (the click itself is the glue's: it knows the button and the long press).
void TopBar::button(bool pressed) {
    if (pressed) ui_.press(kit::Ui::kLeftButton);
    else ui_.release(kit::Ui::kLeftButton);
    if (ui_.takeDirty()) {
        if (!hovered_.empty()) {
            if (const Target *t = find(hovered_)) {
                damageBox(t->x - 4.f, t->x + t->w + 4.f);
                return;
            }
        }
        damageAll();
    }
}

void TopBar::canvasDamage(const ms_rect *r) {
    if (canvas_ && r) host_.canvasDamage(canvas_, *r);
    else if (canvas_) host_.canvasDamage(canvas_);
}

void TopBar::damageAll() {
    if (canvas_) canvasDamage(nullptr);
}

void TopBar::damageMoving() {
    const auto &keys = ui_.movingKeys();
    if (keys.empty()) {
        damageAll();
        return;
    }
    bool any = false;
    bool damagedMiddle = false;
    for (const std::string &key : keys) {
        bool resolved = false;

        // Middle segment keys (slide, width ease, appearance, play/pause morph, hover on middle items)
        auto hashPos = key.find('#');
        std::string targetId = (hashPos != std::string::npos) ? key.substr(0, hashPos) : key;
        auto colonPos = key.find(':');
        std::string baseKey = (colonPos != std::string::npos) ? key.substr(colonPos + 1) : key;

        if (targetId == "clock" || targetId == "media" || targetId == "play" || key.rfind("mid:", 0) == 0 || baseKey == "media_play_pause") {
            if (!damagedMiddle) {
                damageMiddle(layout_.middle, layout_.middleTargets);
                damagedMiddle = true;
            }
            resolved = true;
            any = true;
            continue;
        }

        // 1. Target key: id + "#..."
        if (const Target *t = find(targetId)) {
            damageBox(t->x - 4.f, t->x + t->w + 4.f);
            resolved = true;
            any = true;
        }

        // 2. Colon prefix: e.g. "prog:", "x:", "ip:", "gl:", "sh:", "rot:", "cr:", "cg:", "cb:", "ca:", "o:"
        if (!resolved) {
            if (const Target *t = find(baseKey)) {
                damageBox(t->x - 4.f, t->x + t->w + 4.f);
                resolved = true;
                any = true;
            }
        }

        if (!resolved && !baseKey.empty()) {
            for (const auto *list : {&layout_.left, &layout_.middle, &layout_.right}) {
                for (const Prim &p : *list) {
                    if (p.fadeKey == baseKey) {
                        damageBox(p.x - 4.f, p.x + p.w + 4.f);
                        resolved = true;
                        any = true;
                    }
                }
            }
            if (auto it = ghosts_.find(baseKey); it != ghosts_.end()) {
                damageBox(it->second.x - 4.f, it->second.x + it->second.w + 4.f);
                resolved = true;
                any = true;
            }
        }

        if (!resolved && !baseKey.empty()) {
            if (auto it = layout_.icons.find(baseKey); it != layout_.icons.end()) {
                const auto e = enters_.find(baseKey);
                const float back = e != enters_.end() ? std::max(0.f, -e->second.x()) * it->second.s : 0.f;
                damageBox(it->second.x - 8.f - back, it->second.x + it->second.s + 8.f);
                resolved = true;
                any = true;
            }
            if (auto it = drawn_.find(baseKey); it != drawn_.end()) {
                damageBox(it->second.c.x() - it->second.s / 2.f - 8.f, it->second.c.x() + it->second.s / 2.f + 8.f);
                resolved = true;
                any = true;
            }
            if (auto it = glides_.find(baseKey); it != glides_.end()) {
                damageBox(it->second.from.x() - it->second.fromS / 2.f - 4.f, it->second.from.x() + it->second.fromS / 2.f + 4.f);
                if (auto lic = layout_.icons.find(baseKey); lic != layout_.icons.end()) {
                    damageBox(lic->second.x - 4.f, lic->second.x + lic->second.s + 4.f);
                }
                resolved = true;
                any = true;
            }
            if (auto it = iconGhosts_.find(baseKey); it != iconGhosts_.end()) {
                const IconPlace &q = it->second.place;
                damageBox(q.x - 8.f + std::min(0.f, it->second.dx) * q.s, q.x + q.s + 8.f + std::max(0.f, it->second.dx) * q.s);
                resolved = true;
                any = true;
            }
        }

        if (!resolved) {
            damageAll();
            return;
        }
    }

    if (!any) {
        damageAll();
    }
}

// Logical x0..x1, full height, in texture px with a margin for antialiasing.
void TopBar::damageBox(float x0, float x1) {
    if (x1 <= x0 || !canvas_) return;
    const float s = float(model_.scale);
    const int32_t px0 = std::max(0, int32_t(std::floor(x0 * s)) - 3);
    const int32_t px1 = std::min(texW_, int32_t(std::ceil(x1 * s)) + 3);
    if (px1 > px0) {
        const ms_rect r{px0, 0, px1 - px0, texH_};
        canvasDamage(&r);
    }
}

// The box round both lists' prims (the old place and the new).
void TopBar::damage(const std::vector<Prim> &a, const std::vector<Prim> &b) {
    float x0 = 1e9f, x1 = -1e9f;
    for (const auto *list : {&a, &b})
        for (const Prim &p : *list) {
            x0 = std::min(x0, p.x);
            x1 = std::max(x1, p.x + p.w);
        }
    damageBox(x0, x1);
}

// The box round the middle segment, including its dynamically animated span and previous frame.
void TopBar::damageMiddle(const std::vector<Prim> &nextMiddle, const std::vector<Target> &nextTargets) {
    float mx0 = 1e9f, mx1 = -1e9f;
    if (midX1_ > midX0_) {
        mx0 = std::min(mx0, midX0_);
        mx1 = std::max(mx1, midX1_);
    }
    if (prevMidX1_ > prevMidX0_) {
        mx0 = std::min(mx0, prevMidX0_);
        mx1 = std::max(mx1, prevMidX1_);
    }
    for (const Prim &p : layout_.middle) {
        mx0 = std::min(mx0, p.x);
        mx1 = std::max(mx1, p.x + p.w);
    }
    for (const Prim &p : nextMiddle) {
        mx0 = std::min(mx0, p.x);
        mx1 = std::max(mx1, p.x + p.w);
    }
    for (const Target &t : layout_.middleTargets) {
        mx0 = std::min(mx0, t.x);
        mx1 = std::max(mx1, t.x + t.w);
    }
    for (const Target &t : nextTargets) {
        mx0 = std::min(mx0, t.x);
        mx1 = std::max(mx1, t.x + t.w);
    }
    if (mx1 > mx0) {
        damageBox(mx0 - 4.f, mx1 + 4.f);
    }
}

// The icons after a new layout. One that arrives slides in by its own size as it fades in, from
// the left in the dock (into the gap the row opens for it) and from below in the minimized tray;
// one that goes fades out to 85 % where it was. A pin handing over to its app's first window (or
// the last window back to its pin) is two icons: the old slides out to the right as the new one
// slides in from the left. Minimizing: the icon fades out of the dock and into the tray without sliding (the carried
// glyph lands on it). Restoring: it leaves the tray downward and arrives from the right. One that just shifts with the row
// glides from where it is drawn now on the standard curve.
void TopBar::syncIcons(const std::map<std::string, IconPlace> &before) {
    if (!iconsSeen_) {
        iconsSeen_ = true;
        glides_.clear();
        iconGhosts_.clear();
        enters_.clear();
        drawn_.clear();
        return;
    }
    auto centre = [](const IconPlace &p) { return SkPoint{p.x + p.s / 2, p.y + p.s / 2}; };
    // An icon leaves under `ghostKey`, from where it is drawn now, sliding (dx, dy).
    auto leave = [&](const std::string &key, const std::string &ghostKey, const IconPlace &q, float dx, float dy) {
        glides_.erase(key);
        enters_.erase(key);
        if (auto d = drawn_.find(key); d != drawn_.end()) {
            const Drawn at = d->second;
            drawn_.erase(d);
            drawn_[ghostKey] = at;
        }
        iconGhosts_[ghostKey] = {q, dx, dy};
        if (ghostKey != key) ui_.snap("ip:" + ghostKey, 1.f);
    };
    auto enter = [&](const std::string &key, float dx, float dy) {
        enters_[key] = {dx, dy};
        ui_.snap("ip:" + key, 0.f);
        ui_.snap("sh:" + key, 0.f);
    };
    // A key that arrives while another of the same app leaves, a pin and a window: a handover.
    std::map<std::string, std::string> handed;  // arriving key -> the key it takes over from
    for (const auto &[key, p] : layout_.icons) {
        if (before.count(key)) continue;
        const bool isPin = key.rfind("pin:", 0) == 0;
        for (const auto &[old, q] : before) {
            if (layout_.icons.count(old) || q.appId != p.appId) continue;
            const bool oldPin = old.rfind("pin:", 0) == 0;
            if (isPin == oldPin) continue;
            bool taken = false;
            for (const auto &[k2, o2] : handed) taken = taken || o2 == old;
            if (!taken) {
                handed[key] = old;
                break;
            }
        }
    }
    std::set<std::string> handedFrom;
    for (const auto &[k, o] : handed) handedFrom.insert(o);
    // Gone: out to the right when handed over, else fading out where they were.
    for (const auto &[key, q] : before) {
        if (layout_.icons.count(key)) continue;
        if (handedFrom.count(key)) leave(key, key, q, +1, 0);
        else leave(key, key, q, 0, 0);
    }
    for (const auto &[key, p] : layout_.icons) {
        auto prev = before.find(key);
        if (prev == before.end()) {
            if (!handed.count(key) && iconGhosts_.erase(key)) {
                enters_.erase(key);  // back before it had gone: it fades in again where it is
                continue;
            }
            iconGhosts_.erase(key);
            if (p.tray) enter(key, 0, 0);
            else enter(key, -1, 0);
            continue;
        }
        if (prev->second == p) continue;
        if (prev->second.tray != p.tray) {
            // Minimized: the carried glyph lands right on the tray icon, so neither slides.
            leave(key, key + "#out", prev->second, 0, p.tray ? 0 : +1);
            if (p.tray) enter(key, 0, 0);
            else enter(key, +1, 0);  // restored: in from the right (a spawn comes from the left)
            continue;
        }
        // Still sliding in (a restore's window can be placed twice as its workspace settles):
        // it carries on at its new place rather than gliding across the bar.
        if (enters_.count(key)) continue;
        const auto d = drawn_.find(key);
        const SkPoint from = d != drawn_.end() ? d->second.c : centre(prev->second);
        const float fromS = d != drawn_.end() ? d->second.s : prev->second.s;
        glides_[key] = {from, fromS, 0, "standard"};
        ui_.snap("gl:" + key, 0.f);
    }
}

// A minimize's drop carries the icon into its tray cell: the tray's own is not drawn until it is
// there (4 s at most), then at once, where the carried one stopped.
void TopBar::minimizeIconComing(uint64_t window) {
    heldIcons_["w:" + std::to_string(window)] = host_.timeMs();
    damageAll();
}

void TopBar::minimizeIconLanded(uint64_t window) {
    const std::string key = "w:" + std::to_string(window);
    if (!heldIcons_.erase(key)) return;
    ui_.snap("ip:" + key, 1.f);
    enters_.erase(key);
    ui_.snap("sh:" + key, 0.f);
    damageAll();
}

void TopBar::drawIcons() {
    using namespace icon_fx;
    icons_.frame(4);
    auto rectAt = [](SkPoint c, float s) { return SkRect::MakeXYWH(c.x() - s / 2, c.y() - s / 2, s, s); };
    // Every icon casts a small soft shadow.
    const float shadowA = theme_.dark ? 0.55f : 0.32f;
    for (auto it = iconGhosts_.begin(); it != iconGhosts_.end();) {
        const IconGhost &g = it->second;
        const IconPlace &q = g.place;
        const float pr = ui_.ease("ip:" + it->first, 0.f, "fade");
        const auto d = drawn_.find(it->first);
        SkPoint c = d != drawn_.end() ? d->second.c : SkPoint{q.x + q.s / 2, q.y + q.s / 2};
        float s = d != drawn_.end() ? d->second.s : q.s;
        AppIcons::Fx fx = presence(pr, true, shadowA);
        if (g.dx != 0 || g.dy != 0) {
            const float k = std::clamp(pr, 0.f, 1.f);
            c.offset(g.dx * (1 - k) * q.s, g.dy * (1 - k) * q.s);
            s *= 0.92f + 0.08f * k;
            fx.blur = 0;
        } else {
            s *= destroyScale(pr);
        }
        icons_.draw(ui_, q.appId, rectAt(c, s), fx);
        if (pr < 0.01f) {
            drawn_.erase(it->first);
            it = iconGhosts_.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto &[key, p] : layout_.icons) {
        if (auto h = heldIcons_.find(key); h != heldIcons_.end()) {
            if (p.tray && host_.timeMs() < h->second + 4000) {
                ui_.wake();
                continue;
            }
            heldIcons_.erase(h);  // (restored before it came, or no word: drawn as usual)
        }
        const SkPoint to{p.x + p.s / 2, p.y + p.s / 2};
        SkPoint c = to;
        float s = p.s;
        AppIcons::Fx fx;
        if (auto g = glides_.find(key); g != glides_.end()) {
            const float t = ui_.ease("gl:" + key, 1.f, g->second.curve, true);
            c = arc(g->second.from, to, t, g->second.bow);
            s = (g->second.fromS + (p.s - g->second.fromS) * t) * (g->second.bow > 0 ? glideScale(t) : 1.f);
            if (g->second.bow > 0) fx.lift = glideLift(t);
            if (t >= 1) glides_.erase(g);
        }
        const float pr = ui_.ease("ip:" + key, 1.f, "standard", true);
        const float halo = shadowA;
        fx.shadow = halo;
        if (pr < 1) {
            const AppIcons::Fx in = presence(pr, false, halo);
            fx.opacity = in.opacity, fx.shadow = in.shadow;
            if (auto e = enters_.find(key); e != enters_.end()) {
                const float k = std::clamp(pr, 0.f, 1.f);
                c.offset(e->second.x() * (1 - k) * p.s, e->second.y() * (1 - k) * p.s);
                s *= 0.92f + 0.08f * k;
            } else {
                fx.blur = in.blur;
                s *= spawnScale(pr);
            }
        } else {
            enters_.erase(key);
        }
        fx.sheen = sheen(ui_.easeLinear("sh:" + key, 1.f, 900));
        icons_.draw(ui_, p.appId, rectAt(c, s), fx);
        drawn_[key] = {c, s};
        // Not responding: the red badge on the cell's top-right corner, over the icon.
        if (auto b = layout_.badges.find(key); b != layout_.badges.end()) {
            const float hb = ui_.ease("hung:" + key, b->second.on ? 1.f : 0.f, "fade");
            const float k = p.s > 0 ? s / p.s : 1.f;  // the cell's inset scales with a gliding icon
            const float inset = 4 * k, r = 6;
            notRespondingBadge(ui_, c.x() + s / 2 + inset - 1 - r, c.y() - s / 2 - inset + 1 + r, r, b->second.ground, hb * fx.opacity);
        }
    }
}

void TopBar::drawLeft(bool over) {
    for (auto it = ghosts_.begin(); it != ghosts_.end();) {
        if (it->second.over != over) {
            ++it;
            continue;
        }
        draw(it->second, true);
        it = ui_.ease("o:" + it->first, 0.f, "fade") < 0.01f ? ghosts_.erase(it) : std::next(it);
    }
    for (const Prim &p : layout_.left)
        if (p.over == over) draw(p);
}

// The middle segment's motion. The block's presence eases: arriving, it pushes open from
// the clock's right edge (the clock gliding left as the row stays centred), the clip
// revealing it left to right; leaving, it closes over the last track. The button's width
// eases with the track's text, so the clock and play glide on a resize too. A track change
// pushes the old info out to the right and the new in from the left, clipped to the button.
void TopBar::drawMiddle() {
    using namespace kit;
    const Theme &t = theme_;
    const Rgba on = t.role("colorOnSurface"), onVar = t.role("colorOnSurfaceVariant");
    const float cellR = std::min(model_.windowRadius, kCell / 3);
    const float art = std::min(28.f, kCell - 4);
    SkFont titleFont(gpu_.ui(SkFontStyle::kMedium_Weight), 13), artistFont(gpu_.ui(SkFontStyle::kNormal_Weight), 13);
    for (SkFont *f : {&titleFont, &artistFont}) f->setSubpixel(true), f->setHinting(SkFontHinting::kSlight);

    const Target *clock = find("clock");
    if (!clock) return;  // a stashed canvas repainted before its first update
    const bool shown = model_.full && model_.media.shown;
    const TrackInfo cur = shown ? measureTrack(model_.media) : TrackInfo{};
    const TrackInfo &info = shown ? cur : (trackOut_ ? *trackOut_ : cur);
    const float p = ui_.ease("mid:p", shown ? 1.f : 0.f, "emphasized", true);
    const float bw = ui_.ease("mid:bw", info.w, "emphasized", true);
    const bool sliding = shown && trackOut_;
    const float slide = sliding ? ui_.ease("mid:slide", 1.f, "emphasized", true) : 1.f;
    const float blockW = p * (6 + 1 + 6 + bw + 6 + kCell);
    const float x = std::round((model_.width - (clock->w + blockW + 2 * kPad)) / 2) + kPad;
    Layer layer;
    layer.zoomHover = true;
    layer.flags = kClick | kRightClick;
    stateLayer(ui_, "clock", {x, kCellY, clock->w, kCell}, cellR, on, layer);
    const float dx = x - clock->x;
    for (size_t i = 0; i < 2; ++i) {
        Prim prim = layout_.middle[i];
        prim.x += dx;
        draw(prim);
    }
    if (model_.timerRunning) {  // a timer is running: a theme-coloured dot at the clock's corner
        Prim dot;
        dot.x = x + clock->w - 11, dot.y = kCellY + 6, dot.w = dot.h = 6, dot.radius = 3;
        dot.color = theme_.role("primary");
        draw(dot);
    }
    if (blockW < 0.5f || (!shown && !trackOut_)) {
        if (!shown) trackOut_.reset();
        prevMidX0_ = midX0_;
        prevMidX1_ = midX1_;
        midX0_ = x;
        midX1_ = x + clock->w;
        if (prevMidX1_ <= prevMidX0_) { prevMidX0_ = midX0_; prevMidX1_ = midX1_; }
        return;
    }
    const float blockL = x + clock->w, mx = blockL + 6 + 1 + 6, playX = mx + bw + 6;
    // The block clips to its opening width (the pointer too: a button still covered takes
    // no hover).
    Ui::Scope block(ui_, {blockL, 0, blockW, kBarHeight});
    Prim div;
    div.x = blockL + 6, div.y = kCellY + (kCell - 20) / 2, div.w = 1, div.h = 20, div.color = t.role("outlineVariant");
    draw(div);
    if (shown) stateLayer(ui_, "media", {mx, kCellY, bw, kCell}, cellR, on, layer);
    auto drawInfo = [&](const TrackInfo &tr, float off) {
        Prim a;
        a.kind = Prim::Image;
        a.x = mx + 4 + off, a.y = (kBarHeight - art) / 2, a.w = art, a.h = art, a.radius = cellR, a.text = tr.artUrl;
        a.color = t.role("secondaryContainer");  // the tile while there's no art
        draw(a);
        Prim ti;
        ti.kind = Prim::Text;
        ti.x = mx + 4 + art + 8 + off, ti.y = baseline(titleFont), ti.w = tr.titleW, ti.color = on, ti.text = tr.title, ti.size = 13, ti.weight = SkFontStyle::kMedium_Weight;
        draw(ti);
        if (!tr.artist.empty()) {
            Prim ar;
            ar.kind = Prim::Text;
            ar.x = ti.x + tr.titleW + 8, ar.y = baseline(artistFont), ar.w = tr.artistW, ar.color = onVar, ar.text = tr.artist, ar.size = 13, ar.weight = SkFontStyle::kNormal_Weight;
            draw(ar);
        }
    };
    // The info clips to the button, so the push never crosses the divider or the play.
    SkCanvas *c = ui_.canvas();
    c->save();
    c->clipRect(SkRect::MakeXYWH(mx, 0, bw, kBarHeight));
    if (sliding) {
        const float dist = std::max({bw, cur.w, trackOut_->w});
        drawInfo(*trackOut_, slide * dist);
        drawInfo(cur, (slide - 1) * dist);
    } else {
        drawInfo(info, 0);
    }
    c->restore();
    if (shown) stateLayer(ui_, "play", {playX, kCellY, kCell, kCell}, cellR, on, layer);
    Prim play;
    play.kind = Prim::Lottie;
    play.x = playX, play.y = kCellY, play.w = kCell, play.h = kCell, play.color = on;
    play.text = "play_pause";
    play.rotation = info.playing ? 1.0f : 0.0f;
    play.fadeKey = "media_play_pause";
    play.size = 20;
    draw(play);
    prevMidX0_ = midX0_;
    prevMidX1_ = midX1_;
    midX0_ = x;
    midX1_ = x + clock->w + blockW;
    if (prevMidX1_ <= prevMidX0_) { prevMidX0_ = midX0_; prevMidX1_ = midX1_; }
    if (sliding && slide >= 1.f) trackOut_.reset();
}

void TopBar::draw(const Prim &p, bool ghost) {
    using namespace kit;
    SkCanvas *c = ui_.canvas();
    switch (p.kind) {
    case Prim::Rect: {
        // A tile arriving eases in (the icon is gliding to it); a still one is drawn as is.
        if (p.fadeKey.empty()) {
            fill(ui_, {p.x, p.y, p.w, p.h}, p.radius, p.color);
            break;
        }
        const std::string &k = p.fadeKey;
        const float o = ui_.ease("o:" + k, ghost ? 0.f : 1.f, "fade");
        const Rgba col{ui_.ease("cr:" + k, p.color.r), ui_.ease("cg:" + k, p.color.g), ui_.ease("cb:" + k, p.color.b), ui_.ease("ca:" + k, p.color.a) * o};
        fill(ui_, {ui_.ease("x:" + k, p.x), ui_.ease("y:" + k, p.y), ui_.ease("w:" + k, p.w), ui_.ease("h:" + k, p.h)}, ui_.ease("r:" + k, p.radius), col);
        break;
    }
    case Prim::Glyph: {
        const float rot = p.fadeKey.empty() ? p.rotation : ui_.ease("rot:" + p.fadeKey, p.rotation, "emphasized");
        const Rgba col = p.fadeKey.empty() ? p.color : Rgba{
            ui_.ease("cr:" + p.fadeKey, p.color.r, "fade"),
            ui_.ease("cg:" + p.fadeKey, p.color.g, "fade"),
            ui_.ease("cb:" + p.fadeKey, p.color.b, "fade"),
            ui_.ease("ca:" + p.fadeKey, p.color.a, "fade"),
        };
        glyph(ui_, p.text, p.x + p.w / 2, p.y + p.h / 2, p.size, col, p.fill, p.weight, rot);
        break;
    }
    case Prim::State:
        drawStateGlyph(ui_, p.fadeKey, {p.x, p.y, p.w, p.h}, p.state, p.color, p.size > 0 ? p.size : 1.f, p.ink ? &*p.ink : nullptr);
        break;
    case Prim::Text:
        text(ui_, p.text, p.x, p.y, Font{p.size, p.weight}, p.color);
        break;
    case Prim::Lottie: {
        if (p.text == "play_pause") {
            // The kit's morph (ui/kit/glyphs), shared with the video player's controls.
            const float prog = p.fadeKey.empty() ? p.rotation : ui_.ease("prog:" + p.fadeKey, p.rotation, "emphasized");
            const float size = (p.size > 0.f) ? p.size : 20.f;
            kit::drawMorph(ui_, kit::Morph::PlayPauseLoading, {p.x + (p.w - size) / 2.f, p.y + (p.h - size) / 2.f, size, size}, prog, p.color);
            break;
        }
        skottie::Animation *anim = appsCloseAnim_.get();
        ColorObserver *observer = appsCloseObserver_.get();
        if (!anim) break;
        if (observer) {
            observer->setColor(sk(p.color).toSkColor());
        }
        // Held (weight 1): at the finger, the ease kept there so a release animates on from it.
        float prog = p.rotation;
        if (!p.fadeKey.empty() && p.weight == 1) ui_.snap("prog:" + p.fadeKey, p.rotation);
        else if (!p.fadeKey.empty()) prog = ui_.ease("prog:" + p.fadeKey, p.rotation, "emphasized");
        anim->seek(std::clamp(prog, 0.0f, 1.0f));

        const float size = (p.size > 0.f) ? p.size : 20.f;
        const float dx = p.x + (p.w - size) / 2.f;
        const float dy = p.y + (p.h - size) / 2.f;
        const SkRect dst = SkRect::MakeXYWH(dx, dy, size, size);

        anim->render(c, &dst);
        break;
    }
    case Prim::Image: {
        // The art, rounded (Mu.Art); a tonal tile with a note while there's none.
        const SkRRect box = SkRRect::MakeRectXY(SkRect::MakeXYWH(p.x, p.y, p.w, p.h), p.radius, p.radius);
        auto it = art_.find(p.text);
        if (it != art_.end() && it->second) {
            c->save();
            c->clipRRect(box, true);
            c->drawImageRect(it->second, SkRect::MakeXYWH(p.x, p.y, p.w, p.h), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
            c->restore();
        } else {
            fill(ui_, {p.x, p.y, p.w, p.h}, p.radius, p.color);
            glyph(ui_, "music_note", p.x + p.w / 2, p.y + p.h / 2, p.w * 0.6f, theme_.role("colorOnSecondaryContainer"));
        }
        break;
    }
    case Prim::TrayIcon: {
        const float cx = p.x + p.w / 2, cy = p.y + p.h / 2;
        if (!drawTrayIcon(c, p.text, p.fadeKey, p.pixmap.get(), theme_, darkBehind(theme_.role("colorOnSurface")), cx, cy, p.w, p.w + 4))
            glyph(ui_, "apps", cx, cy, p.w, p.color);
        break;
    }
    }
}

void TopBar::paint(const ms_canvas_target &t) {
    using namespace kit;
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas() || model_.width <= 0) return;
    SkCanvas *c = painting.canvas();
    const float s = float(t.width) / float(model_.width);
    const SkColor4f strip = sk(theme_.windowCard());
    const uint64_t now = host_.timeMs();
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i) clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    if (hero::translucentBar(theme_)) {
        c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
        const float barA = hero::barOpacity(theme_);
        c->drawColor(sk(alpha(theme_.windowShelf(), barA)), SkBlendMode::kSrcOver);
    } else {
        c->drawColor(strip, SkBlendMode::kSrc);
    }
    // Clear where the Qt bar's own segments show through.
    if (!model_.full && model_.clearFrom < model_.width) {
        c->save();
        c->clipRect(SkRect::MakeLTRB(model_.clearFrom * s, 0, float(t.width), float(t.height)));
        c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
        c->restore();
    }
    c->scale(s, s);
    ui_.begin(c, gpu_, theme_, now, model_.windowRadius, float(model_.width), kBarHeight);
    drawLeft(false);
    // StateLayer on every target: the wash over its tile, under its content. The middle's
    // are drawn with its motion (drawMiddle).
    for (const Target &tg : layout_.targets) {
        Layer layer;
        layer.zoomHover = true;
        layer.flags = kClick | kRightClick;
        stateLayer(ui_, tg.key, {tg.x, tg.y, tg.w, tg.h}, tg.radius, tg.wash, layer);
    }
    drawIcons();
    drawLeft(true);
    drawMiddle();
    for (const Prim &p : layout_.right) draw(p);
    ui_.end();
    c->restore();
    painting.done();
    // A wash still on its way: the bar again next frame (the core paints before each frame, so
    // this is the frame loop, no timer).
    if (ui_.moving()) damageMoving();
}

}  // namespace stillwater::ui
