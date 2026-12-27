// The item page (app.hpp, ItemPage): an item opened like a web page of it by a right click.
//
//   ┌ ← back   In Downloads · 4 of 37                       ‹  ›  ⛶ ┐
//   │ ┌───────────────┐  KIND                                         │
//   │ │               │  Name of the item                             │
//   │ │    preview    │  12 MB · Today, 10:42                         │
//   │ │               │  Location / Modified / Owner / ...            │
//   │ └───────────────┘  [Open] [Open with…] [Copy] … [Move to trash] │
//   │ Look (folders): colour swatches, symbols                        │
//   │ Inside (folders) · Package (.rpm/.deb) · Program · Text         │
//   └─────────────────────────────────────────────────────────────────┘
//
// The buttons are the menu's own entries (menuEntries) under their own ids, so a click goes
// through the same dispatch as a menu row (onButton), and pageAfterAction() decides whether the
// page stays (copy, bookmark), moves on (trash: the next item) or closes. The neighbours are drawn
// beside it while it's swiped, with "peek/" ids that do nothing.
#include "app.hpp"
#include "spawn.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;

namespace {
constexpr float kHeaderH = 56.f;
constexpr float kGap = 36.f;          // between a page and its neighbour while swiping
constexpr float kMaxColW = 1120.f;

// Wrapped to maxW at spaces or, in a long name or path, after / - _ . or anywhere; paragraphs kept;
// the last line elided
std::vector<std::string> wrapText(Ui &ui, const std::string &s, Font f, float maxW, int maxLines) {
    std::vector<std::string> out;
    if (maxW < 8.f || maxLines <= 0) return out;
    size_t start = 0;
    while (start <= s.size() && int(out.size()) < maxLines) {
        const size_t nl = s.find('\n', start);
        const std::string para = s.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        size_t pos = 0;
        do {
            if (int(out.size()) == maxLines - 1) {
                // The last line: the rest of everything, elided
                std::string rest = para.substr(pos);
                if (nl != std::string::npos) rest += " …";
                out.push_back(elided(ui, rest, f, maxW));
                return out;
            }
            size_t end = pos, lastBreak = std::string::npos;
            for (size_t i = pos; i < para.size();) {
                size_t n = i + 1;
                while (n < para.size() && (static_cast<unsigned char>(para[n]) & 0xC0) == 0x80) ++n;
                if (textWidth(ui, para.substr(pos, n - pos), f) > maxW) break;
                end = n;
                const char c = para[i];
                if (c == ' ' || c == '/' || c == '-' || c == '_' || c == '.') lastBreak = n;
                i = n;
            }
            if (end == pos) end = std::min(para.size(), pos + 1);
            else if (end < para.size() && lastBreak != std::string::npos && lastBreak > pos + (end - pos) / 3) end = lastBreak;
            std::string line = para.substr(pos, end - pos);
            while (!line.empty() && line.back() == ' ') line.pop_back();
            out.push_back(line);
            pos = end;
            while (pos < para.size() && para[pos] == ' ') ++pos;
        } while (pos < para.size() && int(out.size()) < maxLines);
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return out;
}

std::string locationLabel(const std::string &path) {
    const auto parent = std::filesystem::path(path).parent_path();
    const std::string name = parent.filename().string();
    if (parent.string() == FsModel::getHomeDir()) return "Home";
    return name.empty() ? parent.string() : name;
}
}  // namespace

// For folder_page.cpp
std::vector<std::string> pageWrapText(Ui &ui, const std::string &s, Font f, float maxW, int maxLines) {
    return wrapText(ui, s, f, maxW, maxLines);
}

// ── State ──

int App::pageIndex() const {
    if (page_.path.empty()) return -1;
    const auto &items = fsModel_.items();
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].path == page_.path) return int(i);
    return -1;
}

int App::pageNeighbour(int dir) const {
    const int cur = pageIndex();
    if (cur < 0 || page_.selection) return -1;
    const auto order = visualIndices();
    const auto at = std::find(order.begin(), order.end(), size_t(cur));
    if (at == order.end()) return -1;
    // Selected only: on past what isn't in the selection it was opened from
    const auto &items = fsModel_.items();
    const bool filtered = pageFiltered();
    for (long pos = long(at - order.begin()) + dir; pos >= 0 && pos < long(order.size()); pos += dir) {
        const size_t i = order[size_t(pos)];
        if (!filtered || page_.pool.count(items[i].path)) return int(i);
    }
    return -1;
}

kit::Box App::pageArea() const {
    // Full screen, the page is the whole window; else it covers the view, the details and the status line
    if (wl_.fullscreen) return {0.f, 0.f, float(wl_.width), float(wl_.height)};
    return {contentLeft_, kTitlebarH, std::max(1.f, float(wl_.width) - contentLeft_), std::max(1.f, float(wl_.height) - kTitlebarH)};
}

void App::openPage(int itemIndex, bool selection) {
    const auto &items = fsModel_.items();
    if (itemIndex < 0 || itemIndex >= int(items.size())) return;
    const std::string path = items[size_t(itemIndex)].path;
    contextMenuOpen_ = false;
    if (focus_) focus(0);
    page_.open = true;
    termOpen_ = false;  // the terminal starts folded on every page
    termFocus_ = false;
    page_.selection = selection && selectionCount() > 1;
    page_.path = page_.shownPath = path;
    page_.scroll = page_.maxScroll = 0.f;
    page_.swipe = 0.f;
    page_.swiping = page_.mouseDown = page_.mouseMoved = false;
    page_.axis = 0;
    page_.openWith = page_.openWithReveal = false;
    page_.pool.clear();
    page_.selectedOnly = true;
    pageResetFolder();
    const auto tr = tileRects_.find(path);
    page_.from = tr != tileRects_.end() ? tr->second : kit::Box{};
    if (!page_.selection) {
        if (selectionCount() > 1 && isSelected(path)) {
            // One of a selection: the selection stays, and the page steps through it (Selected only)
            page_.pool.insert(selectedPaths_.begin(), selectedPaths_.end());
        } else {
            // The page's item is the selection, as the viewer keeps it: closing leaves you on it
            selectedPaths_ = {path};
            selectedItem_ = selectAnchor_ = lastToggledItem_ = itemIndex;
        }
    }
    ui_.snap("page/slide", 0.f);
    requestPeek(items[size_t(itemIndex)]);
    dirty_ = true;
}

void App::closePage() {
    if (!page_.open) return;
    page_.open = false;
    termFocus_ = false;
    if (focus_ >= 7 && focus_ <= 10) focus(0);  // a document page's field (its note is kept)
    pageVideoStop(true);                         // where it was left is kept
    page_.pic.reset();
    page_.openWith = false;
    page_.swiping = page_.mouseDown = page_.mouseMoved = false;
    const int idx = pageIndex();
    if (idx >= 0 && !page_.selection) ensureItemVisible(idx);
    // It shrinks back into the tile the item has now (it may have been swiped to another)
    const auto tr = tileRects_.find(page_.shownPath);
    page_.from = tr != tileRects_.end() ? tr->second : kit::Box{};
    dirty_ = true;
}

void App::pageStep(int dir) {
    const int n = pageNeighbour(dir);
    const float w = page_.width + kGap;
    if (n < 0) {
        ui_.snap("page/slide", dir > 0 ? -48.f : 48.f);  // the end: a nudge that springs back
        dirty_ = true;
        return;
    }
    // The neighbour was at ±w + the drag: it carries on from there to the middle
    const float now = page_.swiping ? page_.swipe : ui_.ease("page/slide", 0.f, "emphasized", true);
    ui_.snap("page/slide", now + (dir > 0 ? w : -w));
    page_.swiping = false;
    page_.swipe = 0.f;
    const auto &items = fsModel_.items();
    page_.path = page_.shownPath = items[size_t(n)].path;
    termOpen_ = false;  // folded on each item's page
    termFocus_ = false;
    page_.scroll = 0.f;
    page_.openWith = false;
    pageResetFolder();
    if (!pagePooled()) {
        selectedPaths_ = {page_.path};
        selectedItem_ = selectAnchor_ = lastToggledItem_ = n;
    }
    ensureItemVisible(n);
    requestPeek(items[size_t(n)]);
    dirty_ = true;
}

