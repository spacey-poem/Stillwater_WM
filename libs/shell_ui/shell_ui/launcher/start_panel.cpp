#include "shell_ui/launcher/start_panel.hpp"
#include "shell_ui/base/frame_style.hpp"
#include "shell_ui/base/hero.hpp"

#include "ui/draw_util.hpp"
#include "ui/kit/menu_motion.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkImageFilters.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>

namespace stillwater::ui {

using namespace kit;

namespace {
// LauncherMenu.qml's and StartPanel.qml's measures (logical px).
constexpr float kW = 400, kPanelH = 444, kPad = 16, kFooterH = 56, kPinCell = 112, kPinGap = 6, kGridCell = 88;
constexpr float kBodyH = kPanelH - kFooterH;  // the pane above the footer
constexpr float kItemH = 38, kRuleH = 9, kMenuW = 250, kMenuPad = 6, kMenuGap = 8, kPinHit = 30;
constexpr uint32_t kHoldMs = 800;                                 // StateLayer's longPressThreshold
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kKpEnter = 0xff8d, kUp = 0xff52, kDown = 0xff54, kLeft = 0xff51,
                   kRight = 0xff53, kMenuKey = 0xff67;
const char *const kAllTexts[] = {"All apps", "Pinned"};

std::string lowered(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string trimmed(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    return s.substr(b);
}
// LauncherMenu.filterAppsFuzzy: exact, prefix, in-order letters scored by runs and word starts.
std::vector<const svc::AppEntry *> fuzzy(const std::string &query, const std::vector<svc::AppEntry> &apps) {
    const std::string q = lowered(query);
    std::vector<std::pair<const svc::AppEntry *, int>> scored;
    for (const svc::AppEntry &a : apps) {
        const std::string name = lowered(a.name);
        if (name == q) {
            scored.push_back({&a, 1000});
            continue;
        }
        if (name.rfind(q, 0) == 0) {
            scored.push_back({&a, 900 - int(name.size())});
            continue;
        }
        int score = 0, qi = 0, run = 0, last = -2;
        for (int j = 0; j < int(name.size()) && qi < int(q.size()); ++j) {
            if (name[size_t(j)] != q[size_t(qi)]) continue;
            if (j == last + 1) {
                ++run;
                score += run * 10;
            } else {
                run = 1;
                score += 5;
                if (j == 0 || name[size_t(j - 1)] == ' ' || name[size_t(j - 1)] == '-') score += 15;
            }
            last = j;
            ++qi;
        }
        if (qi == int(q.size())) scored.push_back({&a, score - int(name.size())});
    }
    std::stable_sort(scored.begin(), scored.end(), [](auto &x, auto &y) { return x.second > y.second; });
    std::vector<const svc::AppEntry *> out;
    for (auto &s : scored) out.push_back(s.first);
    return out;
}
sk_sp<SkImageFilter> iconShadow(const Palette &P) {
    const uint8_t a = P.dark ? 115 : 60;
    return SkImageFilters::DropShadow(0.f, 1.5f, 2.f, 2.f, SkColorSetARGB(a, 0, 0, 0), nullptr);
}
}  // namespace

StartPanel::StartPanel(const Host &host, Gpu &gpu, std::function<std::string(const std::string &)> iconPath)
    : host_(host), gpu_(gpu), iconPath_(std::move(iconPath)), heroSheet_(host) {}

StartPanel::~StartPanel() {
    for (ms_handle t : {closeTimer_, tickTimer_, holdTimer_})
        if (t) host_.timerCancel(t);
    if (canvas_) {
        gpu_.forget(canvas_);
        host_.nodeDestroy(canvas_);
    }
}

std::string StartPanel::stash() const {
    std::ostringstream o;
    o << canvas_ << ' ' << (open_ ? 1 : 0);
    return o.str();
}
void StartPanel::adopt(std::string_view s) {
    std::istringstream in{std::string(s)};
    int wasOpen = 0;
    in >> canvas_ >> wasOpen;
    open_ = wasOpen != 0;
    placed_ = false;
    // Its reveal lives on in the core.
    adoptedOpen_ = open_;
}

// ---- state ---------------------------------------------------------------------------------

void StartPanel::rebuildList() {
    filtered_.clear();
    const auto cat = cfg_.catalog;
    if (!cat) return;
    const std::string q = trimmed(edit_.text);
    if (!q.empty()) {
        filtered_ = fuzzy(q, cat->apps);
    } else if (sortAz_) {
        for (const App &a : cat->apps) filtered_.push_back(&a);
    } else {
        // Most launched first, then the rest (AppManager::getFrequentApps).
        std::vector<const App *> counted, rest;
        for (const App &a : cat->apps) {
            auto it = cat->counts.find(a.id);
            (it != cat->counts.end() && it->second > 0 ? counted : rest).push_back(&a);
        }
        std::stable_sort(counted.begin(), counted.end(), [&](const App *x, const App *y) {
            const int a = cat->counts.at(x->id), b = cat->counts.at(y->id);
            return a != b ? a > b : lowered(x->name) < lowered(y->name);
        });
        filtered_ = counted;
        filtered_.insert(filtered_.end(), rest.begin(), rest.end());
    }
}

void StartPanel::rebuild() {
    rebuildList();
    selected_ = !trimmed(edit_.text).empty() && !filtered_.empty() ? 0 : -1;
    scroll_ = 0;
    closeMenu();
}

const StartPanel::App *StartPanel::appAt(const std::string &area, int i) const {
    const auto cat = cfg_.catalog;
    if (!cat || i < 0) return nullptr;
    if (area == "quick") return size_t(i) < cat->shown.size() && !cat->shown[size_t(i)].empty() ? cat->find(cat->shown[size_t(i)]) : nullptr;
    if (area == "top") return filtered_.empty() ? nullptr : filtered_[0];
    const int off = mode() == "search" ? 1 : 0;
    return size_t(i + off) < filtered_.size() ? filtered_[size_t(i + off)] : nullptr;
}

std::vector<StartPanel::Item> StartPanel::buildMenu(const App &a) const {
    std::vector<Item> items;
    items.push_back({"open", "new", "Open in a new workspace", "add_to_queue", false});
    for (const svc::AppAction &ac : a.actions) items.push_back({"action", ac.id, ac.name, "subdirectory_arrow_right", false});
    const auto cat = cfg_.catalog;
    const bool quick = started(a), full = startFull();
    bool docked = false;
    if (cat) {
        docked = std::find(cat->dock.begin(), cat->dock.end(), a.id) != cat->dock.end();
    }
    items.push_back(quick ? Item{"quick", a.id, "Unpin from start", "bookmark_remove", false}
                          : Item{"quick", a.id, full ? "Start is full" : "Pin to start", "bookmark_add", full});
    items.back().rule = true;
    items.push_back({"pin", a.id, docked ? "Unpin from bar" : "Pin to bar", docked ? "keep_off" : "keep", false});
    items.push_back({"details", a.id, "Details", "info", false, true});
    return items;
}

bool StartPanel::started(const App &a) const {
    if (pinnedNow_ == a.id) return pinnedNowOn_;
    const auto cat = cfg_.catalog;
    return cat && std::find(cat->quick.begin(), cat->quick.end(), a.id) != cat->quick.end();
}

bool StartPanel::startFull() const {
    const auto cat = cfg_.catalog;
    return !cat || std::find(cat->quick.begin(), cat->quick.end(), std::string()) == cat->quick.end();
}

// (The person's settings are written by the shell's side; the next catalog shows it.)
void StartPanel::togglePin(const App *a) {
    if (!a || !handler_) return;
    const bool on = started(*a);
    if (!on && startFull()) return;
    pinnedNow_ = a->id, pinnedNowOn_ = !on;
    handler_({"quick", a->id, on ? "remove" : "add"});
}

Box StartPanel::cellBox(const std::string &area, int i) const {
    if (area == "top") return {kPad, 12, kW - 2 * kPad, 64};
    if (area == "quick") {
        const float w = (kW - 2 * kPad - 2 * kPinGap) / 3, top = (kBodyH - 3 * kPinCell - 2 * kPinGap) / 2;
        return {kPad + float(i % 3) * (w + kPinGap), top + float(i / 3) * (kPinCell + kPinGap), w, kPinCell};
    }
    const Layout l = layout(host_.timeMs());
    const size_t r = size_t(std::max(0, i) / 3);
    const float w = (kW - 2 * kPad) / 3, y = r < l.rows.size() ? l.rows[r].y : 0;
    return {kPad + float(i % 3) * w, (mode() == "search" ? 72.f : 0.f) + y - scroll_, w, kGridCell};
}

void StartPanel::openMenu(const std::string &area, int index, bool byPointer) {
    const App *a = appAt(area, index);
    if (!a) return;
    menuArea_ = area, menuIndex_ = index, menuApp_ = a->id;
    menuItems_ = buildMenu(*a);
    menuScroll_ = 0;
    menuSel_ = byPointer ? -1 : 0;
    if (area == "grid") selected_ = index + (mode() == "search" ? 1 : 0);
    else if (area == "quick") pinnedSelected_ = index;
    else selected_ = 0;
    // At the pointer (by the keyboard: the app's icon), as far as the panel lets it.
    const Box c = cellBox(area, index);
    menuFromX_ = byPointer ? float(px_) - left() : c.cx(), menuFromY_ = byPointer ? float(py_) - topY() : c.y + 36;
    const float h = std::min(menuItemsH() + 2 * kMenuPad, kPanelH - 2 * kMenuGap);
    menuBox_ = {std::round(std::clamp(menuFromX_, kMenuGap, kW - kMenuW - kMenuGap)), std::round(std::clamp(menuFromY_, kMenuGap, kPanelH - h - kMenuGap)), kMenuW, h};
    ui_.snap("menu", 0.f);
    damageAll();
}

float StartPanel::menuItemsH() const {
    float h = 0;
    for (const Item &it : menuItems_) h += kItemH + (it.rule ? kRuleH : 0);
    return h;
}

void StartPanel::closeMenu() {
    if (menuArea_.empty()) return;
    menuArea_.clear();
    menuIndex_ = -1;
    damageAll();
}

void StartPanel::launch(const App *a, bool inNew) {
    if (!a || !handler_) return;
    handler_({"launch", a->id, inNew ? "new" : ""});
    close();
}

void StartPanel::launchSelected(bool inNew) {
    if (mode() == "pinned") launch(appAt("quick", pinnedSelected_), inNew);
    else launch(selected_ >= 0 && size_t(selected_) < filtered_.size() ? filtered_[size_t(selected_)] : nullptr, inNew);
}

void StartPanel::activateItem(const App &a, const Item &it) {
    if (it.disabled || !handler_) return;
    if (it.kind == "pin" || it.kind == "quick") {
        if (it.kind == "pin") handler_({"pin", a.id, ""});
        else togglePin(&a);
        closeMenu();
        return;
    }
    if (it.kind == "action") handler_({"action", a.id, it.id});
    else if (it.kind == "details") handler_({"details", a.id, ""});
    else handler_({"launch", a.id, it.id});
    close();
}

void StartPanel::moveSelection(int delta) {
    if (mode() == "pinned") {
        const int p = pinnedSelected_ + delta;
        if (p >= 0 && p < 9) pinnedSelected_ = p;
        selectionByPointer_ = false;
        return;
    }
    const int n = int(filtered_.size());
    if (n == 0) return;
    int next;
    if (mode() == "search") {
        if (selected_ <= 0) next = delta > 0 ? 1 : 0;
        else next = std::max(selected_ + delta, 0) < 1 ? 0 : selected_ + delta;
    } else {
        next = selected_ < 0 ? 0 : selected_ + delta;
    }
    selected_ = std::clamp(next, 0, n - 1);
    selectionByPointer_ = false;
    // Keep its row in view.
    const int off = mode() == "search" ? 1 : 0;
    if (selected_ >= off) {
        const Layout l = layout(host_.timeMs());
        const size_t r = size_t((selected_ - off) / 3);
        if (r < l.rows.size()) {
            if (l.rows[r].y - scroll_ < 0) scroll_ = l.rows[r].y - 12;
            else if (l.rows[r].y + l.rows[r].h - scroll_ > kBodyH) scroll_ = l.rows[r].y + l.rows[r].h - kBodyH + kPad;
        }
    } else {
        scroll_ = 0;
    }
}

bool StartPanel::handleEscape() {
    if (!menuArea_.empty()) return closeMenu(), true;
    if (!edit_.text.empty()) return edit_.clear(host_.timeMs()), rebuild(), true;
    if (allMode_) return allMode_ = false, rebuild(), true;
    return false;
}

void StartPanel::typeText(const std::string &t) {
    edit_.insert(t, host_.timeMs());
    allMode_ = false;
    rebuild();
}

// ---- opening, closing ---------------------------------------------------------------------

void StartPanel::open() {
    if (open_) return;
    open_ = true;
    fieldPresses_ = 0;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = 0;
    edit_.clear(host_.timeMs());
    allMode_ = false;
    pinnedSelected_ = 0;
    selectionByPointer_ = false;
    shift_ = Anim(0);
    topReveal_ = Anim(0);
    menuArea_.clear();
    pinnedNow_.clear();
    rebuild();
    ui_.reset();
    ui_.pointerMove(px_ - left(), py_ - topY());
    lastOver_.clear();
    if (!tickTimer_) tickTimer_ = host_.timerStart(500, true);
    place();
    // Painted once at its final size; the core grows the box out of its button.
    const hero::Launch l = launch_;
    launch_ = {};
    heroSheet_.open(canvas_, heroSpec(), l);
}

void StartPanel::close() {
    if (!open_) return;
    open_ = false;
    ui_.pointerLeave();
    const Motion &m = cfg_.theme.curve("standard");
    if (adoptedOpen_) {
        // Reloaded while open and not placed yet: take the core's reveal over, or drop it.
        adoptedOpen_ = false;
        if (!placed_) return dismiss();
        heroSheet_.adopt(canvas_, heroSpec());
    }
    heroSheet_.close();
    for (ms_handle *t : {&tickTimer_, &closeTimer_, &holdTimer_}) {
        if (*t) host_.timerCancel(*t);
        *t = 0;
    }
    // The node goes when the core says the box is shut (settled()); this is only the fallback.
    closeTimer_ = host_.timerStart(uint32_t(m.firmDuration + 600), false);
    damageAll();
}

void StartPanel::update(const StartConfig &cfg) {
    // The glue sends this on every timer and event (the caret's too): the same one changes nothing.
    if (placed_ && cfg == cfg_) return;
    const bool geom = cfg.movedFrom(cfg_);
    const bool newCat = cfg.catalog != cfg_.catalog;
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (themed && heroSheet_.live()) heroSheet_.setFill(heroSpec().fill);
    if (newCat) {
        pinnedNow_.clear();
        // Keep filtered_ pointing into the current cfg_.catalog even while closing (canvas_ is still
        // painting closing frames, and dropping the old catalog frees the AppEntry strings behind it).
        if (open_) {
            const int sel = selected_;
            const float at = scroll_;  // a pin set in the grid of all apps: it stays where it is
            rebuild();
            scroll_ = at;
            selected_ = sel < int(filtered_.size()) ? sel : selected_;
        } else if (canvas_) {
            rebuildList();
            if (selected_ >= int(filtered_.size())) selected_ = -1;
        } else {
            filtered_.clear();
        }
    }
    if (!open_) return;
    if (geom) placed_ = false;
    place();
}

void StartPanel::place() {
    if (!open_ && !canvas_) return;
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    if ((cfg_.sideRight >= 0 || cfg_.sideLeft >= 0) && cfg_.theme.islands && material_ == MS_MATERIAL_NONE) {
        material_ = MS_MATERIAL_DESKTOP;
    }
    if (!placed_) {
        host_.nodeSet(canvas_, Node().screen().rect(int32_t(left()), int32_t(topY()), int32_t(kW), int32_t(kPanelH)).z(cfg_.z).material(material_).rim(true).shadow(true).catchPointer(true).instant());
        texW_ = std::round(kW * float(cfg_.scale));
        texH_ = std::round(kPanelH * float(cfg_.scale));
        host_.canvasSize(canvas_, int32_t(texW_), int32_t(texH_), false);
        placed_ = true;
        if (adoptedOpen_) heroSheet_.adopt(canvas_, heroSpec()), adoptedOpen_ = false;
        else if (open_ && heroSheet_.live()) heroSheet_.replace(canvas_, heroSpec());
    }
    damageAll();
}

// The sheet's two ends for the core's hero (protocols/hero.cpp's drop): it hangs from the bar
// in the bar's own colour; a sidebar's popout is a card of its own.
float StartPanel::left() const {
    // Under the top bar: at its left end.
    return frame::sheetPlace(cfg_, kW, kPanelH, 1.f, kPanelH).x;
}

float StartPanel::topY() const {
    return frame::sheetPlace(cfg_, kW, kPanelH, 1.f, kPanelH).y;
}

hero::Spec StartPanel::heroSpec() const {
    // Detached, it paints its own island body (paint()): no tint under it.
    return frame::sheetSpec(cfg_, {int32_t(left()), int32_t(topY()), int32_t(kW), int32_t(kPanelH)}, 0.f, Rgba{0, 0, 0, 0});
}

ms_rect StartPanel::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(left()), int32_t(topY()), int32_t(kW), int32_t(kPanelH)};
}

