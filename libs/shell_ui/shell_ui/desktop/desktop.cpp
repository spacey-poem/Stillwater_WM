#include "shell_ui/desktop/desktop.hpp"
#include "shell_ui/base/frame_style.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/icon.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/menu_motion.hpp"
#include "ui/skia_gpu.hpp"
#include "util/json.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkImageFilters.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace stillwater::ui {

using namespace kit;

namespace {
// DesktopArea.qml's grid.
constexpr float kPadding = 16, kCellW = 96, kCellH = 104;
// ShelfWidget.qml's list.
constexpr float kMinColumn = 176, kColumnGap = 10, kRowHeight = 40, kGridRow = 46, kRowGap = 2, kHeader = 26, kHeaderGap = 4;
// DesktopWidgetFrame.qml's card.
constexpr float kCardInset = 4, kCardPad = 12, kCardRadius = 20, kChrome = 26;
constexpr int kShelfMinW = 2, kShelfMinH = 2, kShelfW = 3, kShelfH = 3;
constexpr const char *kShelfKey = "w:shelf";
constexpr float kMenuW = 220, kMenuRow = 36;
constexpr float kMenuPad = 40;  // the menu canvas's room round the card, for the shadow it casts itself
constexpr float kPickerW = 420, kPickerHeaderH = 68, kPickerRowH = 64, kPickerRowGap = 6, kPickerPad = 16, kPickerRadius = 18;
constexpr uint64_t kDoubleClickMs = 400;
constexpr float kDragPx = 10;        // pointer travel before a press becomes a drag
constexpr float kDoubleClickPx = 12;  // how far the second press may land from the first
constexpr int kIconPx = 96;
const SkSamplingOptions kSampling(SkFilterMode::kLinear, SkMipmapMode::kLinear);
// A hover wash: zooms up from 75 % while it fades in.
const CenterFillSpec kZoomFade{0.75f, true, true, std::string()};

// Crop src to match dst's aspect ratio, centered (cover / aspect-fill).
SkRect aspectFillCrop(const SkRect &src, const SkRect &dst) {
    if (src.width() <= 0.f || src.height() <= 0.f || dst.width() <= 0.f || dst.height() <= 0.f)
        return src;
    const float srcAspect = src.width() / src.height();
    const float dstAspect = dst.width() / dst.height();
    if (srcAspect > dstAspect) {
        // Source is wider than destination: crop left and right edges
        const float w = src.height() * dstAspect;
        const float x = src.left() + (src.width() - w) * 0.5f;
        return SkRect::MakeXYWH(x, src.top(), w, src.height());
    } else {
        // Source is taller than destination: crop top and bottom edges
        const float h = src.width() / dstAspect;
        const float y = src.top() + (src.height() - h) * 0.5f;
        return SkRect::MakeXYWH(src.left(), y, src.width(), h);
    }
}

std::string readFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// "file:///a%20b" -> "/a b".
std::string pathOfUrl(std::string_view u) {
    if (u.rfind("file://", 0) != 0) return u.empty() || u[0] != '/' ? std::string() : std::string(u);
    u.remove_prefix(7);
    if (!u.empty() && u[0] != '/') {  // file://host/path
        const size_t slash = u.find('/');
        if (slash == std::string_view::npos) return "";
        u.remove_prefix(slash);
    }
    std::string out;
    for (size_t i = 0; i < u.size(); ++i) {
        if (u[i] == '%' && i + 2 < u.size() && std::isxdigit(static_cast<unsigned char>(u[i + 1])) && std::isxdigit(static_cast<unsigned char>(u[i + 2]))) {
            out += char(std::stoi(std::string(u.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        } else {
            out += u[i];
        }
    }
    return out;
}

std::string urlOfPath(const std::string &p) {
    static const char *hex = "0123456789ABCDEF";
    std::string out = "file://";
    for (const char ch : p) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
        else out += '%', out += hex[c >> 4], out += hex[c & 15];
    }
    return out;
}

std::vector<std::string> pathsOfUriList(std::string_view data) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < data.size()) {
        size_t j = data.find('\n', i);
        if (j == std::string_view::npos) j = data.size();
        std::string_view line = data.substr(i, j - i);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        if (!line.empty() && line[0] != '#')
            if (std::string p = pathOfUrl(line); !p.empty()) out.push_back(std::move(p));
        i = j + 1;
    }
    return out;
}

int pickUris(const std::vector<std::string_view> &mimes) {
    for (size_t i = 0; i < mimes.size(); ++i)
        if (mimes[i] == "text/uri-list") return int(i);
    return -1;
}

size_t utf8Next(const std::string &s, size_t i) {
    ++i;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) ++i;
    return i;
}

// Text.WrapAtWordBoundaryOrAnywhere with maximumLineCount and ElideRight: words where they
// fit, else anywhere; the last line elided.
std::vector<std::string> wrapAnywhere(Ui &ui, const std::string &s, Font f, float maxW, int maxLines) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < s.size() && int(out.size()) < maxLines) {
        if (int(out.size()) == maxLines - 1) {
            out.push_back(elided(ui, s.substr(start), f, maxW));
            break;
        }
        size_t fit = start, lastBreak = std::string::npos;
        for (size_t i = start; i < s.size();) {
            const size_t n = utf8Next(s, i);
            if (textWidth(ui, s.substr(start, n - start), f) > maxW) break;
            fit = n;
            if (s[i] == ' ' || s[i] == '-' || s[i] == '_' || s[i] == '.') lastBreak = n;
            i = n;
        }
        if (fit >= s.size()) {
            out.push_back(s.substr(start));
            break;
        }
        if (fit == start) fit = utf8Next(s, start);  // not even one character fits
        const size_t cut = lastBreak != std::string::npos && lastBreak > start ? lastBreak : fit;
        std::string line = s.substr(start, cut - start);
        while (!line.empty() && line.back() == ' ') line.pop_back();
        out.push_back(line);
        start = cut;
        while (start < s.size() && s[start] == ' ') ++start;
    }
    return out;
}

// Text.ElideMiddle.
std::string elidedMiddle(Ui &ui, const std::string &s, Font f, float maxW) {
    if (textWidth(ui, s, f) <= maxW) return s;
    std::vector<size_t> cuts{0};
    for (size_t i = 0; i < s.size(); i = utf8Next(s, i)) cuts.push_back(utf8Next(s, i));
    const size_t n = cuts.size() - 1;
    for (size_t keep = n; keep > 0; --keep) {
        const size_t head = (keep + 1) / 2, tail = keep - head;
        const std::string t = s.substr(0, cuts[head]) + "…" + s.substr(cuts[n - tail]);
        if (textWidth(ui, t, f) <= maxW) return t;
    }
    return "…";
}

// The shelf's layout for a card's content width and visible height (ShelfWidget.qml).
struct ShelfLayout {
    int columns = 1, rowsPerColumn = 1;
    float columnWidth = 0;
    std::vector<Box> rows;  // in content px (0,0 the content's top-left)
    float height = 0;       // the content's natural height
};
}  // namespace

Desktop::Desktop(const Host &host, Gpu &gpu, std::string layoutPath, std::string legacyLayout)
    : host_(host), gpu_(gpu), layoutPath_(std::move(layoutPath)) {
    loadLayout(legacyLayout);
}

Desktop::~Desktop() {
    destroyPicker();
    destroyMenu();
    for (auto &[_, node] : hoverNodes_) {
        if (node) host_.nodeDestroy(node);
    }
    hoverNodes_.clear();
    if (dnd_) {
        dnd_->forget(this);
        if (canvas_) dnd_->target(canvas_, nullptr);
    }
    if (grabbed_) host_.pointerGrabEnd();
    if (canvas_) {
        gpu_.forget(canvas_);
        host_.nodeDestroy(canvas_);
    }
}

void Desktop::setDnd(Dnd *dnd) {
    dnd_ = dnd;
    if (dnd_ && canvas_) dnd_->target(canvas_, this);
}

void Desktop::setWidgetPlugins(std::vector<desktop::DesktopWidgetPlugin *> plugins) {
    widgetPlugins_ = std::move(plugins);
    if (configured_) {
        place();
        syncNode();
        damage(true);
    }
}

void Desktop::tickWidgets(uint64_t nowMs) {
    if (!cfg_.visible || !cfg_.showWidgets) return;
    bool any = false;
    for (auto *p : widgetPlugins_) {
        if (!p) continue;
        const std::string key = "w:" + p->spec().id;
        if (!placed_.count(key)) continue;
        const uint64_t next = p->nextTickMs();
        if (next != 0 && nowMs >= next) {
            p->tick(nowMs);
            any = true;
        }
    }
    if (any) damage(false);
}

bool Desktop::widgetsTick() const {
    if (!cfg_.visible || !cfg_.showWidgets) return false;
    return std::any_of(widgetPlugins_.begin(), widgetPlugins_.end(), [&](const auto *p) { return p && p->nextTickMs() != 0 && placed_.count("w:" + p->spec().id); });
}

void Desktop::act(DesktopAction a) {
    if (handler_) handler_(a);
}

void Desktop::damage(bool hard) {
    if (canvas_) {
        if (hard) host_.canvasHardDamage(canvas_);
        else host_.canvasDamage(canvas_);
    }
    if (menuCanvas_) host_.canvasDamage(menuCanvas_);
}

// ---- layout ---------------------------------------------------------------------------------

void Desktop::loadLayout(const std::string &legacy) {
    std::string text = readFile(layoutPath_);
    if (text.empty()) text = legacy;  // the QML desktop's, the first time
    const json::Value v = json::parse(text);
    for (const auto &[k, c] : v.o) {
        if (!c.isObject()) continue;
        Cell cell{int(c.num("x")), int(c.num("y")), std::max(1, int(c.num("w", 1))), std::max(1, int(c.num("h", 1)))};
        saved_[k] = cell;
    }
    if (readFile(layoutPath_).empty() && !text.empty()) saveLayout();
}

void Desktop::saveLayout() {
    if (layoutPath_.empty()) return;
    std::string o = "{";
    bool first = true;
    for (const auto &[k, c] : saved_) {
        o += std::string(first ? "\n  " : ",\n  ") + json::quote(k) + ": {\"x\": " + std::to_string(c.x) + ", \"y\": " + std::to_string(c.y) +
             ", \"w\": " + std::to_string(c.w) + ", \"h\": " + std::to_string(c.h) + "}";
        first = false;
    }
    o += "\n}\n";
    const std::string tmp = layoutPath_ + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return;
        f << o;
    }
    std::rename(tmp.c_str(), layoutPath_.c_str());
}

