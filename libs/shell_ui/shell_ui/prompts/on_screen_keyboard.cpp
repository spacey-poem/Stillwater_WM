#include "shell_ui/prompts/on_screen_keyboard.hpp"

#include "shell_ui/base/hero.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkFontMetrics.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>

namespace stillwater::ui {

using namespace kit;
using osk::Keys;

namespace {
constexpr float kPad = 8, kGap = 4;       // round the keys, between two
constexpr float kTop = 26, kGrip = 44;    // the floating one's handle, and its end that resizes
constexpr float kMinW = 420, kMinH = 190, kMaxW = 1100, kMaxH = 460;
constexpr uint32_t kMouse = 0xffffffffu;  // the mouse, as a finger
constexpr uint32_t kGoneMs = 420;
constexpr uint32_t kCopiedMs = 1400;
constexpr float kDragPx = 8.f;
constexpr uint32_t kBackspaceCode = 14;
constexpr uint32_t kModCtrl = 1u << 1, kModAlt = 1u << 2, kModLogo = 1u << 3;
constexpr uint32_t kSymBackSpace = 0xff08, kSymReturn = 0xff0d, kSymKpEnter = 0xff8d, kSymEscape = 0xff1b;
constexpr uint32_t kSymLeft = 0xff51, kSymUp = 0xff52, kSymRight = 0xff53, kSymDown = 0xff54;
}  // namespace

OnScreenKeyboard::OnScreenKeyboard(const Host &host, Gpu &gpu, Hooks hooks) : host_(host), gpu_(gpu), hooks_(std::move(hooks)) {
    emojiRebuild();
}

OnScreenKeyboard::~OnScreenKeyboard() {
    if (gone_) host_.timerCancel(gone_);
    if (copiedTimer_) host_.timerCancel(copiedTimer_);
    act(keys_.reset());
    destroy();
}

void OnScreenKeyboard::destroy() {
    if (!node_) return;
    gpu_.forget(node_);
    host_.nodeDestroy(node_);
    node_ = 0, texW_ = texH_ = 0;
    mode_ = Mode::Keys;
}

OnScreenKeyboard::Edge OnScreenKeyboard::edge() const {
    if (cfg_.screenHeight >= cfg_.screenWidth) return cfg_.top ? Edge::Top : Edge::Bottom;
    return cfg_.left ? Edge::Left : Edge::Right;
}

bool OnScreenKeyboard::turned() const { return !floats() && (edge() == Edge::Right || edge() == Edge::Left); }

int32_t OnScreenKeyboard::depth() const {
    const int32_t shorter = std::min(cfg_.screenWidth, cfg_.screenHeight), longer = std::max(cfg_.screenWidth, cfg_.screenHeight);
    // A row as high as a key is wide, about; never more than two fifths of the screen.
    const float row = std::clamp((float(shorter) - 2 * kPad) / Keys::kUnits * 0.96f, 40.f, 66.f);
    const float d = std::min(row * Keys::kRows + 2 * kPad, float(longer) * 0.4f);
    return int32_t(std::ceil(d / 4)) * 4;  // (whole physical px at any quarter scale)
}

ms_rect OnScreenKeyboard::floatBox() const {
    const float sw = float(cfg_.screenWidth), sh = float(cfg_.screenHeight);
    ms_rect r = activePlace();
    if (r.w <= 0 || r.h <= 0) {
        if (mode_ == Mode::EmojiOnly) {
            r.w = int32_t(std::min(460.f, sw - 32)), r.h = 340;
            r.x = int32_t((sw - float(r.w)) / 2), r.y = int32_t((sh - float(r.h)) / 2);
        } else {
            r.w = int32_t(std::min(620.f, sw - 32)), r.h = 250;
            r.x = int32_t((sw - float(r.w)) / 2), r.y = int32_t(sh) - r.h - 96;
        }
    }
    r.w = int32_t(std::clamp(float(r.w), kMinW, std::max(kMinW, std::min(kMaxW, sw))));
    r.h = int32_t(std::clamp(float(r.h), kMinH, std::max(kMinH, std::min(kMaxH, sh * 0.7f))));
    r.x = std::clamp(r.x, 0, std::max(0, cfg_.screenWidth - r.w));
    r.y = std::clamp(r.y, 0, std::max(0, cfg_.screenHeight - r.h));
    return r;
}

void OnScreenKeyboard::take() const {
    const int32_t d = open_ && !floats() ? depth() : 0;
    const Edge e = edge();
    host_.screenInset(e == Edge::Top ? d : 0, e == Edge::Right ? d : 0, e == Edge::Bottom ? d : 0, e == Edge::Left ? d : 0);
}

std::pair<int, int> OnScreenKeyboard::corner() const {
    const int32_t d = open_ && !floats() ? depth() : 0;
    return {edge() == Edge::Left ? d : 0, edge() == Edge::Top ? d : 0};
}

ms_rect OnScreenKeyboard::box() const {
    if (floats()) return floatBox();
    const int32_t d = depth(), w = cfg_.screenWidth, h = cfg_.screenHeight;
    switch (edge()) {
        case Edge::Bottom: return {0, h - d, w, d};
        case Edge::Right: return {w - d, 0, d, h};
        case Edge::Top: return {0, open_ ? -d : 0, w, d};
        case Edge::Left: return {open_ ? -d : 0, 0, d, h};  // (0 is where the room it takes ends)
    }
    return {};
}

float OnScreenKeyboard::across() const {
    const ms_rect b = box();
    return float(!turned() ? b.w : b.h);
}

float OnScreenKeyboard::down() const {
    const ms_rect b = box();
    return float(!turned() ? b.h : b.w);
}

Box OnScreenKeyboard::keysBox() const {
    const float top = floats() ? kTop : kPad;
    return {kPad, top, across() - 2 * kPad, down() - top - kPad};
}

Box OnScreenKeyboard::keyBox(size_t i) const {
    const Box a = keysBox();
    const osk::Key &k = keys_.all()[i];
    const float ux = a.w / Keys::kUnits, uy = a.h / Keys::kRows;
    return {a.x + k.x * ux + kGap / 2, a.y + k.y * uy + kGap / 2, k.w * ux - kGap, uy - kGap};
}

// From the screen to the keyboard as if it stood upright.
void OnScreenKeyboard::upright(double x, double y, float &u, float &v) const {
    const ms_rect b = box();
    const float px = float(x) - float(b.x), py = float(y) - float(b.y);
    if (!turned()) u = px, v = py;
    else if (edge() == Edge::Right) u = float(b.h) - py, v = px;
    else u = py, v = float(b.w) - px;
}

void OnScreenKeyboard::resize() {
    const ms_rect b = box();
    const int32_t w = int32_t(std::lround(b.w * cfg_.scale)), h = int32_t(std::lround(b.h * cfg_.scale));
    if (w == texW_ && h == texH_) return;
    texW_ = w, texH_ = h;
    host_.canvasSize(node_, w, h, false);
    host_.canvasDamage(node_);
}

void OnScreenKeyboard::place(bool shown, bool animate) {
    if (!node_) return;
    ms_rect b = box();
    const bool fl = floats();
    if (!shown && !fl) {
        if (!turned()) b.y += edge() == Edge::Top ? -b.h : b.h;
        else b.x += edge() == Edge::Right ? b.w : -b.w;
    }
    Node n;
    n.screen()
        .rect(b.x, b.y, b.w, b.h)
        .z(fl ? cfg_.floatZ : cfg_.z)
        .radius(fl ? cfg_.radius : 0)
        .material(MS_MATERIAL_DESKTOP)
        .opacity(shown || !fl ? 1.f : 0.f)
        .rim(fl)
        .shadow(fl)
        .hideFromCaptures()
        .catchPointer(shown);
    if (!animate) n.instant();
    host_.nodeSet(node_, n);
}

void OnScreenKeyboard::update(const OskConfig &cfg) {
    if (cfg == cfg_) return;
    const bool moved = cfg.screenWidth != cfg_.screenWidth || cfg.screenHeight != cfg_.screenHeight || cfg.floating != cfg_.floating || cfg.left != cfg_.left || cfg.top != cfg_.top;
    cfg_ = cfg;
    if (!node_ || cfg_.screenWidth <= 0) return;
    if (moved) act(keys_.reset()), hand_ = Hand::None, hover_ = -1, emojiHover_ = -1, emojiTabHover_ = -1, emojiBtnHover_ = 0, emojiDrag_ = false, looking_.clear();
    if (moved) take();
    resize();
    place(open_, false);
    host_.canvasDamage(node_);
}

void OnScreenKeyboard::faces(std::string_view text) {
    if (keys_.faces(text) && node_) host_.canvasDamage(node_);
}

void OnScreenKeyboard::open(bool slide) {
    if (open_) {
        if (mode_ == Mode::EmojiOnly) {
            mode_ = Mode::Keys;
            take();
            resize();
            place(true, false);
            host_.canvasDamage(node_);
        }
        return;
    }
    if (cfg_.screenWidth <= 0) return;
    mode_ = Mode::Keys;
    if (gone_) host_.timerCancel(gone_), gone_ = 0;
    if (!node_) node_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!node_) return;
    host_.nodeFingers(node_, true);
    resize();
    open_ = true;
    take();
    if (slide) place(false, false);
    place(true, slide);
    host_.canvasDamage(node_);
    if (slide && mood_.speaks) hooks_.say(mood_.hidden ? "Keyboard. A password: its keys aren't said." : "Keyboard");
}