void StartPanel::setGlass(uint32_t material) {
    if (!cfg_.theme.glass && cfg_.sideRight < 0 && cfg_.sideLeft < 0) material = MS_MATERIAL_NONE;
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

// The core's box landed (open) or shut (closing).
bool StartPanel::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (open_) {
        heroSheet_.landed();
        damageAll();
    } else {
        if (closeTimer_) host_.timerCancel(closeTimer_);
        closeTimer_ = 0;
        destroyNode();
    }
    return true;
}

void StartPanel::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    placed_ = false;
    filtered_.clear();
    heroSheet_.reset();
}

void StartPanel::dismiss() {
    open_ = false;
    for (ms_handle *t : {&tickTimer_, &closeTimer_, &holdTimer_}) {
        if (*t) host_.timerCancel(*t);
        *t = 0;
    }
    destroyNode();
}

void StartPanel::damageAll() {
    if (canvas_ && placed_) host_.canvasDamage(canvas_);
}

bool StartPanel::animating(uint64_t now) const {
    return shift_.moving(now) || topReveal_.moving(now) || ui_.moving();
}

bool StartPanel::timer(ms_handle t) {
    if (t && t == tickTimer_) {
        if (open_ && placed_) {
            // The caret: its box in texture px, a pixel round for the antialiasing.
            if (canvas_ && caretBox_.w > 0 && kW > 0) {
                const float s = texW_ / kW;
                const int x0 = int(std::floor(caretBox_.x * s)) - 1, y0 = int(std::floor(caretBox_.y * s)) - 1;
                const int x1 = int(std::ceil((caretBox_.x + caretBox_.w) * s)) + 1, y1 = int(std::ceil((caretBox_.y + caretBox_.h) * s)) + 1;
                host_.canvasDamage(canvas_, ms_rect{x0, y0, x1 - x0, y1 - y0});
            } else damageAll();
        }
        return true;
    }
    if (t && t == holdTimer_) {
        holdTimer_ = 0;
        if (open_) onEvent(ui_.hold());
        if (ui_.takeDirty()) damageAll();
        return true;
    }
    if (t && t == closeTimer_) {
        closeTimer_ = 0;
        if (!open_) destroyNode();
        return true;
    }
    return false;
}