// Where everything is now: the card first (a saved widget wins over an icon), then the icons.
void Desktop::place() {
    std::vector<char> occ(size_t(cols_ * rows_), 0);
    placed_.clear();
    auto free = [&](const Cell &r) {
        if (r.x < 0 || r.y < 0 || r.x + r.w > cols_ || r.y + r.h > rows_) return false;
        for (int x = r.x; x < r.x + r.w; ++x)
            for (int y = r.y; y < r.y + r.h; ++y)
                if (occ[size_t(y * cols_ + x)]) return false;
        return true;
    };
    auto mark = [&](const Cell &r) {
        for (int x = r.x; x < r.x + r.w; ++x)
            for (int y = r.y; y < r.y + r.h; ++y) occ[size_t(y * cols_ + x)] = 1;
    };
    auto firstFree = [&](int w, int h) -> std::optional<Cell> {
        for (int x = 0; x + w <= cols_; ++x)
            for (int y = 0; y + h <= rows_; ++y)
                if (free({x, y, w, h})) return Cell{x, y, w, h};
        return std::nullopt;
    };
    auto put = [&](const std::string &key, const Cell *want, int minW, int minH) {
        const int w = std::min(want ? want->w : minW, cols_), h = std::min(want ? want->h : minH, rows_);
        std::optional<Cell> got;
        if (want && free({want->x, want->y, w, h})) got = Cell{want->x, want->y, w, h};
        if (!got) got = firstFree(w, h);
        if (!got) got = firstFree(std::min(minW, cols_), std::min(minH, rows_));
        if (got) mark(*got);
        placed_[key] = got;
    };
    if (cfg_.showWidgets) {
        if (auto it = saved_.find(kShelfKey); it != saved_.end()) put(kShelfKey, &it->second, kShelfMinW, kShelfMinH);
        for (auto *p : widgetPlugins_) {
            if (!p) continue;
            const auto sp = p->spec();
            const std::string key = "w:" + sp.id;
            if (auto it = saved_.find(key); it != saved_.end()) put(key, &it->second, std::max(1, sp.minCellsW), std::max(1, sp.minCellsH));
        }
    }
    if (cfg_.showIcons)
        for (const svc::DesktopEntry &e : files_.icons) {
            const std::string key = "f:" + e.path;
            auto it = saved_.find(key);
            if (it != saved_.end()) {
                Cell c{it->second.x, it->second.y, 1, 1};
                put(key, &c, 1, 1);
            } else {
                put(key, nullptr, 1, 1);
            }
        }
}