void OnScreenKeyboard::openEmoji(bool standalone, bool slide) {
    if (cfg_.screenWidth <= 0) return;
    emojiQuery_.clear();
    emojiCat_ = osk::EmojiCat::All;
    emojiScroll_ = 0;
    emojiSel_ = 0;
    emojiHover_ = -1;
    emojiTabHover_ = -1;
    emojiBtnHover_ = 0;
    emojiDrag_ = false;
    emojiRebuild();
    act(keys_.reset());
    hover_ = -1;
    looking_.clear();

    if (open_) {
        if (mode_ == Mode::Keys) mode_ = Mode::Emoji;
        if (node_) host_.canvasDamage(node_);
        if (mood_.speaks) hooks_.say("Emoji picker");
        return;
    }
    mode_ = standalone ? Mode::EmojiOnly : Mode::Emoji;
    if (gone_) host_.timerCancel(gone_), gone_ = 0;
    if (!node_) node_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!node_) return;
    host_.nodeFingers(node_, true);
    resize();
    open_ = true;
    take();
    if (slide) place(false, false);
    place(true, slide);
    host_.canvasDamage(node_);
    if (slide && mood_.speaks) hooks_.say("Emoji picker");
}

void OnScreenKeyboard::exitEmoji() {
    if (!open_ || mode_ == Mode::Keys) return;
    if (mode_ == Mode::EmojiOnly) {
        if (hooks_.hide) hooks_.hide();
        else close();
        return;
    }
    mode_ = Mode::Keys;
    emojiHover_ = -1;
    emojiTabHover_ = -1;
    emojiBtnHover_ = 0;
    emojiDrag_ = false;
    if (node_) host_.canvasDamage(node_);
    if (mood_.speaks) hooks_.say("Keyboard");
}