// ---- layout ---------------------------------------------------------------------------------

StartPanel::Layout StartPanel::layout(uint64_t now) const {
    Layout l;
    const bool search = mode() == "search";
    l.headerH = mode() == "all" ? 28.f : 0.f;
    const int off = search ? 1 : 0;
    const int n = std::max(0, int(filtered_.size()) - off);
    const int rows = (n + 2) / 3;
    float y = 12 + l.headerH;
    for (int r = 0; r < rows; ++r) {
        l.rows.push_back({y, kGridCell, r * 3});
        y += kGridCell;
    }
    l.contentH = y + kPad;
    return l;
}

float StartPanel::scrollMax(uint64_t now) const { return std::max(0.f, layout(now).contentH - kBodyH); }

// ---- input --------------------------------------------------------------------------------

bool StartPanel::contains(double x, double y) const {
    return open_ && x >= left() && x < left() + kW && y >= topY() && y < topY() + kPanelH;
}

// The pointer moving over a cell moves the selection there (LauncherRow.pointerMoved).
void StartPanel::pointerSelects() {
    if (Ui::touchOnly()) {
        lastOver_.clear();
        return;
    }
    const std::string over = ui_.over();
    if (over == lastOver_ || !menuArea_.empty()) return;
    lastOver_ = over;
    if (over.rfind("pc:", 0) == 0 || over.rfind("pp:", 0) == 0) pinnedSelected_ = std::atoi(over.c_str() + 3), selectionByPointer_ = true;
    else if (over.rfind("gc:", 0) == 0 || over.rfind("gp:", 0) == 0) selected_ = std::atoi(over.c_str() + 3) + (mode() == "search" ? 1 : 0), selectionByPointer_ = true;
}