void App::pageSwipeEnd() {
    const float thr = std::min(160.f, page_.width * 0.16f);
    const float s = page_.swipe;
    page_.axis = 0;
    if (s < -thr && pageNeighbour(1) >= 0) pageStep(1);
    else if (s > thr && pageNeighbour(-1) >= 0) pageStep(-1);
    else {
        ui_.snap("page/slide", s);  // back where it was, on the spring
        page_.swiping = false;
        page_.swipe = 0.f;
    }
    dirty_ = true;
}

void App::pageSetStyle(const std::string &dir, folder_style::Style st) {
    std::string err;
    if (!folder_style::write(dir, st, &err)) { toastError(err.empty() ? "Couldn’t keep the folder’s look" : err); return; }
    fsModel_.refresh();   // its icon name carries the look
    dirty_ = true;
}

// What happens to the page after one of its buttons went through the menu's dispatch
void App::pageAfterAction(const std::string &id, const std::string &next) {
    if (!page_.open) return;
    if (id == "menu/trash") {
        // Culling: on to the next one, as a photo viewer does
        if (!next.empty() && pageIndex() < 0) {
            const bool pooled = pagePooled();
            page_.pool.erase(page_.path);
            selectedPaths_.erase(page_.path);
            page_.path = page_.shownPath = next;
            page_.openWith = false;
            pageResetFolder();
            for (size_t i = 0; i < fsModel_.items().size(); ++i)
                if (fsModel_.items()[i].path == next) {
                    if (!pooled) {
                        selectedPaths_ = {next};
                        selectedItem_ = selectAnchor_ = lastToggledItem_ = int(i);
                    }
                    requestPeek(fsModel_.items()[i]);
                    break;
                }
            page_.scroll = 0.f;
            ui_.snap("page/slide", page_.width * 0.25f);
        } else if (pageIndex() < 0 || page_.selection) {
            closePage();
        }
        return;
    }
    if (id == "menu/copy" || id == "menu/cut" || id == "menu/copypath") {
        toastInfo(id == "menu/cut" ? "Cut: paste it where it goes" : id == "menu/copy" ? "Copied" : "Path copied");
        return;
    }
    static const char *const kStays[] = {"menu/bookmark/add_item", "menu/bookmark/remove_item", "menu/pkg/install",
                                         "menu/pkg/remove", "menu/pkg/open", "menu/pkg/busy", "menu/exec/run",
                                         "menu/exec/terminal", "menu/appimage/install", "menu/win/run", "menu/win/wine",
                                         "menu/win/proton", "menu/win/shared", "menu/win/isolated", "menu/win/lutris"};
    for (const char *k : kStays)
        if (id == k) return;
    closePage();
}

// The page's own clicks (the menu entries go on to onButton's dispatch). true: nothing else takes it.
bool App::pageButton(const kit::Event &e, uint32_t b, bool down) {
    const Box A = pageArea();
    // A drag across the page (not on a button) swipes it
    if (b == Ui::kLeftButton && !down && page_.mouseDown) {
        page_.mouseDown = false;
        if (page_.mouseMoved) {
            page_.mouseMoved = false;
            pageSwipeEnd();
            return true;  // not a click on whatever it ended over
        }
    }
    if (b == Ui::kLeftButton && down && !page_.selection && (e.is("page/bg") || e.is("page/hero"))) {
        page_.mouseDown = true;
        page_.mouseMoved = false;
        page_.mouseStartX = float(px_);
        page_.mouseStartSwipe = 0.f;
    }
    // Outside it: the sidebar takes the click and the page goes; the titlebar's buttons work
    if (down && (px_ < A.x || py_ < A.y)) {
        if (px_ < A.x && py_ >= kTitlebarH) closePage();
        return false;
    }
    // Declarative inspector plugin actions ("page/inspector/<action-id>").
    if (e.kind == kit::Event::Click && e.under("page/inspector/")) {
        const std::string aid = e.id.substr(std::strlen("page/inspector/"));
        const int cur = pageIndex();
        if (cur >= 0 && cur < int(fsModel_.items().size())) {
            handleInspectorAction(aid, fsModel_.items()[size_t(cur)].path);
        }
        return true;
    }
    // The terminal's own (its cells take presses, drags and releases)
    if (pageTermButton(e, b, down)) return true;
    // A press anywhere else on the page: the keyboard back to the page
    if (down && termFocus_ && !e.under("page/term/")) { termFocus_ = false; dirty_ = true; }
    // A document page's own (its fields take the keyboard on the press)
    if (pagePermsButton(e)) return true;
    if (docPageButton(e, b, down, pageIndex())) return true;
    if (e.kind == kit::Event::Click && e.is("page/doc/origin")) {  // a plain page's source card
        const std::string &url = pageOriginUrl_;
        if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) spawnDetached({"xdg-open", url});
        return true;
    }
    if (e.kind != Event::Click) return e.under("page/") || e.under("peek/");
    if (e.under("peek/")) return true;
    // The Look popover goes with any click that isn't in it
    if (page_.lookOpen && !e.is("page/look") && !e.under("page/look/") && !e.under("page/color/") && !e.under("page/symbol/")) {
        page_.lookOpen = false;
        dirty_ = true;
    }
    if (e.is("nav/back")) { closePage(); return true; }
    if (e.is("nav/forward") || e.is("nav/up")) { closePage(); return false; }

    const int idx = pageIndex();
    const auto &items = fsModel_.items();
    std::string tail;
    if (e.is("page/close")) closePage();
    else if (e.is("page/prev")) pageStep(-1);
    else if (e.is("page/next")) pageStep(1);
    else if (e.is("page/fullscreen")) {
        if (wl_.fullscreen) toggleFullscreen();
        else pageGallery();
    }
    else if (e.is("page/closewin")) wl_.running = false;
    else if (e.is("page/bg") || e.is("page/ow/card")) {}
    else if (e.is("page/selonly")) page_.selectedOnly = !page_.selectedOnly;
    else if (e.is("page/ow/close")) page_.openWith = false;
    else if (e.is("page/ow/default")) openWithMakeDefault_ = !openWithMakeDefault_;
    else if (e.under("page/ow/app/", &tail)) {
        const size_t k = size_t(std::atoi(tail.c_str()));
        if (k < openWithApps_.size()) {
            openWithChosenApp_ = int(k);
            confirmOpenWith();
            closePage();  // as Open does
        }
    }
    else if (e.is("page/hero")) {
        if (idx < 0) { closePage(); return true; }
        const FileItem it = items[size_t(idx)];
        const std::string kind = it.isDir ? "" : MediaViewer::detectViewerKind(it.path, it.mime);
        closePage();
        if (!it.isDir && MediaViewer::isSupported(kind)) mediaViewer_.open(it.path, visibleItems(), {}, true);
        else openItem(idx);
    }
    else if (e.under("page/color/", &tail) || e.under("page/symbol/", &tail)) {
        if (idx >= 0 && items[size_t(idx)].isDir) {
            const std::string dir = items[size_t(idx)].path;
            folder_style::Style st = folder_style::read(dir);
            (e.under("page/color/") ? st.color : st.symbol) = tail == "none" ? std::string() : tail;
            pageSetStyle(dir, st);
        }
    }
    else if (e.under("page/child/", &tail)) {
        // An entry of the folder: into the folder, on that entry's page (pages link to pages)
        ItemPage::Peek::Entry en;
        {
            std::lock_guard lk(page_.peek->mu);
            const size_t k = size_t(std::atoi(tail.c_str()));
            if (k < page_.peek->peek.entries.size()) en = page_.peek->peek.entries[k];
        }
        if (!en.path.empty() && idx >= 0) pageOpenInside(items[size_t(idx)].path, en.path);
    }
    else if (e.is("page/opendir")) {
        if (idx >= 0) {
            const std::string dir = items[size_t(idx)].path;
            closePage();
            navigateTo(dir);
        }
    }
    else if (folderPageButton(e, idx)) {}
    else return false;
    dirty_ = true;
    return true;
}