void OnScreenKeyboard::close() {
    if (!open_) return;
    act(keys_.reset());
    const bool wasEmojiOnly = mode_ == Mode::EmojiOnly;
    open_ = false;
    hand_ = Hand::None, hover_ = -1, mouse_ = false, looking_.clear();
    emojiHover_ = -1, emojiTabHover_ = -1, emojiBtnHover_ = 0, emojiDrag_ = false;
    if (mood_.speaks) hooks_.say(wasEmojiOnly ? "Emoji picker closed" : "Keyboard closed");
    take();
    place(true, false);
    place(false, true);
    gone_ = host_.timerStart(kGoneMs, false);
}

bool OnScreenKeyboard::timer(ms_handle t) {
    if (!t) return false;
    if (t == copiedTimer_) {
        copiedTimer_ = 0;
        copiedUntilMs_ = 0;
        if (node_) host_.canvasDamage(node_);
        return true;
    }
    if (t != gone_) return false;
    gone_ = 0;
    if (!open_) destroy();
    return true;
}

void OnScreenKeyboard::setMood(const Mood &m) {
    if (m == mood_) return;
    const Mood was = std::exchange(mood_, m);
    if (was.speaks != m.speaks) act(keys_.reset()), looking_.clear();
    if (open_ && m.speaks && m.hidden && !was.hidden) hooks_.say("A password. Its keys aren't said.");
    if (node_) host_.canvasDamage(node_);
}

int OnScreenKeyboard::keyAt(double x, double y, bool nearest) const {
    float u, v;
    upright(x, y, u, v);
    const Box a = keysBox();
    float kx = (u - a.x) / a.w * Keys::kUnits, ky = (v - a.y) / a.h * Keys::kRows;
    if (nearest) kx = std::clamp(kx, 0.f, Keys::kUnits - 0.01f), ky = std::clamp(ky, 0.f, Keys::kRows - 0.01f);
    return keys_.at(kx, ky);
}

void OnScreenKeyboard::say(int key) const {
    if (key >= 0) hooks_.say(keys_.name(size_t(key), mood_.hidden));
}

void OnScreenKeyboard::look(uint32_t id, uint32_t phase, double x, double y) {
    if (phase == MS_FINGER_DOWN || phase == MS_FINGER_MOVED) {
        const int i = keyAt(x, y, phase == MS_FINGER_DOWN);
        const auto [it, fresh] = looking_.try_emplace(id, i);
        if (!fresh && it->second == i) return;
        it->second = i;
        say(i);
    } else if (const auto it = looking_.find(id); it != looking_.end()) {
        const int i = it->second;
        looking_.erase(it);
        if (phase == MS_FINGER_UP && i >= 0) {
            bool hide = false, emoji = false;
            const bool mod = keys_.modifies(size_t(i));
            act(keys_.press(id, i, host_.timeMs()));
            act(keys_.release(id, host_.timeMs(), false, &hide, &emoji));
            if (mod && keys_.all()[size_t(i)].code != 58) hooks_.say(keys_.name(size_t(i), false) + (keys_.mod(size_t(i)) == Keys::Mod::Off ? ", off" : ""));
            if (hide && hooks_.hide) return hooks_.hide();
            if (emoji) return openEmoji(false, false);
        }
    }
    if (node_) host_.canvasDamage(node_);
}

void OnScreenKeyboard::act(const std::vector<osk::Out> &out) {
    for (const osk::Out &o : out) hooks_.key(o.code, o.down);
}

// ── Emoji layout & state ────────────────────────────────────────────────────

OnScreenKeyboard::EmojiLayout OnScreenKeyboard::emojiLayout() const {
    EmojiLayout l;
    const float W = across(), H = down();
    const float top = floats() ? kTop : kPad;
    const float btnW = 34, headerH = 30;
    const bool hasSearch = mode_ == Mode::EmojiOnly;
    l.back = {kPad, top, btnW, headerH};
    l.backspace = {W - kPad - btnW, top, btnW, headerH};
    const bool showCopied = copiedUntilMs_ > host_.timeMs();
    const float copiedW = showCopied ? 56.f : 0.f;
    l.copied = {l.backspace.x - (showCopied ? copiedW + 6.f : 0.f), top + 4, copiedW, headerH - 8};
    const float midX = l.back.right() + 6;
    const float midW = std::max(80.f, (showCopied ? l.copied.x - 6.f : l.backspace.x - 6.f) - midX);
    if (hasSearch) {
        l.search = {midX, top, midW, headerH};
        l.clearBtn = {l.search.right() - 26, top + 2, 24, headerH - 4};
        l.tabs = {kPad, top + headerH + 5, W - 2 * kPad, 28};
    } else {
        // Summoned from the OSK (no physical keyboard): skip the search box and
        // put the category tabs right in the header row for more grid room.
        l.search = {};
        l.clearBtn = {};
        l.tabs = {midX, top, midW, headerH};
    }
    const float gy = l.tabs.bottom() + 6;
    l.grid = {kPad, gy, W - 2 * kPad, std::max(40.f, H - gy - kPad)};
    l.cols = std::max(4, int(std::floor(l.grid.w / 40.f)));
    l.cellW = l.grid.w / float(l.cols);
    l.cellH = std::clamp(l.cellW, 34.f, 44.f);
    return l;
}