void StartPanel::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    ui_.pointerMove(x - left(), y - topY());
    pointerSelects();
    if (ui_.takeDirty()) damageAll();
}

bool StartPanel::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    const bool inside = contains(px_, py_);
    if (pressed) {
        if (!inside) {
            close();
            return false;
        }
        if (!menuArea_.empty() && !menuBox_.contains(float(px_ - left()), float(py_ - topY()))) {
            // Off the menu: it goes, and that is all a click does (a right click may be another app's).
            closeMenu();
            if (button != Ui::kRightButton) return true;
        }
        if (fieldBox_.contains(float(px_ - left()), float(py_ - topY()))) ++fieldPresses_;
        onEvent(ui_.press(button));
        if (holdTimer_) host_.timerCancel(holdTimer_), holdTimer_ = 0;
        if (ui_.holdPending()) holdTimer_ = host_.timerStart(kHoldMs, false);
    } else {
        if (holdTimer_) host_.timerCancel(holdTimer_), holdTimer_ = 0;
        onEvent(ui_.release(button));
    }
    if (ui_.takeDirty()) damageAll();
    return inside;
}

void StartPanel::onEvent(const Event &e) {
    if (!e || !open_) return;
    std::string rest;
    if (e.kind == Event::Hold) {
        // A long press opens an app's menu.
        if (e.under("pc:", &rest)) openMenu("quick", std::atoi(rest.c_str()));
        else if (e.under("gc:", &rest)) openMenu("grid", std::atoi(rest.c_str()));
        else if (e.is("top")) openMenu("top", 0);
        return;
    }
    if (e.kind != Event::Click) return;
    const bool right = e.button == Ui::kRightButton;
    if (e.under("pc:", &rest)) {
        const int i = std::atoi(rest.c_str());
        if (right) openMenu("quick", i);
        else launch(appAt("quick", i), false);
    } else if (e.under("gc:", &rest)) {
        const int i = std::atoi(rest.c_str());
        if (right) openMenu("grid", i);
        else launch(appAt("grid", i), false);
    } else if (e.is("top")) {
        if (right) openMenu("top", 0);
        else launch(appAt("top", 0), false);
    } else if (e.under("pp:", &rest) || e.under("gp:", &rest)) {
        if (!right) togglePin(appAt(e.under("pp:") ? "quick" : "grid", std::atoi(rest.c_str())));
    } else if (e.under("mi:", &rest)) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        const App *a = appAt(menuArea_, menuIndex_);
        if (a && i < menuItems_.size()) activateItem(*a, menuItems_[i]);
    } else if (e.is("all")) {
        closeMenu();
        edit_.clear(host_.timeMs());
        allMode_ = mode() != "all";
        rebuild();
    } else if (e.is("sort")) {
        sortAz_ = !sortAz_;
        rebuild();
    } else if (e.is("clear")) {
        edit_.clear(host_.timeMs());
        rebuild();
    } else if (e.is("lookup") && handler_) {
        handler_({"launch", "myshell-applications.desktop", ""});
        close();
    }
    damageAll();
}

