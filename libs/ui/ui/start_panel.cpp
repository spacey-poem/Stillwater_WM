#include "ui/start_panel.hpp"
#include "ui/frame_style.hpp"
#include "ui/hero.hpp"

#include "ui/draw_util.hpp"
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
constexpr float kW = 400, kTabsH = 44, kPad = 16, kFooterH = 56, kPinCell = 104, kGridCell = 88;
constexpr float kLauncherH = 2 * kPad + 3 * kPinCell + kFooterH;  // LauncherMenu.minHeight: 400
constexpr float kPanelH = kTabsH + kLauncherH;                    // StartPanel.wantedHeight: 444
constexpr float kBodyH = kLauncherH - kFooterH;                   // the pane above the footer: 344
constexpr float kItemH = 38;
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
// The fillet that rounds the inside corner where the tab meets the card:
// a `r` square at (x, y) with a quarter circle cut out of it, centred on (cx, cy).
void fillet(SkCanvas *c, float x, float y, float r, float cx, float cy, const SkPaint &p) {
    c->save();
    c->clipPath(SkPath::Circle(cx, cy, r), SkClipOp::kDifference, true);
    c->drawRect(SkRect::MakeXYWH(x, y, r, r), p);
    c->restore();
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
    items.push_back(cfg_.openHere ? Item{"open", "here", "Open on this workspace", "open_in_new", false}
                                  : Item{"open", "new", "Open in a new workspace", "add_to_queue", false});
    for (const svc::AppAction &ac : a.actions) items.push_back({"action", ac.id, ac.name, "subdirectory_arrow_right", false});
    const auto cat = cfg_.catalog;
    bool quick = false, docked = false, full = true;
    if (cat) {
        quick = std::find(cat->quick.begin(), cat->quick.end(), a.id) != cat->quick.end();
        full = std::find(cat->quick.begin(), cat->quick.end(), std::string()) == cat->quick.end();
        docked = std::find(cat->dock.begin(), cat->dock.end(), a.id) != cat->dock.end();
    }
    items.push_back(quick ? Item{"quick", a.id, "Remove from pinned", "bookmark_remove", false}
                          : Item{"quick", a.id, full ? "Pinned apps are full" : "Add to pinned", "bookmark_add", full});
    items.push_back({"pin", a.id, docked ? "Unpin from dock" : "Pin to dock", docked ? "keep_off" : "keep", false});
    items.push_back({"details", a.id, "Details", "info", false});
    return items;
}

void StartPanel::openMenu(const std::string &area, int index) {
    if (menuArea_ == area && menuIndex_ == index) {
        closeMenu();
        return;
    }
    const App *a = appAt(area, index);
    if (!a) return;
    menuArea_ = area, menuIndex_ = index;
    menuItems_ = buildMenu(*a);
    lastItems_ = menuItems_;
    shownColumn_ = index % 3;
    if (area == "grid") selected_ = index + (mode() == "search" ? 1 : 0);
    else if (area == "quick") pinnedSelected_ = index;
    else selected_ = 0;
    menuCard_.set(1, cfg_.theme.curve("emphasized"), true, host_.timeMs());
    damageAll();
}