void OnScreenKeyboard::emojiRebuild() {
    emojiFiltered_ = osk::emojiFilter(emojiCat_, emojiQuery_);
    if (emojiSel_ >= int(emojiFiltered_.size())) emojiSel_ = emojiFiltered_.empty() ? 0 : int(emojiFiltered_.size()) - 1;
    if (emojiSel_ < 0) emojiSel_ = 0;
}

float OnScreenKeyboard::emojiMaxScroll(const EmojiLayout &l) const {
    const int rows = (int(emojiFiltered_.size()) + l.cols - 1) / l.cols;
    return std::max(0.f, float(rows) * l.cellH - l.grid.h);
}

void OnScreenKeyboard::emojiClampScroll(const EmojiLayout &l) {
    emojiScroll_ = std::clamp(emojiScroll_, 0.f, emojiMaxScroll(l));
}

void OnScreenKeyboard::emojiEnsureVisible(const EmojiLayout &l, int sel) {
    if (sel < 0 || emojiFiltered_.empty()) return;
    const int row = sel / l.cols;
    const float y0 = float(row) * l.cellH, y1 = y0 + l.cellH;
    if (y0 < emojiScroll_) emojiScroll_ = y0;
    else if (y1 > emojiScroll_ + l.grid.h) emojiScroll_ = y1 - l.grid.h;
    emojiClampScroll(l);
}

int OnScreenKeyboard::emojiCellAt(const EmojiLayout &l, float u, float v) const {
    if (!l.grid.contains(u, v)) return -1;
    const int col = int((u - l.grid.x) / l.cellW);
    const int row = int((v - l.grid.y + emojiScroll_) / l.cellH);
    if (col < 0 || col >= l.cols || row < 0) return -1;
    const int idx = row * l.cols + col;
    return idx >= 0 && idx < int(emojiFiltered_.size()) ? idx : -1;
}

int OnScreenKeyboard::emojiTabAt(const EmojiLayout &l, float u, float v) const {
    if (!l.tabs.contains(u, v)) return -1;
    const int n = int(osk::emojiCategories().size());
    if (n <= 0) return -1;
    const int i = int((u - l.tabs.x) / (l.tabs.w / float(n)));
    return std::clamp(i, 0, n - 1);
}

void OnScreenKeyboard::emojiPick(size_t filteredIdx) {
    if (filteredIdx >= emojiFiltered_.size()) return;
    const auto &item = osk::emojiItems()[emojiFiltered_[filteredIdx]];
    const bool inserted = hooks_.text ? hooks_.text(item.glyph) : false;
    if (mood_.speaks) hooks_.say(std::string(item.label) + (inserted ? "" : ", copied"));
    if (!inserted) {
        copiedUntilMs_ = host_.timeMs() + kCopiedMs;
        if (copiedTimer_) host_.timerCancel(copiedTimer_);
        copiedTimer_ = host_.timerStart(kCopiedMs, false);
        if (node_) host_.canvasDamage(node_);
    }
}

void OnScreenKeyboard::emojiTapBackspace() {
    if (!emojiQuery_.empty()) {
        emojiQuery_.pop_back();
        emojiSel_ = 0;
        emojiScroll_ = 0;
        emojiRebuild();
        if (node_) host_.canvasDamage(node_);
        return;
    }
    hooks_.key(kBackspaceCode, true);
    hooks_.key(kBackspaceCode, false);
}