bool StartPanel::axis(double dy, int32_t v120y, uint32_t source) {
    if (!open_ || !contains(px_, py_)) return false;
    const double d = kit::scrollDelta(dy, v120y, source);
    if (!menuArea_.empty()) {
        menuScroll_ = std::clamp(menuScroll_ + float(d), 0.f, std::max(0.f, menuItemsH() + 2 * kMenuPad - menuBox_.h));
        damageAll();
        return true;
    }
    if (mode() == "pinned") return true;
    scroll_ = std::clamp(scroll_ + float(d), 0.f, scrollMax(host_.timeMs()));
    damageAll();
    return true;
}

bool StartPanel::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    const bool shift = mods & MS_MOD_SHIFT;
    const uint64_t now = host_.timeMs();
    if (!menuArea_.empty() && (sym == kUp || sym == kDown || sym == kReturn || sym == kKpEnter)) {
        // The menu's own rows.
        const int n = int(menuItems_.size());
        if (sym == kUp || sym == kDown) {
            const int d = sym == kDown ? 1 : -1;
            menuSel_ = menuSel_ < 0 ? (d > 0 ? 0 : n - 1) : (menuSel_ + d + n) % n;
            float y = 0;
            for (int i = 0; i <= menuSel_; ++i) y += kItemH + (menuItems_[size_t(i)].rule ? kRuleH : 0);
            const float room = menuBox_.h - 2 * kMenuPad;
            menuScroll_ = std::clamp(menuScroll_, std::max(0.f, y - room), y - kItemH);
        } else if (const App *a = appAt(menuArea_, menuIndex_); a && menuSel_ >= 0 && menuSel_ < n) {
            const Item it = menuItems_[size_t(menuSel_)];
            activateItem(*a, it);
        }
        damageAll();
        return true;
    }
    if (!menuArea_.empty() && (sym == kLeft || sym == kRight)) return true;
    if (sym == kEscape) {
        if (!handleEscape()) close();
    } else if (sym == kReturn || sym == kKpEnter) {
        launchSelected(shift);
    } else if (sym == kDown) {
        moveSelection(3);
    } else if (sym == kUp) {
        moveSelection(-3);
    } else if ((sym == kLeft || sym == kRight) && edit_.text.empty()) {
        moveSelection(sym == kLeft ? -1 : 1);
    } else if (sym == kMenuKey) {
        if (mode() == "pinned") openMenu("quick", pinnedSelected_, false);
        else if (mode() == "search" && selected_ == 0) openMenu("top", 0, false);
        else if (selected_ >= (mode() == "search" ? 1 : 0)) openMenu("grid", selected_ - (mode() == "search" ? 1 : 0), false);
    } else {
        // The search field's own keys: text, BackSpace, Delete, the caret's moves.
        const std::string before = edit_.text;
        if (!edit_.key(sym, mods, now)) return true;  // taken, nothing: the panel owns the keyboard while it's up
        if (edit_.text != before) {
            if (!edit_.text.empty()) allMode_ = false;
            rebuild();
        }
    }
    damageAll();
    return true;
}

std::string StartPanel::layoutText() const {
    if (!open_) return "start shut";
    auto at = [](float x, float y, float w, float h) {
        return std::to_string(int(x)) + "," + std::to_string(int(y)) + " " + std::to_string(int(w)) + "x" + std::to_string(int(h));
    };
    std::string o = "start " + at(left(), topY(), kW, kPanelH) + " " + mode();
    if (!menuArea_.empty()) o += " menu " + menuApp_ + " " + at(left() + menuBox_.x, topY() + menuBox_.y, menuBox_.w, menuBox_.h);
    if (const auto cat = cfg_.catalog) {
        static const char *const kinds[] = {"empty", "pinned", "frequent", "new"};
        for (int i = 0; i < int(cat->shown.size()) && i < int(cat->shownKind.size()); ++i) {
            const Box b = cellBox("quick", i);
            o += "\nplace " + std::to_string(i) + " " + kinds[int(cat->shownKind[size_t(i)])] + " " + (cat->shown[size_t(i)].empty() ? "-" : cat->shown[size_t(i)]) + " " + at(left() + b.x, topY() + b.y, b.w, b.h);
        }
    }
    return o;
}

// ---- icons --------------------------------------------------------------------------------