// ── Open with, in the page ──

void App::pageToggleOpenWith() {
    if (page_.openWith) { page_.openWith = false; dirty_ = true; return; }
    std::vector<std::string> paths;
    if (page_.selection) paths = getSelectedPaths();
    else if (const int idx = pageIndex(); idx >= 0) paths = {fsModel_.items()[size_t(idx)].path};
    if (paths.empty()) return;
    prepareOpenWith(paths);
    page_.openWith = page_.openWithReveal = true;
    dirty_ = true;
}

// A card of the apps that say they open it: a click opens it in that one. Under them "Always use
// for <kind>", which a click on an app then makes its default.
float App::pageOpenWithPanel(float x, float y, float w) {
    const auto &P = ui_.pal();
    const float rowH = 46.f, pad = 12.f;
    const bool hasApps = !openWithApps_.empty();
    const float listH = hasApps ? float(openWithApps_.size()) * (rowH + 2.f) - 2.f : 26.f;
    const float h = pad + 36.f + 6.f + listH + (hasApps ? 10.f + 30.f : 0.f) + pad;
    const Box card{x, y, w, h};
    fill(ui_, card, 20.f, P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer);
    ui_.hit("page/ow/card", card, 20.f, kClick | kNoHover);

    float cy = y + pad;
    glyph(ui_, "apps", x + pad + 14.f, cy + 18.f, 20, P.primary);
    const std::string kindText = openWithTargetKind_.empty() ? "this kind of file" : openWithTargetKind_;
    const std::string title = openWithTargetPaths_.size() > 1 ? "Open " + std::to_string(openWithTargetPaths_.size()) + " items with" : "Open with";
    text(ui_, elided(ui_, title, type::titleSmall, w - 110.f), x + pad + 36.f, midBaseline(ui_, type::titleSmall, cy, 36.f), type::titleSmall,
         P.colorOnSurface);
    iconButton(ui_, "page/ow/close", x + w - pad - 32.f, cy + 2.f,
               {.icon = "close", .size = 32, .radius = ui_.shapeRadius(32), .zoomHover = true, .tip = "Close (Esc)"});
    cy += 36.f + 6.f;

    if (!hasApps) {
        text(ui_, elided(ui_, "No installed app says it opens " + kindText + ".", type::bodyMedium, w - pad * 2.f), x + pad + 4.f,
             midBaseline(ui_, type::bodyMedium, cy, 26.f), type::bodyMedium, P.colorOnSurfaceVariant);
        return card.bottom();
    }
    for (size_t i = 0; i < openWithApps_.size(); ++i) {
        const auto &app = openWithApps_[i];
        const Box rb{x + 6.f, cy, w - 12.f, rowH};
        listRow(ui_, "page/ow/app/" + std::to_string(i), rb,
                {.text = app.name, .trailingText = app.isDefault ? "Default" : "", .radius = rowH / 2.f, .leftPadding = 52.f,
                 .flags = kClick, .itemKey = app.id});
        if (sk_sp<SkImage> img = kit::iconImage(app.icon, 56))
            ui_.canvas()->drawImageRect(img, SkRect::MakeXYWH(rb.x + 14.f, rb.cy() - 14.f, 28.f, 28.f), SkSamplingOptions(SkFilterMode::kLinear));
        else
            glyph(ui_, "apps", rb.x + 28.f, rb.cy(), 22, P.primary);
        cy += rowH + 2.f;
    }
    cy += 10.f;
    // Always use: taken by the click on an app
    const Box chk{x + 6.f, cy, w - 12.f, 30.f};
    stateLayer(ui_, "page/ow/default", chk, 15.f, P.colorOnSurface, {.zoomHover = false});
    const Box ind{chk.x + 12.f, chk.cy() - 9.f, 18.f, 18.f};
    if (openWithMakeDefault_) {
        fill(ui_, ind, 4.f, P.primary);
        glyph(ui_, "check", ind.cx(), ind.cy(), 14, P.colorOnPrimary);
    } else {
        stroke(ui_, ind, 4.f, 2.f, fade(P.colorOnSurfaceVariant, 0.7f));
    }
    text(ui_, elided(ui_, "Always use for " + kindText, type::bodyMedium, chk.w - 50.f), ind.right() + 10.f,
         midBaseline(ui_, type::bodyMedium, chk.y, chk.h), type::bodyMedium, P.colorOnSurface);
    return card.bottom();
}

// ── Peek: what's read off the window's thread ──

void App::requestPeek(const FileItem &f) {
    const std::string key = f.path + "\n" + std::to_string(f.mtimeSec) + "\n" + std::to_string(f.sizeBytes);
    auto box = page_.peek;
    {
        std::lock_guard lk(box->mu);
        if (box->peek.key == key) return;
        box->peek = {};
        box->peek.key = key;
    }
    const bool isDir = f.isDir;
    const std::string kind = MediaViewer::detectViewerKind(f.path, f.mime);
    const bool text = !isDir && (kind == "text" || kind == "markdown" || f.mime.rfind("text/", 0) == 0 ||
                                 programKind(f) == programs::Kind::Script) && f.sizeBytes < 64 * 1024 * 1024;
    if ((!isDir && !text) || f.path.empty() || f.path[0] != '/') {
        std::lock_guard lk(box->mu);
        box->peek.ready = true;
        return;
    }
    const bool hidden = showHidden_;
    std::thread([box, key, path = f.path, isDir, hidden, wake = wakeFn()] {
        ItemPage::Peek p;
        p.key = key;
        if (isDir) {
            std::error_code ec;
            std::filesystem::directory_iterator it(path, std::filesystem::directory_options::skip_permission_denied, ec);
            size_t total = 0;
            for (; !ec && it != std::filesystem::directory_iterator() && total < 20000; it.increment(ec)) {
                const std::string name = it->path().filename().string();
                if (name.empty() || (!hidden && name[0] == '.')) continue;
                ++total;
                if (p.entries.size() >= 60) continue;
                std::error_code e2;
                const bool d = it->is_directory(e2);
                std::string icon = FsModel::detectKindAndIcon(name, d, false, false).second;
                if (d) icon = folder_style::iconFor(icon, folder_style::read(it->path().string()));
                p.entries.push_back({name, icon, it->path().string(), d});
            }
            std::sort(p.entries.begin(), p.entries.end(), [](const auto &a, const auto &b) {
                if (a.isDir != b.isDir) return a.isDir;
                return a.name < b.name;
            });
            p.more = total > p.entries.size() ? total - p.entries.size() : 0;
        } else {
            std::ifstream in(path, std::ios::binary);
            std::string buf(16384, '\0');
            in.read(buf.data(), std::streamsize(buf.size()));
            buf.resize(size_t(std::max<std::streamsize>(0, in.gcount())));
            if (buf.find('\0') == std::string::npos) {
                std::string line;
                for (char c : buf) {
                    if (c == '\n') { p.lines.push_back(line); line.clear(); if (p.lines.size() >= 120) break; }
                    else if (c == '\t') line += "    ";
                    else if (c != '\r') line += c;
                }
                if (!line.empty() && p.lines.size() < 120) p.lines.push_back(line);
            }
        }
        p.ready = true;
        {
            std::lock_guard lk(box->mu);
            if (box->peek.key != key) return;  // another item since
            box->peek = std::move(p);
        }
        wake();
    }).detach();
}

// ── Drawing ──