void OnScreenKeyboard::emojiFinger(uint32_t id, uint32_t phase, double x, double y, float u, float v) {
    const EmojiLayout l = emojiLayout();
    (void)x;
    if (phase == MS_FINGER_DOWN) {
        if (l.back.contains(u, v)) {
            exitEmoji();
            return;
        }
        if (l.clearBtn.w > 0 && !emojiQuery_.empty() && l.clearBtn.contains(u, v)) {
            emojiQuery_.clear();
            emojiSel_ = 0;
            emojiScroll_ = 0;
            emojiRebuild();
            if (node_) host_.canvasDamage(node_);
            return;
        }
        if (l.backspace.contains(u, v)) {
            emojiTapBackspace();
            return;
        }
        if (const int tab = emojiTabAt(l, u, v); tab >= 0) {
            emojiCat_ = osk::emojiCategories()[size_t(tab)].cat;
            emojiScroll_ = 0;
            emojiSel_ = 0;
            emojiRebuild();
            if (mood_.speaks) hooks_.say(osk::emojiCategories()[size_t(tab)].name);
            if (node_) host_.canvasDamage(node_);
            return;
        }
        if (l.grid.contains(u, v)) {
            emojiDrag_ = true;
            emojiDragged_ = false;
            emojiDragId_ = id;
            emojiDragStartY_ = y;
            emojiDragStartScroll_ = emojiScroll_;
            if (const int cell = emojiCellAt(l, u, v); cell >= 0) {
                emojiSel_ = cell;
                if (node_) host_.canvasDamage(node_);
            }
        }
        return;
    }
    if (!emojiDrag_ || id != emojiDragId_) return;
    if (phase == MS_FINGER_MOVED) {
        const float dy = float(y - emojiDragStartY_);
        if (!emojiDragged_ && std::abs(dy) >= kDragPx) emojiDragged_ = true;
        if (emojiDragged_) {
            emojiScroll_ = emojiDragStartScroll_ - dy;
            emojiClampScroll(l);
            if (node_) host_.canvasDamage(node_);
        }
        return;
    }
    const bool tap = phase == MS_FINGER_UP && !emojiDragged_;
    emojiDrag_ = false;
    emojiDragged_ = false;
    if (tap) {
        if (const int cell = emojiCellAt(l, u, v); cell >= 0) {
            emojiSel_ = cell;
            emojiPick(size_t(cell));
        }
    }
}

void OnScreenKeyboard::emojiPaint(const Palette &P, float W, float H) {
    (void)W;
    (void)H;
    const EmojiLayout l = emojiLayout();
    const float r = std::min(cfg_.radius * .6f, 10.f);
    SkCanvas *cv = ui_.canvas();

    // Back / Close button.
    const bool backHover = emojiBtnHover_ == 1 && !mood_.quiet;
    fill(ui_, l.back, r, backHover ? fade(P.colorOnSurface, .14f) : fade(P.surfaceContainerHighest, .65f));
    glyph(ui_, mode_ == Mode::EmojiOnly ? "close" : "arrow_back", l.back.cx(), l.back.cy(), 18, P.colorOnSurface);

    // Search box (only when summoned as the standalone floating picker).
    if (l.search.w > 0) {
        rect(ui_, l.search, r, P.surfaceContainerHigh, 1, fade(P.outlineVariant, .65f));
        glyph(ui_, "search", l.search.x + 15, l.search.cy(), 16, P.colorOnSurfaceVariant);
        const float textX = l.search.x + 28;
        const float textW = std::max(10.f, (emojiQuery_.empty() ? l.search.right() - 8 : l.clearBtn.x - 2) - textX);
        if (emojiQuery_.empty()) {
            label(ui_, "Search emoji\u2026", {textX, l.search.y, textW, l.search.h}, type::bodySmall.px(12.5f), fade(P.colorOnSurfaceVariant, .75f), Align::Left);
        } else {
            label(ui_, emojiQuery_, {textX, l.search.y, textW, l.search.h}, type::bodySmall.px(12.5f), P.colorOnSurface, Align::Left);
            if (emojiBtnHover_ == 2 && !mood_.quiet) fill(ui_, l.clearBtn, 8, fade(P.colorOnSurface, .10f));
            glyph(ui_, "close", l.clearBtn.cx(), l.clearBtn.cy(), 14, P.colorOnSurfaceVariant);
        }
    }

    // Brief "Copied" badge when clipboard fallback was used.
    if (l.copied.w > 0) {
        fill(ui_, l.copied, l.copied.h / 2, P.primaryContainer);
        label(ui_, "Copied", l.copied, type::labelSmall.px(10.5f), P.colorOnPrimaryContainer, Align::Center);
    }

    // Backspace button.
    const bool bsHover = emojiBtnHover_ == 3 && !mood_.quiet;
    fill(ui_, l.backspace, r, bsHover ? fade(P.colorOnSurface, .14f) : fade(P.surfaceContainerHighest, .65f));
    glyph(ui_, "backspace", l.backspace.cx(), l.backspace.cy(), 18, P.colorOnSurface);

    // Category tabs.
    const auto &cats = osk::emojiCategories();
    const float tw = l.tabs.w / float(std::max<size_t>(1, cats.size()));
    for (size_t i = 0; i < cats.size(); ++i) {
        const Box tb{l.tabs.x + float(i) * tw + 1, l.tabs.y, tw - 2, l.tabs.h};
        const bool active = cats[i].cat == emojiCat_;
        const bool hovered = int(i) == emojiTabHover_ && !mood_.quiet;
        if (active) fill(ui_, tb, 8, P.primaryContainer);
        else if (hovered) fill(ui_, tb, 8, fade(P.colorOnSurface, .08f));
        glyph(ui_, cats[i].icon, tb.cx(), tb.cy(), 17, active ? P.colorOnPrimaryContainer : P.colorOnSurfaceVariant, active ? 1 : 0);
    }

    // Scrollable emoji grid.
    cv->save();
    cv->clipRect(SkRect::MakeXYWH(l.grid.x, l.grid.y, l.grid.w, l.grid.h));
    if (emojiFiltered_.empty()) {
        label(ui_, "No matching emoji", l.grid, type::bodyMedium.px(13), P.colorOnSurfaceVariant, Align::Center);
    } else {
        const auto &items = osk::emojiItems();
        const int firstRow = std::max(0, int(std::floor(emojiScroll_ / l.cellH)));
        const int lastRow = std::min((int(emojiFiltered_.size()) + l.cols - 1) / l.cols - 1,
                                     int(std::ceil((emojiScroll_ + l.grid.h) / l.cellH)));
        const char *emojiFamily = gpu_.hasFamily("Noto Color Emoji") ? "Noto Color Emoji" : "emoji";
        SkFont efont(gpu_.face(emojiFamily, SkFontStyle::Normal()), std::clamp(std::min(l.cellW, l.cellH) * 0.58f, 18.f, 26.f));
        efont.setEdging(SkFont::Edging::kAntiAlias);
        SkFontMetrics fm{};
        efont.getMetrics(&fm);
        const float baselineOff = -(fm.fAscent + fm.fDescent) / 2.f;
        SkPaint epaint;
        epaint.setAntiAlias(true);
        epaint.setColor(SkColors::kBlack);

        for (int row = firstRow; row <= lastRow; ++row) {
            for (int col = 0; col < l.cols; ++col) {
                const int idx = row * l.cols + col;
                if (idx >= int(emojiFiltered_.size())) break;
                const Box cell{l.grid.x + float(col) * l.cellW + 2, l.grid.y + float(row) * l.cellH - emojiScroll_ + 2,
                               l.cellW - 4, l.cellH - 4};
                if (!mood_.quiet) {
                    if (idx == emojiHover_) fill(ui_, cell, 8, fade(P.colorOnSurface, .12f));
                    else if (idx == emojiSel_) fill(ui_, cell, 8, fade(P.primaryContainer, .75f));
                }
                const auto shaped = gpu_.shapeText(items[emojiFiltered_[size_t(idx)]].glyph, efont);
                if (shaped.blob) {
                    cv->drawTextBlob(shaped.blob, cell.cx() - shaped.advance / 2.f, cell.cy() + baselineOff, epaint);
                }
            }
        }

        // Scrollbar thumb.
        const float maxS = emojiMaxScroll(l);
        if (maxS > 0.5f) {
            const float totalH = l.grid.h + maxS;
            const float thumbH = std::max(24.f, l.grid.h * (l.grid.h / totalH));
            const float thumbY = l.grid.y + (l.grid.h - thumbH) * (emojiScroll_ / maxS);
            fill(ui_, {l.grid.right() - 4, thumbY, 3, thumbH}, 1.5f, fade(P.colorOnSurfaceVariant, .35f));
        }
    }
    cv->restore();
}