sk_sp<SkImage> StartPanel::icon(const App &a) {
    const std::string key = a.key();
    auto it = icons_.find(key);
    if (it != icons_.end()) return it->second;
    if (iconBudget_ <= 0) return nullptr;  // a few a frame; the paint asks again
    --iconBudget_;
    sk_sp<SkImage> img;
    const std::string path = iconPath_ ? iconPath_(key) : std::string();
    if (!path.empty()) {
        constexpr int kPx = 128;
        SkBitmap bm;
        bm.allocPixels(SkImageInfo::Make(kPx, kPx, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
        if (host_.iconRgba(path, kPx, static_cast<uint8_t *>(bm.getPixels()))) img = bm.asImage();
        else if (!iconFailed_) {
            iconFailed_ = true;
            host_.warn("start panel: the core could not rasterize " + path + " (a core older than icon_rgba, or an unreadable file; log in again after installing)");
        }
    } else if (!iconMissing_.count(key)) {
        iconMissing_.insert(key);
        host_.debug("start panel: no icon file for " + key);
    }
    icons_[key] = img;
    return img;
}

// ---- drawing ------------------------------------------------------------------------------

void StartPanel::drawMenu() {
    const bool open = !menuArea_.empty();
    if (!open && menuItems_.empty()) return;
    // As the desktop's menu: a box out of the point clicked, back into it.
    const float t = menuProgress(ui_, "menu", open), corner = menuCorner(ui_, 14);
    if (!open && t <= 0.002f) {
        menuItems_.clear();
        return;
    }
    const Palette &P = ui_.pal();
    const Box b = menuBox_;
    const auto motion = beginMenuMotion(ui_, b, corner, {menuFromX_, menuFromY_}, t, true, true);
    if (open) ui_.hit("menu", b, corner, kClick | kRightClick | kNoHover);  // nothing under it is clicked
    rect(ui_, b, corner, P.surfaceContainer, 1, P.outlineVariant);
    {
        Ui::Scope rows(ui_, {b.x, b.y + kMenuPad, b.w, b.h - 2 * kMenuPad}, 0, -menuScroll_, false);
        float y = b.y + kMenuPad;
        for (size_t i = 0; i < menuItems_.size(); ++i) {
            const Item &it = menuItems_[i];
            if (it.rule) fill(ui_, {b.x + 14, y + kRuleH / 2, b.w - 28, 1}, 0, P.outlineVariant), y += kRuleH;
            const Box r{b.x + kMenuPad, y, b.w - 2 * kMenuPad, kItemH};
            const float o = it.disabled ? disabledContent : 1.f;
            if (int(i) == menuSel_) fill(ui_, r, radiusSm, fade(P.colorOnSurface, P.dark ? 0.14f : 0.10f));
            Layer layer;
            layer.zoomHover = true;
            layer.enabled = open && !it.disabled;
            stateLayer(ui_, "mi:" + std::to_string(i), r, radiusSm, P.colorOnSurface, layer);
            glyph(ui_, it.icon, r.x + 20, r.cy(), 20, fade(P.colorOnSurfaceVariant, o));
            label(ui_, it.label, {r.x + 42, r.y, r.w - 52, r.h}, type::bodyMedium, fade(P.colorOnSurface, o));
            y += kItemH;
        }
    }
    endMenuMotion(ui_, motion);
}

// An app: of the nine places (`area` "quick") or of the grid of three under a search and in all apps.
void StartPanel::drawCell(const std::string &area, int idx, Box cb) {
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const bool grid = area == "grid";
    const App *a = appAt(area, idx);
    if (!a) {
        if (!grid) circle(ui_, cb.cx(), cb.cy(), 4, fade(P.colorOnSurface, 0.3f));
        return;
    }
    using Slot = svc::AppCatalog::Slot;
    const std::string id = (grid ? "gc:" : "pc:") + std::to_string(idx), pinId = (grid ? "gp:" : "pp:") + std::to_string(idx);
    const bool selected = grid ? selected_ == idx + (mode() == "search" ? 1 : 0) : pinnedSelected_ == idx && mode() == "pinned";
    const bool menuHere = !menuArea_.empty() && menuApp_ == a->id;
    const bool over = menuHere || (!Ui::touchOnly() && menuArea_.empty() && (ui_.over(id) || ui_.over(pinId)));
    const bool pinned = started(*a);
    const Slot kind = grid || !cfg_.catalog ? Slot::Pinned : cfg_.catalog->slotOf(a->id);
    const bool picked = kind == Slot::Auto || kind == Slot::New;
    const float R = std::min(cfg_.radius, radiusLg);
    if (!grid && !picked) fill(ui_, cb, R, P.surfaceContainerLow);  // the person's own stand on a tile
    // Hover uses the kit hover ripple; keyboard selection uses circular fill/cutout.
    const float washAlpha = P.dark ? 0.14f : 0.10f;
    hoverRipple(ui_, id + "#wash", cb, R, P.colorOnSurface, over, washAlpha);
    CenterFillSpec wash;
    wash.fade = true;
    wash.itemKey = a->id;
    centerFill(ui_, id + "#selwash", cb, !over && selected && !selectionByPointer_, fade(P.colorOnSurface, washAlpha), R, wash);
    Layer layer;
    layer.hoverVisible = false;
    layer.flags = kClick | kRightClick | kHold;
    stateLayer(ui_, id, cb, R, P.colorOnSurface, layer);
    const float iconSize = grid ? 44 : 56, iy = cb.y + (grid ? 7 : 10), ix = cb.cx() - iconSize / 2;
    if (sk_sp<SkImage> img = icon(*a)) {
        SkPaint ip;
        ip.setImageFilter(iconShadow(P));
        c->drawImageRect(img, SkRect::MakeXYWH(ix, iy, iconSize, iconSize), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &ip);
    } else {
        fill(ui_, {ix + iconSize * 0.15f, iy + iconSize * 0.15f, iconSize * 0.7f, iconSize * 0.7f}, iconSize * 0.2f, fade(P.colorOnSurfaceVariant, 0.18f));
        ui_.wake();  // its icon is a few frames away
    }
    if (picked) {
        // Its name on one line, and why it is here.
        const bool fresh = kind == Slot::New;
        label(ui_, a->name, {cb.x + 4, iy + iconSize + 3, cb.w - 8, 18}, Font{12, 400}, P.colorOnSurface, Align::Center);
        label(ui_, fresh ? "New" : "Frequent", {cb.x + 4, iy + iconSize + 20, cb.w - 8, 16}, Font{11, 600}, fresh ? P.primary : P.tertiary, Align::Center);
    } else {
        // Two lines at most, centred.
        const Font f{grid ? 11.f : 12.f, 400};
        lines(ui_, wrap(ui_, a->name, f, cb.w - 8, 2), cb.cx(), iy + iconSize + (grid ? 12 : 13), f.size * 0.9f + 1.5f, f, P.colorOnSurface, Align::Center);
    }
    // The pin: outlined to pin to start, filled in the accent once it is.
    const float show = ui_.ease(pinId + "#show", over || (grid && pinned) || (selected && !selectionByPointer_) ? 1.f : 0.f, "fade");
    const float on = ui_.ease(pinId + "#on:" + a->id, pinned ? 1.f : 0.f, "fade");
    if (show > 0.01f) {
        IconButtonSpec p;
        p.icon = "keep", p.size = kPinHit, p.iconSize = 16, p.fill = on;
        p.enabled = pinned || !startFull();
        p.iconColor = fade(mix(fade(P.colorOnSurfaceVariant, p.enabled ? 0.75f : 0.35f), P.primary, on), show);
        p.tip = pinned ? "Unpin from start" : p.enabled ? "Pin to start" : "Start is full";
        iconButton(ui_, pinId, cb.right() - kPinHit, cb.y, p);
    }
}

void StartPanel::drawPinned(float x0) {
    Ui::Scope body(ui_, {0, 0, kW, kBodyH}, x0, 0);
    for (int i = 0; i < 9; ++i) drawCell("quick", i, cellBox("quick", i));
}

void StartPanel::drawResults(float x0) {
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const std::string m = mode();
    const float bodyY = 0, cellW = kW - 2 * kPad;
    const float tr = ui_.shapeRadius(64);
    float topH = 0;
    Ui::Scope body(ui_, {0, bodyY, kW, kBodyH}, x0, 0);
    // The top hit: Enter's app, with its own menu under it.
    const float reveal = std::clamp(topReveal_.at(ui_.now()), 0.f, 1.f);
    if (m == "search" && !filtered_.empty()) {
        const App &a = *filtered_[0];
        topH = (64 + 8) * reveal;
        const Box b{kPad, bodyY + 12, cellW, 64};
        fill(ui_, b, tr, fade(P.windowBar, reveal));
        if (selected_ == 0) stroke(ui_, b, tr, 1.5f, fade(alpha(P.primary, 0.6f), reveal));
        Layer layer;
        layer.flags = kClick | kRightClick | kHold;
        stateLayer(ui_, "top", b, tr, fade(P.colorOnSurface, reveal), layer);
        if (sk_sp<SkImage> img = icon(a)) {
            SkPaint ip;
            ip.setImageFilter(iconShadow(P));
            if (reveal < 0.999f) ip.setAlphaf(reveal);
            c->drawImageRect(img, SkRect::MakeXYWH(b.x + 10, b.y + 10, 44, 44), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &ip);
        }
        const float tx = b.x + 10 + 44 + 12, tw = cellW - 10 - 44 - 12 - 14 - 20 - 12;
        const Font nameF{15, 500}, hintF{11, 400};
        const float l1 = lineHeight(ui_, nameF), l2 = lineHeight(ui_, hintF), top = b.y + (64 - l1 - 2 - l2) / 2;
        label(ui_, a.name, {tx, top, tw, l1}, nameF, fade(P.colorOnSurface, reveal));
        label(ui_, "Shift+Enter: a new workspace", {tx, top + l1 + 2, tw, l2}, hintF, fade(P.colorOnSurfaceVariant, reveal));
        glyph(ui_, "keyboard_return", b.right() - 14 - 10, b.cy(), 20, fade(P.colorOnSurfaceVariant, reveal));
    }
    // The grid under it (a ListView of rows).
    const Layout l = layout(ui_.now());
    scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, l.contentH - kBodyH));
    const float listTop = bodyY + topH;
    {
        Ui::Scope list(ui_, {0, listTop, kW, bodyY + kBodyH - listTop}, 0, -scroll_);
        if (m == "all") {
            const float hy = listTop + 12;
            label(ui_, "All apps · " + std::to_string(filtered_.size()), {kPad + 4, hy, 200, 28}, type::labelMedium, P.colorOnSurfaceVariant);
            // The sort button: a text SwapButton, A-Z / Frequent.
            SwapSpec sort;
            sort.tonal = false;
            sort.texts = {"A–Z", "Frequent"};
            sort.forward = sortAz_;
            sort.icon = "swap_vert";
            sort.text = sortAz_ ? "A–Z" : "Frequent";
            swapButton(ui_, "sort", kW - kPad - swapWidth(ui_, sort), hy - 2, sort);
        }
        for (const Row &row : l.rows) {
            const float y = listTop + row.y;
            if (y + row.h < listTop + scroll_ || y > bodyY + kBodyH + scroll_) continue;
            for (int i = row.first; i < row.first + 3; ++i) drawCell("grid", i, {kPad + float(i % 3) * cellW / 3, y, cellW / 3, kGridCell});
        }
    }
    // Nothing found.
    if (m == "search" && filtered_.empty()) {
        const float cx = kW / 2, cy = bodyY + kBodyH / 2;
        glyph(ui_, "search_off", cx, cy - 30, 40, P.colorOnSurfaceVariant);
        text(ui_, "No apps match “" + edit_.text + "”", cx, cy + 10, type::titleSmall, P.colorOnSurface, Align::Center);
        PillSpec look;
        look.variant = PillVariant::Outlined;
        look.icon = "travel_explore";
        look.text = "Look for it in Applications";
        pillButton(ui_, "lookup", cx - pillWidth(ui_, look) / 2, cy + 28, look);
    }
}