void App::itemPage() {
    float t = ui_.easeHero("page/t", page_.open ? 1.f : 0.f);
    if (page_.open && t > 0.985f && t < 1.f) {
        // Settled: drawn straight, not through the fade layer (where the view would show through faintly)
        ui_.snap("page/t", 1.f);
        t = 1.f;
    }
    if (!page_.open && t < 0.004f) {
        page_.shownPath.clear();
        return;
    }
    const auto &P = ui_.pal();
    const Box A = pageArea();
    page_.width = A.w;
    const auto &items = fsModel_.items();
    const FileItem *f = nullptr;
    int idx = -1;
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].path == page_.shownPath) { f = &items[i]; idx = int(i); break; }
    if (!f) {
        if (page_.open) closePage();  // gone from the folder (deleted elsewhere, a reload)
        return;
    }

    SkCanvas *cv = ui_.canvas();
    const int saved = cv->save();
    const bool animating = t < 0.999f;
    // Growing or shrinking, the page is drawn at its own size into an offscreen surface and that
    // picture is scaled: text drawn straight under a changing scale is laid out again each frame
    // and steps between pixel rows. Without a surface it falls back to drawing under the scale.
    sk_sp<SkSurface> off;
    SkRect offRect;  // the surface in logical px
    if (animating) {
        const SkMatrix m = cv->getTotalMatrix();
        const SkIRect dev = m.mapRect(A.sk()).roundOut();
        SkMatrix inv;
        if (dev.width() > 0 && dev.height() > 0 && m.invert(&inv)) {
            off = cv->makeSurface(SkImageInfo::MakeN32Premul(dev.width(), dev.height()));
            if (off) {
                SkCanvas *oc = off->getCanvas();
                oc->clear(SK_ColorTRANSPARENT);
                oc->translate(-float(dev.x()), -float(dev.y()));
                oc->concat(m);
                offRect = inv.mapRect(SkRect::Make(dev));
                ui_.swapCanvas(oc);
            }
        }
        if (!off) {
            const SkRect lb = A.sk();
            cv->saveLayerAlphaf(&lb, std::clamp(t, 0.f, 1.f));
            pageGrowTransform(t);
            ui_.setSmoothText(true);
        }
    }

    {
    const Ui::Group told(ui_, "page", kit::Role::Panel, f->label());
    Ui::Scope scope(ui_, A);
    fill(ui_, A, 0, P.windowBody);
    if (page_.open) ui_.hit("page/bg", A, 0, kClick | kWheel | kNoHover);

    // ── The header: back, where it is, the neighbours, full screen ──
    std::optional<Ui::Group> header;
    header.emplace(ui_, "pageHeader", kit::Role::ToolBar, "Page");
    iconButton(ui_, page_.open ? "page/close" : "peek/close", A.x + 12.f, A.y + 10.f,
               {.icon = "arrow_back", .size = 36, .radius = ui_.shapeRadius(36), .zoomHover = true, .tip = "Back to the folder (Esc)"});
    // Right to left: full screen, close (full screen), next, previous, Selected only
    const std::string hp = page_.open ? "page/" : "peek/";
    float hx = A.right() - 12.f - 36.f;
    // Full screen is the viewer's, for pictures and videos only (their gallery); else it's off
    const bool canFull = wl_.fullscreen || pageFullscreenable();
    iconButton(ui_, hp + "fullscreen", hx, A.y + 10.f,
               {.icon = wl_.fullscreen ? "fullscreen_exit" : "fullscreen", .size = 36, .radius = ui_.shapeRadius(36), .zoomHover = true,
                .enabled = canFull,
                .tip = wl_.fullscreen ? "Leave full screen (F11)"
                       : canFull      ? "Full screen: the folder's pictures and videos (F11)"
                                      : "Full screen is for pictures and videos"});
    if (wl_.fullscreen) {
        hx -= 40.f;
        iconButton(ui_, hp + "closewin", hx, A.y + 10.f,
                   {.icon = "close", .size = 36, .radius = ui_.shapeRadius(36), .zoomHover = true, .tip = "Close the window"});
    }
    if (!page_.selection) {
        hx -= 48.f;
        iconButton(ui_, hp + "next", hx, A.y + 10.f,
                   {.icon = "chevron_right", .size = 36, .radius = ui_.shapeRadius(36), .zoomHover = true,
                    .enabled = pageNeighbour(1) >= 0, .tip = "Next (→, or swipe)"});
        hx -= 38.f;
        iconButton(ui_, hp + "prev", hx, A.y + 10.f,
                   {.icon = "chevron_left", .size = 36, .radius = ui_.shapeRadius(36), .zoomHover = true,
                    .enabled = pageNeighbour(-1) >= 0, .tip = "Previous (←, or swipe)"});
    }
    if (pagePooled()) {
        // Opened from a selection of several: step through only it, or through the whole folder
        const std::string lab = "Selected only";
        const float bw = 12.f + 18.f + 8.f + textWidth(ui_, lab, type::labelLarge) + 14.f;
        hx -= bw + 6.f;
        const Box cb{hx, A.y + 10.f, bw, 36.f};
        const std::string id = hp + "selonly";
        if (page_.open) {
            stateLayer(ui_, id, cb, 18.f, P.colorOnSurface, {.zoomHover = false});
            ui_.tip(id, "Step through the " + std::to_string(page_.pool.size()) + " selected items only (S)");
        }
        const Box ind{cb.x + 12.f, cb.cy() - 9.f, 18.f, 18.f};
        if (page_.selectedOnly) {
            fill(ui_, ind, 4.f, P.primary);
            glyph(ui_, "check", ind.cx(), ind.cy(), 14, P.colorOnPrimary);
        } else {
            stroke(ui_, ind, 4.f, 2.f, fade(P.colorOnSurfaceVariant, 0.7f));
        }
        text(ui_, lab, ind.right() + 8.f, midBaseline(ui_, type::labelLarge, cb.y, cb.h), type::labelLarge, P.colorOnSurface);
    }
    {
        std::string where, pos;
        if (page_.selection) {
            where = std::to_string(selectionCount()) + " selected in " + (crumbs_.empty() ? std::string("this folder") : crumbs_.back().name);
        } else {
            where = fsModel_.isRecent() ? "In Recent" : "In " + locationLabel(f->path);
            const auto order = visualIndices();
            const bool filtered = pageFiltered();
            size_t at = 0, total = 0;
            bool found = false;
            for (size_t i : order) {
                if (filtered && !page_.pool.count(items[i].path)) continue;
                ++total;
                if (int(i) == idx) { at = total; found = true; }
            }
            if (found) pos = std::to_string(at) + " of " + std::to_string(total) + (filtered ? " selected" : "");
            else if (filtered) pos = "not in the selection";
        }
        const float tx = A.x + 60.f;
        const float room = std::max(40.f, hx - tx - 16.f);
        const std::string w = elided(ui_, where, type::titleSmall, std::min(room, std::max(40.f, A.w * 0.5f)));
        text(ui_, w, tx, midBaseline(ui_, type::titleSmall, A.y, kHeaderH), type::titleSmall, P.colorOnSurface);
        if (!pos.empty()) {
            const float ww = textWidth(ui_, w, type::titleSmall);
            const float left = room - ww - 10.f;
            if (left > 40.f)
                text(ui_, elided(ui_, "·  " + pos, type::bodyMedium, left), tx + ww + 10.f, midBaseline(ui_, type::bodyMedium, A.y, kHeaderH),
                     type::bodyMedium, P.colorOnSurfaceVariant);
        }
    }
    fill(ui_, {A.x, A.y + kHeaderH - 1.f, A.w, 1.f}, 0, fade(P.outlineVariant, 0.35f));

    header.reset();

    // ── The body: this page, and while swiping the neighbour coming in; a folder's terminal docked under it ──
    Box B{A.x, A.y + kHeaderH, A.w, std::max(1.f, A.h - kHeaderH)};
    Box dock{};
    if (pageHasTerminal(*f)) {
        const float dh = pageTermHeight(B.h);
        dock = {B.x, B.bottom() - dh, B.w, dh};
        B.h = std::max(0.f, B.h - dh);
    } else {
        termGrid_ = {};
    }
    if (B.h >= 1.f) {
        Ui::Scope body(ui_, B);
        float slide;
        if (page_.swiping) {
            // Past the last item the page follows the finger only a little
            float s = page_.swipe;
            if ((s < 0.f && pageNeighbour(1) < 0) || (s > 0.f && pageNeighbour(-1) < 0)) s *= 0.3f;
            ui_.snap("page/slide", s);
            slide = s;
        } else {
            slide = ui_.ease("page/slide", 0.f, "emphasized", true);
        }
        if (std::abs(slide) > 0.5f && !page_.selection) {
            const int n = pageNeighbour(slide < 0.f ? 1 : -1);
            if (n >= 0) {
                const float nx = slide < 0.f ? slide + B.w + kGap : slide - B.w - kGap;
                drawPage(&items[size_t(n)], {B.x + nx, B.y, B.w, B.h}, 0.f, false, false);
            }
        }
        drawPage(f, {B.x + slide, B.y, B.w, B.h}, page_.scroll, page_.open && std::abs(slide) < 1.f, true);
    }
    if (dock.h > 0.f) pageTerminal(dock, *f);

    }

    if (off) {
        ui_.swapCanvas(cv);
        pageGrowTransform(t);
        SkPaint p;
        p.setAlphaf(std::clamp(t, 0.f, 1.f));
        cv->drawImageRect(off->makeImageSnapshot(), offRect, SkSamplingOptions(SkFilterMode::kLinear), &p);
    } else if (animating) {
        ui_.setSmoothText(false);
    }
    cv->restoreToCount(saved);
}