// Saves spots for newly placed icons, forgets files that are gone, lays out the shelf on the
// very first run (beside the dock, at its default size).
void Desktop::persist() {
    if (!configured_ || !haveFiles_ || cfg_.area.w <= 0 || cfg_.area.h <= 0) return;
    bool changed = false;
    if (saved_.empty() && !std::ifstream(layoutPath_)) {
        const int h = std::min(kShelfH, rows_);
        if (h >= kShelfMinH && kShelfW <= cols_) saved_[kShelfKey] = {cols_ - kShelfW, 0, kShelfW, h};
        saveLayout();
        place();
        return;
    }
    for (const svc::DesktopEntry &e : files_.icons) {
        const std::string key = "f:" + e.path;
        auto p = placed_.find(key);
        if (!saved_.count(key) && p != placed_.end() && p->second) {
            saved_[key] = *p->second;
            changed = true;
        }
    }
    // Only prune with a listing to prune against (an empty one may mean the folder is briefly gone).
    if (!files_.icons.empty()) {
        std::set<std::string> present;
        for (const svc::DesktopEntry &e : files_.icons) present.insert("f:" + e.path);
        for (auto it = saved_.begin(); it != saved_.end();) {
            if (it->first.rfind("f:", 0) == 0 && !present.count(it->first)) {
                it = saved_.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
    }
    if (changed) saveLayout();
}

bool Desktop::fits(const std::string &key, const Cell &r) const {
    if (r.x < 0 || r.y < 0 || r.x + r.w > cols_ || r.y + r.h > rows_) return false;
    for (const auto &[k, o] : placed_) {
        if (k == key || !o) continue;
        if (r.x < o->x + o->w && o->x < r.x + r.w && r.y < o->y + o->h && o->y < r.y + r.h) return false;
    }
    return true;
}

void Desktop::commit(const std::string &key, const Cell &c) {
    preview_.reset();
    auto cur = placed_.find(key);
    if (cur != placed_.end() && cur->second && *cur->second == c) return;
    if (!fits(key, c)) return;
    saved_[key] = c;
    saveLayout();
    place();
    damage(true);
}

void Desktop::addWidget(const std::string &key, int defW, int defH, int minW, int minH, int cx, int cy) {
    std::optional<Cell> spot;
    for (const auto &[w, h] : {std::pair{defW, defH}, std::pair{minW, minH}}) {
        const Cell r{cx, cy, w, h};
        if (!spot && fits(key, r)) spot = r;
    }
    // No room here: the requested spot, and the placement finds the first free space for it.
    saved_[key] = spot ? *spot : Cell{cx, cy, minW, minH};
    saveLayout();
    place();
    damage(true);
}

void Desktop::addShelf(int cx, int cy) {
    addWidget(kShelfKey, kShelfW, kShelfH, kShelfMinW, kShelfMinH, cx, cy);
}

void Desktop::resetLayout() {
    preview_.reset();
    saved_.clear();
    std::remove(layoutPath_.c_str());
    place();
    persist();
    syncNode();
    damage(true);
}

Box Desktop::cellBox(const Cell &c) const { return {originX_ + float(c.x) * kCellW, originY_ + float(c.y) * kCellH, float(c.w) * kCellW, float(c.h) * kCellH}; }

desktop::DesktopWidgetPlugin *Desktop::findPlugin(const std::string &key) const {
    if (key.rfind("w:", 0) != 0 || key == kShelfKey) return nullptr;
    const std::string id = key.substr(2);
    for (auto *p : widgetPlugins_) {
        if (p && p->spec().id == id) return p;
    }
    return nullptr;
}

Box Desktop::widgetBox(const std::string &key, int minW, int minH) const {
    auto it = placed_.find(key);
    if (it == placed_.end() || !it->second) return {};
    const Box b = cellBox(*it->second);
    const std::string moveId = key == kShelfKey ? "c:move" : key + ":move";
    const std::string resizeId = key == kShelfKey ? "c:resize" : key + ":resize";
    const bool moving = press_ && press_->id == moveId && press_->moved;
    const bool resizing = press_ && press_->id == resizeId && press_->moved;
    Box out{b.x + kCardInset, b.y + kCardInset, b.w - 2 * kCardInset, b.h - 2 * kCardInset};
    if (moving) out = out.moved(dx_, dy_);
    if (resizing) {
        out.w = std::max(float(minW) * kCellW - 2 * kCardInset, out.w + sizeDx_);
        out.h = std::max(float(minH) * kCellH - 2 * kCardInset, out.h + sizeDy_);
    }
    return out;
}

Box Desktop::cardBox() const {
    return widgetBox(kShelfKey, kShelfMinW, kShelfMinH);
}

bool Desktop::overCard(float x, float y) const {
    const Box b = cardBox();
    return b.w > 0 && b.contains(x, y);
}

Desktop::Cell Desktop::iconTarget(const std::string &key) const {
    auto it = placed_.find(key);
    if (it == placed_.end() || !it->second) return {};
    const Box b = cellBox(*it->second);
    return {int(std::lround((b.x + dx_ - originX_) / kCellW)), int(std::lround((b.y + dy_ - originY_) / kCellH)), 1, 1};
}

Desktop::Cell Desktop::widgetTarget(const std::string &key, int minW, int minH) const {
    auto it = placed_.find(key);
    if (it == placed_.end() || !it->second) return {};
    const Box b = widgetBox(key, minW, minH);
    Cell c = *it->second;
    const std::string moveId = key == kShelfKey ? "c:move" : key + ":move";
    if (press_ && press_->id == moveId) {
        c.x = int(std::lround((b.x - kCardInset - originX_) / kCellW));
        c.y = int(std::lround((b.y - kCardInset - originY_) / kCellH));
    } else {
        c.w = std::max(minW, int(std::lround((b.w + 2 * kCardInset) / kCellW)));
        c.h = std::max(minH, int(std::lround((b.h + 2 * kCardInset) / kCellH)));
    }
    return c;
}

Desktop::Cell Desktop::cardTarget() const {
    return widgetTarget(kShelfKey, kShelfMinW, kShelfMinH);
}

// ---- the world --------------------------------------------------------------------------------

void Desktop::update(const DesktopConfig &cfg) {
    if (configured_ && cfg == cfg_) return;
    const bool areaChanged = !configured_ || cfg.area.x != cfg_.area.x || cfg.area.y != cfg_.area.y || cfg.area.w != cfg_.area.w ||
                             cfg.area.h != cfg_.area.h || cfg.scale != cfg_.scale;
    const bool prefsChanged = !configured_ || cfg.showIcons != cfg_.showIcons || cfg.showWidgets != cfg_.showWidgets;
    cfg_ = cfg;
    configured_ = true;
    const float w = cfg_.area.w, h = cfg_.area.h;
    cols_ = std::max(1, int(std::floor((w - 2 * kPadding) / kCellW)));
    rows_ = std::max(1, int(std::floor((h - 2 * kPadding) / kCellH)));
    originX_ = std::round((w - float(cols_) * kCellW) / 2);
    originY_ = std::round((h - float(rows_) * kCellH) / 2);
    if (areaChanged || prefsChanged) {
        place();
        persist();
    }
    if ((areaChanged || !cfg_.visible || !cfg_.showWidgets || cfg_.camera) && (pickerOpen_ || pickerClosing_)) destroyPicker();
    if ((areaChanged || !cfg_.visible || cfg_.camera) && (menuOpen_ || menuClosing_)) destroyMenu();
    if (areaChanged || !cfg_.visible) {
        for (auto &[_, node] : hoverNodes_) {
            if (node) host_.nodeDestroy(node);
        }
        hoverNodes_.clear();
    }
    if (!canvas_ && cfg_.area.w > 0 && cfg_.area.h > 0) {
        canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
        if (canvas_ && dnd_) dnd_->target(canvas_, this);
        shapesShown_.clear();
    }
    if (canvas_ && areaChanged)
        host_.canvasSize(canvas_, int32_t(std::lround(w * float(cfg_.scale))), int32_t(std::lround(h * float(cfg_.scale))), false);
    syncNode();
    damage(areaChanged || prefsChanged);
}

void Desktop::setFiles(const svc::DesktopSnapshot &snap) {
    bool filesChanged = !haveFiles_ || files_.icons.size() != snap.icons.size() || files_.shelf.size() != snap.shelf.size();
    if (!filesChanged) {
        for (size_t i = 0; i < snap.icons.size(); ++i) {
            if (files_.icons[i].path != snap.icons[i].path || files_.icons[i].mtime != snap.icons[i].mtime || files_.icons[i].size != snap.icons[i].size ||
                files_.icons[i].glyph != snap.icons[i].glyph) {
                filesChanged = true;
                break;
            }
        }
    }
    // Icons whose file changed are rasterized again.
    std::set<std::string> live;
    for (const auto &e : snap.icons) live.insert(e.icon);
    for (const auto &e : snap.shelf) live.insert(e.icon);
    for (auto it = images_.begin(); it != images_.end();) it = live.count(it->first) ? std::next(it) : images_.erase(it);
    files_ = snap;
    haveFiles_ = true;
    if (!selected_.empty() && std::none_of(files_.icons.begin(), files_.icons.end(), [&](const auto &e) { return e.path == selected_; })) selected_.clear();
    std::set<std::string> livePaths;
    for (const auto &e : snap.icons) livePaths.insert(e.path);
    for (auto it = hoverNodes_.begin(); it != hoverNodes_.end();) {
        if (!livePaths.count(it->first)) {
            if (it->second) host_.nodeDestroy(it->second);
            it = hoverNodes_.erase(it);
        } else {
            ++it;
        }
    }
    place();
    persist();
    damage(filesChanged);
}

// The node: where it is, its catch, the card's glass.
void Desktop::syncNode() {
    if (!canvas_) return;
    Node n;
    if (cfg_.camera) n.cameraSpace();
    else n.screen();
    const auto &a = cfg_.area;
    n.rect(int32_t(std::lround(a.x)), int32_t(std::lround(a.y)), int32_t(std::lround(a.w)), int32_t(std::lround(a.h)))
        .z(cfg_.z)
        .radius(0)
        .shadow(false)
        .catchPointer(true)
        .opacity(cfg_.visible ? 1.f : 0.f)
        .desktop(true)
        .instant();
    // The cards' glass: the desktop picture under their translucent backgrounds (and a rim),
    // only round the cards; none for opaque cards, none while a card moves (shown fully then).
    const bool held = press_ && (press_->id == "c:move" || press_->id == "c:resize" ||
                                 press_->id.rfind(":move") != std::string::npos ||
                                 press_->id.rfind(":resize") != std::string::npos) && press_->moved;
    std::vector<Box> glassBoxes;
    if (cfg_.theme.glassDock && cfg_.widgetOpacity < 0.999f && !held) {
        if (const Box card = cardBox(); card.w > 0) glassBoxes.push_back(card);
        for (auto *p : widgetPlugins_) {
            if (!p) continue;
            const auto sp = p->spec();
            if (const Box wb = widgetBox("w:" + sp.id, std::max(1, sp.minCellsW), std::max(1, sp.minCellsH)); wb.w > 0)
                glassBoxes.push_back(wb);
        }
    }
    auto sameBoxes = [](const std::vector<Box> &a, const std::vector<Box> &b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (a[i].x != b[i].x || a[i].y != b[i].y || a[i].w != b[i].w || a[i].h != b[i].h) return false;
        }
        return true;
    };
    const bool glass = !glassBoxes.empty();
    const uint32_t mat = glass ? MS_MATERIAL_DESKTOP : MS_MATERIAL_NONE;
    n.material(mat).rim(glass);
    if (glass && !sameBoxes(shapesShown_, glassBoxes)) {
        std::vector<ms_shape> shapes;
        shapes.reserve(glassBoxes.size());
        for (const Box &b : glassBoxes) {
            shapes.push_back({{int32_t(std::lround(b.x)), int32_t(std::lround(b.y)), int32_t(std::lround(b.w)), int32_t(std::lround(b.h))}, kCardRadius, 0});
        }
        n.shapes(shapes.data(), uint32_t(shapes.size()));
        shapesShown_ = std::move(glassBoxes);
        host_.nodeSet(canvas_, n);
    } else {
        if (!glass) shapesShown_.clear();
        host_.nodeSet(canvas_, n);
    }
    material_ = mat;
}

// ---- input ----------------------------------------------------------------------------------

void Desktop::pointer(double x, double y, bool mine) {
    px_ = x, py_ = y;
    bool overPicker = false;
    if (pickerOpen_ && !pickerClosing_ && pickerCanvas_) {
        const float lx = float(x - cfg_.area.x), ly = float(y - cfg_.area.y);
        if (mine && lx >= 0 && lx <= cfg_.area.w && ly >= 0 && ly <= cfg_.area.h) {
            overPicker = true;
            pickerUi_.pointerMove(lx, ly);
            host_.canvasDamage(pickerCanvas_);
        } else {
            pickerUi_.pointerLeave();
            if (pickerUi_.moving()) host_.canvasDamage(pickerCanvas_);
        }
        // Modal picker owns the desktop pointer: never hover or damage the desktop canvas behind it.
        if (canvas_) ui_.pointerLeave();
        return;
    }
    bool overMenu = false;
    if (menuOpen_ && !menuClosing_ && menuCanvas_) {
        const float screenX = cfg_.area.x + menuX_;
        const float screenY = cfg_.area.y + menuY_;
        const float mx = float(x - screenX);
        const float my = float(y - screenY);
        if (mx >= 0 && mx <= menuW_ && my >= 0 && my <= menuH_) {
            overMenu = true;
            menuUi_.pointerMove(mx, my);
            host_.canvasDamage(menuCanvas_);
        } else {
            menuUi_.pointerLeave();
            if (menuUi_.moving()) host_.canvasDamage(menuCanvas_);
        }
    }
    if (!canvas_) return;
    const float lx = float(x - cfg_.area.x), ly = float(y - cfg_.area.y);
    if ((mine && !overMenu && !overPicker) || held_) ui_.pointerMove(lx, ly);
    else ui_.pointerLeave();
    if (held_ && press_) {
        if (press_->opened) {
            // A double click's second press: it opened the item, so no drag follows.
        } else if (!press_->moved && std::hypot(lx - press_->x, ly - press_->y) > kDragPx) {
            press_->moved = true;
            std::string rest;
            kit::Event probe;
            probe.id = press_->id;
            if (probe.under("i:", &rest)) selected_ = rest;
            if (probe.under("e:", &rest)) {
                startShelfDrag(std::atoi(rest.c_str()));
                damage();
                return;
            }
        }
        if (press_->moved) {
            bool movingWidget = false;
            if (press_->id.rfind("i:", 0) == 0) {
                dx_ = lx - press_->x, dy_ = ly - press_->y;
                const std::string key = "f:" + press_->id.substr(2);
                const Cell t = iconTarget(key);
                preview_ = Preview{key, t, fits(key, t)};
            } else if (press_->id == "c:move") {
                dx_ = lx - press_->x, dy_ = ly - press_->y;
                const Cell t = cardTarget();
                preview_ = Preview{kShelfKey, t, fits(kShelfKey, t)};
                syncNode();
                movingWidget = true;
            } else if (press_->id == "c:resize") {
                sizeDx_ = lx - press_->x, sizeDy_ = ly - press_->y;
                const Cell t = cardTarget();
                preview_ = Preview{kShelfKey, t, fits(kShelfKey, t)};
                syncNode();
                movingWidget = true;
            } else if (const size_t colon = press_->id.rfind(':'); colon != std::string::npos && press_->id.rfind("w:", 0) == 0) {
                const std::string key = press_->id.substr(0, colon);
                const std::string action = press_->id.substr(colon + 1);
                if (auto *plugin = findPlugin(key); plugin && (action == "move" || action == "resize")) {
                    const auto sp = plugin->spec();
                    if (action == "move") dx_ = lx - press_->x, dy_ = ly - press_->y;
                    else sizeDx_ = lx - press_->x, sizeDy_ = ly - press_->y;
                    const Cell t = widgetTarget(key, std::max(1, sp.minCellsW), std::max(1, sp.minCellsH));
                    preview_ = Preview{key, t, fits(key, t)};
                    syncNode();
                    movingWidget = true;
                }
            }
            damage(movingWidget);
        }
    }
    if (ui_.takeDirty()) damage(false);
}

bool Desktop::button(uint32_t button, bool pressed, bool mine) {
    if (!canvas_ || !cfg_.visible) return false;
    if (pressed) {
        if (pickerOpen_ && !pickerClosing_ && pickerCanvas_) {
            if (!mine) {
                dismissModal();
                return false;
            }
            onPickerEvent(pickerUi_.press(button));
            pickerUi_.takeDirty();
            if (pickerCanvas_) host_.canvasDamage(pickerCanvas_);
            return true;
        }
        if (menuOpen_ && !menuClosing_ && menuCanvas_) {
            const float screenX = cfg_.area.x + menuX_;
            const float screenY = cfg_.area.y + menuY_;
            const float mx = float(px_ - screenX);
            const float my = float(py_ - screenY);
            if (mx >= 0 && mx <= menuW_ && my >= 0 && my <= menuH_) {
                onMenuEvent(menuUi_.press(button));
                menuUi_.takeDirty();
                if (menuCanvas_) host_.canvasDamage(menuCanvas_);
                return true;
            } else {
                closeMenu();
                if (!mine) return false;
            }
        } else if (!mine) {
            if (menuOpen_ || menuClosing_ || pickerOpen_ || pickerClosing_) dismissModal();
            return false;
        }
        held_ = true;
        onEvent(ui_.press(button));
        ui_.takeDirty();
        damage();
        return true;
    }
    if (pickerOpen_ && !pickerClosing_ && pickerCanvas_) {
        onPickerEvent(pickerUi_.release(button));
        pickerUi_.takeDirty();
        if (pickerCanvas_) host_.canvasDamage(pickerCanvas_);
        return mine;
    }
    if (menuOpen_ && !menuClosing_ && menuCanvas_) {
        onMenuEvent(menuUi_.release(button));
        menuUi_.takeDirty();
        if (menuCanvas_) host_.canvasDamage(menuCanvas_);
    }
    if (!held_) return false;
    held_ = false;
    onEvent(ui_.release(button));
    if (grabbed_) {
        grabbed_ = false;
        host_.pointerGrabEnd();
    }
    ui_.takeDirty();
    damage();
    return true;
}

bool Desktop::grabEnd() {
    if (!grabbed_) return false;
    grabbed_ = false;
    if (press_ && press_->moved) {
        preview_.reset();
        dx_ = dy_ = sizeDx_ = sizeDy_ = 0;
        syncNode();
    }
    press_.reset();
    held_ = false;
    ui_.release(Ui::kLeftButton);
    damage();
    return true;
}

bool Desktop::axis(double dy, int32_t v120y, uint32_t source, bool mine) {
    if (!mine || !canvas_) return false;
    const double d = kit::scrollDelta(dy, v120y, source);
    if (pickerOpen_ && !pickerClosing_ && pickerCanvas_) {
        if (pickerContentH_ > pickerViewH_) {
            pickerScroll_ = std::clamp(pickerScroll_ + float(d), 0.f, std::max(0.f, pickerContentH_ - pickerViewH_));
            host_.canvasDamage(pickerCanvas_);
        }
        return true;
    }
    const float lx = float(px_ - cfg_.area.x), ly = float(py_ - cfg_.area.y);
    if (!overCard(lx, ly) || contentH_ <= viewH_) return false;
    scroll_ = std::clamp(scroll_ + float(d), 0.f, std::max(0.f, contentH_ - viewH_));
    damage();
    return true;
}

// Opens an icon ("i:<path>") or a shelf row ("e:<index>").
void Desktop::openItem(const std::string &id) {
    std::string rest;
    kit::Event probe;
    probe.id = id;
    if (probe.under("i:", &rest)) {
        selected_ = rest;
        for (const svc::DesktopEntry &de : files_.icons)
            if (de.path == rest) return act({"open", de, {}, false});
    } else if (probe.under("e:", &rest)) {
        const int i = std::atoi(rest.c_str());
        if (i >= 0 && i < int(files_.shelf.size()) && files_.shelf[size_t(i)].exists) {
            const svc::ShelfEntry &s = files_.shelf[size_t(i)];
            act({"open", {s.path, s.name, s.icon, s.isDir ? "dir" : "file", "", s.mime, s.mtime, s.size, s.thumbable}, {}, false});
        }
    }
}

void Desktop::onEvent(const Event &e) {
    if (!e) return;
    const float lx = float(px_ - cfg_.area.x), ly = float(py_ - cfg_.area.y);
    std::string rest;
    if (e.kind == Event::Press) {
        const bool isPluginGrip = e.id.rfind("w:", 0) == 0 &&
                                  (e.id.rfind(":move") != std::string::npos || e.id.rfind(":resize") != std::string::npos);
        if (e.button == Ui::kLeftButton && (e.under("i:") || e.under("e:") || e.is("c:move") || e.is("c:resize") || isPluginGrip)) {
            press_ = Press{e.id, lx, ly, false};
            dx_ = dy_ = sizeDx_ = sizeDy_ = 0;
            // A double click opens on the second press, so jitter while it is held can't turn it
            // into a move or a drag. The first click is recorded on its release (not moved).
            const uint64_t now = host_.timeMs();
            if (!lastClickId_.empty() && lastClickId_ == e.id && now - lastClickAt_ < kDoubleClickMs &&
                std::hypot(lx - lastClickX_, ly - lastClickY_) <= kDoubleClickPx) {
                lastClickId_.clear();
                press_->opened = true;
                openItem(e.id);
            }
            // Kept through the drag, wherever the pointer goes (over a window too).
            if (!grabbed_) host_.pointerGrabBegin();
            grabbed_ = true;
        } else {
            for (auto *plugin : widgetPlugins_) {
                if (plugin && plugin->handleEvent(e)) return;
            }
        }
        return;
    }
    if (e.kind == Event::Release) {
        const std::optional<Press> p = press_;
        press_.reset();
        if (!p) {
            for (auto *plugin : widgetPlugins_) {
                if (plugin && plugin->handleEvent(e)) return;
            }
            return;
        }
        if (p->moved) {
            if (p->id.rfind("i:", 0) == 0) {
                const std::string key = "f:" + p->id.substr(2);
                const Cell t = iconTarget(key);
                dx_ = dy_ = 0;
                commit(key, t);
            } else if (p->id == "c:move" || p->id == "c:resize") {
                press_ = p;  // cardTarget reads which grip
                const Cell t = cardTarget();
                press_.reset();
                dx_ = dy_ = sizeDx_ = sizeDy_ = 0;
                commit(kShelfKey, t);
                syncNode();
            } else if (const size_t colon = p->id.rfind(':'); colon != std::string::npos && p->id.rfind("w:", 0) == 0) {
                const std::string key = p->id.substr(0, colon);
                if (auto *plugin = findPlugin(key)) {
                    const auto sp = plugin->spec();
                    press_ = p;
                    const Cell t = widgetTarget(key, std::max(1, sp.minCellsW), std::max(1, sp.minCellsH));
                    press_.reset();
                    dx_ = dy_ = sizeDx_ = sizeDy_ = 0;
                    commit(key, t);
                    syncNode();
                }
            }
            preview_.reset();
            return;
        }
        // A click on an icon or a shelf row: selects, and starts a double click.
        if (p->opened) return;
        if (e.under("i:", &rest)) selected_ = rest;
        lastClickId_ = p->id;
        lastClickAt_ = host_.timeMs();
        lastClickX_ = p->x, lastClickY_ = p->y;
        return;
    }
    if (e.kind == Event::Click) {
        if (e.is("bg")) {
            selected_.clear();
            if (e.button == Ui::kRightButton) {
                menuCellX_ = std::clamp(int(std::floor((lx - originX_) / kCellW)), 0, cols_ - 1);
                menuCellY_ = std::clamp(int(std::floor((ly - originY_) / kCellH)), 0, rows_ - 1);
                openMenu(lx, ly);
            } else {
                closeMenu();
            }
        } else if (e.is("c:remove")) {
            saved_.erase(kShelfKey);
            saveLayout();
            place();
            syncNode();
            damage(true);
        } else if (const size_t colon = e.id.rfind(':'); colon != std::string::npos && e.id.rfind("w:", 0) == 0 && e.id.substr(colon) == ":remove") {
            saved_.erase(e.id.substr(0, colon));
            saveLayout();
            place();
            syncNode();
            damage(true);
        } else if (e.under("x:", &rest)) {
            const int i = std::atoi(rest.c_str());
            if (i >= 0 && i < int(files_.shelf.size())) act({"shelf-remove", {}, {files_.shelf[size_t(i)].path}, false});
        } else {
            for (auto *plugin : widgetPlugins_) {
                if (plugin && plugin->handleEvent(e)) return;
            }
        }
    }
}

void Desktop::onMenuEvent(const Event &e) {
    if (!e) return;
    if (e.kind == Event::Click) {
        std::string rest;
        if (e.under("m:", &rest)) {
            const float ox = menuX_ + menuOriginX_, oy = menuY_ + menuOriginY_;
            const int cx = menuCellX_, cy = menuCellY_;
            closeMenu();
            if (rest == "widgets") openPicker(ox, oy, cx, cy);
            else if (rest == "folder") act({"folder", {}, {}, false});
            else if (rest == "reset") resetLayout();
        }
    }
}

// ---- drag and drop --------------------------------------------------------------------------

void Desktop::startShelfDrag(int index) {
    if (!dnd_ || index < 0 || index >= int(files_.shelf.size())) return;
    const svc::ShelfEntry &s = files_.shelf[size_t(index)];
    if (!s.exists) return;
    // The row as drawn follows the pointer.
    Dnd::Icon icon;
    const float k = float(cfg_.scale);
    const float w = 180, h = kGridRow;
    icon.canvas = canvas_;
    icon.crop = {int32_t(std::floor((press_->x - 20) * k)), int32_t(std::floor((press_->y - h / 2) * k)), int32_t(std::ceil(w * k)), int32_t(std::ceil(h * k))};
    icon.w = w, icon.h = h, icon.hotX = 20, icon.hotY = h / 2;
    icon.radius = radiusMd;
    if (grabbed_) {
        grabbed_ = false;
        host_.pointerGrabEnd();
    }
    held_ = false;
    press_.reset();
    ui_.release(Ui::kLeftButton);
    const std::vector<Host::DndItem> items{{"text/uri-list", urlOfPath(s.path) + "\r\n"}, {"text/plain;charset=utf-8", s.path}, {"text/plain", s.path}};
    draggingShelf_ = dnd_->start(this, items, MS_DND_COPY, icon, px_, py_);
}

void Desktop::dndEnd(bool, uint32_t) {
    draggingShelf_ = false;
    damage();
}

uint32_t Desktop::dndOver(double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime) {
    const int i = pickUris(mimes);
    if (i < 0 || !cfg_.visible || !(actions & (MS_DND_COPY | MS_DND_MOVE))) {
        dndLeave();
        return 0;
    }
    const bool fromShelf = own && draggingShelf_;
    const bool shelf = overCard(float(x), float(y));
    // A shelf entry dragged back onto the shelf: it's already there.
    if (shelf && fromShelf) {
        dndLeave();
        return 0;
    }
    mime = uint32_t(i);
    if (shelf != dropShelf_ || !shelf != dropDesktop_ || fromShelf != dropFromShelf_) {
        dropShelf_ = shelf, dropDesktop_ = !shelf, dropFromShelf_ = fromShelf;
        damage();
    }
    // A copy where the source allows it: the source must never delete anything itself.
    return actions & MS_DND_COPY ? MS_DND_COPY : MS_DND_MOVE;
}

void Desktop::dndLeave() {
    if (!dropShelf_ && !dropDesktop_) return;
    dropShelf_ = dropDesktop_ = false;
    damage();
}

void Desktop::dndDrop(double x, double y, std::string_view, std::string_view data, uint32_t, bool own) {
    const bool fromShelf = own && draggingShelf_;
    dndLeave();
    const std::vector<std::string> paths = pathsOfUriList(data);
    if (paths.empty()) return;
    if (overCard(float(x), float(y))) {
        if (!fromShelf) act({"shelf-add", {}, paths, false});
        return;
    }
    act({"drop", {}, paths, fromShelf});
}

// ---- drawing --------------------------------------------------------------------------------

sk_sp<SkImage> Desktop::image(const std::string &file) {
    if (file.empty()) return nullptr;
    auto it = images_.find(file);
    if (it != images_.end()) return it->second;
    if (imageBudget_ <= 0) {  // a few a frame; the paint asks again
        ui_.wake();
        return nullptr;
    }
    --imageBudget_;
    sk_sp<SkImage> img;
    SkBitmap bm;
    bm.allocPixels(SkImageInfo::Make(kIconPx, kIconPx, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
    if (host_.iconRgba(file, kIconPx, static_cast<uint8_t *>(bm.getPixels()))) img = bm.asImage();
    images_[file] = img;
    return img;
}

void Desktop::drawImage(const std::string &file, Box b, float opacity, bool shadow) {
    const sk_sp<SkImage> img = image(file);
    if (!img) {
        fill(ui_, b.inset(b.w * 0.15f), b.w * 0.2f, fade(ui_.pal().colorOnSurfaceVariant, 0.18f * opacity));
        return;
    }
    SkPaint p;
    p.setAlphaf(opacity);
    if (shadow) {
        const Palette &P = ui_.pal();
        const uint8_t a = P.dark ? 110 : 60;
        p.setImageFilter(SkImageFilters::DropShadow(0.f, 1.5f, 2.f, 2.f, SkColorSetARGB(a, 0, 0, 0), nullptr));
    }
    ui_.canvas()->drawImageRect(img, b.sk(), kSampling, &p);
}

void Desktop::drawIcons() {
    const Palette &P = ui_.pal();
    const Font labelFont = type::bodySmall;  // 12 px
    const float lh = lineHeight(ui_, labelFont);
    std::set<std::string> activeWells;
    // The one moving draws last, over the others.
    std::vector<const svc::DesktopEntry *> order;
    const svc::DesktopEntry *moving = nullptr;
    for (const svc::DesktopEntry &e : files_.icons) {
        if (press_ && press_->moved && press_->id == "i:" + e.path) moving = &e;
        else order.push_back(&e);
    }
    if (moving) order.push_back(moving);
    for (const svc::DesktopEntry *ep : order) {
        const svc::DesktopEntry &e = *ep;
        auto pl = placed_.find("f:" + e.path);
        if (pl == placed_.end() || !pl->second) continue;
        const std::string id = "i:" + e.path;
        const bool isMoving = ep == moving;
        Box tile = cellBox(*pl->second);
        if (isMoving) tile = tile.moved(dx_, dy_);
        const bool hovered = ui_.hit(id, tile, 0, kClick | kDrag) || isMoving;
        const bool selected = selected_ == e.path;
        const Box well = tile.inset(3);
        const float r = ui_.shapeRadius(48);
        // Hover uses the kit hover ripple; selected fills from the clicked point or centre.
        hoverRipple(ui_, "h:" + e.path, well, r, P.surfaceContainerHigh, hovered, 0.55f);
        const float hAmount = ui_.ease("h:" + e.path + "#amount", hovered ? 1.f : 0.f, "standard", true);
        centerFill(ui_, "s:" + e.path, well, selected, fade(P.primaryContainer, 0.9f), r);
        const float sAmount = ui_.ease("s:" + e.path + "#amount", selected ? 1.f : 0.f, "standard", true);
        const float activeAmount = std::max(hAmount, sAmount);
        if (activeAmount > 0.001f && cfg_.visible) {
            const float k = std::max(kZoomFade.minScale + (1.f - kZoomFade.minScale) * std::max(hAmount, 0.f), sAmount);
            const Box f = well.scaled(k);
            const float boxR = std::min(r, std::min(f.w, f.h) / 2.f);
            auto &node = hoverNodes_[e.path];
            if (!node) node = host_.nodeCreate(MS_NODE_RECT);
            if (node) {
                const float sx = cfg_.area.x + f.x;
                const float sy = cfg_.area.y + f.y;
                Node n;
                if (cfg_.camera) n.cameraSpace();
                else n.screen();
                n.rect(int32_t(std::lround(sx)), int32_t(std::lround(sy)),
                       int32_t(std::lround(f.w)), int32_t(std::lround(f.h)))
                 .z(cfg_.z - 0.001f)
                 .radius(boxR)
                 .material(MS_MATERIAL_DESKTOP)
                 .desktop(true)
                 .rim(false)
                 .shadow(false)
                 .catchPointer(false)
                 .color(0, 0, 0, 0)
                 .opacity(activeAmount)
                 .instant();
                host_.nodeSet(node, n);
            }
            activeWells.insert(e.path);
        }
        const float pressA = ui_.ease("p:" + e.path, ui_.pressed(id) && !isMoving ? ui_.style().states.press : 0.f, "quick");
        if (pressA > 0.002f) fill(ui_, well, r, fade(selected ? P.colorOnPrimaryContainer : P.colorOnSurface, pressA));
        // Thumbnail / storyboard drawing.
        // For thumbable files (images, videos, PDFs) show a content thumbnail instead of the
        // MIME icon. For videos with a storyboard, cycle frames while the icon is hovered.
        const Box iconBox = {tile.cx() - 24, tile.y + 10, 48, 48};
        bool drewThumb = false;
        if (e.thumbable) {
            bool needWake = false;
            ThumbInfo ti = thumbs_.get(e.path, e.mime, e.mtime, e.size, needWake);
            if (needWake) ui_.wake();
            // Storyboard cycling: advance frame every ~600 ms while hovered.
            if (ti.story && ti.story->valid() && hovered) {
                const uint64_t now = host_.timeMs();
                if (storyIconPath_ != e.path) {
                    storyIconPath_ = e.path;
                    storyFrame_ = 0;
                    storyTick_ = now;
                }
                const int nFrames = ti.story->frames;
                // Determine frame duration from timesMs (use inter-frame delta, default 600 ms)
                int64_t frameDuration = 600;
                if (int(ti.story->timesMs.size()) > storyFrame_ + 1)
                    frameDuration = ti.story->timesMs[storyFrame_ + 1] - ti.story->timesMs[storyFrame_];
                else if (!ti.story->timesMs.empty() && nFrames > 1)
                    frameDuration = ti.story->timesMs.back() / int64_t(nFrames - 1);
                if (int64_t(now - storyTick_) >= frameDuration) {
                    storyFrame_ = (storyFrame_ + 1) % nFrames;
                    storyTick_ = now;
                }
                ui_.wake();  // keep animating
                // Store the frame rect; we'll draw from the sprite with a src rect below.
                storyFrameRect_ = ti.story->frameRect(storyFrame_);
                storySprite_    = ti.story->sprite;
            } else if (storyIconPath_ == e.path && !hovered) {
                storyIconPath_.clear();
                storyFrame_ = 0;
                storyFrameRect_ = SkIRect::MakeEmpty();
                storySprite_    = nullptr;
            }
            // Pick the image to display: storyboard frame > poster > MIME icon fallback.
            sk_sp<SkImage> displayImg;
            SkRect         srcRect;
            bool           hasSrcRect = false;
            if (storySprite_ && !storyFrameRect_.isEmpty() && storyIconPath_ == e.path) {
                displayImg = storySprite_;
                srcRect    = SkRect::Make(storyFrameRect_);
                hasSrcRect = true;
            } else if (ti.image) {
                displayImg = ti.image;
                srcRect    = SkRect::MakeIWH(ti.image->width(), ti.image->height());
                hasSrcRect = true;
            }
            if (displayImg && hasSrcRect) {
                // Subtle drop shadow matching the desktop icon shadow.
                SkPaint sp;
                sp.setAntiAlias(true);
                const uint8_t sa = P.dark ? 110 : 60;
                sp.setColor(SkColorSetARGB(sa, 0, 0, 0));
                sp.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 2.0f));
                const SkRect shadowRect = SkRect::MakeXYWH(iconBox.x, iconBox.y + 1.5f, iconBox.w, iconBox.h);
                ui_.canvas()->drawRRect(SkRRect::MakeRectXY(shadowRect, r, r), sp);

                // Draw with rounded corners matching the icon cell radius,
                // maintaining aspect ratio by cropping outer edges into the square glyph.
                SkPaint p;
                p.setAlphaf(1.f);
                const SkRect cropRect = aspectFillCrop(srcRect, iconBox.sk());
                ui_.canvas()->save();
                ui_.canvas()->clipRRect(SkRRect::MakeRectXY(iconBox.sk(), r, r), true);
                const SkSamplingOptions sampling(SkFilterMode::kLinear, SkMipmapMode::kLinear);
                ui_.canvas()->drawImageRect(displayImg, cropRect, iconBox.sk(), sampling, &p,
                                            SkCanvas::kStrict_SrcRectConstraint);
                ui_.canvas()->restore();
                drewThumb = true;
            }
        }
        if (!drewThumb && !e.glyph.empty()) {
            // Folders, Home and the trash: the kit glyph Files draws, with the icons' shadow
            const uint8_t a = P.dark ? 110 : 60;
            SkPaint layer;
            layer.setImageFilter(SkImageFilters::DropShadow(0.f, 1.5f, 2.f, 2.f, SkColorSetARGB(a, 0, 0, 0), nullptr));
            const SkRect bounds = iconBox.sk().makeOutset(6.f, 6.f);
            ui_.canvas()->saveLayer(&bounds, &layer);
            kit::icon(ui_, e.glyph, iconBox);
            ui_.canvas()->restore();
        } else if (!drewThumb) {
            drawImage(e.icon, iconBox, 1.f, true);
        }
        // The label on a pill of its own, readable over any wallpaper.
        const std::vector<std::string> ls = wrapAnywhere(ui_, e.name, labelFont, kCellW - 18, 2);
        float widest = 0;
        for (const std::string &l : ls) widest = std::max(widest, textWidth(ui_, l, labelFont));
        const float pillW = std::min(kCellW - 8, widest + 10), pillH = float(ls.size()) * lh + 4;
        const float pillA = ui_.ease("lp:" + e.path, selected ? 0.f : 0.8f, "fade");
        if (pillA > 0.002f) fill(ui_, {tile.cx() - pillW / 2, tile.y + 10 + 48 + 6, pillW, pillH}, 6, fade(P.surfaceContainer, pillA));
        const Rgba tc = mix(P.colorOnSurface, P.colorOnPrimaryContainer, ui_.ease("lc:" + e.path, selected ? 1.f : 0.f, "quick"));
        const float firstBase = tile.y + 10 + 48 + 8 + midBaseline(ui_, labelFont, 0, lh);
        lines(ui_, ls, tile.cx(), firstBase, lh, labelFont, tc, Align::Center);
    }
    for (auto it = hoverNodes_.begin(); it != hoverNodes_.end();) {
        if (!activeWells.count(it->first)) {
            if (it->second) host_.nodeDestroy(it->second);
            it = hoverNodes_.erase(it);
        } else {
            ++it;
        }
    }
}

void Desktop::drawCard() {
    const Box card = cardBox();
    if (card.w <= 0) {
        contentH_ = viewH_ = 0;
        return;
    }
    const Palette &P = ui_.pal();
    const bool moving = press_ && press_->moved && (press_->id == "c:move" || press_->id == "c:resize");
    const bool hover = ui_.hit("card", card, kCardRadius, kWheel) || (ui_.pointerIn() && card.contains(ui_.pointer().x(), ui_.pointer().y()));
    const bool chrome = hover || moving;
    const float bgA = moving ? 1.f : cfg_.widgetOpacity;
    if (moving || !drawStyledFrame(ui_.canvas(), FrameKind::Card, card.sk()))  // a bar style's outline (frame_style.hpp)
        rect(ui_, card, kCardRadius, alpha(P.surfaceContainer, bgA), 1, moving ? P.primary : alpha(P.outlineVariant, bgA));

    // The content: a scrolling viewport.
    const Box content = card.inset(kCardPad);
    const float W = content.w;
    viewH_ = content.h;
    const int count = int(files_.shelf.size());
    const Font nameFont = type::bodySmall, commentFont = type::bodySmall.px(11);
    const float nameH = lineHeight(ui_, nameFont), commentH = lineHeight(ui_, commentFont);
    ShelfLayout L;
    {
        const int widest = std::max(1, int(std::floor((W + kColumnGap) / (kMinColumn + kColumnGap))));
        const int fit = std::max(1, int(std::floor((viewH_ - kHeader - kHeaderGap + kRowGap) / (kGridRow + kRowGap))));
        L.columns = std::max(1, std::min({widest, std::max(1, count), int(std::ceil(float(count) / float(fit)))}));
        L.rowsPerColumn = std::max(1, int(std::ceil(float(count) / float(L.columns))));
        L.columnWidth = (W - float(L.columns - 1) * kColumnGap) / float(L.columns);
        float y = kHeader + kHeaderGap, colH = 0;
        for (int i = 0; i < count; ++i) {
            const int col = i / L.rowsPerColumn, row = i % L.rowsPerColumn;
            float h = kGridRow;
            if (L.columns == 1) {
                const svc::ShelfEntry &s = files_.shelf[size_t(i)];
                const int cl = s.comment.empty() ? 0 : int(wrap(ui_, s.comment, commentFont, W - 6 - 26 - 10 - 6 - 36, 2).size());
                h = std::max(kRowHeight, nameH + (cl ? 2 + float(cl) * commentH : 0) + 14);
            }
            if (row == 0) y = kHeader + kHeaderGap;
            L.rows.push_back({float(col) * (L.columnWidth + kColumnGap), y, L.columnWidth, h});
            y += h + kRowGap;
            colH = std::max(colH, y - kRowGap);
        }
        L.height = count ? colH : kHeader + kHeaderGap + lineHeight(ui_, nameFont) * 2;
    }
    contentH_ = std::max(viewH_, L.height);
    scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, contentH_ - viewH_));
    {
        Ui::Scope scope(ui_, content, content.x, content.y - scroll_);
        // The header (room left of it for the move grip).
        label(ui_, count > 0 ? "Shelf · " + std::to_string(count) : "Shelf", {32, 0, W - 64, kHeader}, type::labelMedium, P.colorOnSurfaceVariant);
        if (count == 0) {
            const auto ls = wrap(ui_, "Drop files or folders here to pin them.", nameFont, W, 3);
            lines(ui_, ls, 0, kHeader + kHeaderGap + midBaseline(ui_, nameFont, 0, nameH), nameH, nameFont, P.colorOnSurfaceVariant);
        }
        // Hairlines between the columns, the list's full height.
        const float gridH = L.height - kHeader - kHeaderGap;
        for (int c = 1; c < L.columns && count; ++c) {
            const float x = std::round(float(c) * (L.columnWidth + kColumnGap) - kColumnGap / 2);
            fill(ui_, {x, kHeader + kHeaderGap + 6, 1, std::max(0.f, gridH - 12)}, 0, alpha(P.outlineVariant, 0.6f * P.outlineVariant.a));
        }
        for (int i = 0; i < count; ++i) {
            const svc::ShelfEntry &s = files_.shelf[size_t(i)];
            // Entries glide to their new places when the columns rebalance.
            const Box target = L.rows[size_t(i)];
            Box b{ui_.ease("ex:" + s.path, target.x, "standard", true), ui_.ease("ey:" + s.path, target.y, "standard", true), target.w, target.h};
            const bool lastColumn = i / L.rowsPerColumn == L.columns - 1;
            const Box wash{b.x, b.y, b.w - (lastColumn ? 4.f : 0.f), b.h};
            const std::string id = "e:" + std::to_string(i);
            const bool rowHover = ui_.hit(id, wash, ui_.shapeRadius(b.h), kClick | kDrag);
            const std::string xid = "x:" + std::to_string(i);
            hoverRipple(ui_, "eh:" + s.path, wash, ui_.shapeRadius(b.h), P.surfaceContainerHighest, rowHover || ui_.hovered(xid), 0.8f);
            const float pressA = ui_.ease("ep:" + s.path, ui_.pressed(id) ? ui_.style().states.press : 0.f, "quick");
            if (pressA > 0.002f) fill(ui_, wash, ui_.shapeRadius(b.h), fade(P.colorOnSurface, pressA));
            const float iconY = L.columns > 1 ? b.y + (kGridRow - 26) / 2 : b.y + 7;
            const Box shelfIconBox = {b.x + 6, iconY, 26, 26};
            const float iconOpacity = s.exists ? 1.f : 0.4f;
            // For thumbable files show a content thumbnail in the 26×26 icon slot.
            bool drewShelfThumb = false;
            if (s.thumbable && s.exists) {
                bool needWake = false;
                ThumbInfo ti = thumbs_.get(s.path, s.mime, s.mtime, s.size, needWake);
                if (needWake) ui_.wake();
                if (ti.image) {
                    SkPaint tp;
                    tp.setAlphaf(iconOpacity);
                    const float cr = ui_.shapeRadius(26.f);
                    const SkRect srcRect = SkRect::MakeIWH(ti.image->width(), ti.image->height());
                    const SkRect cropRect = aspectFillCrop(srcRect, shelfIconBox.sk());
                    ui_.canvas()->save();
                    ui_.canvas()->clipRRect(
                        SkRRect::MakeRectXY(shelfIconBox.sk(), cr, cr), true);
                    ui_.canvas()->drawImageRect(
                        ti.image, cropRect, shelfIconBox.sk(),
                        SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &tp,
                        SkCanvas::kStrict_SrcRectConstraint);
                    ui_.canvas()->restore();
                    drewShelfThumb = true;
                }
            }
            if (!drewShelfThumb) {
                drawImage(s.icon, shelfIconBox, iconOpacity);
            }
            // The name, and the comment under it (edited in the shell's app-widgets popout).
            const float tx = b.x + 6 + 26 + 10, tw = std::max(0.f, b.right() - 12 - 15 - 6 - tx);
            const int cl = s.comment.empty() ? 0 : 1;
            std::vector<std::string> cls;
            if (cl) cls = wrap(ui_, s.comment, commentFont, tw, L.columns > 1 ? 1 : 2);
            const float textH = nameH + (cls.empty() ? 0 : 2 + float(cls.size()) * commentH);
            const float ty = b.y + (b.h - textH) / 2;
            const std::string name = s.exists ? s.name : s.name + " (missing)";
            text(ui_, elidedMiddle(ui_, name, nameFont, tw), tx, ty + midBaseline(ui_, nameFont, 0, nameH), nameFont, fade(P.colorOnSurface, s.exists ? 1.f : 0.5f));
            if (!cls.empty()) lines(ui_, cls, tx, ty + nameH + 2 + midBaseline(ui_, commentFont, 0, commentH), commentH, commentFont, P.colorOnSurfaceVariant);
            // ✕ unpins (shown while the row is hovered).
            const bool showX = rowHover || ui_.hovered(xid);
            const float xo = ui_.ease("xo:" + s.path, showX ? 1.f : 0.f, "fade");
            const float xs = ui_.ease("xs:" + s.path, showX ? 1.f : 0.75f, "standard", true);
            const float xcx = b.right() - 12 - 7.5f, xcy = b.cy();
            if (showX) ui_.hit(xid, {xcx - 12 - 4, xcy - 12 - 4, 32, 32}, 16, kClick);
            const bool xHover = ui_.hovered(xid);
            hoverRipple(ui_, "xh:" + s.path, {xcx - 12, xcy - 12, 24, 24}, 12, P.colorOnSurface, xHover);
            if (xo > 0.002f) glyph(ui_, "close", xcx, xcy, 15, fade(xHover ? P.colorOnSurface : P.colorOnSurfaceVariant, xo), 0, 400, 0, xs);
        }
    }
    // The scroll position, when there's something to scroll.
    if (contentH_ > viewH_ + 0.5f) {
        const float ratio = viewH_ / contentH_;
        const float h = std::max(12.f, ratio * viewH_);
        const float y = content.y + (scroll_ / std::max(1.f, contentH_ - viewH_)) * (viewH_ - h);
        fill(ui_, {card.right() - 6, y, 3, h}, 1.5f, alpha(P.outline, 0.7f));
    }
    // Over the card while files are dragged over it.
    if (dropShelf_) {
        rect(ui_, card, kCardRadius, alpha(P.primary, 0.10f), 1.5f, P.primary);
        label(ui_, "Drop to pin on the shelf", card, type::labelLarge.px(13), P.primary, Align::Center);
    }
    // The chrome: move, remove, resize; up from 75 % as it fades in.
    drawWidgetChrome("c", card, chrome);
}