void StartPanel::drawFooter() {
    const Palette &P = ui_.pal();
    const float y0 = kBodyH;
    const bool isSidebar = (cfg_.sideRight >= 0 || cfg_.sideLeft >= 0) && cfg_.theme.islands;
    if (isSidebar) {
        SkRRect footerRR;
        const float R = cfg_.radius;
        const SkVector radii[4] = {{0, 0}, {0, 0}, {R, R}, {R, R}};
        footerRR.setRectRadii(SkRect::MakeXYWH(0, y0, kW, kFooterH), radii);
        SkPaint fp;
        fp.setAntiAlias(true);
        const float shelfOpacity = cfg_.theme.sheetOpacity >= 0 ? cfg_.theme.sheetOpacity : 0.6f;
        const Rgba shelfFill = alpha(cfg_.theme.windowShelf(), shelfOpacity);
        fp.setColor4f(sk(shelfFill));
        ui_.canvas()->drawRRect(footerRR, fp);
    }
    fill(ui_, {0, y0, kW, 1}, 0, isSidebar ? alpha(P.outlineVariant, 0.35f) : alpha(P.outlineVariant, 0.7f));
    // The all-apps button: a SwapButton naming where it goes.
    SwapSpec all;
    all.texts = {kAllTexts[0], kAllTexts[1]};
    all.forward = mode() != "pinned";
    all.icon = mode() == "all" ? "arrow_back" : "apps";
    all.text = mode() == "all" ? "Pinned" : "All apps";
    const float bw = swapWidth(ui_, all);
    swapButton(ui_, "all", kW - 12 - bw, y0 + (kFooterH - 32) / 2, all);
    // The search field: a hint until typed into.
    const bool typed = !edit_.text.empty();
    const Box f{8, y0 + (kFooterH - 36) / 2, kW - 8 - 12 - 8 - bw, 36};
    fieldBox_ = f;
    const Rgba searchBg = typed ? P.surfaceContainerLow : (isSidebar ? alpha(P.surfaceContainerHigh, 0.35f) : transparent());
    const float borderW = typed ? 2.f : (isSidebar ? 1.f : 0.f);
    const Rgba borderCol = typed ? P.primary : (isSidebar ? alpha(P.outlineVariant, 0.35f) : P.primary);
    rect(ui_, f, ui_.shapeRadius(36), searchBg, borderW, borderCol);
    glyph(ui_, typed ? "search" : "keyboard", f.x + 10 + 9.5f, f.cy(), 19, typed ? P.primary : P.colorOnSurfaceVariant);
    const float tx = f.x + 10 + 19 + 8, right = f.right() - 6 - (typed ? 26 + 8 : 0);
    const Font tf{13, 400};
    const float base = midBaseline(ui_, tf, f.y, f.h);
    SkCanvas *c = ui_.canvas();
    c->save();
    c->clipRect(SkRect::MakeLTRB(tx - 1, f.y, right, f.bottom()));
    const float caretX = textWidth(ui_, edit_.text.substr(0, std::min(edit_.cursor, edit_.text.size())), tf);
    const float shift = std::max(0.f, caretX - (right - tx) + 2);
    if (!typed) text(ui_, "Type to search", tx, base, tf, P.colorOnSurfaceVariant);
    else {
        if (edit_.all) fill(ui_, {tx - shift, f.cy() - 9, textWidth(ui_, edit_.text, tf), 18}, 2, fade(P.primary, 0.3f));
        text(ui_, edit_.text, tx - shift, base, tf, P.colorOnSurface);
    }
    // The caret blinks from the last edit; the tick repaints its box alone.
    caretBox_ = {tx + caretX - shift, f.cy() - 8, 1, 16};
    if (((ui_.now() - edit_.edited) / 500) % 2 == 0) fill(ui_, caretBox_, 0, P.colorOnSurface);
    c->restore();
    if (typed) {
        const Box cb{f.right() - 6 - 26, f.cy() - 13, 26, 26};
        stateLayer(ui_, "clear", cb, 13, P.colorOnSurface);
        glyph(ui_, "cancel", cb.cx(), cb.cy(), 17, P.colorOnSurfaceVariant);
    }
}