// Grows out of the item's tile (or the middle) as it opens; shrinks back into it
void App::pageGrowTransform(float t) {
    const Box A = pageArea();
    const float s = 0.90f + 0.10f * t;
    const float ox = page_.from.w > 0.f ? page_.from.cx() : A.cx();
    const float oy = page_.from.w > 0.f ? page_.from.cy() : A.cy();
    SkCanvas *cv = ui_.canvas();
    cv->translate(ox, oy);
    cv->scale(s, s);
    cv->translate(-ox, -oy);
}

// The actions: the menu's entries for the item, as buttons, a group per separator; under them the
// Open with panel when it's unfolded. Compact (a folder's page): the first group as buttons, the
// rest one row of icon buttons with their names as tips. Returns the bottom.
float App::pageActions(const FileItem *f, int idx, bool sel, bool live, bool front, bool viewable, float ix, float iy, float iw,
                       kit::Box area, bool compact) {
    const auto &P = ui_.pal();
    const std::string pre = live ? "" : "peek/";
    const int savedTarget = menuTargetItem_;
    menuTargetItem_ = sel ? -2 : idx;
    auto entries = menuEntries();
    menuTargetItem_ = savedTarget;
    std::erase_if(entries, [](const MenuEntry &e) { return e.id == "menu/details" || e.id == "menu/view"; });
    // A folder's page has its own terminal (page_terminal.cpp): no other one to open
    if (compact) std::erase_if(entries, [](const MenuEntry &e) { return e.id == "menu/terminal"; });
    if (viewable && !sel) entries.insert(entries.begin(), {"menu/view", "View", "visibility", "Space"});
    // What this kind of item is for goes first (the filled button): install / update / open
    // the app of a package, run a program; Open would only do the same again
    std::vector<MenuEntry> lead;
    for (auto it = entries.begin(); it != entries.end();) {
        const bool leads = it->id == "menu/pkg/install" || it->id == "menu/pkg/open" || it->id == "menu/pkg/busy" || it->id == "menu/pkg/remove" ||
                           it->id == "menu/exec/run" || it->id == "menu/exec/terminal" || it->id == "menu/win/run" ||
                           it->id == "menu/win/wine" || it->id == "menu/win/proton";
        if (leads) { lead.push_back(*it); it = entries.erase(it); }
        else ++it;
    }
    // An archive's page: Extract (the way that fits it), Browse as a folder, Extract to…
    if (!sel && f && pageDocKind(*f) == doc::Kind::Archive) {
        std::erase_if(entries, [](const MenuEntry &e) { return e.id == "menu/extract"; });
        for (auto &l : archiveLead(*f)) lead.push_back(l);
    }
    if (!lead.empty()) {
        std::erase_if(entries, [](const MenuEntry &e) { return e.id == "menu/open"; });
        lead.push_back({"", "", "", "", false, true});
        entries.insert(entries.begin(), lead.begin(), lead.end());
    }
    std::optional<Ui::Group> told;
    told.emplace(ui_, "pageActions", kit::Role::ToolBar, "Actions");
    float bx = ix, by = iy;
    bool first = true, groupStart = true, icons = false;
    constexpr float kIconBtn = 36.f;
    for (const auto &e : entries) {
        if (e.separator) {
            if (groupStart) continue;
            groupStart = true;
            if (!compact) { bx = ix; by += 32.f + 14.f; }
            else if (!icons) { icons = true; bx = ix; by += 32.f + 12.f; }
            else bx += 12.f;  // a little room between groups of icons
            continue;
        }
        if (icons) {
            if (bx > ix && bx + kIconBtn > ix + iw) { bx = ix; by += kIconBtn + 6.f; }
            std::string tip = e.label + (e.shortcut.empty() ? "" : "  (" + e.shortcut + ")");
            if (e.id == "menu/trash" && !inTrashView()) tip += " · Shift: delete permanently";
            iconButton(ui_, pre + e.id, bx, by,
                       {.icon = e.icon, .variant = Variant::Tonal, .size = kIconBtn,
                        .iconColor = e.destructive ? std::optional<Rgba>(P.errorColor) : std::nullopt, .enabled = live,
                        .tip = live ? tip : std::string()});
            bx += kIconBtn + 6.f;
            groupStart = false;
            continue;
        }
        const bool owOpen = front && page_.openWith && e.id == "menu/openwith";
        PillSpec ps{.text = e.label, .icon = owOpen ? std::string("expand_less") : e.icon,
                    .variant = first ? PillVariant::Filled : (e.destructive ? PillVariant::Tonal : PillVariant::Tonal),
                    .destructive = e.destructive, .compact = true, .zoomHover = true,
                    .enabled = live && e.id != "menu/pkg/busy"};
        const float pw = pillWidth(ui_, ps);
        if (bx > ix && bx + pw > ix + iw) { bx = ix; by += 32.f + 8.f; }
        pillButton(ui_, pre + e.id, bx, by, ps);
        if (live && !e.shortcut.empty()) ui_.tip(e.id, e.label + "  (" + e.shortcut + ")");
        bx += pw + 8.f;
        first = false;
        groupStart = false;
    }
    told.reset();
    iy = by + (icons ? kIconBtn : 32.f);
    if (front && !sel && !compact && (input_.mods() & 1) == 0 && !inTrashView()) {
        text(ui_, "Hold Shift to delete permanently", ix, iy + 22.f, type::bodySmall, fade(P.colorOnSurfaceVariant, 0.7f));
        iy += 30.f;
    }
    if (front && page_.openWith) {
        const float panelTop = iy + 10.f;
        iy = pageOpenWithPanel(ix, panelTop, iw) + 8.f;
        if (page_.openWithReveal) {
            // Just unfolded: scrolled into sight when it ends under the page's edge
            page_.openWithReveal = false;
            const float over = iy + 16.f - area.bottom();
            if (over > 0.f) {
                page_.scroll += std::min(over, std::max(0.f, panelTop - area.y - 16.f));
                dirty_ = true;
            }
        }
    }
    return iy;
}

// Called by the page in front once drawn down to y: how far it scrolls, and its scroll bar
void App::pageScrollEnd(kit::Box area, float scroll, float y) {
    const auto &P = ui_.pal();
    const float contentH = (y + scroll) - area.y + 24.f;
    page_.maxScroll = std::max(0.f, contentH - area.h);
    page_.scroll = std::clamp(page_.scroll, 0.f, page_.maxScroll);
    if (page_.maxScroll > 0.f) {
        const float trackH = area.h - 16.f;
        const float thumbH = std::max(28.f, trackH * (area.h / contentH));
        const float thumbY = area.y + 8.f + (trackH - thumbH) * std::clamp(page_.scroll / page_.maxScroll, 0.f, 1.f);
        fill(ui_, {area.right() - 7.f, thumbY, 3.f, thumbH}, 1.5f, fade(P.colorOnSurfaceVariant, 0.4f));
    }
}