// ── Input & painting ────────────────────────────────────────────────────────

void OnScreenKeyboard::finger(uint32_t id, uint32_t phase, double x, double y) {
    if (phase == MS_FINGER_DOWN) {
        if (!open_) return;
        float u, v;
        upright(x, y, u, v);
        if (floats() && v < kTop) {
            if (hand_ != Hand::None) return;
            hand_ = u >= across() - kGrip ? Hand::Resize : Hand::Move;
            handId_ = id, handX_ = x, handY_ = y, handBox_ = box();
            host_.canvasDamage(node_);
            return;
        }
        if (mode_ != Mode::Keys) return emojiFinger(id, phase, x, y, u, v);
        if (mood_.speaks && id != kMouse) return look(id, phase, x, y);
        // Between two keys, or in the margin: the nearest one.
        act(keys_.press(id, keyAt(x, y, true), host_.timeMs()));
        host_.canvasDamage(node_);
        return;
    }
    if (hand_ != Hand::None && id == handId_) {
        if (phase == MS_FINGER_MOVED) {
            const int32_t dx = int32_t(std::lround(x - handX_)), dy = int32_t(std::lround(y - handY_));
            ms_rect r = handBox_;
            if (hand_ == Hand::Move) r.x += dx, r.y += dy;
            else {
                // By its top right corner: the bottom left one stays.
                r.w = int32_t(std::clamp(float(r.w + dx), kMinW, std::max(kMinW, std::min(kMaxW, float(cfg_.screenWidth - r.x)))));
                const int32_t h = int32_t(std::clamp(float(r.h - dy), kMinH, std::max(kMinH, std::min(kMaxH, float(r.y + r.h)))));
                r.y += r.h - h, r.h = h;
            }
            activePlace() = r;
            activePlace() = floatBox();
            resize();
            place(true, false);
        } else {
            hand_ = Hand::None;
            host_.canvasDamage(node_);
            if (hooks_.placed && mode_ != Mode::EmojiOnly) hooks_.placed(place_);
        }
        return;
    }
    if (mode_ != Mode::Keys) {
        float u, v;
        upright(x, y, u, v);
        emojiFinger(id, phase, x, y, u, v);
        return;
    }
    if (looking_.count(id)) return look(id, phase, x, y);
    if (phase == MS_FINGER_MOVED) return;  // (a key is the one the finger came down on)
    bool hide = false, emoji = false;
    act(keys_.release(id, host_.timeMs(), phase == MS_FINGER_CANCEL, &hide, &emoji));
    if (node_) host_.canvasDamage(node_);
    if (hide && hooks_.hide) return hooks_.hide();
    if (emoji) openEmoji(false, false);
}