void StartPanel::draw() {
    const Theme &th = cfg_.theme;
    const uint64_t now = ui_.now();
    // The whole sheet at its final size, nothing under it: the compositor
    // fills the box with the card's colour and cuts this to the box (square
    // at the bar, rounded below, the fillets) as it grows.
    SkCanvas *c = ui_.canvas();
    const bool isSidebar = (cfg_.sideRight >= 0 || cfg_.sideLeft >= 0) && th.islands;
    const float R = cfg_.radius;
    const float y0 = kBodyH;
    static_assert(kW == kLauncherFrameW && kPanelH == kLauncherFrameH, "frame_style.hpp: the launcher's size");
    // A bar style's backdrop under the content (frame_style.hpp), over the compositor's card fill.
    if (drawStyledFrame(c, FrameKind::Launcher, SkRect::MakeWH(kW, kPanelH))) {
    } else if (isSidebar) {
        const Palette &P = ui_.pal();
        const float cardAlpha = hero::cardAlpha(th);
        SkRRect bodyRR;
        const SkVector bodyRadii[4] = {{R, R}, {R, R}, {0, 0}, {0, 0}};
        bodyRR.setRectRadii(SkRect::MakeXYWH(0, 0, kW, y0), bodyRadii);
        SkPaint bodyPaint;
        bodyPaint.setAntiAlias(true);
        bodyPaint.setColor4f(sk(fade(P.windowCard, cardAlpha)));
        c->drawRRect(bodyRR, bodyPaint);
    }
    // Pinned and the results swipe past each other.
    const std::string m = mode();
    shift_.set(m == "pinned" ? 0.f : 1.f, th.curve("standard"), true, now);
    topReveal_.set(m == "search" && !filtered_.empty() ? 1.f : 0.f, th.curve("standard"), true, now);
    const float shift = clamp01(shift_.at(now));
    if (shift < 0.999f) drawPinned(-shift * kW);
    if (shift > 0.001f) drawResults((1 - shift) * kW);
    drawFooter();
    drawMenu();
}

void StartPanel::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    iconBudget_ = 6;
    SkCanvas *c = painting.canvas();
    const uint64_t now = host_.timeMs();
    const float s = float(t.width) / kW;
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i) clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    ui_.begin(c, gpu_, cfg_.theme, now, cfg_.radius, kW, kPanelH);
    draw();
    ui_.end();
    c->restore();
    painting.done();
    // On its way (a wash, a swipe, a menu): the next frame again. The grow is the core's.
    if (animating(now)) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