void Desktop::drawWidgetChrome(const std::string &prefix, const Box &card, bool chrome) {
    const Palette &P = ui_.pal();
    const float co = ui_.ease(prefix + ":chrome-o", chrome ? 1.f : 0.f, "fade");
    const float cs = ui_.ease(prefix + ":chrome-s", chrome ? 1.f : 0.75f, "standard", true);
    auto chromeButton = [&](const std::string &id, const char *g, float cx, float cy, uint32_t flags) {
        if (co <= 0.002f) return;
        if (chrome) ui_.hit(id, {cx - kChrome / 2, cy - kChrome / 2, kChrome, kChrome}, kChrome / 2, flags);
        const Box b = Box{cx - kChrome / 2, cy - kChrome / 2, kChrome, kChrome}.scaled(cs);
        rect(ui_, b, b.w / 2, fade(P.surfaceContainerHigh, co), 1, fade(P.outlineVariant, co));
        hoverRipple(ui_, id + "#h", b, b.w / 2, P.surfaceContainerHighest, ui_.hovered(id) || ui_.pressed(id), co);
        glyph(ui_, g, cx, cy, 16 * cs, fade(P.colorOnSurfaceVariant, co));
    };
    chromeButton(prefix + ":move", "drag_pan", card.x + 6 + kChrome / 2, card.y + 6 + kChrome / 2, kDrag);
    chromeButton(prefix + ":remove", "close", card.right() - 6 - kChrome / 2, card.y + 6 + kChrome / 2, kClick);
    chromeButton(prefix + ":resize", "open_in_full", card.right() - 6 - kChrome / 2, card.bottom() - 6 - kChrome / 2, kDrag);
}