bool OnScreenKeyboard::pointer(double x, double y) {
    if (!open_) return false;
    if (mouse_) return finger(kMouse, MS_FINGER_MOVED, x, y), true;
    if (mode_ != Mode::Keys) {
        float u, v;
        upright(x, y, u, v);
        const EmojiLayout l = emojiLayout();
        const int cell = emojiCellAt(l, u, v);
        const int tab = emojiTabAt(l, u, v);
        int btn = 0;
        if (l.back.contains(u, v)) btn = 1;
        else if (l.clearBtn.w > 0 && !emojiQuery_.empty() && l.clearBtn.contains(u, v)) btn = 2;
        else if (l.backspace.contains(u, v)) btn = 3;
        if (cell != emojiHover_ || tab != emojiTabHover_ || btn != emojiBtnHover_) {
            emojiHover_ = cell, emojiTabHover_ = tab, emojiBtnHover_ = btn;
            if (node_) host_.canvasDamage(node_);
            if (mood_.speaks && cell >= 0) hooks_.say(osk::emojiItems()[emojiFiltered_[size_t(cell)]].label);
        }
        return false;
    }
    if (const int over = keyAt(x, y, false); over != hover_) {
        hover_ = over, host_.canvasDamage(node_);
        if (mood_.speaks) say(over);
    }
    return false;
}

bool OnScreenKeyboard::button(double x, double y, uint32_t button, bool pressed) {
    if (!pressed) {
        if (!mouse_ || button != 0x110) return false;
        mouse_ = false;
        finger(kMouse, MS_FINGER_UP, x, y);
        return true;
    }
    const ms_rect b = box();
    if (!open_ || x < b.x || y < b.y || x >= b.x + b.w || y >= b.y + b.h) return false;
    if (button == 0x110 && !mouse_) mouse_ = true, finger(kMouse, MS_FINGER_DOWN, x, y);
    return true;
}

bool OnScreenKeyboard::scroll(double x, double y, double dy) {
    if (!open_ || mode_ == Mode::Keys || dy == 0) return false;
    const ms_rect b = box();
    if (x < b.x || y < b.y || x >= b.x + b.w || y >= b.y + b.h) return false;
    const EmojiLayout l = emojiLayout();
    emojiScroll_ += float(dy);
    emojiClampScroll(l);
    if (node_) host_.canvasDamage(node_);
    return true;
}

bool OnScreenKeyboard::key(uint32_t sym, uint32_t mods) {
    if (!open_ || mode_ == Mode::Keys) return false;
    const bool superDot = sym == '.' && (mods & kModLogo) && !(mods & (kModCtrl | kModAlt));
    if (superDot) {
        exitEmoji();
        return true;
    }
    if (sym == kSymEscape) {
        if (!emojiQuery_.empty()) {
            emojiQuery_.clear();
            emojiSel_ = 0;
            emojiScroll_ = 0;
            emojiRebuild();
            if (node_) host_.canvasDamage(node_);
        } else {
            exitEmoji();
        }
        return true;
    }
    if (sym == kSymBackSpace && !(mods & (kModCtrl | kModAlt | kModLogo))) {
        emojiTapBackspace();
        return true;
    }
    if ((sym == kSymReturn || sym == kSymKpEnter) && !(mods & (kModCtrl | kModAlt | kModLogo))) {
        if (!emojiFiltered_.empty()) emojiPick(size_t(std::clamp(emojiSel_, 0, int(emojiFiltered_.size()) - 1)));
        return true;
    }
    const EmojiLayout l = emojiLayout();
    if (sym == kSymLeft || sym == kSymRight || sym == kSymUp || sym == kSymDown) {
        if (!emojiFiltered_.empty()) {
            const int n = int(emojiFiltered_.size());
            if (sym == kSymLeft) emojiSel_ = std::max(0, emojiSel_ - 1);
            else if (sym == kSymRight) emojiSel_ = std::min(n - 1, emojiSel_ + 1);
            else if (sym == kSymUp) emojiSel_ = std::max(0, emojiSel_ - l.cols);
            else if (sym == kSymDown) emojiSel_ = std::min(n - 1, emojiSel_ + l.cols);
            emojiEnsureVisible(l, emojiSel_);
            if (node_) host_.canvasDamage(node_);
        }
        return true;
    }
    if (mode_ == Mode::EmojiOnly && sym >= 0x20 && sym < 0x7f && !(mods & (kModCtrl | kModAlt | kModLogo))) {
        if (emojiQuery_.size() < 40) {
            emojiQuery_.push_back(char(sym));
            emojiSel_ = 0;
            emojiScroll_ = 0;
            emojiRebuild();
            if (node_) host_.canvasDamage(node_);
        }
        return true;
    }
    return mode_ == Mode::EmojiOnly;  // keep keys out of app while standalone search is open
}