float App::drawInspectorCards(const InspectorDoc &doc, float colX, float y, float colW, bool live) {
    const auto &P = ui_.pal();
    const std::string pre = live ? "" : "peek/";
    const bool wide = colW >= 780.f;
    auto toneColor = [&](const std::string &tone) -> stillwater::ui::Rgba {
        if (tone == "warn") return P.warningOrange;
        if (tone == "error") return P.errorColor;
        if (tone == "ok") return P.primary;
        return P.colorOnSurface;
    };

    const float gap = 16.f;
    const float cw = wide ? (colW - gap) * 0.5f : colW;
    float cy[2] = {y, y};
    int col = 0;
    for (const auto &card : doc.cards) {
        if (wide) col = cy[0] <= cy[1] ? 0 : 1;
        else col = 0;
        const float cx = colX + float(col) * (cw + gap);
        float top = cy[col];
        float ch = 18.f + 24.f;
        if (!card.body.empty()) ch += 24.f;
        ch += float(card.rows.size()) * 28.f;
        if (!card.actions.empty()) ch += 42.f;
        ch += 14.f;

        const Box cb{cx, top, cw, ch};
        const auto tint = card.tone == "warn" ? fade(P.warningOrange, P.dark ? 0.14f : 0.10f)
                        : card.tone == "error" ? fade(P.errorColor, P.dark ? 0.14f : 0.10f)
                        : (P.dark ? fade(P.surfaceContainer, 0.9f) : P.surfaceContainerLow);
        fill(ui_, cb, 16.f, tint);
        stroke(ui_, cb, 16.f, 1.f, fade(card.tone == "warn" ? P.warningOrange : card.tone == "error" ? P.errorColor : P.outlineVariant, 0.35f));

        float ry = top + 14.f;
        const float ix = cx + 16.f;
        if (!card.icon.empty()) {
            glyph(ui_, card.icon, ix + 9.f, ry + 11.f, 18.f, toneColor(card.tone));
            label(ui_, card.title, {ix + 26.f, ry, cw - 58.f, 22.f}, type::titleSmall, toneColor(card.tone));
        } else {
            label(ui_, card.title, {ix, ry, cw - 32.f, 22.f}, type::titleSmall, toneColor(card.tone));
        }
        ry += 26.f;

        if (!card.body.empty()) {
            label(ui_, card.body, {ix, ry, cw - 32.f, 20.f}, type::bodySmall, P.colorOnSurfaceVariant);
            ry += 24.f;
        }
        for (const auto &row : card.rows) {
            const float vw = std::min(cw * 0.48f, textWidth(ui_, row.value, type::bodySmall) + 8.f);
            label(ui_, row.label, {ix, ry + 3.f, cw - 32.f - vw - 8.f, 20.f}, type::bodySmall, P.colorOnSurfaceVariant);
            label(ui_, row.value, {cx + cw - 16.f - vw, ry + 3.f, vw, 20.f}, type::bodySmall, toneColor(row.tone), Align::Right);
            ry += 28.f;
        }
        if (!card.actions.empty()) {
            float ax = ix;
            for (const auto &a : card.actions) {
                ax += pillButton(ui_, pre + "page/inspector/" + a.id, ax, ry + 4.f, {
                    .text = a.label,
                    .icon = a.icon,
                    .variant = a.primary ? PillVariant::Filled : PillVariant::Tonal,
                    .compact = true,
                    .zoomHover = true,
                }) + 8.f;
            }
        }
        cy[col] = top + ch + gap;
    }
    return std::max(cy[0], cy[1]);
}

float App::drawInspectorPage(const FileItem *f, const InspectorDoc &doc, kit::Box area, float scroll, bool live) {
    const auto &P = ui_.pal();
    const std::string pre = live ? "" : "peek/";
    const float pad = area.w < 640.f ? 20.f : 32.f;
    const float colW = std::min(kMaxColW, area.w - pad * 2.f);
    const float colX = area.x + (area.w - colW) * 0.5f;
    float y = area.y + 24.f - scroll;

    // Header card: icon, filename, format subtitle, and primary/secondary actions.
    const float headPad = 20.f;
    float hx = colX + headPad;
    const Box iconBox{hx, y + headPad, 56.f, 56.f};
    fill(ui_, iconBox, 16.f, fade(P.primary, P.dark ? 0.18f : 0.12f));
    const std::string headerIcon = (doc.format.find("RPM") != std::string::npos ||
                                    doc.format.find("Debian") != std::string::npos ||
                                    doc.format.find("Flatpak") != std::string::npos ||
                                    doc.format == "Package")
                                   ? "package_2"
                                   : (doc.format.find("Windows") != std::string::npos)
                                   ? "window"
                                   : "folder_zip";
    glyph(ui_, headerIcon, iconBox.cx(), iconBox.cy(), 28.f, P.primary);

    const float tx = iconBox.right() + 16.f;
    const float tw = colW - headPad * 2.f - 72.f;
    label(ui_, f->label(), {tx, y + headPad, tw, 28.f}, type::headlineSmall, P.colorOnSurface);
    const std::string sub = doc.subtitle.empty() ? doc.format : (doc.format + " · " + doc.subtitle);
    label(ui_, sub, {tx, y + headPad + 30.f, tw, 20.f}, type::bodyMedium, P.colorOnSurfaceVariant);

    float actY = y + headPad + 72.f;
    if (!doc.actions.empty()) {
        float ax = colX + headPad;
        for (const auto &a : doc.actions) {
            const float bw = pillButton(ui_, pre + "page/inspector/" + a.id, ax, actY, {
                .text = a.label,
                .icon = a.icon,
                .variant = a.primary ? PillVariant::Filled : PillVariant::Tonal,
                .zoomHover = true,
            });
            ax += bw + 10.f;
            if (ax > colX + colW - 140.f) {
                ax = colX + headPad;
                actY += 42.f;
            }
        }
        actY += 46.f;
    }

    const float headH = actY - y + 8.f;
    fill(ui_, {colX, y, colW, headH}, 20.f, P.dark ? fade(P.surfaceContainerHigh, 0.85f) : P.surfaceContainer);
    stroke(ui_, {colX, y, colW, headH}, 20.f, 1.f, fade(P.outlineVariant, 0.35f));
    y += headH + 16.f;

    // Stats strip
    if (!doc.stats.empty()) {
        const float gap = 12.f;
        const float sw = (colW - gap * float(doc.stats.size() - 1)) / float(doc.stats.size());
        const float sh = 62.f;
        for (size_t i = 0; i < doc.stats.size(); ++i) {
            const Box sb{colX + float(i) * (sw + gap), y, sw, sh};
            fill(ui_, sb, 14.f, P.dark ? fade(P.surfaceContainer, 0.9f) : P.surfaceContainerLow);
            stroke(ui_, sb, 14.f, 1.f, fade(P.outlineVariant, 0.3f));
            label(ui_, doc.stats[i].value, {sb.x + 14.f, sb.y + 10.f, sb.w - 28.f, 24.f}, type::titleMedium, P.colorOnSurface);
            label(ui_, doc.stats[i].label, {sb.x + 14.f, sb.y + 34.f, sb.w - 28.f, 18.f}, type::labelSmall, P.colorOnSurfaceVariant);
        }
        y += sh + 16.f;
    }

    return drawInspectorCards(doc, colX, y, colW, live) + 24.f;
}

bool App::handleInspectorAction(const std::string &actionId, const std::string &path) {
    if (actionId.rfind("run:", 0) == 0) {
        pageTermRun(actionId.substr(4));
        return true;
    }
    if (actionId.rfind("open-url:", 0) == 0) {
        const std::string url = actionId.substr(9);
        if (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) spawnDetached({"xdg-open", url});
        return true;
    }
    if (actionId == "native-page") {
        for (ArchiveWasmHost *h : {&archiveWasm_, &pkgInspectorWasm_, &winInspectorWasm_}) {
            if (h->supports(path)) h->forceFallback(path);
        }
        dirty_ = true;
        return true;
    }
    if (actionId == "browse") {
        closePage();
        browseArchive(path);
        return true;
    }
    if (actionId == "extract-folder") {
        extractArchives({path}, true);
        return true;
    }
    if (actionId == "extract-here") {
        extractArchives({path}, false);
        return true;
    }
    if (actionId == "verify") {
        archiveWasm_.verify(path);
        toastInfo("Verifying “" + std::filesystem::path(path).filename().string() + "”…");
        return true;
    }
    return false;
}