void Desktop::drawPluginWidget(desktop::DesktopWidgetPlugin &plugin, const std::string &key) {
    const auto sp = plugin.spec();
    const Box card = widgetBox(key, std::max(1, sp.minCellsW), std::max(1, sp.minCellsH));
    if (card.w <= 0) return;
    const Palette &P = ui_.pal();
    const bool moving = press_ && press_->moved && (press_->id == key + ":move" || press_->id == key + ":resize");
    const bool hover = ui_.hit(key, card, kCardRadius, kWheel) || (ui_.pointerIn() && card.contains(ui_.pointer().x(), ui_.pointer().y()));
    const bool chrome = hover || moving;
    const float bgA = moving ? 1.f : cfg_.widgetOpacity;
    if (moving || !drawStyledFrame(ui_.canvas(), FrameKind::Card, card.sk()))  // a bar style's outline (frame_style.hpp)
        rect(ui_, card, kCardRadius, alpha(P.surfaceContainer, bgA), 1, moving ? P.primary : alpha(P.outlineVariant, bgA));

    SkCanvas *c = ui_.canvas();
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(card.sk(), kCardRadius, kCardRadius), true);
    plugin.render(ui_, card);
    c->restore();

    drawWidgetChrome(key, card, chrome);
}

std::vector<Desktop::MenuItem> Desktop::menuItems() const {
    std::vector<MenuItem> items;
    if (cfg_.showWidgets) items.push_back({"m:widgets", "widgets", "Add Widget…"});
    items.push_back({"m:folder", "folder", "Open Desktop folder"});
    items.push_back({"m:reset", "refresh", "Reset layout"});
    return items;
}