void OnScreenKeyboard::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, node_, t);
    SkCanvas *cv = painting.canvas();
    if (!cv) return;
    const ms_rect b = box();
    const float s = float(t.width) / float(std::max(1, b.w)), W = across(), H = down();
    const bool fl = floats();
    cv->save();
    cv->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    cv->scale(s, s);
    if (!fl && edge() == Edge::Right) cv->translate(0, W), cv->rotate(-90);
    if (!fl && edge() == Edge::Left) cv->translate(H, 0), cv->rotate(90);
    ui_.begin(cv, gpu_, cfg_.theme, host_.timeMs(), fl ? cfg_.radius : 0, W, H);
    const Palette &P = ui_.pal();
    Rgba body = P.windowBody;
    body.a *= hero::cardAlpha(cfg_.theme);
    fill(ui_, {0, 0, W, H}, fl ? cfg_.radius : 0, body);
    if (fl) {
        fill(ui_, {W / 2 - 24, kTop / 2 - 2, 48, 4}, 2, fade(P.colorOnSurfaceVariant, hand_ == Hand::Move ? .9f : .45f));
        glyph(ui_, "open_in_full", W - kGrip / 2, kTop / 2 + 1, 14, fade(P.colorOnSurfaceVariant, hand_ == Hand::Resize ? 1.f : .7f));
    }
    if (mode_ != Mode::Keys) {
        emojiPaint(P, W, H);
        ui_.end();
        cv->restore();
        painting.done();
        return;
    }
    const float unit = keysBox().w / Keys::kUnits, rowH = keysBox().h / Keys::kRows;
    const float big = std::clamp(std::min(unit, rowH) * 0.42f, 13.f, 22.f);
    for (size_t i = 0; i < keys_.all().size(); ++i) {
        const osk::Key &k = keys_.all()[i];
        const Box q = keyBox(i);
        const osk::Face f = keys_.face(i);
        const bool pressed = !mood_.quiet && (keys_.down(i) || std::any_of(looking_.begin(), looking_.end(), [&](const auto &l) { return l.second == int(i); }));
        const Keys::Mod mod = keys_.mod(i);
        const bool types = f.icon.empty() && k.code < osk::kFn && k.code != 1 && k.code != 29 && k.code != 56 && k.code != 100 && k.code != 125;
        const float r = std::min(cfg_.radius * .6f, q.h / 3);
        Rgba ground = types ? P.surfaceContainerHighest : fade(P.surfaceContainerHighest, .5f), ink = types ? P.colorOnSurface : P.colorOnSurfaceVariant;
        if (mod != Keys::Mod::Off) ground = mod == Keys::Mod::Locked ? P.primary : P.primaryContainer, ink = mod == Keys::Mod::Locked ? P.colorOnPrimary : P.colorOnPrimaryContainer;
        if (pressed) ground = P.primary, ink = P.colorOnPrimary;
        fill(ui_, q, r, ground);
        if (int(i) == hover_ && !pressed && !mood_.quiet) fill(ui_, q, r, fade(P.colorOnSurface, .08f));
        if (!f.icon.empty()) {
            glyph(ui_, f.icon, q.cx(), q.cy(), std::min(big + 4, q.h * .6f), ink, mod == Keys::Mod::Locked ? 1 : 0);
        } else if (!f.text.empty()) {
            // A character as large as fits; words smaller.
            Font font = types && (f.text.size() == 1 || static_cast<unsigned char>(f.text[0]) >= 0x80) ? type::titleMedium.px(big) : type::labelMedium.px(std::clamp(big * .72f, 10.f, 14.f));
            while (font.size > 8 && textWidth(ui_, f.text, font) > q.w - 4) font = font.px(font.size - 1);
            label(ui_, f.text, q, font, ink, Align::Center);
        }
        if (!f.corner.empty() && q.h >= 30) label(ui_, f.corner, {q.x + 5, q.y + 2, q.w - 8, big * .8f}, type::labelSmall.px(std::max(9.f, big * .58f)), fade(ink, .7f));
    }
    ui_.end();
    cv->restore();
    painting.done();
}

std::string OnScreenKeyboard::describe() const {
    if (!open_) return "closed";
    std::ostringstream o;
    const ms_rect b = box();
    const char *where = floats() ? "floating" : edge() == Edge::Bottom ? "bottom" : edge() == Edge::Top ? "top" : edge() == Edge::Right ? "right" : "left";
    o << where << ' ' << b.x << ',' << b.y << ' ' << b.w << 'x' << b.h;
    if (mode_ == Mode::Emoji) o << " emoji";
    if (mode_ == Mode::EmojiOnly) o << " emoji-only";
    if (mood_.quiet) o << " quiet";
    if (mood_.speaks) o << " speaks";
    if (mode_ != Mode::Keys) {
        o << " items=" << emojiFiltered_.size();
        if (!emojiQuery_.empty()) o << " query=" << emojiQuery_;
        return o.str();
    }
    // Where each key's middle is on the screen, for the tests.
    for (size_t i = 0; i < keys_.all().size(); ++i) {
        const Box q = keyBox(i);
        float x = q.cx(), y = q.cy();
        if (!floats() && edge() == Edge::Right) x = q.cy(), y = float(b.h) - q.cx();
        if (!floats() && edge() == Edge::Left) x = float(b.w) - q.cy(), y = q.cx();
        const osk::Face f = keys_.face(i);
        const auto m = keys_.mod(i);
        o << "\nkey " << keys_.all()[i].code << ' ' << b.x + int32_t(x) << ' ' << b.y + int32_t(y) << ' ' << (f.text.empty() ? f.icon.empty() ? "-" : f.icon : f.text)
          << (m == Keys::Mod::Next ? " next" : m == Keys::Mod::Locked ? " locked" : "") << (keys_.down(i) ? " down" : "");
    }
    return o.str();
}

}  // namespace stillwater::ui