void App::drawPage(const FileItem *f, kit::Box area, float scroll, bool live, bool front) {
    const auto &P = ui_.pal();
    const auto &items = fsModel_.items();
    const std::string pre = live ? "" : "peek/";
    int idx = -1;
    for (size_t i = 0; i < items.size(); ++i)
        if (&items[i] == f) { idx = int(i); break; }
    const bool sel = page_.selection && front;
    // The page's player plays only the video page in front (media_page.cpp)
    // (not while the viewer has it full screen)
    if (front && page_.open)
        pageVideoWant(!sel && !f->isDir && !mediaViewer_.isVisible() && (pageDocKind(*f) == doc::Kind::Video || pageDocKind(*f) == doc::Kind::Audio) ? f->path : std::string());
    if (!sel && f->isDir) {
        // A folder has a page of its own (folder_page.cpp)
        const float bottom = drawFolderPage(f, idx, area, scroll, live, front);
        if (front) pageScrollEnd(area, scroll, bottom);
        return;
    }
    if (!sel && !f->isDir && !inArchive() && !inTrashView()) {
        ArchiveWasmHost *insp = nullptr;
        for (ArchiveWasmHost *h : {&archiveWasm_, &pkgInspectorWasm_, &winInspectorWasm_}) {
            if (h->supports(f->path)) { insp = h; break; }
        }
        if (insp) {
            bool fellBack = false;
            const auto doc = insp->inspectorFor(f->path, &fellBack);
            if (!fellBack) {
                if (doc) {
                    const float bottom = drawInspectorPage(f, *doc, area, scroll, live);
                    if (front) pageScrollEnd(area, scroll, bottom);
                    return;
                }
                if (front) insp->inspect(f->path);
                InspectorDoc loading;
                loading.format = insp == &pkgInspectorWasm_ ? "Package"
                               : insp == &winInspectorWasm_ ? "Windows program"
                               : "Archive";
                loading.subtitle = "Reading metadata…";
                const float bottom = drawInspectorPage(f, loading, area, scroll, live);
                if (front) pageScrollEnd(area, scroll, bottom);
                return;
            }
        }
    }
    if (!sel && pageDocKind(*f) != doc::Kind::None) {
        // A document has a page of its own (doc_page.cpp)
        const float bottom = drawDocPage(f, idx, area, scroll, live, front);
        if (front) pageScrollEnd(area, scroll, bottom);
        return;
    }

    // A centred column, wide like a reading page
    const float pad = area.w < 640.f ? 20.f : 36.f;
    const float colW = std::min(kMaxColW, area.w - pad * 2.f);
    const float colX = area.x + (area.w - colW) * 0.5f;
    const bool wide = colW >= 820.f;
    float y = area.y + 24.f - scroll;
    const float top = y;

    // ── Hero (the preview) ──
    const float heroW = wide ? std::round(colW * 0.52f) : colW;
    const float heroH = wide ? std::clamp(area.h - 140.f, 300.f, 560.f) : std::clamp(colW * 0.62f, 220.f, 420.f);
    const Box hero{colX, y, heroW, heroH};
    const float heroR = 22.f;
    fill(ui_, hero, heroR, P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer);
    const std::string kind = f->isDir ? "" : MediaViewer::detectViewerKind(f->path, f->mime);
    const bool viewable = !f->isDir && MediaViewer::isSupported(kind);

    ItemPage::Peek peek;
    if (front) {
        std::lock_guard lk(page_.peek->mu);
        peek = page_.peek->peek;
    }
    auto drawFit = [&](const sk_sp<SkImage> &img, Box in, float r) {
        const float iw = float(img->width()), ih = float(img->height());
        if (iw <= 0 || ih <= 0) return;
        const float s = std::min(in.w / iw, in.h / ih);
        const Box d{in.cx() - iw * s / 2.f, in.cy() - ih * s / 2.f, iw * s, ih * s};
        SkCanvas *c = ui_.canvas();
        c->save();
        c->clipRRect(SkRRect::MakeRectXY(d.sk(), r, r), true);
        SkPaint p;
        c->drawImageRect(img, d.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &p);
        c->restore();
        stroke(ui_, d, r, 1.f, fade(P.colorOnSurface, 0.10f));
    };
    {
        Ui::Scope clip(ui_, hero);
        if (sel) {
            // The selection fanned out: up to five of it, the first on top
            auto paths = getSelectedPaths();
            if (paths.size() > 5) paths.resize(5);
            const float card = std::min(hero.w, hero.h) * 0.46f;
            for (int i = int(paths.size()) - 1; i >= 0; --i) {
                const FileItem *it = nullptr;
                for (const auto &x : items) if (x.path == paths[size_t(i)]) { it = &x; break; }
                if (!it) continue;
                const float k = paths.size() > 1 ? float(i) / float(paths.size() - 1) - 0.5f : 0.f;
                const float cx = hero.cx() + k * card * 0.9f, cy = hero.cy() + std::abs(k) * card * 0.12f;
                SkCanvas *c = ui_.canvas();
                c->save();
                c->translate(cx, cy);
                c->rotate(k * 18.f);
                const Box cb{-card / 2.f, -card / 2.f, card, card};
                fill(ui_, cb.scaled(1.02f), 14.f, Rgba{0.f, 0.f, 0.f, 0.18f});
                fill(ui_, cb, 14.f, P.windowCard);
                stroke(ui_, cb, 14.f, 1.f, fade(P.outlineVariant, 0.6f));
                bool drew = false;
                if (!it->isDir) {
                    bool wake = false;
                    auto th = thumbCache_.get(it->path, it->mime, it->mtimeSec, it->sizeBytes, wake);
                    if (wake) dirty_ = true;
                    if (th.image) { drawFit(th.image, cb.scaled(0.86f), 8.f); drew = true; }
                }
                if (!drew) kit::icon(ui_, it->icon, 0.f, 0.f, card * 0.55f);
                c->restore();
            }
        } else if (front && !peek.lines.empty() && !viewable) {
            // A text file: its first lines, as a sheet
            const Box sheet{hero.x + 20.f, hero.y + 20.f, hero.w - 40.f, hero.h - 40.f};
            fill(ui_, sheet, 12.f, P.windowCard);
            Ui::Scope sc(ui_, sheet);
            float ly = sheet.y + 22.f;
            for (const auto &l : peek.lines) {
                if (ly > sheet.bottom() + 16.f) break;
                text(ui_, elided(ui_, l, type::bodySmall, sheet.w - 32.f), sheet.x + 16.f, ly, type::bodySmall, P.colorOnSurfaceVariant);
                ly += 17.f;
            }
        } else {
            bool drew = false;
            if (!f->isDir) {
                bool wake = false;
                auto th = thumbCache_.get(f->path, f->mime, f->mtimeSec, f->sizeBytes, wake);
                if (wake) dirty_ = true;
                if (th.image && th.image->width() > 0) {
                    const bool small = th.image->width() < 200 && th.image->height() < 200;  // an icon (AppImage): not blown up
                    if (small) {
                        const float sz = std::min(160.f, std::min(hero.w, hero.h) * 0.5f);
                        drawFit(th.image, {hero.cx() - sz / 2.f, hero.cy() - sz / 2.f, sz, sz}, 12.f);
                    } else {
                        drawFit(th.image, {hero.x + 18.f, hero.y + 18.f, hero.w - 36.f, hero.h - 36.f}, 14.f);
                    }
                    drew = true;
                }
            }
            if (!drew) kit::icon(ui_, f->icon, hero.cx(), hero.cy(), std::min(150.f, std::min(hero.w, hero.h) * 0.5f));
        }
    }
    if (live && !sel) {
        // The preview is a button: view it, open the folder, or open the file
        const bool over = ui_.hit("page/hero", hero, heroR, kClick);
        const float ht = ui_.ease("page/hero/hover", over ? 1.f : 0.f, "quick");
        if (ht > 0.01f) {
            const std::string what = viewable ? "View" : f->isDir ? "Open folder" : "Open";
            const std::string ic = viewable ? "visibility" : f->isDir ? "folder_open" : "open_in_new";
            const float pw = textWidth(ui_, what, type::labelLarge) + 52.f;
            const Box pb{hero.right() - pw - 14.f, hero.y + 14.f, pw, 36.f};  // top corner: clear of the folder's contents strip
            fill(ui_, pb, 18.f, fade(P.inverseSurface, 0.85f * ht));
            glyph(ui_, ic, pb.x + 22.f, pb.cy(), 18, fade(P.inverseOnSurface, ht));
            text(ui_, what, pb.x + 38.f, midBaseline(ui_, type::labelLarge, pb.y, pb.h), type::labelLarge, fade(P.inverseOnSurface, ht));
        }
    }

    // ── What it is, and its actions ──
    float ix = wide ? colX + heroW + 36.f : colX;
    float iw = wide ? colW - heroW - 36.f : colW;
    float iy = wide ? top + 6.f : hero.bottom() + 28.f;

    const programs::Kind progKind = (sel || f->isDir || inArchive() || inTrashView()) ? programs::Kind::None : programKind(*f);
    const bool winProg = !sel && !f->isDir && !inArchive() && !inTrashView() && windowsProgram(*f);
    std::string kindLabel = sel ? "Selection" : winProg ? "Windows program" : progKind == programs::Kind::Script ? "Script"
                                             : progKind == programs::Kind::Binary ? "Program" : f->kind;
    for (auto &c : kindLabel) c = char(std::toupper(static_cast<unsigned char>(c)));
    text(ui_, elided(ui_, kindLabel, type::labelLarge, iw), ix, iy + 14.f, type::labelLarge, P.primary);
    iy += 26.f;
    const std::string title = sel ? std::to_string(selectionCount()) + " items" : f->label();
    const auto tl = wrapText(ui_, title, type::headlineMedium, iw, 3);
    iy = kit::lines(ui_, tl, ix, iy + 30.f, 36.f, type::headlineMedium, P.colorOnSurface) + 10.f;
    {
        std::string sub;
        if (sel) sub = selectionSummary();
        else {
            sub = f->size;
            if (!f->modified.empty()) sub += (sub.empty() ? "" : "  ·  ") + f->modified;
        }
        text(ui_, elided(ui_, sub, type::bodyLarge, iw), ix, iy + 18.f, type::bodyLarge, P.colorOnSurfaceVariant);
        iy += 34.f;
    }

    // Facts, label and value
    auto fact = [&](const std::string &k, const std::string &v) {
        if (v.empty()) return;
        text(ui_, k, ix, iy + 14.f, type::labelLarge, P.colorOnSurfaceVariant);
        const auto vl = wrapText(ui_, v, type::bodyMedium, iw - 112.f, 2);
        const float under = kit::lines(ui_, vl, ix + 112.f, iy + 14.f, 19.f, type::bodyMedium, P.colorOnSurface);
        iy = vl.size() > 1 ? under + 8.f : iy + 22.f;
    };
    if (!sel) {
        // Read for the page in front only (Details holds one item): a neighbour sliding in, and the
        // page until its read is in, shows the rows to come as placeholders, so nothing jumps
        const bool readable = !f->path.empty() && f->path[0] == '/';
        const Details::Info info = (front && readable) ? details_.get({f->path}, f->mime, f->mtimeSec * 1000003 + f->sizeBytes) : Details::Info{};
        const bool loaded = !readable || (front && info.ready);
        fact("Location", FsModel::collapseHome(std::filesystem::path(f->path).parent_path().string()));
        auto ghost = [&](const std::string &k, float w) {
            text(ui_, k, ix, iy + 14.f, type::labelLarge, P.colorOnSurfaceVariant);
            fill(ui_, {ix + 112.f, iy + 4.f, std::min(w, std::max(0.f, iw - 112.f)), 13.f}, 6.5f, fade(P.colorOnSurface, 0.08f));
            iy += 22.f;
        };
        if (!loaded) {
            if (f->isDir) ghost("Contains", 150.f);
            if (kind == "image") ghost("Dimensions", 80.f);
            ghost("Created", 120.f);
        } else if (f->isDir && readable && !info.counting && !info.counted) {
            ghost("Contains", 150.f);  // the count starts after the rest is in
        } else if (f->isDir && (info.counting || info.counted)) {
            std::string c = FsModel::formatSize(int64_t(info.bytes), false) + " in " + std::to_string(info.files) + " files";
            if (info.folders) c += ", " + std::to_string(info.folders) + " folders";
            fact("Contains", c + (info.counting ? "…" : ""));
        }
        fact("Dimensions", info.dims);
        fact("Created", info.created);
        if (f->isLink) fact("Points to", info.linkTarget + (info.linkBroken ? " (missing)" : ""));
        fact("Comment", info.comment);
        fact("From", info.trashFrom);
    }
    iy += 10.f;

    iy = pageActions(f, idx, sel, live, front, viewable, ix, iy, iw, area);

    y = std::max(hero.bottom(), iy) + 36.f;

    // ── Sections under both ──
    auto section = [&](const std::string &name) {
        fill(ui_, {colX, y, colW, 1.f}, 0, fade(P.outlineVariant, 0.35f));
        y += 22.f;
        text(ui_, name, colX, y + 18.f, type::titleMedium, P.colorOnSurface);
        y += 38.f;
    };

    // Owner and permissions (page_perms.cpp), with when it was last opened
    if (!sel && front && !f->path.empty() && f->path[0] == '/') {
        const Details::Info di = details_.get({f->path}, f->mime, f->mtimeSec * 1000003 + f->sizeBytes);
        const float h = pagePermsCard(f->path, di, colX, y, std::min(colW, 520.f), live, live && pageHasTerminal(*f));
        if (h > 0.f) y += h + 20.f;
    }

    // Where it came from: the app that downloaded or saved it, and the link (doc_page.cpp)
    if (!sel && !f->isDir && !f->path.empty() && f->path[0] == '/' && !inTrashView()) {
        const float h = pageSourceCard(f->path, {}, {}, colX, y, std::min(colW, 520.f), live);
        if (h > 0.f) y += h + 20.f;
    }

    // A program: what kind, and whether it can run as it is
    if (!sel && !f->isDir && !inArchive() && !inTrashView()) {
        if (const auto pk = programKind(*f); pk != programs::Kind::None) {
            section("Program");
            const std::string what = pk == programs::Kind::Binary ? "A Linux program (ELF). It runs on its own, in its folder."
                                                                  : "A script for " + programs::interpreter(f->path) + ". It runs in a terminal, so you can see what it says.";
            const auto wl = wrapText(ui_, what, type::bodyMedium, colW, 3);
            y = kit::lines(ui_, wl, colX, y + 14.f, 20.f, type::bodyMedium, P.colorOnSurface) + 8.f;
            if (!programs::isExecutable(f->path)) {
                text(ui_, "It isn’t marked executable yet: running it asks first, then marks it.", colX, y + 14.f, type::bodyMedium, P.colorOnSurfaceVariant);
                y += 28.f;
            }
            y += 12.f;
        }
    }

    // A text file that is viewed elsewhere: its first lines under it too
    if (front && !sel && viewable && !peek.lines.empty() && (kind == "text" || kind == "markdown")) {
        section("Beginning");
        const Box sheet{colX, y, colW, std::min(360.f, 24.f + 17.f * float(std::min<size_t>(peek.lines.size(), 20)))};
        fill(ui_, sheet, 12.f, P.surfaceContainer);
        Ui::Scope sc(ui_, sheet);
        float ly = sheet.y + 22.f;
        for (const auto &l : peek.lines) {
            if (ly > sheet.bottom()) break;
            text(ui_, elided(ui_, l, type::bodySmall, sheet.w - 32.f), sheet.x + 16.f, ly, type::bodySmall, P.colorOnSurfaceVariant);
            ly += 17.f;
        }
        y += sheet.h + 20.f;
    }

    if (front) pageScrollEnd(area, scroll, y);
}

}  // namespace files