void Desktop::openMenu(float lx, float ly) {
    menuOpen_ = true;
    menuClosing_ = false;
    const auto items = menuItems();
    menuW_ = kMenuW;
    menuH_ = float(items.size()) * kMenuRow + 12.f;
    menuX_ = std::clamp(lx, 4.f, std::max(4.f, cfg_.area.w - menuW_ - 4.f));
    menuY_ = std::clamp(ly, 4.f, std::max(4.f, cfg_.area.h - menuH_ - 4.f));
    // The point inside the menu where the click occurred (the origin for scale grow/shrink)
    menuOriginX_ = std::clamp(lx - menuX_, 0.f, menuW_);
    menuOriginY_ = std::clamp(ly - menuY_, 0.f, menuH_);
    const float screenX = cfg_.area.x + menuX_;
    const float screenY = cfg_.area.y + menuY_;

    if (!menuCanvas_) {
        menuCanvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    }
    if (!menuCanvas_) return;

    // The spawn starts from nothing (paintMenu: the reveal on the hero spring)
    menuUi_.snap("mo", 0.f);

    Node n;
    if (cfg_.camera) n.cameraSpace();
    else n.screen();
    // The node is the card plus a margin: the card and its growing shadow are drawn in the canvas
    // (paintMenu), so the node casts none and rounds nothing; only the card takes the pointer.
    const ms_rect cardRect{int32_t(kMenuPad), int32_t(kMenuPad), int32_t(std::lround(menuW_)), int32_t(std::lround(menuH_))};
    n.rect(int32_t(std::lround(screenX - kMenuPad)), int32_t(std::lround(screenY - kMenuPad)),
           int32_t(std::lround(menuW_ + 2 * kMenuPad)), int32_t(std::lround(menuH_ + 2 * kMenuPad)))
     .z(cfg_.z + 0.05f)
     .catchRects(&cardRect, 1)
     .opacity(1.f)
     .instant();
    host_.nodeSet(menuCanvas_, n);
    host_.canvasSize(menuCanvas_, int32_t(std::lround((menuW_ + 2 * kMenuPad) * float(cfg_.scale))),
                                 int32_t(std::lround((menuH_ + 2 * kMenuPad) * float(cfg_.scale))), false);
    host_.canvasDamage(menuCanvas_);
}