void StartPanel::closeMenu() {
    if (menuArea_.empty()) return;
    menuArea_.clear();
    menuIndex_ = -1;
    menuCard_.set(0, cfg_.theme.curve("emphasized"), true, host_.timeMs());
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
    if (it.kind == "pin") {
        handler_({"pin", a.id, ""});
        // The label flips at once (the shell's file follows within a poll).
        for (Item &m : menuItems_)
            if (m.kind == "pin") m.label = m.label == "Pin to dock" ? "Unpin from dock" : "Pin to dock", m.icon = m.icon == "keep" ? "keep_off" : "keep";
        lastItems_ = menuItems_;
        damageAll();
        return;
    }
    if (it.kind == "quick") {
        const bool removing = it.label == "Remove from pinned";
        handler_({"quick", a.id, removing ? "remove" : "add"});
        if (removing && menuArea_ == "quick") closeMenu();
        else
            for (Item &m : menuItems_)
                if (m.kind == "quick") m.label = removing ? "Add to pinned" : "Remove from pinned", m.icon = removing ? "bookmark_add" : "bookmark_remove";
        lastItems_ = menuItems_;
        damageAll();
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
    pinScroll_ = 0;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = 0;
    edit_.clear(host_.timeMs());
    allMode_ = false;
    pinnedSelected_ = 0;
    selectionByPointer_ = false;
    tab_ = "apps";
    dock_.setTarget("", "");
    tabShift_ = Anim(0);
    shift_ = Anim(0);
    topReveal_ = Anim(0);
    menuCard_ = Anim(0);
    menuArea_.clear();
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

void StartPanel::showTab(const std::string &tab) {
    if (tab == "dock" && dock_.empty()) return;
    if (tab_ == tab) return;
    tab_ = tab;
    dock_.escape();
    closeMenu();
    tabShift_.set(tab == "dock" ? 1.f : 0.f, cfg_.theme.curve("standard"), true, host_.timeMs());
    damageAll();
}

void StartPanel::openDock(const std::string &kind, const std::string &id) {
    const bool wasOpen = open_;
    // The same icon again: back to Apps (DockMenu: isDockTarget).
    if (wasOpen && tab_ == "dock" && dock_.kind() == kind && dock_.id() == id) {
        showTab("apps");
        return;
    }
    if (!wasOpen) open();
    dock_.setTarget(kind, id);
    closeMenu();
    if (wasOpen) {
        tab_ = "dock";
        tabShift_.set(1, cfg_.theme.curve("standard"), true, host_.timeMs());
    } else {
        tab_ = "dock";
        tabShift_ = Anim(1);
    }
    damageAll();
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
        // Keep filtered_ pointing into the current cfg_.catalog even while closing (canvas_ is still
        // painting closing frames, and dropping the old catalog frees the AppEntry strings behind it).
        if (open_) {
            const int sel = selected_;
            rebuild();
            selected_ = sel < int(filtered_.size()) ? sel : selected_;
        } else if (canvas_) {
            rebuildList();
            if (selected_ >= int(filtered_.size())) selected_ = -1;
        } else {
            filtered_.clear();
        }
    }
    if (!open_) return;
    if (tab_ == "dock") {
        // The icon went away (the window closed, the pin was removed): back to Apps.
        if (dock_.info(dockConfig()).gone) {
            dock_.setTarget("", "");
            showTab("apps");
        }
    }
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
    return shift_.moving(now) || topReveal_.moving(now) || menuCard_.moving(now) || tabShift_.moving(now) || ui_.moving();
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
    const float card = std::clamp(menuCard_.at(now), 0.f, 1.f);
    for (int r = 0; r < rows; ++r) {
        Row row;
        row.y = y, row.first = r * 3;
        const bool hasMenu = menuArea_ == "grid" && menuIndex_ / 3 == r;
        // A row that had a menu keeps its card while it folds.
        row.card = (hasMenu ? card : 0) * float(menuItems_.size() * kItemH + 12);
        row.h = kGridCell + row.card + 8 * std::min(1.f, row.card / 24);
        l.rows.push_back(row);
        y += row.h;
    }
    l.contentH = y + kPad;
    return l;
}

float StartPanel::scrollMax(uint64_t now) const { return std::max(0.f, layout(now).contentH - kBodyH); }

// The pinned grid: three rows at their card heights, centred when they fit (drawPinned).
float StartPanel::pinnedMax() const {
    const float card = std::clamp(menuCard_.at(host_.timeMs()), 0.f, 1.f);
    float h = 0;
    for (int r = 0; r < 3; ++r) {
        const bool hasMenu = menuArea_ == "quick" && menuIndex_ / 3 == r;
        h += kPinCell + (hasMenu ? card : 0) * float(menuItems_.size() * kItemH + 12) + 8 * std::min(1.f, (hasMenu ? card : 0) * float(menuItems_.size() * kItemH + 12) / 24);
    }
    const float top = std::max(kPad, (kBodyH - h) / 2);
    return std::max(0.f, top + h + kPad - kBodyH);
}

// ---- input --------------------------------------------------------------------------------

bool StartPanel::contains(double x, double y) const {
    return open_ && x >= left() && x < left() + kW && y >= topY() && y < topY() + kPanelH;
}

// The pointer moving over a cell moves the selection there (LauncherRow.pointerMoved).
void StartPanel::pointerSelects() {
    const std::string over = ui_.over();
    if (over == lastOver_) return;
    lastOver_ = over;
    if (over.rfind("pc:", 0) == 0) pinnedSelected_ = std::atoi(over.c_str() + 3), selectionByPointer_ = true;
    else if (over.rfind("gc:", 0) == 0) selected_ = std::atoi(over.c_str() + 3) + (mode() == "search" ? 1 : 0), selectionByPointer_ = true;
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
    if (e.under("tab:") || e.under("dk:")) return dockClick(e);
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
    } else if (e.under("mi:", &rest) || e.under("tm:", &rest)) {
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
    if (tab_ == "dock") {
        dock_.scroll(float(d));
        damageAll();
        return true;
    }
    if (mode() == "pinned") {
        pinScroll_ = std::clamp(pinScroll_ + float(d), 0.f, pinnedMax());
        damageAll();
        return true;
    }
    scroll_ = std::clamp(scroll_ + float(d), 0.f, scrollMax(host_.timeMs()));
    damageAll();
    return true;
}

bool StartPanel::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    const bool shift = mods & MS_MOD_SHIFT;
    const uint64_t now = host_.timeMs();
    if (tab_ == "dock") {
        // Esc peels a layer: Force stop's question, then the tab back to Apps.
        if (sym == kEscape) {
            if (!dock_.escape()) showTab("apps");
        }
        damageAll();
        return true;
    }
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
        if (mode() == "pinned") openMenu("quick", pinnedSelected_);
        else if (mode() == "search" && selected_ == 0) openMenu("top", 0);
        else if (selected_ >= (mode() == "search" ? 1 : 0)) openMenu("grid", selected_ - (mode() == "search" ? 1 : 0));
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

// ---- icons --------------------------------------------------------------------------------

sk_sp<SkImage> StartPanel::icon(const App &a) { return iconByKey(a.key()); }

sk_sp<SkImage> StartPanel::iconByKey(const std::string &key) {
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

void StartPanel::drawMenuItems(const std::string &prefix, const std::vector<Item> &items, float x, float y, float w, float openness) {
    const Palette &P = ui_.pal();
    for (size_t i = 0; i < items.size(); ++i) {
        const Item &it = items[i];
        const Box b{x + 6, y + 6 + float(i) * kItemH, w - 12, kItemH};
        const float o = openness * (it.disabled ? disabledContent : 1.f);
        Layer layer;
        layer.zoomHover = true;
        layer.enabled = !it.disabled;
        stateLayer(ui_, prefix + std::to_string(i), b, radiusSm, fade(P.colorOnSurface, openness), layer);
        glyph(ui_, it.icon, b.x + 10 + 10, b.cy(), 20, fade(P.colorOnSurfaceVariant, o));
        label(ui_, it.label, {b.x + 10 + 20 + 12, b.y, b.w - 42 - 10, b.h}, type::bodyMedium, fade(P.colorOnSurface, o));
    }
}

void StartPanel::drawRow(const std::string &area, int firstIndex, float x, float y, float w, float cellH, float iconSize, const Row &row) {
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const float cellW = w / 3, tabR = std::min(cfg_.radius, radiusLg);
    const bool grid = area == "grid";
    const int off = grid && mode() == "search" ? 1 : 0;
    const int menuCol = menuArea_ == area && menuIndex_ >= 0 && menuIndex_ / 3 == firstIndex / 3 ? menuIndex_ % 3 : -1;
    const float openness = std::min(1.f, row.card / 24);
    const sk_sp<SkImageFilter> shadow = iconShadow(P);
    // The tab around the cell with the menu, its fillets, and the card under the row.
    if ((menuCol >= 0 || (row.card > 0.5f && shownColumn_ >= 0)) && openness > 0) {
        const int col = menuCol >= 0 ? menuCol : shownColumn_;
        SkPaint p;
        p.setAntiAlias(true);
        p.setColor4f(sk(fade(P.surfaceContainerLow, openness)));
        const float tx = x + float(col) * cellW;
        const SkVector radii[4] = {{tabR, tabR}, {tabR, tabR}, {0, 0}, {0, 0}};
        SkRRect rr;
        rr.setRectRadii(SkRect::MakeXYWH(tx, y, cellW, cellH + 1), radii);
        c->drawRRect(rr, p);
        if (col > 0) fillet(c, tx - tabR, y + cellH - tabR, tabR, tx - tabR, y + cellH - tabR, p);
        if (col < 2) fillet(c, tx + cellW, y + cellH - tabR, tabR, tx + cellW + tabR, y + cellH - tabR, p);
        const float l = col == 0 ? 0.f : tabR, r = col == 2 ? 0.f : tabR;
        const SkVector cr[4] = {{l, l}, {r, r}, {tabR, tabR}, {tabR, tabR}};
        SkRRect card;
        card.setRectRadii(SkRect::MakeXYWH(x, y + cellH, w, row.card), cr);
        c->save();
        c->clipRRect(card, true);
        c->drawRRect(card, p);
        {
            Ui::Scope inCard(ui_, {x, y + cellH, w, row.card}, 0, 0, false);
            drawMenuItems("mi:", menuCol >= 0 ? menuItems_ : lastItems_, x, y + cellH, w, openness);
        }
        c->restore();
    }
    // The cells.
    for (int col = 0; col < 3; ++col) {
        const int idx = firstIndex + col;
        const App *a = appAt(grid ? "grid" : "quick", idx);
        const Box cb{x + float(col) * cellW, y, cellW, cellH};
        if (!a) {
            if (!grid) circle(ui_, cb.cx(), cb.cy(), 4, fade(P.colorOnSurface, 0.3f));
            continue;
        }
        const std::string id = std::string(grid ? "gc:" : "pc:") + std::to_string(idx);
        const bool selected = grid ? selected_ == idx + off : pinnedSelected_ == idx && mode() == "pinned";
        const bool menuHere = col == menuCol;
        // Hover uses the kit hover ripple; keyboard selection uses circular fill/cutout.
        const float washAlpha = P.dark ? 0.14f : 0.10f;
        hoverRipple(ui_, id + "#wash", cb, tabR, P.colorOnSurface, !menuHere && ui_.over(id), washAlpha);
        CenterFillSpec wash;
        wash.fade = true;
        wash.itemKey = a->id;
        centerFill(ui_, id + "#selwash", cb, !menuHere && selected && !selectionByPointer_, fade(P.colorOnSurface, washAlpha), tabR, wash);
        Layer layer;
        layer.hoverVisible = false;
        layer.flags = kClick | kRightClick | kHold;
        stateLayer(ui_, id, cb, tabR, P.colorOnSurface, layer);
        // A slot the launcher filled itself: a tint and an outline, secondary for the most
        // launched, tertiary (with a dot) for a new install. The person's own pins stay plain.
        if (!grid && cfg_.catalog) {
            const auto kind = cfg_.catalog->slotOf(a->id);
            if (kind == svc::AppCatalog::Slot::Auto || kind == svc::AppCatalog::Slot::New) {
                const bool fresh = kind == svc::AppCatalog::Slot::New;
                const Box rb{cb.x + 3, cb.y + 3, cb.w - 6, cb.h - 6};
                fill(ui_, rb, tabR - 3, fade(fresh ? P.tertiaryContainer : P.secondaryContainer, P.dark ? 0.35f : 0.45f));
                stroke(ui_, rb, tabR - 3, 1.5f, fade(fresh ? P.tertiary : P.secondary, 0.7f));
                if (fresh) circle(ui_, rb.x + rb.w - 9, rb.y + 9, 3.5f, P.tertiary);
            }
        }
        const float iy = y + 7, ix = cb.cx() - iconSize / 2;
        if (sk_sp<SkImage> img = icon(*a)) {
            SkPaint ip;
            ip.setImageFilter(shadow);
            c->drawImageRect(img, SkRect::MakeXYWH(ix, iy, iconSize, iconSize), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &ip);
        } else {
            fill(ui_, {ix + iconSize * 0.15f, iy + iconSize * 0.15f, iconSize * 0.7f, iconSize * 0.7f}, iconSize * 0.2f,
                 fade(P.colorOnSurfaceVariant, 0.18f));
            ui_.wake();  // its icon is a few frames away
        }
        // The label: two lines at most, centred.
        const Font f{11, menuHere ? 600 : 400};
        const auto ls = wrap(ui_, a->name, f, cellW - 6, 2);
        lines(ui_, ls, cb.cx(), iy + iconSize + 3 + 9, 11 * 0.9f + 1.5f, f, P.colorOnSurface, Align::Center);
    }
}

void StartPanel::drawPinned(float x0) {
    const float card = std::clamp(menuCard_.at(ui_.now()), 0.f, 1.f);
    float h = 0;
    std::vector<Row> rows(3);
    for (int r = 0; r < 3; ++r) {
        Row &row = rows[size_t(r)];
        const bool hasMenu = menuArea_ == "quick" && menuIndex_ / 3 == r;
        row.card = (hasMenu ? card : 0) * float(menuItems_.size() * kItemH + 12);
        row.h = kPinCell + row.card + 8 * std::min(1.f, row.card / 24);
        row.first = r * 3;
        h += row.h;
    }
    const float top = std::max(kPad, (kBodyH - h) / 2);
    pinScroll_ = std::clamp(pinScroll_, 0.f, std::max(0.f, top + h + kPad - kBodyH));
    float y = kTabsH + top;
    Ui::Scope body(ui_, {0, kTabsH, kW, kBodyH}, x0, -pinScroll_);
    for (int r = 0; r < 3; ++r) {
        drawRow("quick", r * 3, kPad, y, kW - 2 * kPad, kPinCell, 56, rows[size_t(r)]);
        y += rows[size_t(r)].h;
    }
}

void StartPanel::drawResults(float x0) {
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const std::string m = mode();
    const float bodyY = kTabsH, cellW = kW - 2 * kPad;
    const float card = std::clamp(menuCard_.at(ui_.now()), 0.f, 1.f), tr = ui_.shapeRadius(64);
    float topH = 0;
    Ui::Scope body(ui_, {0, bodyY, kW, kBodyH}, x0, 0);
    // The top hit: Enter's app, with its own menu under it.
    const float reveal = std::clamp(topReveal_.at(ui_.now()), 0.f, 1.f);
    if (m == "search" && !filtered_.empty()) {
        const App &a = *filtered_[0];
        const bool menuOpen = menuArea_ == "top";
        const float menuH = menuOpen ? card * float(menuItems_.size() * kItemH + 12) : 0.f;
        topH = (64 + menuH + 8) * reveal;
        const Box b{kPad, bodyY + 12, cellW, 64};
        SkPaint p;
        p.setAntiAlias(true);
        p.setColor4f(sk(fade(menuOpen ? P.surfaceContainerLow : P.windowBar, reveal)));
        const float br = menuOpen ? 0.f : tr;
        const SkVector radii[4] = {{tr, tr}, {tr, tr}, {br, br}, {br, br}};
        SkRRect rr;
        rr.setRectRadii(b.sk(), radii);
        c->drawRRect(rr, p);
        if (selected_ == 0 && !menuOpen) stroke(ui_, b, tr, 1.5f, fade(alpha(P.primary, 0.6f), reveal));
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
        if (menuH > 1) {
            const SkVector cr[4] = {{0, 0}, {0, 0}, {tr, tr}, {tr, tr}};
            SkRRect mr;
            mr.setRectRadii(SkRect::MakeXYWH(b.x, b.bottom(), cellW, menuH), cr);
            SkPaint mp;
            mp.setAntiAlias(true);
            mp.setColor4f(sk(P.surfaceContainerLow));
            c->save();
            c->clipRRect(mr, true);
            c->drawRRect(mr, mp);
            {
                Ui::Scope inCard(ui_, {b.x, b.bottom(), cellW, menuH}, 0, 0, false);
                drawMenuItems("tm:", menuItems_, b.x, b.bottom(), cellW, 1);
            }
            c->restore();
        }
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
            drawRow("grid", row.first, kPad, y, cellW, kGridCell, 44, row);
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
    const float y0 = kTabsH + kBodyH;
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

void StartPanel::drawTabs() {
    const Palette &P = ui_.pal();
    struct T { const char *id, *label; };
    std::vector<T> tabs{{"apps", "Apps"}};
    if (!dock_.empty()) tabs.push_back({"dock", "Dock"});
    const float r = ui_.shapeRadius(32);
    float x = 12;
    std::vector<Box> boxes;
    for (const T &t : tabs) {
        const bool cur = tab_ == t.id;
        const float w = textWidth(ui_, t.label, Font{13, cur ? 600 : 400}) + 28;
        boxes.push_back({x, 6, w, 32});
        x += w + 4;
    }
    // One pill gliding to the current tab.
    for (size_t i = 0; i < tabs.size(); ++i)
        if (tab_ == tabs[i].id) {
            const float px = ui_.ease("tabpill.x", boxes[i].x, "standard", true), pw = ui_.ease("tabpill.w", boxes[i].w, "standard", true);
            fill(ui_, {px, 6, pw, 32}, r, P.primary);
        }
    for (size_t i = 0; i < tabs.size(); ++i) {
        const bool cur = tab_ == tabs[i].id;
        const float c = ui_.ease(std::string("tabcur:") + tabs[i].id, cur ? 1.f : 0.f, "fade");
        stateLayer(ui_, std::string("tab:") + tabs[i].id, boxes[i], r, P.colorOnSurface);
        const Font f{13, cur ? 600 : 400};
        label(ui_, tabs[i].label, boxes[i], f, mix(P.colorOnSurfaceVariant, P.colorOnPrimary, c), Align::Center);
    }
}

// ---- the Dock tab -------------------------------------------------------------------------

DockMenuConfig StartPanel::dockConfig() const {
    DockMenuConfig c;
    c.glass = cfg_.theme.glass;
    c.windows = cfg_.windows;
    c.catalog = cfg_.catalog;
    c.browserTabs = cfg_.browserTabs;
    return c;
}

void StartPanel::drawDock() {
    const DockMenuConfig cfg = dockConfig();
    const DockMenu::Info d = dock_.info(cfg);
    // The app's icon and what it is, then the menu (ui/dock_menu.cpp).
    dock_.drawHeader(ui_, d, {0, kTabsH, kW, 52}, d.home ? nullptr : iconByKey(d.iconKey), cfg.glass);
    dock_.drawPane(ui_, d, cfg, {0, kTabsH + 52, kW, kPanelH - kTabsH - 52});
}

void StartPanel::dockClick(const Event &e) {
    if (e.is("tab:apps")) return showTab("apps");
    if (e.is("tab:dock")) return showTab("dock");
    const DockMenuConfig cfg = dockConfig();
    // Whatever is done, the panel is done with (DockMenu.done()).
    if (dock_.click(e, dock_.info(cfg), cfg, handler_) == DockMenu::Click::Done) close();
    damageAll();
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
    const float y0 = kTabsH + kBodyH;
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
    {
        drawTabs();
        // The panes swipe past each other, fading.
        const float ts = clamp01(tabShift_.at(now));
        const float appsO = ui_.ease("pane:apps", tab_ == "apps" ? 1.f : 0.f, "fade");
        const float dockO = ui_.ease("pane:dock", tab_ == "dock" ? 1.f : 0.f, "fade");
        const SkRect panes = SkRect::MakeXYWH(0, kTabsH, kW, kPanelH - kTabsH);
        if (ts < 0.999f && appsO > 0.002f) {
            if (appsO < 0.999f) c->saveLayerAlphaf(&panes, appsO);
            Ui::Scope pane(ui_, {0, kTabsH, kW, kPanelH - kTabsH}, -ts * kW, 0);
            // Pinned and the results swipe past each other.
            const std::string m = mode();
            shift_.set(m == "pinned" ? 0.f : 1.f, th.curve("standard"), true, now);
            topReveal_.set(m == "search" && !filtered_.empty() ? 1.f : 0.f, th.curve("standard"), true, now);
            const float shift = clamp01(shift_.at(now));
            if (shift < 0.999f) drawPinned(-shift * kW);
            if (shift > 0.001f) drawResults((1 - shift) * kW);
            drawFooter();
            if (appsO < 0.999f) c->restore();
        }
        if (ts > 0.001f && dockO > 0.002f && !dock_.empty()) {
            if (dockO < 0.999f) c->saveLayerAlphaf(&panes, dockO);
            Ui::Scope pane(ui_, {0, kTabsH, kW, kPanelH - kTabsH}, (1 - ts) * kW, 0);
            drawDock();
            if (dockO < 0.999f) c->restore();
        }
    }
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