void Desktop::closeMenu() {
    if (!menuOpen_ && !menuClosing_) return;
    menuOpen_ = false;
    menuClosing_ = true;
    if (menuCanvas_) {
        // Disallow clicks while fading out
        host_.nodeSet(menuCanvas_, Node().catchPointer(false).instant());
        host_.canvasDamage(menuCanvas_);
    }
}

void Desktop::destroyMenu() {
    menuOpen_ = false;
    menuClosing_ = false;
    if (menuCanvas_) {
        gpu_.forget(menuCanvas_);
        host_.nodeDestroy(menuCanvas_);
        menuCanvas_ = 0;
        menuGlass_ = false;
    }
    menuUi_.reset();
}

void Desktop::paintMenu(const ms_canvas_target &t) {
    if (!menuCanvas_) return;
    gpu_.keepInPlace(menuCanvas_);  // its glass goes with this very picture
    Gpu::Painting painting(gpu_, menuCanvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = menuW_ > 0 ? float(t.width) / (menuW_ + 2 * kMenuPad) : 1.f;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    c->translate(kMenuPad, kMenuPad);  // the card's own coordinates, inside the margin
    menuUi_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.windowRadius, menuW_, menuH_);

    // The menu's progress (0 gone, 1 settled).
    const float o = menuProgress(menuUi_, "mo", menuOpen_);

    if (o <= 0.002f && !menuOpen_) {
        menuUi_.end();
        c->restore();
        painting.done();
        destroyMenu();
        return;
    }

    // Revealed from the pointer position where the menu opened as a window spawns
    // (kit/menu_motion.hpp), with its shadow drawn in the canvas.
    const float corner = menuCorner(menuUi_, 14);
    const Style::Menu &look = menuUi_.style().menu;
    const bool glass = look.glass && cfg_.theme.glass;
    const auto motion = beginMenuMotion(menuUi_, {0.f, 0.f, menuW_, menuH_}, corner, {menuOriginX_, menuOriginY_}, o, true, true, !glass);
    const Style::Glass g = glass ? look.from.value_or(*look.glass).towards(*look.glass, o) : Style::Glass{};
    drawMenu(corner, glass ? g.tint : 1.f);
    endMenuMotion(menuUi_, motion, !glass);
    menuGlass(glass ? &g : nullptr, motion.shown, motion.alpha);

    menuUi_.end();
    c->restore();
    painting.done();

    if (menuCanvas_) {
        if (menuUi_.moving() || menuClosing_) host_.canvasDamage(menuCanvas_);
    }
}

// The core's glass under what is seen of the menu in this very frame (null: none).
void Desktop::menuGlass(const Style::Glass *g, const SkRRect &shown, float alpha) {
    if (!g && !menuGlass_) return;
    menuGlass_ = g != nullptr;
    const SkRect &r = shown.rect();
    if (!g || r.isEmpty()) {
        host_.nodeSet(menuCanvas_, Node().material(MS_MATERIAL_NONE).rim(false).shapesF(nullptr, 0).instant());
        return;
    }
    const ms_glass_look look{g->band, g->bend, g->curve, g->split, g->light, g->blur, g->brightness, g->saturation};
    host_.nodeGlass(menuCanvas_, &look);
    const ms_fshape s{{r.x() + kMenuPad, r.y() + kMenuPad, r.width(), r.height()}, shown.getSimpleRadii().x(), 0};
    host_.nodeSet(menuCanvas_, Node().material(MS_MATERIAL_DESKTOP).rim(true).opacity(alpha).shapesF(&s, 1).instant());
}

void Desktop::drawMenu(float corner, float tint) {
    const Palette &P = menuUi_.pal();
    const auto items = menuItems();
    const Box panel{0, 0, menuW_, menuH_};
    if (tint < 1) fill(menuUi_, panel, corner, fade(P.surfaceContainer, tint));  // (its glass has an edge)
    else rect(menuUi_, panel, corner, P.surfaceContainer, 1, P.outlineVariant);
    for (size_t i = 0; i < items.size(); ++i) {
        const Box row{6, 6 + float(i) * kMenuRow, menuW_ - 12, kMenuRow};
        const bool hov = menuOpen_ && menuUi_.hit(items[i].id, row, menuUi_.shapeRadius(row.h), kClick);
        hoverRipple(menuUi_, items[i].id + "#h", row, menuUi_.shapeRadius(row.h), tint < 1 ? fade(P.colorOnSurface, 0.12f) : P.surfaceContainerHighest, hov, 1.f);
        glyph(menuUi_, items[i].icon, row.x + 10 + 9, row.cy(), 18, P.colorOnSurfaceVariant);
        label(menuUi_, items[i].label, {row.x + 10 + 18 + 10, row.y, row.w - 48, row.h}, type::bodyMedium.px(13), P.colorOnSurface);
    }
}

std::vector<Desktop::WidgetOption> Desktop::widgetOptions() const {
    std::vector<WidgetOption> out;
    out.push_back({kShelfKey, "shelf", "Desktop Shelf", "Pin files & folders for quick access", "view_list", kShelfW, kShelfH, kShelfMinW, kShelfMinH});
    for (auto *p : widgetPlugins_) {
        if (!p) continue;
        const auto sp = p->spec();
        out.push_back({"w:" + sp.id, sp.id, sp.title.empty() ? sp.id : sp.title, "Desktop widget",
                       sp.iconName.empty() ? "widgets" : sp.iconName,
                       std::max(1, sp.defaultCellsW), std::max(1, sp.defaultCellsH),
                       std::max(1, sp.minCellsW), std::max(1, sp.minCellsH)});
    }
    return out;
}

Box Desktop::pickerCardBox(float *listH) const {
    const auto opts = widgetOptions();
    const float w = std::min(kPickerW, std::max(240.f, cfg_.area.w - 32.f));
    const float naturalList = float(opts.size()) * kPickerRowH + std::max(0, int(opts.size()) - 1) * kPickerRowGap;
    const float maxH = std::max(180.f, cfg_.area.h - 48.f);
    const float h = std::min(maxH, kPickerHeaderH + naturalList + kPickerPad);
    if (listH) *listH = naturalList;
    return {(cfg_.area.w - w) * 0.5f, (cfg_.area.h - h) * 0.5f, w, h};
}

void Desktop::openPicker(float lx, float ly, int cx, int cy) {
    if (!cfg_.showWidgets || !cfg_.visible || cfg_.area.w <= 0 || cfg_.area.h <= 0) return;
    pickerOpen_ = true;
    pickerClosing_ = false;
    pickerScroll_ = 0.f;
    pickerCellX_ = std::clamp(cx, 0, std::max(0, cols_ - 1));
    pickerCellY_ = std::clamp(cy, 0, std::max(0, rows_ - 1));
    pickerOriginX_ = std::clamp(lx, 0.f, cfg_.area.w);
    pickerOriginY_ = std::clamp(ly, 0.f, cfg_.area.h);

    if (!pickerCanvas_) {
        pickerCanvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    }
    if (!pickerCanvas_) return;

    pickerUi_.snap("po", 0.f);

    // Desktop-level modal: above desktop canvas & context menu, strictly below windows,
    // and NOT marked desktop(true) so it never contributes to desktop picture / desktop damage.
    Node n;
    if (cfg_.camera) n.cameraSpace();
    else n.screen();
    n.rect(int32_t(std::lround(cfg_.area.x)), int32_t(std::lround(cfg_.area.y)),
           int32_t(std::lround(cfg_.area.w)), int32_t(std::lround(cfg_.area.h)))
     .z(cfg_.z + 0.06f)
     .catchPointer(true)
     .opacity(1.f)
     .desktop(false)
     .instant();
    host_.nodeSet(pickerCanvas_, n);
    host_.canvasSize(pickerCanvas_, int32_t(std::lround(cfg_.area.w * float(cfg_.scale))),
                                   int32_t(std::lround(cfg_.area.h * float(cfg_.scale))), false);
    host_.canvasDamage(pickerCanvas_);
}

void Desktop::closePicker(bool immediate) {
    if (!pickerOpen_ && !pickerClosing_) return;
    if (immediate) {
        destroyPicker();
        return;
    }
    pickerOpen_ = false;
    pickerClosing_ = true;
    if (pickerCanvas_) {
        host_.nodeSet(pickerCanvas_, Node().catchPointer(false).instant());
        host_.canvasDamage(pickerCanvas_);
    }
}

void Desktop::destroyPicker() {
    pickerOpen_ = false;
    pickerClosing_ = false;
    pickerScroll_ = pickerContentH_ = pickerViewH_ = 0.f;
    if (pickerCanvas_) {
        gpu_.forget(pickerCanvas_);
        host_.nodeDestroy(pickerCanvas_);
        pickerCanvas_ = 0;
    }
    pickerUi_.reset();
}

void Desktop::dismissModal() {
    destroyMenu();
    destroyPicker();
}

void Desktop::onPickerEvent(const Event &e) {
    if (!e || e.kind != Event::Click) return;
    if (e.is("p:backdrop") || e.is("p:close")) {
        closePicker(false);
        return;
    }
    std::string rest;
    if (e.under("p:add:", &rest)) {
        const auto opts = widgetOptions();
        for (const auto &opt : opts) {
            if (opt.key == rest && !saved_.count(opt.key)) {
                addWidget(opt.key, opt.defW, opt.defH, opt.minW, opt.minH, pickerCellX_, pickerCellY_);
                syncNode();
                closePicker(false);
                return;
            }
        }
    }
}

void Desktop::paintPicker(const ms_canvas_target &t) {
    if (!pickerCanvas_) return;
    Gpu::Painting painting(gpu_, pickerCanvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = cfg_.area.w > 0 ? float(t.width) / cfg_.area.w : 1.f;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    pickerUi_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.windowRadius, cfg_.area.w, cfg_.area.h);

    const float p = pickerUi_.easeHero("po", pickerOpen_ ? 1.f : 0.f);
    if (p <= 0.002f && !pickerOpen_) {
        pickerUi_.end();
        c->restore();
        painting.done();
        destroyPicker();
        return;
    }

    const Box card = pickerCardBox(&pickerContentH_);
    if (pickerOpen_) pickerUi_.hit("p:backdrop", {0.f, 0.f, cfg_.area.w, cfg_.area.h}, 0.f, kClick | kNoHover);
    fill(pickerUi_, {0.f, 0.f, cfg_.area.w, cfg_.area.h}, 0.f, Rgba{0.f, 0.f, 0.f, 0.28f * p});

    const auto motion = beginMenuMotion(pickerUi_, MenuMotion::Reveal, card, kPickerRadius,
                                        {pickerOriginX_, pickerOriginY_}, p, true, true);
    drawPicker();
    endMenuMotion(pickerUi_, motion);

    pickerUi_.end();
    c->restore();
    painting.done();

    if (pickerCanvas_ && (pickerUi_.moving() || pickerClosing_)) host_.canvasDamage(pickerCanvas_);
}

void Desktop::drawPicker() {
    const Palette &P = pickerUi_.pal();
    const Box card = pickerCardBox(&pickerContentH_);
    rect(pickerUi_, card, kPickerRadius, P.surfaceContainer, 1, P.outlineVariant);

    // Header
    const float hx = card.x + kPickerPad;
    const float hy = card.y + kPickerPad;
    fill(pickerUi_, {hx, hy + 2, 34, 34}, 10, alpha(P.primaryContainer, 0.9f));
    glyph(pickerUi_, "widgets", hx + 17, hy + 19, 18, P.colorOnPrimaryContainer);
    label(pickerUi_, "Add Widget", {hx + 44, hy, card.w - 44 - 44 - kPickerPad, 20}, type::titleSmall.px(15), P.colorOnSurface);
    label(pickerUi_, "Choose a widget for your desktop", {hx + 44, hy + 20, card.w - 44 - 44 - kPickerPad, 16}, type::bodySmall.px(11), P.colorOnSurfaceVariant);
    if (pickerOpen_) pickerUi_.hit("p:close", {card.right() - kPickerPad - 32, hy + 2, 32, 32}, 16, kClick);
    const bool closeHov = pickerUi_.hovered("p:close") || pickerUi_.pressed("p:close");
    hoverRipple(pickerUi_, "p:close#h", {card.right() - kPickerPad - 32, hy + 2, 32, 32}, 16, P.surfaceContainerHighest, closeHov, 1.f);
    glyph(pickerUi_, "close", card.right() - kPickerPad - 16, hy + 18, 18, closeHov ? P.colorOnSurface : P.colorOnSurfaceVariant);

    // Scrollable widget list
    const Box listBox{card.x + kPickerPad, card.y + kPickerHeaderH, card.w - 2 * kPickerPad, card.h - kPickerHeaderH - kPickerPad};
    pickerViewH_ = std::max(0.f, listBox.h);
    pickerScroll_ = std::clamp(pickerScroll_, 0.f, std::max(0.f, pickerContentH_ - pickerViewH_));

    SkCanvas *c = pickerUi_.canvas();
    c->save();
    c->clipRect(listBox.sk(), true);

    const auto opts = widgetOptions();
    float ry = listBox.y - pickerScroll_;
    for (const auto &opt : opts) {
        const Box row{listBox.x, ry, listBox.w, kPickerRowH};
        ry += kPickerRowH + kPickerRowGap;
        if (row.bottom() < listBox.y || row.y > listBox.bottom()) continue;

        const bool added = saved_.count(opt.key) > 0;
        const std::string hitId = "p:add:" + opt.key;
        const bool hov = !added && pickerOpen_ && pickerUi_.hit(hitId, row, 12, kClick);
        rect(pickerUi_, row, 12, hov ? P.surfaceContainerHighest : P.surfaceContainerHigh, 1,
             hov ? alpha(P.primary, 0.55f) : alpha(P.outlineVariant, 0.6f));

        const Box iconBox{row.x + 12, row.cy() - 18, 36, 36};
        fill(pickerUi_, iconBox, 10, added ? alpha(P.surfaceContainer, 0.8f) : alpha(P.primaryContainer, 0.85f));
        glyph(pickerUi_, opt.icon, iconBox.cx(), iconBox.cy(), 19, added ? P.colorOnSurfaceVariant : P.colorOnPrimaryContainer);

        const float textX = iconBox.right() + 12;
        const float badgeW = added ? 76.f : 64.f;
        const float textW = std::max(40.f, row.right() - 12 - badgeW - 8 - textX);
        label(pickerUi_, opt.title, {textX, row.y + 11, textW, 20}, type::labelLarge.px(13), P.colorOnSurface);
        const std::string sub = opt.subtitle + " · " + std::to_string(opt.defW) + "×" + std::to_string(opt.defH);
        label(pickerUi_, sub, {textX, row.y + 33, textW, 18}, type::bodySmall.px(11), P.colorOnSurfaceVariant);

        const Box pill{row.right() - 12 - badgeW, row.cy() - 14, badgeW, 28};
        if (added) {
            fill(pickerUi_, pill, 14, alpha(P.surfaceContainer, 0.9f));
            glyph(pickerUi_, "check", pill.x + 14, pill.cy(), 15, P.colorOnSurfaceVariant);
            label(pickerUi_, "Added", {pill.x + 24, pill.y, pill.w - 28, pill.h}, type::labelSmall.px(11), P.colorOnSurfaceVariant);
        } else {
            fill(pickerUi_, pill, 14, hov ? P.primary : alpha(P.primary, 0.16f));
            const Rgba fg = hov ? P.colorOnPrimary : P.primary;
            glyph(pickerUi_, "add", pill.x + 15, pill.cy(), 15, fg);
            label(pickerUi_, "Add", {pill.x + 25, pill.y, pill.w - 29, pill.h}, type::labelSmall.px(11), fg);
        }
    }
    c->restore();

    if (pickerContentH_ > pickerViewH_ + 0.5f) {
        const float ratio = pickerViewH_ / pickerContentH_;
        const float sh = std::max(16.f, ratio * pickerViewH_);
        const float sy = listBox.y + (pickerScroll_ / std::max(1.f, pickerContentH_ - pickerViewH_)) * (pickerViewH_ - sh);
        fill(pickerUi_, {card.right() - 6, sy, 3, sh}, 1.5f, alpha(P.outline, 0.65f));
    }
}

void Desktop::draw() {
    const Palette &P = ui_.pal();
    // Empty desktop: a click drops the selection, a right click opens the menu.
    ui_.hit("bg", {0, 0, cfg_.area.w, cfg_.area.h}, 0, kClick | kRightClick | kNoHover);
    // The grid, only while something is being moved or resized.
    if (preview_) {
        for (int cx = 0; cx < cols_; ++cx)
            for (int cy = 0; cy < rows_; ++cy) stroke(ui_, cellBox({cx, cy, 1, 1}).inset(2), 10, 1, alpha(P.outlineVariant, 0.6f * P.outlineVariant.a));
    }
    drawIcons();
    if (preview_) fill(ui_, cellBox(preview_->cell).inset(2), 12, alpha(preview_->ok ? P.primary : P.errorColor, 0.25f));
    drawCard();
    if (cfg_.showWidgets) {
        for (auto *plugin : widgetPlugins_) {
            if (!plugin) continue;
            drawPluginWidget(*plugin, "w:" + plugin->spec().id);
        }
    }
    // Files over the desktop itself go into the desktop folder.
    if (dropDesktop_) {
        const Box b{8, 8, cfg_.area.w - 16, cfg_.area.h - 16};
        rect(ui_, b, 20, alpha(P.primary, 0.06f), 1.5f, P.primary);
        label(ui_, dropFromShelf_ ? "Drop to copy to the Desktop folder" : "Drop to put on the Desktop", {b.x, b.bottom() - 24 - 20, b.w, 20}, type::labelLarge.px(13),
              P.primary, Align::Center);
    }
}

void Desktop::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = cfg_.area.w > 0 ? float(t.width) / cfg_.area.w : 1.f;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    imageBudget_ = 8;
    thumbs_.frame(6);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.windowRadius, cfg_.area.w, cfg_.area.h);
    if (cfg_.visible) draw();
    ui_.end();
    c->restore();
    painting.done();
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

std::string Desktop::describe() const {
    std::ostringstream o;
    o << "desktop " << (canvas_ ? "up" : "down") << " area " << cfg_.area.x << "," << cfg_.area.y << " " << cfg_.area.w << "x" << cfg_.area.h << " grid " << cols_ << "x" << rows_
      << " icons " << files_.icons.size() << " shelf " << files_.shelf.size() << " folder " << (files_.folder.empty() ? "(none)" : files_.folder) << "\n";
    for (const auto &[k, c] : placed_) {
        o << "  " << k << " ";
        if (c) o << c->x << "," << c->y << " " << c->w << "x" << c->h << "\n";
        else o << "(no room)\n";
    }
    for (const svc::ShelfEntry &s : files_.shelf) o << "  shelf " << s.path << (s.exists ? "" : " (missing)") << (s.comment.empty() ? "" : " — " + s.comment) << "\n";
    return o.str();
}

}  // namespace stillwater::ui
