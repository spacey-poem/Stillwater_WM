// The Qt-free files application UI aligned with shell/UI/files and tools/settings:
// 1. Title bar holds the shelf header, sidebar toggle (on the shelf right edge like settings),
//    navigation (back/forward/up), interactive path breadcrumbs / address bar, filter search,
//    view mode, sort, panel toggle & handle, details/stacks tabs, separator, and window controls.
// 2. Sidebar functions as the shelf and as a floating shade with drop shadow when peeked/collapsed.
// 3. Central folder view with grid/list mode and bottom status bar.
// 4. Right details pane with preview card, metadata fields, close button, and display handle.
#include <sys/stat.h>
#include "app.hpp"
#include "fsguard.hpp"
#include "util/appimage.hpp"
#include "util/i18n.hpp"
#include "details.hpp"
#include "media_viewer.hpp"
#include "ui/kit/menu.hpp"
#include "tracker_index.hpp"
#include "include/codec/SkCodec.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkRRect.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkImageFilters.h"
#include <cmath>
#include <cstdio>
#include <ctime>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;

namespace {
std::vector<std::string> wrapAnywhere(kit::Ui &ui, const std::string &s, kit::Font f, float maxW, int maxLines) {
    std::vector<std::string> lines;
    if (s.empty() || maxW <= 5.f || maxLines <= 0) return lines;

    const auto width = [&](const std::string &t) { return kit::textWidth(ui, t, f); };

    if (width(s) <= maxW) {
        lines.push_back(s);
        return lines;
    }

    std::vector<size_t> charIndices;
    charIndices.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            charIndices.push_back(i);
        }
    }
    charIndices.push_back(s.size());

    const size_t totalChars = charIndices.size() - 1;
    size_t charPos = 0;

    while (charPos < totalChars && int(lines.size()) < maxLines) {
        const bool isLastLine = (int(lines.size()) == maxLines - 1);

        if (isLastLine) {
            std::string rem = s.substr(charIndices[charPos]);
            lines.push_back(kit::elided(ui, rem, f, maxW));
            break;
        }

        size_t bestChar = charPos;
        size_t lastBreakChar = 0;
        bool foundNewline = false;
        size_t newlineNext = 0;

        for (size_t c = charPos + 1; c <= totalChars; ++c) {
            const char ch = s[charIndices[c - 1]];
            if (ch == '\n') {
                bestChar = c - 1;
                foundNewline = true;
                newlineNext = c;
                break;
            }
            std::string sub = s.substr(charIndices[charPos], charIndices[c] - charIndices[charPos]);
            if (width(sub) <= maxW) {
                bestChar = c;
                if (ch == ' ' || ch == '/' || ch == '\\' || ch == '.' || ch == '_' || ch == '-' || ch == ':') {
                    lastBreakChar = c;
                }
            } else {
                break;
            }
        }

        if (foundNewline) {
            lines.push_back(s.substr(charIndices[charPos], charIndices[bestChar] - charIndices[charPos]));
            charPos = newlineNext;
            continue;
        }

        if (bestChar == charPos) {
            bestChar = std::min(charPos + 1, totalChars);
        }

        if (bestChar < totalChars && lastBreakChar > charPos &&
            (lastBreakChar - charPos) >= std::max(size_t(2), (bestChar - charPos) * 4 / 10)) {
            bestChar = lastBreakChar;
        }

        std::string lineStr = s.substr(charIndices[charPos], charIndices[bestChar] - charIndices[charPos]);
        while (!lineStr.empty() && lineStr.back() == ' ') lineStr.pop_back();
        lines.push_back(lineStr);

        charPos = bestChar;
        while (charPos < totalChars && s[charIndices[charPos]] == ' ') {
            charPos++;
        }
    }

    return lines;
}
} // namespace

// ── Mockup skeleton ──
void App::mockupSkeleton(Box b, const std::string &label, int rows,
                         stillwater::ui::Rgba accent, float shimmerPhase) {
    const auto &P = ui_.pal();
    if (!label.empty()) {
        const float baseline = midBaseline(ui_, type::labelMedium, b.y, 24);
        text(ui_, label, b.x + 8, baseline, type::labelMedium, fade(P.colorOnSurfaceVariant, .75f));
    }

    const float rowH = 26.f, gap = 6.f;
    float y = b.y + (label.empty() ? 0.f : 26.f);
    for (int i = 0; i < rows && y + rowH <= b.y + b.h; ++i) {
        const float frac = 0.5f + 0.45f * float((i * 7 + 3) % 11) / 10.f;
        const float rw = std::max(40.f, (b.w - 16.f) * frac);
        const Box rb{b.x + 8, y, rw, rowH};
        const SkRRect rr = SkRRect::MakeRectXY(rb.sk(), radiusSm, radiusSm);

        const float pulse = 0.5f + 0.5f * std::sin(shimmerPhase + float(i) * 0.9f);
        const auto baseColor = mix(P.surfaceContainerHigh, accent, 0.08f * pulse);
        fill(ui_, rb, radiusSm, baseColor);

        const float t = std::fmod(shimmerPhase / 6.28f + float(i) * 0.15f, 1.f);
        fx::shine(ui_, rr, t, fade(accent, 0.16f), 1.f, 0.f, 0.45f);

        y += rowH + gap;
    }
}

// ── Titlebar ──
void App::titlebar() {
    const auto &P = ui_.pal();
    const float barA = glass() ? barOpacity_ : 1.f;
    const float dockedT = std::clamp((contentLeft_ - kSidebarRail) / (kSidebarFull - kSidebarRail), 0.f, 1.f);

    // Titlebar spans the entire top of the window using the theme's windowBar color
    const Box b{0, 0, float(wl_.width), kTitlebarH};
    fill(ui_, b, 0, fade(P.windowBar, barA));
    fill(ui_, {0, kTitlebarH - 1.f, float(wl_.width), 1.f}, 0, fade(P.outlineVariant, 0.35f));

    Ui::Scope scope(ui_, b);
    ui_.hit("titlebar", b, 0, kClick | kNoHover);

    // ── Shelf header & collapse button (positioned like tools/settings) ──
    if (!sidebarAutoCollapsed()) {
        const float toggleX = 18.f + (contentLeft_ - 44.f - 18.f) * dockedT;
        iconButton(ui_, "sidebar/close", toggleX, 8, {
            .icon = sidebarOpen_ ? "left_panel_close" : "left_panel_open",
            .size = 36,
            .radius = ui_.shapeRadius(36),
            .zoomHover = true,
            .tip = sidebarOpen_ ? "Collapse sidebar" : "Expand sidebar"
        });

        if (dockedT > 0.05f) {
            // A picker says what it's for: the app's title ("Export image"), open or save
            const char *icon = !pick_ ? "folder_open" : pick_->mode == "open" && !pick_->directory ? "file_open" : "save";
            const std::string title = pick_ ? kit::elided(ui_, pick_->title, type::titleMedium, std::max(40.f, toggleX - 52.f)) : "Files";
            glyph(ui_, icon, 22, kTitlebarH / 2, 22, fade(P.primary, dockedT), 1.f);
            text(ui_, title, 44, midBaseline(ui_, type::titleMedium, 0, kTitlebarH),
                 type::titleMedium, fade(P.colorOnSurface, dockedT));
        }
    }

    // ── Navigation buttons (aligned with content pane at contentLeft_) ──
    float curX = std::max(12.f, contentLeft_ + 8.f);
    iconButton(ui_, "nav/back", curX, 8, {
        .icon = "arrow_back",
        .size = 36,
        .radius = ui_.shapeRadius(36),
        .zoomHover = true,
        .enabled = settingsOpen_ || historyIndex_ > 0,
        .tip = "Back"
    });
    curX += 36.f;

    iconButton(ui_, "nav/forward", curX, 8, {
        .icon = "arrow_forward",
        .size = 36,
        .radius = ui_.shapeRadius(36),
        .zoomHover = true,
        .enabled = historyIndex_ + 1 < int(history_.size()),
        .tip = "Forward"
    });
    curX += 36.f;

    iconButton(ui_, "nav/up", curX, 8, {
        .icon = "arrow_upward",
        .size = 36,
        .radius = ui_.shapeRadius(36),
        .zoomHover = true,
        .enabled = crumbs_.size() > 1,
        .tip = "Up"
    });
    curX += 40.f;

    // ── Right Controls ──
    // Separator between window controls and the rest of the titlebar
    const float sepX = float(wl_.width) - 122.f;
    fill(ui_, {sepX, 16.f, 1.f, 20.f}, 0, fade(P.outlineVariant, 0.5f));

    // Window controls
    iconButton(ui_, "minimize", float(wl_.width) - 114, 8, {.icon = "remove", .size = 36, .zoomHover = true, .tip = "Minimize"});
    iconButton(ui_, "maximize", float(wl_.width) - 78, 8, {.icon = wl_.maximized ? "filter_none" : "crop_square", .size = 36, .zoomHover = true, .tip = wl_.maximized ? "Restore" : "Maximize"});
    iconButton(ui_, "close", float(wl_.width) - 42, 8, {.icon = "close", .size = 36, .zoomHover = true, .tip = "Close"});

    // Info toggle button for the details panel
    const float infoW = 36.f;
    const float sortW = 36.f;
    const float viewW = 36.f;

    float rx = sepX - 12.f;
    if (!panelAutoHidden()) {
        rx -= infoW;
        iconButton(ui_, "panel/info", rx, 8, {
            .icon = "info",
            .checkable = true,
            .checked = panelOpen_,
            .size = 36,
            .radius = ui_.shapeRadius(36),
            .fill = panelOpen_ ? 1.f : 0.f,
            .zoomHover = true,
            .tip = panelOpen_ ? "Hide details (Ctrl I)" : "Show details (Ctrl I)"
        });
    }

    // Group button
    const float groupW = 36.f;
    rx -= groupW + 6.f;
    groupButtonX_ = rx;
    iconButton(ui_, "view/group", rx, 8, {
        .icon = "view_agenda",
        .size = 36,
        .radius = ui_.shapeRadius(36),
        .zoomHover = true,
        .tip = "Group by"
    });

    const bool isRecent = fsModel_.isRecent();

    // Sort and show button
    rx -= sortW + 6.f;
    sortButtonX_ = rx;
    iconButton(ui_, "view/sort", rx, 8, {
        .icon = "sort",
        .size = 36,
        .radius = ui_.shapeRadius(36),
        .zoomHover = !isRecent,
        .enabled = !isRecent,
        .tip = isRecent ? "Sorted by newest" : "Sort options"
    });

    // View mode button with animated Lottie glyph (Grid <-> List morph)
    const std::string curView = currentViewMode();
    rx -= viewW + 6.f;
    iconButton(ui_, "view/mode", rx, 8, {
        .icon = "",
        .size = 36,
        .radius = ui_.shapeRadius(36),
        .zoomHover = true,
        .tip = (curView == "list") ? "Icons (Ctrl 1)" : "List (Ctrl 2)"
    });
    const float morphProgress = ui_.ease("view/mode/morph", (curView == "list") ? 1.f : 0.f, "emphasized", true);
    const float glyphSize = 20.f;
    drawMorph(ui_, Morph::GridList, {rx + (36.f - glyphSize) * 0.5f, 8.f + (36.f - glyphSize) * 0.5f, glyphSize, glyphSize}, morphProgress, P.colorOnSurfaceVariant);

    // Calculate space between left navigation and right tools to prevent any overlap
    const float availableForFilterAndAddress = rx - 12.f - curX;
    const bool compactFilter = availableForFilterAndAddress < 280.f;

    float filterX = 0.f;
    float filterW = 0.f;

    if (compactFilter) {
        filterW = 36.f;
        filterX = rx - 6.f - filterW;
        iconButton(ui_, "filter/compact_toggle", filterX, 8, {
            .icon = focus_ == 1 ? "close" : "search",
            .size = 36,
            .radius = ui_.shapeRadius(36),
            .zoomHover = true,
            .tip = "Filter (Ctrl F)"
        });
    } else {
        filterW = std::clamp(availableForFilterAndAddress * 0.35f, 130.f, 200.f);
        filterX = rx - 8.f - filterW;
        const std::string curFolder = crumbs_.empty() ? "Folder" : crumbs_.back().name;
        const SearchSpec fs{.placeholder = "Filter " + curFolder, .hint = "Ctrl F", .focused = focus_ == 1};
        searchField(ui_, "filter", {filterX, 8, filterW, 36}, filterEdit_, fs);
    }

    // ── Address Bar / Breadcrumbs in Title Bar ──
    // Width is constrained to stop 12px before filterX: strictly never overlaps!
    const float addrMaxW = std::max(0.f, filterX - 12.f - curX);
    const Box addrBox{curX, 8, addrMaxW, 36};
    if (editingPath_) {
        // Editable text input for path (Ctrl+L)
        const SearchSpec ss{.placeholder = "Type a folder path", .focused = focus_ == 2};
        searchField(ui_, "address/field", addrBox, pathEdit_, ss);
    } else {
        // Interactive breadcrumb bar (drag moves window; double-click opens text edit)
        ui_.hit("address/area", addrBox, radiusSm, kClick | kNoHover);
        Ui::Scope addrScope(ui_, addrBox);

        float cx = curX + 4.f;
        for (size_t i = 0; i < crumbs_.size(); ++i) {
            const bool last = (i == crumbs_.size() - 1);
            const std::string &crumbName = crumbs_[i].name;
            const Font f = last ? type::bodyLarge.bold(500) : type::bodyLarge;
            const float tw = textWidth(ui_, crumbName, f);
            const float cw = tw + 16.f;

            if (cx + cw > curX + addrMaxW - 8.f) break;

            const Box cb{cx, 10, cw, 32};
            const std::string cid = "crumb/" + std::to_string(i);
            stateLayer(ui_, cid, cb, ui_.shapeRadius(32), P.colorOnSurface, {.zoomHover = true});

            const float baseline = midBaseline(ui_, f, 10, 32);
            text(ui_, crumbName, cx + 8.f, baseline, f, last ? P.colorOnSurface : P.colorOnSurfaceVariant);
            cx += cw + 2.f;

            if (!last) {
                if (cx + 20.f > curX + addrMaxW - 8.f) break;
                const Box chevBox{cx, 10, 20.f, 32};
                const std::string chevId = "crumb/sep/" + std::to_string(i);
                stateLayer(ui_, chevId, chevBox, ui_.shapeRadius(32), P.colorOnSurface, {.zoomHover = true});
                glyph(ui_, "chevron_right", chevBox.cx(), 26, 16, fade(P.colorOnSurfaceVariant, .75f));
                cx += 20.f + 2.f;
            }
        }
    }
}

// ── Sidebar (Shelf & Shade) ──
void App::sidebar() {
    const auto &P = ui_.pal();
    const float h = std::max(0.f, float(wl_.height) - kTitlebarH);
    const float sw = sidebarW_;
    if (sw <= 0.5f || h <= 0) return;

    const float openT = std::clamp((sidebarW_ - kSidebarRail) / (kSidebarFull - kSidebarRail), 0.f, 1.f);
    const float dockedT = std::clamp((contentLeft_ - kSidebarRail) / (kSidebarFull - kSidebarRail), 0.f, 1.f);
    const float sheet = shelfOpacity_;

    // Translucent glass shelf tint matching theme (surface / windowShelf)
    const auto baseBg = (glass() && dockedT > 0.001f) ? mix(P.surface, fade(P.surface, sheet), dockedT) : P.surface;
    fill(ui_, {0, kTitlebarH, sw, h}, 0, baseBg);

    // Subtle edge border separating shelf from the box
    if (dockedT > 0.001f) {
        fill(ui_, {contentLeft_ - 1, kTitlebarH, 1, h}, 0, fade(P.outlineVariant, .55f * dockedT));
    }

    // Shadow when extended as shade over content (sidebarW_ > contentLeft_)
    const float over = sidebarW_ - contentLeft_;
    if (over > 0.5f && h > 0) {
        const float sa = std::clamp(over / 40.f, 0.f, 1.f);
        const SkRect sr = SkRect::MakeXYWH(sidebarW_, kTitlebarH, 12, h);
        const SkPoint pts[2] = {{sidebarW_, kTitlebarH}, {sidebarW_ + 12, kTitlebarH}};
        const SkColor4f cols[2] = {{0, 0, 0, 0.16f * sa}, {0, 0, 0, 0}};
        SkPaint sp;
        sp.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, SkTileMode::kClamp), {})));
        ui_.canvas()->drawRect(sr, sp);
    }

    Ui::Scope scope(ui_, {0, kTitlebarH, sw, h});
    ui_.hit("sidebar", {0, kTitlebarH, sw, h}, 0, kWheel);

    const float itemW = sw - 16.f;
    // The list scrolls when the window is too short for it; Settings stays pinned below it.
    const float listTop = kTitlebarH, listBottom = float(wl_.height) - 46.f - 6.f;
    sidebarScroll_ = std::clamp(sidebarScroll_, 0.f, sidebarMaxScroll_);
    float y = kTitlebarH + 12.f - sidebarScroll_;
    const float groupH = 30.f;

    // Render grouped sidebar sections: Places, Devices, Shortcuts
    std::string currentSec;
    placeRects_.clear();
    float zoneTop = -1.f, zoneBottom = -1.f;
    std::optional<Ui::Scope> listClip;
    listClip.emplace(ui_, Box{0, listTop, sw, std::max(0.f, listBottom - listTop)});
    for (const auto &pl : fsModel_.places()) {
        if (pl.section != currentSec) {
            if (currentSec == "Shortcuts" && zoneBottom < 0.f) zoneBottom = y;
            currentSec = pl.section;
            if (currentSec == "Shortcuts") zoneTop = y + 6.f;
            if (y + sidebarScroll_ > kTitlebarH + 16.f) {
                y += 6.f;
                fill(ui_, {16.f, y, itemW - 8.f, 1.f}, 0, fade(P.outlineVariant, 0.4f));
                y += 10.f;
            }
            if (openT > 0.02f) {
                label(ui_, currentSec, {20.f, y + 6.f, itemW, 20.f}, type::labelMedium, fade(P.colorOnSurfaceVariant, openT));
            }
            if (openT < 0.98f) {
                const float lineW = 32.f;
                const float lineX = (kSidebarRail - lineW) / 2.f;
                fill(ui_, {lineX, y + 16.f, lineW, 1.f}, 0, fade(P.outlineVariant, (1.f - openT) * 0.45f));
            }
            y += groupH;
        }

        const bool selected = (pl.name == selectedPlace_ || pl.path == currentPath_);
        const bool isDevice = (pl.section == "Devices");
        const float rH = (isDevice || !pl.subtitle.empty()) ? 48.f : 36.f;
        const Box rb{8.f, y, itemW, rH};
        placeRects_[pl.path] = rb;

        listRow(ui_, "place/" + pl.id, rb, {
            .icon = pl.icon == "folder-gdrive" ? "" : pl.icon,
            .checked = selected,
            .zoomHover = true,
            .centerFill = true,
            .radius = radiusSm,
            .leftPadding = 12.f + 4.f * (1.f - openT),
            .trailingWidth = (isDevice && pl.ejectable) ? 38.f : 0.f,
            .itemKey = pl.id
        });

        if (pl.icon == "folder-gdrive") {
            const float lp = 12.f + 4.f * (1.f - openT);
            const float gs = 22.f;
            const float gT = ui_.ease("place/" + pl.id + "#cf#amount", selected ? 1.f : 0.f, "standard", true);
            drawDriveActivity(ui_, "place/" + pl.id, {rb.x + lp, rb.y + (rH - gs) * 0.5f, gs, gs}, pl.busy,
                              mix(P.colorOnSurfaceVariant, P.colorOnSecondaryContainer, std::clamp(gT, 0.f, 1.f)));
        }

        if (openT > 0.05f) {
            const float selT = ui_.ease("place/" + pl.id + "#cf#amount", selected ? 1.f : 0.f, "standard", true);
            const auto textCol = mix(P.colorOnSurface, P.colorOnSecondaryContainer, std::clamp(selT, 0.f, 1.f));
            if (!pl.subtitle.empty()) {
                // Two lines: the name, then a device's capacity or another place's problem (a warning)
                text(ui_, pl.name, 48.f, y + 18.f, type::bodyMedium, fade(textCol, openT));
                const float subW = itemW - 48.f;
                text(ui_, kit::elided(ui_, pl.subtitle, type::labelSmall, subW), 48.f, y + 36.f, type::labelSmall,
                     isDevice ? fade(P.colorOnSurfaceVariant, openT * 0.85f) : fade(P.errorColor, openT));
            } else {
                text(ui_, pl.name, 48.f, midBaseline(ui_, type::bodyMedium, y, rH), type::bodyMedium, fade(textCol, openT));
            }

            if (isDevice && pl.ejectable) {
                const float ejSize = 28.f;
                const float ejX = rb.x + rb.w - ejSize - 4.f;
                const float ejY = y + (rH - ejSize) / 2.f;
                iconButton(ui_, "device/eject/" + pl.id, ejX, ejY, {
                    .icon = "eject",
                    .size = ejSize,
                    .radius = ui_.shapeRadius(ejSize),
                    .zoomHover = true,
                    .tip = "Eject " + pl.name
                });
            }
        }

        y += rH + 2.f;
    }
    listClip.reset();
    sidebarMaxScroll_ = std::max(0.f, y + sidebarScroll_ + 8.f - listBottom);
    if (zoneTop >= 0.f) zoneTop = std::max(zoneTop, listTop);
    if (zoneBottom >= 0.f) zoneBottom = std::min(zoneBottom, listBottom);

    // Where a dragged folder becomes a shortcut: the Shortcuts section, or the free space below the list
    {
        const float settingsTop = float(wl_.height) - 46.f - 6.f;
        const float z0 = zoneTop >= 0.f ? zoneTop : y + 4.f;
        const float z1 = zoneTop >= 0.f ? (zoneBottom >= 0.f ? zoneBottom : settingsTop) : settingsTop;
        shortcutsZone_ = (z1 - z0 >= 28.f) ? Box{8.f, z0, itemW, z1 - z0} : Box{};
    }

    // Settings at the bottom of the sidebar (matches ShelfNavItem settings in FilesWindow.qml)
    const Box sbBox{8, float(wl_.height) - 46.f, itemW, 36};
    listRow(ui_, "nav/settings", sbBox, {
        .icon = "settings",
        .checked = settingsOpen_,
        .zoomHover = true,
        .radius = radiusSm,
        .leftPadding = 12.f
    });
    if (openT > 0.05f) {
        text(ui_, "Settings", 48, midBaseline(ui_, type::bodyMedium, sbBox.y, 36), type::bodyMedium, fade(P.colorOnSurface, openT));
    }
}

// ── New downloads (NewDownloadsStrip.qml) ──
void App::layoutStrip() {
    stripCards_.clear();
    if (fsModel_.isStack()) {  // a stack's toolbar takes the strip's place (stacks_ui.cpp)
        stripRects_.clear();
        stripScroll_ = stripMaxScroll_ = 0.f;
        stripH_ = kStackBarH;
        return;
    }
    if (fsModel_.isRecent()) {
        const std::string dls = FsModel::xdgDir("DOWNLOAD");
        const int64_t dayAgo = int64_t(std::time(nullptr)) - 24 * 3600;
        const auto &items = fsModel_.items();  // the Recent page is newest first
        for (size_t i = 0; i < items.size() && stripCards_.size() < 12; ++i) {
            const FileItem &f = items[i];
            if (f.isDir || f.mtimeSec < dayAgo || f.path.size() <= dls.size() + 1) continue;
            if (f.path.compare(0, dls.size() + 1, dls + "/") != 0 || f.path.find('/', dls.size() + 1) != std::string::npos) continue;
            const std::string ext = f.name.substr(f.name.rfind('.') + 1);
            if (ext == "part" || ext == "crdownload" || ext == "download") continue;
            stripCards_.push_back(i);
        }
    }
    // Shown when there's room for it and the files under it (mainArea.height > 520).
    const float mainH = float(wl_.height) - kTitlebarH - statusBarH();
    stripH_ = !stripCards_.empty() && mainH > 520.f ? kStripH : 0.f;
    if (stripH_ <= 0.f) stripRects_.clear(), stripScroll_ = 0.f;
}

void App::drawStrip(float left, float w) {
    if (fsModel_.isStack()) { drawStackBar(left, w); return; }
    const auto &P = ui_.pal();
    const float top = kTitlebarH;
    fill(ui_, {left, top, w, stripH_}, 0, P.windowBody);
    text(ui_, "New downloads", left + 20.f, midBaseline(ui_, type::titleSmall, top + 10.f, 20.f), type::titleSmall, P.colorOnSurface);

    constexpr float cardW = 168.f, cardH = 164.f, gap = 10.f, margin = 16.f;
    const float listY = top + 40.f, listH = 172.f;
    stripMaxScroll_ = std::max(0.f, margin * 2.f + float(stripCards_.size()) * (cardW + gap) - gap - w);
    stripScroll_ = std::clamp(stripScroll_, 0.f, stripMaxScroll_);
    stripRects_.clear();
    const int64_t now = int64_t(std::time(nullptr));
    const auto &items = fsModel_.items();

    Ui::Scope scope(ui_, {left, listY, w, listH});
    for (size_t k = 0; k < stripCards_.size(); ++k) {
        const size_t idx = stripCards_[k];
        const FileItem &f = items[idx];
        const Box card{left + margin + float(k) * (cardW + gap) - stripScroll_, listY, cardW, cardH};
        if (card.right() < left || card.x > left + w) continue;
        stripRects_.push_back({card, idx});
        const bool fresh = now - f.mtimeSec < 3600;
        const bool selected = isSelected(f.path);
        const float rad = ui_.shapeRadius(48.f);
        fill(ui_, card, rad, selected ? P.secondaryContainer : P.windowCard);
        if (fresh) stroke(ui_, card, rad, 2.f, P.primary);
        // A click toggles, a double-click opens, a right-click is this file's menu: as the views.
        stateLayer(ui_, "dlcard/" + std::to_string(idx), card, rad, P.colorOnSurface);

        const Box prev{card.x + 10.f, card.y + 10.f, card.w - 20.f, 96.f};
        bool needWake = false;
        stillwater::ui::ThumbInfo thumb = thumbCache_.get(f.path, f.mime, f.mtimeSec, f.sizeBytes, needWake);
        if (needWake) dirty_ = true;
        if (thumb.image && thumb.image->width() > 0 && thumb.image->height() > 0) {
            const float aspect = float(thumb.image->width()) / float(thumb.image->height());
            float dw = prev.w, dh = prev.w / aspect;
            if (dh > prev.h) dh = prev.h, dw = prev.h * aspect;
            const Box d{prev.cx() - dw / 2.f, prev.cy() - dh / 2.f, dw, dh};
            heroRects_[f.path] = d;
            SkPaint p;
            ui_.canvas()->drawImageRect(thumb.image, d.sk(), SkSamplingOptions(SkFilterMode::kLinear), &p);
        } else {
            kit::icon(ui_, f.icon, prev.cx(), prev.cy(), 64);
        }
        if (fresh) {
            const float tw = textWidth(ui_, "New", type::labelSmall) + 12.f;
            const Box badge{card.right() - 8.f - tw, card.y + 8.f, tw, 20.f};
            fill(ui_, badge, 6.f, P.primary);
            label(ui_, "New", badge, type::labelSmall, P.colorOnPrimary, Align::Center);
        }
        const float tx = card.x + 12.f, tw = card.w - 24.f;
        label(ui_, f.name, {tx, prev.bottom() + 8.f, tw, 20.f}, type::labelLarge, selected ? P.colorOnSecondaryContainer : P.colorOnSurface);
        const auto &wr = TrackerIndex::instance().writerFor(f.path);
        const bool hasIcon = !wr.icon.empty();
        if (hasIcon) kit::icon(ui_, wr.icon, tx + 7.f, prev.bottom() + 38.f, 14);
        const std::string sub = (wr.name.empty() ? "" : wr.name + " · ") + f.modified;
        label(ui_, sub, {tx + (hasIcon ? 18.f : 0.f), prev.bottom() + 29.f, tw - (hasIcon ? 18.f : 0.f), 18.f}, type::bodySmall, P.colorOnSurfaceVariant);
    }
}

// ── Folder View (Center Content Pane) ──
void App::folderView() {
    const auto &P = ui_.pal();
    const float navT = navAnimStep();
    const float left = contentLeft_;
    const float pw = folderPanelW();
    const float panelX = float(wl_.width) - pw;
    const float w = std::max(1.f, panelX - left);
    const float totalW = std::max(1.f, float(wl_.width) - left + 4.f);
    const float h = std::max(0.f, float(wl_.height) - kTitlebarH + 4.f);
    const float statusH = statusBarH();
    const float statusY = float(wl_.height) - statusH;

    // Solid opaque background for the center content and the bottom status bar spanning all the way to right edge
    NavKind navKind = (navT < 0.999f) ? navKind_ : NavKind::None;
    if (navKind == NavKind::Back) {
        auto at = folderIconsPrev_.find(navPath_);
        if (at != folderIconsPrev_.end()) navAnchorIcon_ = at->second;
        else navKind = NavKind::Push;
    }
    if (navKind == NavKind::Into && !navHasFromIcon_) navKind = NavKind::Push;
    if (navKind != NavKind::None && !navOld_) navKind = NavKind::None;
    // Into / Push: the old view stays underneath as a snapshot, the new one comes over it
    const bool oldBeneath = (navKind == NavKind::Into || navKind == NavKind::Push);
    fill(ui_, {left, kTitlebarH, totalW, h}, 0, P.windowBody);
    ui_.hit("folder/bg", {left, kTitlebarH, w, h}, 0, kClick | kWheel);

    layoutStrip();
    const std::string curView = currentViewMode();
    const float headerH = (curView == "list") ? 34.f : 0.f;
    const float viewTop = kTitlebarH + stripH_ + headerH;  // the downloads strip, then the column header
    const float viewH = statusY - viewTop;
    const bool isRecent = fsModel_.isRecent();
    const bool isStack = fsModel_.isStack();
    const GroupMode eff = effectiveGroupMode();

    {
        // Scope clipping strictly for folder items so they do not bleed into the panel or status bar or selection bar or header
        Ui::Scope scope(ui_, {left, viewTop, w, viewH});

        // Navigation transition. The last frame of the old folder is replayed as a snapshot.
        // Folders animate with the folder-open glyph: its sheet ends as a square that is the page.
        //  Into: the folder opens on its tile, then the page grows out of the sheet square
        //  Back: the page shrinks into the sheet square, then the folder closes; the new view settles
        //        in with a zoom-out around that icon
        //  Push (nothing to anchor to): the old folder stays, the new one slides up from below
        const SkRect V = SkRect::MakeXYWH(left, viewTop, w, viewH);
        constexpr float kSplit = 0.35f;  // share of the animation for the folder opening / closing
        auto smooth = [](float x) { x = std::clamp(x, 0.f, 1.f); return x * x * (3.f - 2.f * x); };
        struct NavXform {
            SkCanvas *c = nullptr;
            int saveCount = 0;
            std::function<void()> overlay;
            ~NavXform() {
                if (c) c->restoreToCount(saveCount);
                if (overlay) overlay();
            }
        } navXform;
        if (navKind != NavKind::None) {
            SkCanvas *cv = ui_.canvas();
            const float k = navT;
            // tile background under the glyph, hiding the static icon of the snapshot / the real view
            auto glyphOnTile = [this, &P](const FolderIcon &fi, float open) {
                fill(ui_, fi.tile, ui_.shapeRadius(std::min(fi.tile.w, fi.tile.h)) * 0.f + 12.f,
                     fi.selected ? P.secondaryContainer : P.windowBody);
                // A coloured folder (folder_style.hpp) opens in its colour: the animation through its tint
                const auto tint = kit::folderColor(kit::folderLook(fi.iconName).color);
                if (tint) {
                    SkPaint lp;
                    lp.setColorFilter(kit::folderTint(*tint));
                    const SkRect lb = fi.icon.sk().makeOutset(4.f, 4.f);
                    ui_.canvas()->saveLayer(&lb, &lp);
                }
                drawFolderOpen(ui_, fi.icon, open, P.windowBody, P.outlineVariant, kit::folderOverlayGlyph(fi.iconName));
                if (tint) ui_.canvas()->restore();
            };
            if (oldBeneath) {
                cv->save();
                cv->clipRect(V);
                cv->drawPicture(navOld_);
                if (navKind == NavKind::Into) {
                    glyphOnTile(navFromIcon_, smooth(k / kSplit));
                }
                cv->restore();
                navXform.c = cv;
                navXform.saveCount = cv->save();
                cv->clipRect(V);
                if (navKind == NavKind::Into) {
                    const SkRect S = navFromIcon_.icon.sk();
                    const float kb = smooth((k - kSplit) / (1.f - kSplit));
                    if (k <= kSplit) {
                        cv->clipRect(SkRect::MakeEmpty());  // the folder is still opening: no page yet
                    } else {
                        const SkRect R = SkRect::MakeLTRB(S.fLeft + (V.fLeft - S.fLeft) * kb, S.fTop + (V.fTop - S.fTop) * kb,
                                                          S.fRight + (V.fRight - S.fRight) * kb, S.fBottom + (V.fBottom - S.fBottom) * kb);
                        const float rad = 6.f * (1.f - kb);
                        cv->clipRRect(SkRRect::MakeRectXY(R, rad, rad), true);
                        // zoom about the centre of the target icon, so the page grows from the icon itself
                        const float s0 = std::max(S.width() / V.width(), S.height() / V.height());
                        const float sc = s0 + (1.f - s0) * kb;
                        cv->translate(S.centerX(), S.centerY());
                        cv->scale(sc, sc);
                        cv->translate(-S.centerX(), -S.centerY());
                    }
                } else {
                    cv->translate(0.f, (1.f - navT) * V.height());
                }
                fill(ui_, {left, viewTop, w, viewH}, 0, P.windowBody);
            } else {
                const float zs = 1.f + 0.12f * (1.f - k);
                const FolderIcon fi = navAnchorIcon_;
                const SkRect S0 = fi.icon.sk();
                const SkRect S = SkRect::MakeXYWH(S0.centerX() - S0.width() * zs / 2.f, S0.centerY() - S0.height() * zs / 2.f,
                                                  S0.width() * zs, S0.height() * zs);
                navXform.c = cv;
                navXform.saveCount = cv->save();
                cv->clipRect(V);
                cv->translate(S0.centerX(), S0.centerY());
                cv->scale(zs, zs);
                cv->translate(-S0.centerX(), -S0.centerY());
                navXform.overlay = [this, V, S, S0, fi, k, zs, glyphOnTile, smooth]() {
                    SkCanvas *c2 = ui_.canvas();
                    const float shrink = smooth(k / (1.f - kSplit));  // page into the square
                    const float close = smooth((k - (1.f - kSplit)) / kSplit);  // then the folder closes
                    c2->save();
                    c2->clipRect(V);
                    c2->translate(S0.centerX(), S0.centerY());
                    c2->scale(zs, zs);
                    c2->translate(-S0.centerX(), -S0.centerY());
                    glyphOnTile(fi, 1.f - close);
                    c2->restore();
                    if (k >= 1.f - kSplit) return;  // page is gone, only the closing folder remains
                    const SkRect R = SkRect::MakeLTRB(V.fLeft + (S.fLeft - V.fLeft) * shrink, V.fTop + (S.fTop - V.fTop) * shrink,
                                                      V.fRight + (S.fRight - V.fRight) * shrink, V.fBottom + (S.fBottom - V.fBottom) * shrink);
                    c2->save();
                    c2->clipRect(V);
                    const float rad = 6.f * shrink;
                    c2->clipRRect(SkRRect::MakeRectXY(R, rad, rad), true);
                    const float s0 = std::max(S.width() / V.width(), S.height() / V.height());
                    const float sc = 1.f + (s0 - 1.f) * shrink;
                    c2->translate(S.centerX(), S.centerY());
                    c2->scale(sc, sc);
                    c2->translate(-S.centerX(), -S.centerY());
                    c2->clipRect(V);  // only the old folder view: the snapshot is the whole window
                    c2->drawPicture(navOld_);
                    c2->restore();
                };
            }
        }

        const float now = float(monoMs()) * 0.003f;
        const auto &items = fsModel_.items();
        const auto indices = filteredIndices();
        const auto groups = buildGroups(indices);

        if (indices.empty()) {
            folderMaxScroll_ = 0.f;
            folderTiles_.clear();
            pendingFolderTiles_.clear();
            const std::string emptyIcon = isRecent ? "schedule" : "folder_open";
            const std::string emptyText = isRecent ? "Nothing new in the last 30 days." : isStack ? "Nothing in this stack matches." : "This folder is empty.";
            const float midX = left + w / 2.f;
            const float midY = viewTop + viewH * 0.42f;
            glyph(ui_, emptyIcon, midX, midY, 56, fade(P.colorOnSurfaceVariant, 0.45f));
            const Box textBox{left + 20.f, midY + 40.f, w - 40.f, 30.f};
            label(ui_, emptyText, textBox, type::bodyLarge, fade(P.colorOnSurfaceVariant, 0.75f), Align::Center);
        } else {
            ++folderTileFrame_;
            pendingFolderTiles_.clear();

            auto hashU64 = [](uint64_t &h, uint64_t v) {
                h ^= v;
                h *= 1099511628211ULL;
            };
            auto hashF32 = [&](uint64_t &h, float v) {
                uint32_t bits = 0;
                std::memcpy(&bits, &v, sizeof(bits));
                hashU64(h, bits);
            };
            auto hashStr = [&](uint64_t &h, const std::string &s) {
                hashU64(h, s.size());
                for (unsigned char ch : s) hashU64(h, ch);
            };
            auto hashRgba = [&](uint64_t &h, const Rgba &c) {
                hashF32(h, c.r); hashF32(h, c.g); hashF32(h, c.b); hashF32(h, c.a);
            };

            const bool isGrid = (curView == "grid");
            const float cellW = isGrid ? gridCellW() : 0.f;
            const float cellH = isGrid ? gridCellH() : 0.f;
            const int cols = isGrid ? std::max(1, int((w - 24.f) / cellW)) : 1;
            const float actualCellW = isGrid ? (w - 24.f) / float(cols) : 0.f;
            const float rowH = isGrid ? 0.f : listRowH();

            const bool showSize = !isGrid && (w > 460.f);
            const bool showKind = !isGrid && (w > 540.f);
            const float sizeW = showSize ? 96.f : 0.f;
            const float timeW = 140.f;
            const float kindW = showKind ? std::clamp(w * 0.20f, 130.f, 200.f) : 0.f;
            const float nameW = std::max(120.f, (w - 24.f) - sizeW - timeW - kindW);

            float totalH = 0.f;
            for (const auto &grp : groups) {
                if (eff != GroupMode::None && !grp.name.empty()) {
                    totalH += 34.f;
                }
                if (isGrid) {
                    const int groupRows = int((grp.indices.size() + cols - 1) / cols);
                    totalH += float(groupRows) * cellH + (eff != GroupMode::None ? 8.f : 0.f);
                } else {
                    totalH += float(grp.indices.size()) * rowH + (eff != GroupMode::None ? 6.f : 0.f);
                }
            }
            folderMaxScroll_ = std::max(0.f, totalH - viewH + 24.f);
            if (folderScrollAnimating_) {
                folderScrollTarget_ = std::clamp(folderScrollTarget_, 0.f, folderMaxScroll_);
                folderScroll_ = ui_.ease("folder/scroll", folderScrollTarget_, "quick", true);
                if (std::abs(folderScroll_ - folderScrollTarget_) <= 0.005f) {
                    folderScroll_ = folderScrollTarget_;
                    ui_.snap("folder/scroll", folderScroll_);
                    folderScrollAnimating_ = false;
                } else {
                    dirty_ = true;
                }
            }

            const float contentH = std::max(1.f, totalH + 24.f);
            const float visTop = std::max(0.f, folderScroll_);
            const float visBot = std::min(contentH, folderScroll_ + std::max(1.f, viewH));
            const int firstTile = std::max(0, int(std::floor(visTop / kFolderTileH)));
            const int lastTile = std::max(firstTile, int(std::floor(std::max(0.f, visBot - 0.001f) / kFolderTileH)));
            const float rangeTop = float(firstTile) * kFolderTileH;
            const float rangeBot = float(lastTile + 1) * kFolderTileH;

            uint64_t baseHash = 14695981039346656037ULL;
            hashF32(baseHash, w);
            hashF32(baseHash, float(wl_.scale));
            hashU64(baseHash, isGrid ? 1ULL : 0ULL);
            hashF32(baseHash, zoom_);
            hashU64(baseHash, uint64_t(eff));
            hashU64(baseHash, isRecent ? 1ULL : isStack ? 2ULL : 0ULL);
            hashU64(baseHash, theme_.dark ? 1ULL : 0ULL);
            hashRgba(baseHash, P.windowBody);
            hashRgba(baseHash, P.colorOnSurface);
            hashRgba(baseHash, P.colorOnSurfaceVariant);
            hashRgba(baseHash, P.colorOnSecondaryContainer);
            hashRgba(baseHash, P.primary);
            hashRgba(baseHash, P.outlineVariant);

            std::vector<uint64_t> tileHashes(size_t(lastTile - firstTile + 1), baseHash);
            std::unordered_map<size_t, stillwater::ui::ThumbInfo> itemThumbs;

            struct DynOverlay {
                bool scrub = false;
                bool shimmer = false;
                size_t k = 0;
                Box drawBox;
                Box shimBox;
                stillwater::ui::ThumbInfo thumb;
            };
            std::vector<DynOverlay> dynOverlays;

            // Pass 1: Hit testing, selection/hover backgrounds, and per-tile cache hashes
            float contentY = 0.f;
            for (const auto &grp : groups) {
                if (eff != GroupMode::None && !grp.name.empty()) {
                    const float hy = contentY;
                    if (hy + 34.f > rangeTop && hy < rangeBot) {
                        const int t0 = std::max(firstTile, int(std::floor(hy / kFolderTileH)));
                        const int t1 = std::min(lastTile, int(std::floor(std::max(0.f, hy + 34.f - 0.001f) / kFolderTileH)));
                        for (int t = t0; t <= t1; ++t) {
                            auto &th = tileHashes[size_t(t - firstTile)];
                            hashStr(th, grp.name);
                            hashU64(th, grp.indices.size());
                        }
                    }
                    contentY += 34.f;
                }

                if (isGrid) {
                    const int groupRows = int((grp.indices.size() + cols - 1) / cols);
                    for (size_t k = 0; k < grp.indices.size(); ++k) {
                        const size_t idx = grp.indices[k];
                        const auto &it = items[idx];
                        const int col = int(k % cols);
                        const int row = int(k / cols);
                        const float itemY = contentY + float(row) * cellH;
                        if (itemY + cellH <= rangeTop || itemY >= rangeBot) continue;

                        const float cx = left + 12.f + float(col) * actualCellW;
                        const float cy = viewTop + itemY - folderScroll_;
                        const bool selected = isSelected(it.path);

                        stillwater::ui::ThumbInfo thumb;
                        if (!it.isDir) {
                            bool needWake = false;
                            thumb = thumbCache_.get(it.path, it.mime, it.mtimeSec, it.sizeBytes, needWake);
                            if (needWake) dirty_ = true;
                            itemThumbs[idx] = thumb;
                        }

                        const int t0 = std::max(firstTile, int(std::floor(itemY / kFolderTileH)));
                        const int t1 = std::min(lastTile, int(std::floor(std::max(0.f, itemY + cellH - 0.001f) / kFolderTileH)));
                        for (int t = t0; t <= t1; ++t) {
                            auto &th = tileHashes[size_t(t - firstTile)];
                            hashU64(th, idx);
                            hashStr(th, it.path);
                            hashStr(th, it.icon);  // a folder's look (folder_style.hpp) changes no mtime
                            hashU64(th, uint64_t(it.mtimeSec));
                            hashU64(th, uint64_t(it.sizeBytes));
                            hashU64(th, selected ? 1ULL : 0ULL);
                            hashU64(th, reinterpret_cast<uintptr_t>(thumb.image.get()));
                            hashU64(th, (thumb.story && thumb.story->valid()) ? reinterpret_cast<uintptr_t>(thumb.story.get()) : 0ULL);
                        }

                        if (cy + cellH < viewTop || cy > viewTop + viewH) continue;

                        const Box tileBox{cx + 4.f, cy + 4.f, actualCellW - 8.f, cellH - 8.f};
                        tileRects_[it.path] = tileBox;
                        const std::string id = "file/" + std::to_string(idx);
                        const float selT = centerFill(ui_, id + "#sel", tileBox, selected, P.secondaryContainer, radiusMd, {
                            .itemKey = it.path
                        });
                        const bool isCurrent = (selectedItem_ == int(idx));
                        if (isCurrent && !selected) {
                            stroke(ui_, tileBox, radiusMd, 1.f, fade(P.colorOnSurface, 0.3f));
                        }
                        const auto wash = mix(P.colorOnSurface, P.colorOnSecondaryContainer, std::clamp(selT, 0.f, 1.f));
                        stateLayer(ui_, id, tileBox, radiusMd, wash, {.zoomHover = true});

                        const float iconY = cy + 12.f;
                        const float maxVisualW = std::round(72.f * zoom_);
                        const float maxVisualH = std::round(64.f * zoom_);
                        const int folderPx = int(std::round(52.f * zoom_));
                        if (it.isDir) {
                            const float fh = float(folderPx) / 2.f;
                            folderIcons_[it.path] = {tileBox, {cx + actualCellW / 2.f - fh, iconY + maxVisualH / 2.f - fh, float(folderPx), float(folderPx)}, selected, it.icon};
                        } else {
                            const bool isHovered = (px_ >= tileBox.x && px_ < tileBox.right() && py_ >= tileBox.y && py_ < tileBox.bottom());
                            const bool hasStory = (thumb.story && thumb.story->valid());
                            if (thumb.image || hasStory) {
                                float imgW = float(thumb.image ? thumb.image->width() : (thumb.story ? thumb.story->frameW : 72));
                                float imgH = float(thumb.image ? thumb.image->height() : (thumb.story ? thumb.story->frameH : 64));
                                if (imgW <= 0.f || imgH <= 0.f) { imgW = maxVisualW; imgH = maxVisualH; }
                                const float aspect = imgW / imgH;
                                float drawW = maxVisualW, drawH = maxVisualW / aspect;
                                if (drawH > maxVisualH) { drawH = maxVisualH; drawW = maxVisualH * aspect; }
                                const Box drawBox{cx + (actualCellW - drawW) / 2.f, iconY + (maxVisualH - drawH) / 2.f, drawW, drawH};
                                heroRects_[it.path] = drawBox;
                                if (isHovered && hasStory) {
                                    dynOverlays.push_back({true, false, k, drawBox, {}, thumb});
                                }
                            } else if (thumb.isVideo || it.mime == "application/pdf") {
                                const Box shimBox{cx + (actualCellW - 60.f) / 2.f, iconY + (maxVisualH - 46.f) / 2.f, 60.f, 46.f};
                                dynOverlays.push_back({false, true, k, {}, shimBox, thumb});
                            }
                        }
                    }
                    contentY += float(groupRows) * cellH + (eff != GroupMode::None ? 8.f : 0.f);
                } else {
                    const float nameX = left + 12.f;
                    for (size_t idx : grp.indices) {
                        const auto &it = items[idx];
                        const float itemY = contentY;
                        contentY += rowH;
                        if (itemY + rowH <= rangeTop || itemY >= rangeBot) continue;

                        const float ry = viewTop + itemY - folderScroll_;
                        const bool selected = isSelected(it.path);

                        stillwater::ui::ThumbInfo thumb;
                        if (!it.isDir) {
                            bool needWake = false;
                            thumb = thumbCache_.get(it.path, it.mime, it.mtimeSec, it.sizeBytes, needWake);
                            if (needWake) dirty_ = true;
                            itemThumbs[idx] = thumb;
                        }

                        const int t0 = std::max(firstTile, int(std::floor(itemY / kFolderTileH)));
                        const int t1 = std::min(lastTile, int(std::floor(std::max(0.f, itemY + rowH - 0.001f) / kFolderTileH)));
                        for (int t = t0; t <= t1; ++t) {
                            auto &th = tileHashes[size_t(t - firstTile)];
                            hashU64(th, idx);
                            hashStr(th, it.path);
                            hashStr(th, it.icon);  // a folder's look (folder_style.hpp) changes no mtime
                            hashU64(th, uint64_t(it.mtimeSec));
                            hashU64(th, uint64_t(it.sizeBytes));
                            hashU64(th, selected ? 1ULL : 0ULL);
                            hashU64(th, reinterpret_cast<uintptr_t>(thumb.image.get()));
                        }

                        if (ry + rowH < viewTop || ry > viewTop + viewH) continue;

                        const Box rowBox{left + 12.f, ry, w - 24.f, rowH};
                        tileRects_[it.path] = rowBox;
                        const std::string id = "file/" + std::to_string(idx);
                        const float selT = centerFill(ui_, id + "#sel", rowBox, selected, P.secondaryContainer, radiusSm, {
                            .itemKey = it.path
                        });
                        const bool isCurrent = (selectedItem_ == int(idx));
                        if (isCurrent && !selected) {
                            stroke(ui_, rowBox, radiusSm, 1.f, fade(P.colorOnSurface, 0.3f));
                        }
                        const auto wash = mix(P.colorOnSurface, P.colorOnSecondaryContainer, std::clamp(selT, 0.f, 1.f));
                        stateLayer(ui_, id, rowBox, radiusSm, wash, {.zoomHover = true});

                        const float iconX = nameX + 8.f;
                        const float iconY = ry + (rowH - 26.f) / 2.f;
                        if (it.isDir) folderIcons_[it.path] = {rowBox, {iconX + 2.f, ry + (rowH - 22.f) / 2.f, 22.f, 22.f}, selected, it.icon};
                        else if (thumb.image) {
                            float imgW = float(thumb.image->width());
                            float imgH = float(thumb.image->height());
                            if (imgW <= 0.f || imgH <= 0.f) { imgW = 26.f; imgH = 26.f; }
                            const float aspect = imgW / imgH;
                            float drawW = 26.f, drawH = 26.f / aspect;
                            if (drawH > 26.f) { drawH = 26.f; drawW = 26.f * aspect; }
                            heroRects_[it.path] = {iconX + (26.f - drawW) / 2.f, iconY + (26.f - drawH) / 2.f, drawW, drawH};
                        }
                    }
                    if (eff != GroupMode::None) contentY += 6.f;
                }
            }

            // Helper to draw a single tile's static content in tile-local coordinates (0..w, 0..tileH)
            auto drawTileContent = [&](kit::Ui &tu, float tileTopY, float tileH) {
                float curY = -tileTopY;
                for (const auto &grp : groups) {
                    if (eff != GroupMode::None && !grp.name.empty()) {
                        const float hy = curY;
                        if (hy + 34.f > 0.f && hy < tileH) {
                            const std::string headerTitle = grp.name + " (" + std::to_string(grp.indices.size()) + ")";
                            const float textW = textWidth(tu, headerTitle, type::titleSmall);
                            label(tu, headerTitle, {16.f, hy + 4.f, textW + 8.f, 26.f}, type::titleSmall, P.primary);
                            fill(tu, {24.f + textW, hy + 17.f, w - 36.f - textW, 1.f}, 0, fade(P.outlineVariant, 0.45f));
                        }
                        curY += 34.f;
                    }

                    if (isGrid) {
                        const int groupRows = int((grp.indices.size() + cols - 1) / cols);
                        for (size_t k = 0; k < grp.indices.size(); ++k) {
                            const size_t idx = grp.indices[k];
                            const auto &it = items[idx];
                            const int col = int(k % cols);
                            const int row = int(k / cols);
                            const float cx = 12.f + float(col) * actualCellW;
                            const float cy = curY + float(row) * cellH;
                            if (cy + cellH <= 0.f || cy >= tileH) continue;

                            const bool selected = isSelected(it.path);
                            // A stack's item whose file isn't there: faded (stacks.hpp)
                            struct Dim { SkCanvas *c = nullptr; ~Dim() { if (c) c->restore(); } } dim;
                            if (it.missing) { dim.c = tu.canvas(); dim.c->saveLayerAlphaf(nullptr, 0.45f); }
                            const float iconY = cy + 12.f;
                            const float maxVisualW = std::round(72.f * zoom_);
                            const float maxVisualH = std::round(64.f * zoom_);
                            const int folderPx = int(std::round(52.f * zoom_));

                            if (it.isDir) {
                                kit::icon(tu, it.icon, cx + actualCellW / 2.f, iconY + maxVisualH / 2.f, folderPx);
                            } else {
                                const auto thumbIt = itemThumbs.find(idx);
                                const stillwater::ui::ThumbInfo thumb = (thumbIt != itemThumbs.end()) ? thumbIt->second : stillwater::ui::ThumbInfo{};
                                const bool hasStory = (thumb.story && thumb.story->valid());

                                if (thumb.image || hasStory) {
                                    float imgW = float(thumb.image ? thumb.image->width() : (thumb.story ? thumb.story->frameW : 72));
                                    float imgH = float(thumb.image ? thumb.image->height() : (thumb.story ? thumb.story->frameH : 64));
                                    if (imgW <= 0.f || imgH <= 0.f) { imgW = maxVisualW; imgH = maxVisualH; }

                                    const float aspect = imgW / imgH;
                                    float drawW = maxVisualW, drawH = maxVisualW / aspect;
                                    if (drawH > maxVisualH) { drawH = maxVisualH; drawW = maxVisualH * aspect; }
                                    const Box drawBox{cx + (actualCellW - drawW) / 2.f, iconY + (maxVisualH - drawH) / 2.f, drawW, drawH};
                                    const float thumbRad = 6.f;
                                    const SkRRect drawRR = SkRRect::MakeRectXY(drawBox.sk(), thumbRad, thumbRad);

                                    auto *c = tu.canvas();
                                    c->save();
                                    c->clipRRect(drawRR, true);
                                    if (thumb.image) {
                                        SkPaint p;
                                        c->drawImageRect(thumb.image, drawBox.sk(), SkSamplingOptions(SkFilterMode::kLinear), &p);
                                    } else if (hasStory) {
                                        const SkIRect srcR = thumb.story->frameRect(0);
                                        SkPaint p;
                                        c->drawImageRect(thumb.story->sprite, SkRect::Make(srcR), drawBox.sk(),
                                                         SkSamplingOptions(SkFilterMode::kLinear), &p, SkCanvas::kFast_SrcRectConstraint);
                                    }
                                    c->restore();
                                    stroke(tu, drawBox, thumbRad, 1.f, fade(P.colorOnSurface, 0.12f));

                                    if (thumb.isVideo) {
                                        int64_t durMs = (thumb.story && !thumb.story->timesMs.empty()) ? thumb.story->timesMs.back() : 0;
                                        if (durMs > 0) {
                                            const int secs = int(std::round(double(durMs) / 1000.0));
                                            char durBuf[32];
                                            if (secs >= 3600) {
                                                snprintf(durBuf, sizeof(durBuf), "%d:%02d:%02d", secs / 3600, (secs % 3600) / 60, secs % 60);
                                            } else {
                                                snprintf(durBuf, sizeof(durBuf), "%d:%02d", secs / 60, secs % 60);
                                            }
                                            const std::string durStr = durBuf;
                                            const float durW = textWidth(tu, durStr, type::labelSmall) + 6.f;
                                            const float durH = 15.f;
                                            const Box durBox{drawBox.right() - durW - 2.f, drawBox.bottom() - durH - 2.f, durW, durH};
                                            fill(tu, durBox, durH / 2.f, Rgba{0.f, 0.f, 0.f, 0.65f});
                                            const float baseline = midBaseline(tu, type::labelSmall, durBox.y, durH);
                                            text(tu, durStr, durBox.x + 3.f, baseline, type::labelSmall, Rgba{1.f, 1.f, 1.f, 1.f});
                                        } else {
                                            const Box playBox{drawBox.right() - 17.f, drawBox.bottom() - 17.f, 15.f, 15.f};
                                            fill(tu, playBox, 4.f, Rgba{0.f, 0.f, 0.f, 0.65f});
                                            glyph(tu, "play_arrow", playBox.cx(), playBox.cy(), 11, Rgba{1.f, 1.f, 1.f, 0.95f});
                                        }
                                    }
                                } else {
                                    kit::icon(tu, it.icon, cx + actualCellW / 2.f, iconY + maxVisualH / 2.f, int(std::round(48.f * zoom_)));
                                }
                            }

                            const Box nameBox{cx + 6.f, iconY + maxVisualH + 4.f, actualCellW - 12.f, 36.f};
                            const auto textCol = selected ? P.colorOnSecondaryContainer : P.colorOnSurface;
                            const auto nameLines = wrapAnywhere(tu, it.label(), type::bodySmall, nameBox.w, 2);
                            const float lineH = 15.f;
                            const float totalTextH = float(nameLines.size()) * lineH;
                            const float startY = nameBox.y + (nameBox.h - totalTextH) / 2.f;
                            for (size_t li = 0; li < nameLines.size(); ++li) {
                                text(tu, nameLines[li], nameBox.cx(),
                                     midBaseline(tu, type::bodySmall, startY + float(li) * lineH, lineH),
                                     type::bodySmall, textCol, Align::Center);
                            }
                        }
                        curY += float(groupRows) * cellH + (eff != GroupMode::None ? 8.f : 0.f);
                    } else {
                        const float nameX = 12.f;
                        const float sizeX = nameX + nameW;
                        const float timeX = sizeX + sizeW;
                        const float kindX = timeX + timeW;
                        for (size_t idx : grp.indices) {
                            const auto &it = items[idx];
                            const float ry = curY;
                            curY += rowH;
                            if (ry + rowH <= 0.f || ry >= tileH) continue;

                            const bool selected = isSelected(it.path);
                            // A stack's item whose file isn't there: faded (stacks.hpp)
                            struct Dim { SkCanvas *c = nullptr; ~Dim() { if (c) c->restore(); } } dim;
                            if (it.missing) { dim.c = tu.canvas(); dim.c->saveLayerAlphaf(nullptr, 0.45f); }
                            const float iconX = nameX + 8.f;
                            const float iconY = ry + (rowH - 26.f) / 2.f;

                            if (!it.isDir) {
                                const auto thumbIt = itemThumbs.find(idx);
                                const stillwater::ui::ThumbInfo thumb = (thumbIt != itemThumbs.end()) ? thumbIt->second : stillwater::ui::ThumbInfo{};
                                if (thumb.image) {
                                    float imgW = float(thumb.image->width());
                                    float imgH = float(thumb.image->height());
                                    if (imgW <= 0.f || imgH <= 0.f) { imgW = 26.f; imgH = 26.f; }
                                    const float aspect = imgW / imgH;
                                    float drawW = 26.f, drawH = 26.f / aspect;
                                    if (drawH > 26.f) { drawH = 26.f; drawW = 26.f * aspect; }
                                    const Box drawBox{iconX + (26.f - drawW) / 2.f, iconY + (26.f - drawH) / 2.f, drawW, drawH};
                                    const SkRRect thumbRR = SkRRect::MakeRectXY(drawBox.sk(), 4.f, 4.f);
                                    auto *c = tu.canvas();
                                    c->save();
                                    c->clipRRect(thumbRR, true);
                                    SkPaint p;
                                    c->drawImageRect(thumb.image, drawBox.sk(), SkSamplingOptions(SkFilterMode::kLinear), &p);
                                    c->restore();
                                    stroke(tu, drawBox, 4.f, 1.f, fade(P.colorOnSurface, 0.12f));
                                } else {
                                    kit::icon(tu, it.icon, iconX + 13.f, ry + rowH / 2.f, 22);
                                }
                            } else {
                                kit::icon(tu, it.icon, iconX + 13.f, ry + rowH / 2.f, 22);
                            }

                            const auto textCol = selected ? P.colorOnSecondaryContainer : P.colorOnSurface;
                            const auto subCol = selected ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant;
                            label(tu, it.label(), {nameX + 42.f, ry, nameW - 50.f, rowH}, type::bodyMedium, textCol, Align::Left);
                            if (showSize) label(tu, it.size, {sizeX + 8.f, ry, sizeW - 16.f, rowH}, type::bodySmall, subCol, Align::Right);
                            label(tu, it.modified, {timeX + 8.f, ry, timeW - 16.f, rowH}, type::bodySmall, subCol, Align::Left);
                            if (showKind) {
                                const std::string col4Text = (isRecent || isStack) ? (!it.source.empty() ? it.source : it.kind) : it.kind;
                                const bool srcIcon = isRecent && !it.sourceIcon.empty();
                                if (srcIcon) kit::icon(tu, it.sourceIcon, kindX + 16.f, ry + rowH / 2.f, 16);
                                const float tx = kindX + 8.f + (srcIcon ? 22.f : 0.f);
                                label(tu, col4Text, {tx, ry, kindW - 16.f - (srcIcon ? 22.f : 0.f), rowH}, type::bodySmall, subCol, Align::Left);
                            }
                        }
                        if (eff != GroupMode::None) curY += 6.f;
                    }
                }
            };

            // Pass 2: Blit cached tiles (or record & queue rasterization on cache miss)
            const float devScale = std::max(0.5f, float(wl_.scale));
            const bool scrollingNow = folderScrollAnimating_ ||
                                      (std::abs(folderScroll_ - folderScrollPrev_) > 0.001f) ||
                                      (std::abs(left - folderLeftPrev_) > 0.001f);
            folderScrollPrev_ = folderScroll_;
            folderLeftPrev_ = left;

            for (int t = firstTile; t <= lastTile; ++t) {
                const float tileTopY = float(t) * kFolderTileH;
                const float tileH = std::min(kFolderTileH, std::max(1.f, contentH - tileTopY));
                const int pxW = std::max(1, int(std::ceil(w * devScale)));
                const int pxH = std::max(1, int(std::ceil(tileH * devScale)));
                const float screenY = viewTop + tileTopY - folderScroll_;
                // On the device grid as a whole (origin + scroll): tiles are rasterized at phase 0.
                const SkPoint at = kit::devicePoint(ui_, left, screenY);
                const float drawX = at.fX;
                const float drawY = at.fY;
                const SkRect dst = SkRect::MakeXYWH(drawX, drawY, float(pxW) / devScale, float(pxH) / devScale);
                const uint64_t expectedHash = tileHashes[size_t(t - firstTile)];

                auto itTile = folderTiles_.find(t);
                if (itTile != folderTiles_.end() && itTile->second.hash == expectedHash && itTile->second.image &&
                    std::abs(itTile->second.w - w) < 0.5f && std::abs(itTile->second.h - tileH) < 0.5f &&
                    itTile->second.scale == wl_.scale) {
                    itTile->second.lastUsedFrame = folderTileFrame_;
                    const SkRect src = SkRect::MakeWH(float(pxW), float(pxH));
                    const SkSamplingOptions sampling(scrollingNow ? SkFilterMode::kLinear : SkFilterMode::kNearest);
                    ui_.canvas()->drawImageRect(itTile->second.image, src, dst, sampling, nullptr,
                                                 SkCanvas::kFast_SrcRectConstraint);
                } else {
                    SkPictureRecorder rec;
                    SkCanvas *rc = rec.beginRecording(float(pxW), float(pxH));
                    rc->scale(devScale, devScale);
                    kit::Ui tileUi;
                    tileUi.begin(rc, ui_.gpu(), ui_.theme(), ui_.now(), ui_.windowRadius(), w, tileH);
                    drawTileContent(tileUi, tileTopY, tileH);
                    sk_sp<SkPicture> pic = rec.finishRecordingAsPicture();

                    SkCanvas *c = ui_.canvas();
                    c->save();
                    c->clipRect(dst);
                    c->translate(drawX, drawY);
                    c->scale(1.f / devScale, 1.f / devScale);
                    c->drawPicture(pic);
                    c->restore();

                    pendingFolderTiles_.push_back({t, expectedHash, w, tileH, wl_.scale, std::move(pic)});
                }
            }

            // Pass 3: Dynamic overlays (storyboard scrubbing & thumbnail shimmer)
            for (const auto &ov : dynOverlays) {
                if (ov.scrub && ov.thumb.story && ov.thumb.story->valid()) {
                    const float scrub = std::clamp((float(px_) - ov.drawBox.x) / std::max(1.f, ov.drawBox.w), 0.f, 1.f);
                    const int frameIdx = std::clamp(int(scrub * float(ov.thumb.story->frames)), 0, ov.thumb.story->frames - 1);
                    const SkIRect srcR = ov.thumb.story->frameRect(frameIdx);
                    const SkRRect drawRR = SkRRect::MakeRectXY(ov.drawBox.sk(), 6.f, 6.f);
                    auto *c = ui_.canvas();
                    c->save();
                    c->clipRRect(drawRR, true);
                    SkPaint p;
                    c->drawImageRect(ov.thumb.story->sprite, SkRect::Make(srcR), ov.drawBox.sk(),
                                     SkSamplingOptions(SkFilterMode::kLinear), &p, SkCanvas::kFast_SrcRectConstraint);
                    const float progW = ov.drawBox.w * float(frameIdx + 1) / float(ov.thumb.story->frames);
                    fill(ui_, {ov.drawBox.x, ov.drawBox.bottom() - 3.f, progW, 3.f}, 0.f, fade(P.primary, 0.9f));
                    c->restore();
                    stroke(ui_, ov.drawBox, 6.f, 1.f, fade(P.colorOnSurface, 0.12f));
                    dirty_ = true;
                } else if (ov.shimmer) {
                    const float t = std::fmod(now / 3.f + float(ov.k) * 0.15f, 1.f);
                    fx::shine(ui_, SkRRect::MakeRectXY(ov.shimBox.sk(), 6.f, 6.f), t, fade(P.primary, 0.10f), 1.f, 0.f, 0.45f);
                    dirty_ = true;
                }
            }

            // Prune oldest cached tiles beyond budget
            while (folderTiles_.size() > kMaxFolderTiles) {
                auto oldest = folderTiles_.begin();
                for (auto it = folderTiles_.begin(); it != folderTiles_.end(); ++it) {
                    if (it->second.lastUsedFrame < oldest->second.lastUsedFrame) oldest = it;
                }
                folderTiles_.erase(oldest);
            }
        }

        // ── Rubber-band / Marquee selection box (matching BandSelect.qml) ──
        if (banding_) {
            const float bx = std::min(bandStartX_, bandCurrentX_);
            const float by = std::min(bandStartY_, bandCurrentY_);
            const float bw = std::abs(bandCurrentX_ - bandStartX_);
            const float bh = std::abs(bandCurrentY_ - bandStartY_);
            const Box bandBox{bx, by, bw, bh};
            fill(ui_, bandBox, 4.f, fade(P.primary, 0.14f));
            stroke(ui_, bandBox, 4.f, 1.f, fade(P.primary, 0.75f));
        }
    }

    // ── Folder View Scrollbar (matching FileGridView / FileListView scrollbar) ──
    if (folderMaxScroll_ > 0.f) {
        const float trackH = std::max(10.f, viewH - 12.f);
        const float thumbH = std::max(28.f, trackH * (viewH / (viewH + folderMaxScroll_)));
        const float thumbY = viewTop + 6.f + (trackH - thumbH) * std::clamp(folderScroll_ / folderMaxScroll_, 0.f, 1.f);
        const Box scrollHitBox{left + w - 12.f, viewTop, 12.f, viewH};
        ui_.hit("folder/scrollbar", scrollHitBox, 0, kDrag);
        const bool hov = ui_.hovered("folder/scrollbar") || folderScrollDragging_;
        const float barW = hov ? 5.f : 3.5f;
        const float barRad = barW / 2.f;
        fill(ui_, {left + w - barW - 2.f, thumbY, barW, thumbH}, barRad, fade(P.colorOnSurfaceVariant, hov ? 0.70f : 0.40f));
    }

    if (stripH_ > 0.f) drawStrip(left, w);

    // ── Column Header for Details / List View ──
    if (curView == "list") {
        const float headerY = kTitlebarH + stripH_;
        const Box headerBox{left, headerY, w, headerH};
        fill(ui_, headerBox, 0, P.windowBody);
        fill(ui_, {left, headerY + headerH - 1.f, w, 1.f}, 0, fade(P.outlineVariant, 0.45f));

        const bool showSize = (w > 460.f);
        const bool showKind = (w > 540.f);
        const float sizeW = showSize ? 96.f : 0.f;
        const float timeW = 140.f;
        const float kindW = showKind ? std::clamp(w * 0.20f, 130.f, 200.f) : 0.f;
        const float nameW = std::max(120.f, (w - 24.f) - sizeW - timeW - kindW);

        const float nameX = left + 12.f;
        const float sizeX = nameX + nameW;
        const float timeX = sizeX + sizeW;
        const float kindX = timeX + timeW;

        auto drawHeaderCol = [&](const std::string &id, float colX, float colW, const std::string &title, FsModel::SortKey key, bool alignRight = false) {
            const Box b{colX, headerY + 3.f, colW, headerH - 6.f};
            const bool isSorted = (fsModel_.sortKey() == key);
            const bool isDesc = fsModel_.isDescending();

            stateLayer(ui_, id, b, radiusSm, P.colorOnSurface);

            const auto textCol = isSorted ? P.colorOnSurface : P.colorOnSurfaceVariant;
            const float titleW = textWidth(ui_, title, type::labelMedium);
            const float sortIconW = isSorted ? 18.f : 0.f;
            const float contentW = titleW + sortIconW;

            float startX = alignRight ? (b.right() - 8.f - contentW) : (b.x + 8.f);
            const float baseline = midBaseline(ui_, type::labelMedium, b.y, b.h);
            text(ui_, title, startX, baseline, type::labelMedium, textCol);

            if (isSorted) {
                const std::string arrowIcon = isDesc ? "arrow_upward" : "arrow_downward";
                glyph(ui_, arrowIcon, startX + titleW + 9.f, b.cy(), 14, P.colorOnSurface);
            }
        };

        const std::string col3Title = isRecent ? "When" : "Modified";
        const std::string col4Title = isRecent ? "Source" : fsModel_.isStack() ? "Folder" : "Kind";

        drawHeaderCol("header/col/name", nameX, nameW, "Name", FsModel::SortKey::Name, false);
        if (showSize) {
            drawHeaderCol("header/col/size", sizeX, sizeW, "Size", FsModel::SortKey::Size, true);
        }
        drawHeaderCol("header/col/modified", timeX, timeW, col3Title, FsModel::SortKey::Modified, false);
        if (showKind) {
            drawHeaderCol("header/col/kind", kindX, kindW, col4Title, FsModel::SortKey::Kind, false);
        }
    }

    const auto &items = fsModel_.items();
    const auto indices = filteredIndices();

    // ── Status Bar at the bottom extending all the way up to the right edge ──
    fill(ui_, {left, statusY, totalW, 1.f}, 0, fade(P.outlineVariant, 0.25f));
    if (pick_) { stackBtnBox_ = {}; pickerBar(left, statusY, totalW); return; }  // a picker's bottom section in its place

    // Stack button on the right corner of the statusbar (bottom right of the window)
    const float stackBtnSize = 32.f;
    const float stackBtnX = float(wl_.width) - stackBtnSize - 8.f;
    const float stackBtnY = statusY + (statusH - stackBtnSize) * 0.5f;
    // The menu of file stacks (stacks_ui.cpp); files dropped on it go into the last one
    stackBtnBox_ = {stackBtnX, stackBtnY, stackBtnSize, stackBtnSize};
    iconButton(ui_, "status/stacks", stackBtnX, stackBtnY, {
        .icon = "stacks",
        .variant = fsModel_.isStack() ? Variant::Tonal : Variant::Standard,
        .size = stackBtnSize,
        .iconSize = 18.f,
        .radius = ui_.shapeRadius(stackBtnSize),
        .zoomHover = true,
        .tip = "Stacks"
    });

    if (selectionCount() > 0) {
        // Left: Clear selection button and summary text
        iconButton(ui_, "selection/clear", left + 8.f, statusY + (statusH - 36.f) * 0.5f, {
            .icon = "close",
            .size = 36,
            .radius = ui_.shapeRadius(36),
            .zoomHover = true,
            .tip = "Clear selection (Esc)"
        });

        const std::string sumText = selectionSummary();
        text(ui_, sumText, left + 48.f, midBaseline(ui_, type::titleSmall, statusY, statusH),
             type::titleSmall, P.colorOnSurface);

        // Right (left of Stacks): More and Select all buttons
        float rx = stackBtnX - 42.f;
        iconButton(ui_, "selection/more", rx, statusY + (statusH - 36.f) * 0.5f, {
            .icon = "more_vert",
            .size = 36,
            .radius = ui_.shapeRadius(36),
            .zoomHover = true,
            .tip = "More actions"
        });

        if (selectionCount() < int(items.size())) {
            rx -= 40.f;
            iconButton(ui_, "selection/all", rx, statusY + (statusH - 36.f) * 0.5f, {
                .icon = "select_all",
                .size = 36,
                .radius = ui_.shapeRadius(36),
                .zoomHover = true,
                .tip = "Select all (Ctrl A)"
            });
        }

        // Middle: Action buttons
        const float sumW = textWidth(ui_, sumText, type::titleSmall);
        float actX = left + 52.f + sumW + 16.f;
        const float actMaxX = rx - 12.f;
        const float availW = actMaxX - actX;

        struct ActDef {
            std::string id, label, icon;
            bool destructive = false;
        };
        std::vector<ActDef> acts;
        bool allMedia = true;
        for (const auto &p : getSelectedPaths()) {
            std::string k = MediaViewer::detectViewerKind(p);
            if (!MediaViewer::isSupported(k)) {
                allMedia = false;
                break;
            }
        }
        if (allMedia && selectionCount() > 0) {
            acts.push_back({"selection/act/view", (selectionCount() == 1) ? "View" : "View selection",
                            (selectionCount() == 1) ? "visibility" : "slideshow", false});
        }
        if (selectionCount() == 1) {
            acts.push_back({"selection/act/open",  "Open",          "open_in_new", false});
        }
        if (inTrashView()) {
            acts.push_back({"selection/act/restore", "Restore", "restore_from_trash", false});
            acts.push_back({"selection/act/copy",    "Copy",    "content_copy",       false});
            acts.push_back({"selection/act/delete",  "Delete permanently…", "delete_forever", true});
        } else {
            acts.push_back({"selection/act/copy",  "Copy",          "content_copy", false});
            acts.push_back({"selection/act/cut",   "Cut",           "content_cut",  false});
            if (selectionCount() == 1) {
                acts.push_back({"selection/act/rename", "Rename…", "edit", false});
            }
            if (allArchives(getSelectedPaths())) acts.push_back({"selection/act/extract", "Extract…", "unarchive", false});
            // Shift turns the red button into a permanent delete (the bar redraws on Shift)
            if (input_.mods() & 1) acts.push_back({"selection/act/delete", "Delete permanently…", "delete_forever", true});
            else acts.push_back({"selection/act/trash", "Move to trash", "delete", true});
        }

        if (availW >= 420.f) {
            for (const auto &act : acts) {
                const float pw = pillButton(ui_, act.id, actX, statusY + (statusH - 32.f) * 0.5f, {
                    .text = act.label,
                    .icon = act.icon,
                    .variant = act.destructive ? PillVariant::Tonal : PillVariant::Text,
                    .destructive = act.destructive,
                    .compact = true,
                    .zoomHover = true
                });
                actX += pw + 6.f;
                if (actX > actMaxX) break;
            }
        } else if (availW >= 160.f) {
            for (const auto &act : acts) {
                iconButton(ui_, act.id, actX, statusY + (statusH - 36.f) * 0.5f, {
                    .icon = act.icon,
                    .size = 36,
                    .radius = ui_.shapeRadius(36),
                    .iconColor = act.destructive ? std::optional<Rgba>(P.errorColor) : std::nullopt,
                    .zoomHover = true,
                    .tip = act.label
                });
                actX += 40.f;
                if (actX > actMaxX) break;
            }
        }
    } else {
        std::string statusText;
        if (indices.size() != items.size()) {
            statusText = std::to_string(indices.size()) + " of " + std::to_string(items.size()) + " items";
        } else {
            statusText = std::to_string(items.size()) + (items.size() == 1 ? " item" : " items");
        }
        const float statW = textWidth(ui_, statusText, type::bodySmall);
        const float statBaseline = midBaseline(ui_, type::bodySmall, statusY, statusH);
        text(ui_, statusText, left + 16.f, statBaseline, type::bodySmall, P.colorOnSurfaceVariant);

        float nextX = left + 16.f + statW + 12.f;
        if (canPasteHere()) {
            const float btnW = pillButton(ui_, "status/paste", nextX, statusY + (statusH - 28.f) * 0.5f, {
                .text = "Paste here",
                .icon = "content_paste",
                .variant = PillVariant::Tonal,
                .compact = true,
                .zoomHover = true
            });
            nextX += btnW + 12.f;
        }

        if (showHidden_) {
            const std::string hidText = "Showing hidden files";
            const float hidW = textWidth(ui_, hidText, type::bodySmall);
            const float hidX = stackBtnX - hidW - 12.f;
            if (hidX > nextX) {
                text(ui_, hidText, hidX, midBaseline(ui_, type::bodySmall, statusY, statusH),
                     type::bodySmall, fade(P.colorOnSurfaceVariant, 0.7f));
            }
        }
    }
}

// ── Right Panel (DetailsPane) ──
void App::panel() {
    const auto &P = ui_.pal();
    const float pw = panelW_;
    if (pw <= 0.5f || panelAutoHidden()) return;
    const float panelX = float(wl_.width) - pw;
    const float statusH = statusBarH();
    const float statusY = float(wl_.height) - statusH;
    const float panelH = std::max(0.f, statusY - kTitlebarH);

    // Seamless panel background fill sitting on top of the status bar
    fill(ui_, {panelX, kTitlebarH, pw, panelH}, 0, P.windowBody);

    // Hairline vertical divider line between folder view and details pane sitting on top of status bar
    fill(ui_, {panelX, kTitlebarH, 1.f, panelH}, 0, fade(P.outlineVariant, P.dark ? 0.35f : 0.45f));

    // Display handle on the separating border (centered on panel height above status bar)
    const float handleY = kTitlebarH + (panelH - 44.f) / 2.f;
    const Box handleBox{panelX - 8.f, handleY, 16.f, 44.f};
    ui_.hit("panel/handle", handleBox, 4.f, kDrag);
    const bool handleHover = ui_.hovered("panel/handle") || panelDragging_;
    fill(ui_, {panelX - 1.5f, handleY, 3.f, 44.f}, 1.5f,
         fade(P.outlineVariant, handleHover ? 1.0f : 0.65f));

    const float pad = 16.f;
    const float innerW = std::max(160.f, panelTargetW_ - pad * 2.f);

    Ui::Scope panelScope(ui_, {panelX, kTitlebarH, pw, panelH});

    // Header row with Tab 1 (Details) and Tab 2 (Navigation tree)
    const float headerY = kTitlebarH + 8.f;
    std::vector<Segment> tabs = {
        {.value = "details", .label = stillwater::i18n::tr("files.pane.details", "Details"), .icon = "info", .tip = stillwater::i18n::tr("files.pane.details", "Details")},
        {.value = "tree", .label = stillwater::i18n::tr("files.pane.tree", "Navigation tree"), .icon = "account_tree", .tip = stillwater::i18n::tr("files.pane.tree_tip", "Navigation tree (Ctrl+Shift+I)")},
    };
    float tabPad = 10.f;
    if (segmentedWidth(ui_, tabs, tabPad) > innerW) {
        tabs[0].icon.clear();
        tabs[1].icon.clear();
        tabPad = 8.f;
        if (segmentedWidth(ui_, tabs, tabPad) > innerW) {
            tabs[1].label = stillwater::i18n::tr("files.pane.tree_short", "Tree");
        }
    }
    const float segW = segmentedWidth(ui_, tabs, tabPad);
    segmented(ui_, "pane/tab", panelX + std::max(pad, (pw - segW) * 0.5f), headerY, tabs, paneTab_, true, tabPad);

    const float headerBottom = headerY + 36.f + 6.f;
    const float viewH = statusY - headerBottom;
    if (viewH <= 0.f) return;

    // Clip scrollable panel contents below the header and above status bar
    Ui::Scope scope(ui_, {panelX, headerBottom, pw, viewH});
    ui_.hit("panel/scroll", {panelX, headerBottom, pw, viewH}, 0, kWheel);

    if (paneTab_ == "tree") {
        float y = headerBottom + 8.f - treeScroll_;
        const float rowH = 34.f;
        const float indent = 14.f;
        bool foundCurrent = false;
        bool anyBranchAnimating = false;
        float currentRowY = 0.f;

        auto drawTreeNode = [&](auto &self, const std::string &name, const std::string &path,
                                const std::string &iconName, bool isComputerRoot, bool hasChildren, int depth) -> void {
            const float rowX = panelX + 8.f + float(depth) * indent;
            const float rowW = std::max(60.f, panelX + pw - 10.f - rowX);
            const float trunkX = rowX + 9.f;
            const bool open = hasChildren && isTreeNodeOpen(path, isComputerRoot);
            const bool isCurrent = (path == currentPath_);

            if (isCurrent) {
                currentRowY = y + treeScroll_;
                foundCurrent = true;
            }

            if (hasChildren) {
                const float rot = ui_.ease("tree/rot/" + path, open ? 90.f : 0.f, "standard", true);
                stateLayer(ui_, "tree/toggle/" + path, {rowX, y + 4.f, 18.f, rowH - 8.f}, radiusSm, P.colorOnSurface, {.zoomHover = true});
                glyph(ui_, "chevron_right", trunkX, y + rowH * 0.5f, 16, P.colorOnSurfaceVariant, 0, 400, rot);
            }

            const bool isGdrive = (iconName == "folder-gdrive");
            auto isValidGlyph = [&](const std::string &g) -> bool {
                if (g.empty()) return false;
                for (unsigned char c : g) {
                    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
                }
                SkFont font(ui_.gpu().icons(0, 400.f), 20.f);
                sk_sp<SkTextBlob> blob = ui_.gpu().icon(g, font);
                return blob && blob->bounds().width() <= 20.f * 1.4f;
            };
            std::string rowIcon;
            if (!isGdrive) {
                if (open && iconName == "folder") rowIcon = "folder_open";
                else if (isValidGlyph(iconName)) rowIcon = iconName;
                else rowIcon = "hard_drive";
            }

            const Box rowBox{rowX + 18.f, y, std::max(24.f, rowW - 18.f), rowH};
            listRow(ui_, "tree/nav/" + path, rowBox, {
                .icon = rowIcon,
                .checked = isCurrent,
                .zoomHover = true,
                .centerFill = true,
                .radius = ui_.shapeRadius(rowH),
                .leftPadding = 6.f
            });
            const float selT = ui_.ease("tree/nav/" + path + "#cf#amount", isCurrent ? 1.f : 0.f, "standard", true);
            const auto textCol = mix(P.colorOnSurface, P.colorOnSecondaryContainer, std::clamp(selT, 0.f, 1.f));
            if (isGdrive) {
                const float gs = 20.f;
                drawDriveActivity(ui_, "tree/drive/" + path, {rowBox.x + 6.f, y + (rowH - gs) * 0.5f, gs, gs}, false,
                                  mix(P.colorOnSurfaceVariant, P.colorOnSecondaryContainer, std::clamp(selT, 0.f, 1.f)));
            }
            label(ui_, name, {rowBox.x + 34.f, y, std::max(0.f, rowBox.w - 40.f), rowH}, type::bodyMedium, textCol);

            y += rowH;

            if (!hasChildren) return;

            const std::vector<TreeDirEntry> *kidsPtr = nullptr;
            if (open) {
                kidsPtr = &treeChildren(path);
            } else {
                auto it = treeCache_.find(path);
                if (it != treeCache_.end()) kidsPtr = &it->second;
            }
            if (!kidsPtr || kidsPtr->empty()) {
                ui_.ease("tree/h/" + path, 0.f, "emphasized", true);
                return;
            }

            const float childStartY = y;
            // Measure target height for smooth animated expand/collapse
            auto measureH = [&](auto &mSelf, const std::string &pPath) -> float {
                const auto &kids = treeChildren(pPath);
                float h = 0.f;
                for (const auto &ch : kids) {
                    h += rowH;
                    if (ch.hasChildren && isTreeNodeOpen(ch.path, false)) {
                        h += mSelf(mSelf, ch.path);
                    }
                }
                return h;
            };
            const float targetH = open ? measureH(measureH, path) : 0.f;
            const float amount = ui_.ease("tree/h/" + path, targetH, "emphasized", true);
            if (std::abs(amount - targetH) > 0.5f) anyBranchAnimating = true;

            if (amount > 0.5f) {
                Ui::Scope childrenScope(ui_, {panelX, childStartY, pw, amount});
                std::vector<kit::TreeBranchChild> branchKids;
                branchKids.reserve(kidsPtr->size());

                const float childRowX = rowX + indent;
                const float savedY = y;
                for (const auto &ch : *kidsPtr) {
                    std::optional<float> childEndX;
                    if (ch.hasChildren) childEndX = childRowX + 2.5f;
                    branchKids.push_back({y + rowH * 0.5f, 1.f, childEndX});
                    self(self, ch.name, ch.path, "folder", false, ch.hasChildren, depth + 1);
                }
                y = savedY + amount;

                kit::treeBranch(ui_, {
                    .trunkX = trunkX,
                    .trunkTop = childStartY - 4.f,
                    .endX = (rowX + indent) + 16.5f,
                    .radius = 7.f,
                    .strokeWidth = 1.5f,
                    .opacity = 0.75f
                }, branchKids);
            }
        };

        const std::string homeDir = FsModel::getHomeDir();
        drawTreeNode(drawTreeNode, stillwater::i18n::tr("files.tree.home", "Home"), homeDir, "home", false, true, 0);
        drawTreeNode(drawTreeNode, stillwater::i18n::tr("files.tree.computer", "Computer"), "/", "computer", true, true, 0);
        // Folders plugins name (unlocked vaults): roots of their own, under their names
        const auto named = registry_.namedRoots();
        for (const NamedRoot &nr : named)
            drawTreeNode(drawTreeNode, nr.name, nr.path, nr.icon.empty() ? "folder" : nr.icon, false, true, 0);
        // Network and cloud/Drive mounts: roots of their own, under their mount names
        for (const PlaceItem &pl : fsModel_.mountRoots()) {
            const bool dup = std::any_of(named.begin(), named.end(), [&](const NamedRoot &nr) { return nr.path == pl.path; });
            if (!dup)
                drawTreeNode(drawTreeNode, pl.name, pl.path, pl.icon.empty() ? "lan" : pl.icon, false, true, 0);
        }

        const float contentTotalH = y + treeScroll_ - (headerBottom + 8.f);
        treeMaxScroll_ = std::max(0.f, contentTotalH - viewH + 24.f);
        if (treeScroll_ > treeMaxScroll_) {
            treeScroll_ = treeMaxScroll_;
            dirty_ = true;
        }
        if (treeRevealCurrent_ && foundCurrent) {
            const float targetRelY = currentRowY - (headerBottom + 8.f);
            if (targetRelY < treeScroll_ + 16.f || targetRelY + rowH > treeScroll_ + viewH - 16.f) {
                treeScroll_ = std::clamp(targetRelY - viewH * 0.35f, 0.f, treeMaxScroll_);
                dirty_ = true;
            }
            if (!anyBranchAnimating) treeRevealCurrent_ = false;
        }

        if (treeMaxScroll_ > 0.f) {
            const float trackH = viewH - 16.f;
            const float thumbH = std::max(28.f, trackH * (viewH / (viewH + treeMaxScroll_)));
            const float thumbY = headerBottom + 8.f + (trackH - thumbH) * (treeScroll_ / treeMaxScroll_);
            fill(ui_, {panelX + pw - 4.f, thumbY, 3.f, thumbH}, 1.5f, fade(P.colorOnSurfaceVariant, 0.4f));
        }
        return;
    }

    const float now = float(monoMs()) * 0.003f;
    float y = headerBottom + 8.f - panelScroll_;

    const auto &items = fsModel_.items();
    FileItem cur;
    bool stackCard = false;          // the shown stack itself (nothing selected in it)
    std::string stackCreated;
    if (selectionCount() == 1) {
        const auto selPaths = getSelectedPaths();
        for (const auto &it : items) {
            if (it.path == selPaths[0]) {
                cur = it;
                break;
            }
        }
    } else if (selectionCount() > 1) {
        cur.name = std::to_string(selectionCount()) + " items selected";
        cur.kind = "Multiple items";
        cur.isDir = true;
        cur.icon = "library_add_check";
        cur.size = selectionSummary();
        cur.path = "";
        cur.modified = "";
        cur.permissions = "";
    } else if (selectedItem_ >= 0 && selectedItem_ < int(items.size())) {
        cur = items[size_t(selectedItem_)];
    } else {
        cur.name = crumbs_.empty() ? "Folder" : crumbs_.back().name;
        cur.kind = fsModel_.isStack() ? "Stack" : "Folder";
        cur.isDir = true;
        cur.icon = fsModel_.isStack() ? "stacks" : "folder";
        cur.size = std::to_string(items.size()) + (items.size() == 1 ? " item" : " items");
        cur.path = currentPath_;
        cur.modified = "Active";
        cur.permissions = "Read and write";
        if (const auto *st = shownStack()) {
            // The stack itself: what it holds, when it changed and was made (its file's ISO times)
            stackCard = true;
            size_t missing = 0;
            for (const auto &it : items) missing += it.missing;
            if (missing) cur.size += " (" + std::to_string(missing) + " not found)";
            const auto when = [](std::string t) { if (t.size() >= 16) { t.resize(16); t[10] = ' '; } return t; };
            cur.modified = when(st->updated);
            stackCreated = when(st->created);
            if (st->fromApp()) {
                cur.kind = "Stack from " + st->appName;
                cur.modified.clear();  // the app's own: no times kept here
            }
        }
    }

    // ── Preview Box (matching DetailsPane.qml) ──
    bool needWake = false;
    stillwater::ui::ThumbInfo thumb;
    if (!cur.isDir && !cur.path.empty()) {
        const auto tg0 = std::chrono::steady_clock::now();
        thumb = thumbCache_.get(cur.path, cur.mime, cur.mtimeSec, cur.sizeBytes, needWake);
        if (std::getenv("MYSHELL_FILES_TRACE")) {
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tg0).count();
            if (ms > 10.0) std::fprintf(stderr, "[files-trace]   panel thumb get %.0f ms (%s, %s)\n", ms, cur.mime.c_str(), cur.path.c_str());
        }
        if (needWake) dirty_ = true;
    }

    const bool hasStory = (thumb.story && thumb.story->valid());
    const bool hasThumb = (thumb.image != nullptr || hasStory);
    const bool isLoading = !cur.isDir && !cur.path.empty() && (needWake || thumbCache_.isPending(cur.path));

    float targetH = std::round(innerW * 0.65f); // default fallback height for icons/folders
    if (hasThumb) {
        float imgW = float(thumb.image ? thumb.image->width() : thumb.story->frameW);
        float imgH = float(thumb.image ? thumb.image->height() : thumb.story->frameH);
        if (imgW > 0.f && imgH > 0.f) {
            const float aspect = imgW / imgH;
            targetH = std::round(innerW / aspect);
            targetH = std::clamp(targetH, 80.f, 340.f);
        }
    }

    const float prevH = ui_.ease("panel/preview_h", targetH, "emphasized", true);
    const Box prevBox{panelX + pad, y, innerW, prevH};
    const SkRRect prevRR = SkRRect::MakeRectXY(prevBox.sk(), radiusLg, radiusLg);

    // Uniform subtle drop shadow for the thumbnail display
    fx::glow(ui_, prevRR, fade(P.scrim, P.dark ? 0.38f : 0.16f), 12.f, true);

    // Card background fill and outline
    fill(ui_, prevBox, radiusLg, P.windowCard);
    stroke(ui_, prevBox, radiusLg, 1.f, fade(P.outlineVariant, P.dark ? 0.3f : 0.5f));

    if (hasThumb) {
        ui_.hit("panel/preview", prevBox, 0);
        const bool prevHover = (px_ >= prevBox.x && px_ < prevBox.right() && py_ >= prevBox.y && py_ < prevBox.bottom());

        auto *c = ui_.canvas();
        c->save();
        c->clipRRect(prevRR, true);

        if (prevHover && hasStory) {
            const float scrub = std::clamp((float(px_) - prevBox.x) / std::max(1.f, prevBox.w), 0.f, 1.f);
            const int frameIdx = std::clamp(int(scrub * float(thumb.story->frames)), 0, thumb.story->frames - 1);
            const SkIRect srcR = thumb.story->frameRect(frameIdx);
            SkPaint p;
            c->drawImageRect(thumb.story->sprite, SkRect::Make(srcR), prevBox.sk(),
                             SkSamplingOptions(SkFilterMode::kLinear), &p,
                             SkCanvas::kFast_SrcRectConstraint);

            const float progW = prevBox.w * float(frameIdx + 1) / float(thumb.story->frames);
            fill(ui_, {prevBox.x, prevBox.bottom() - 4.f, progW, 4.f}, 0.f, fade(P.primary, 0.9f));
            dirty_ = true;
        } else if (thumb.image) {
            SkPaint p;
            c->drawImageRect(thumb.image, prevBox.sk(), SkSamplingOptions(SkFilterMode::kLinear), &p);
        } else if (hasStory) {
            const SkIRect srcR = thumb.story->frameRect(0);
            SkPaint p;
            c->drawImageRect(thumb.story->sprite, SkRect::Make(srcR), prevBox.sk(),
                             SkSamplingOptions(SkFilterMode::kLinear), &p,
                             SkCanvas::kFast_SrcRectConstraint);
        }
        c->restore();

        if (thumb.isVideo && !prevHover) {
            int64_t durMs = (thumb.story && !thumb.story->timesMs.empty()) ? thumb.story->timesMs.back() : 0;
            if (durMs > 0) {
                const int secs = int(std::round(double(durMs) / 1000.0));
                char durBuf[32];
                if (secs >= 3600) {
                    snprintf(durBuf, sizeof(durBuf), "%d:%02d:%02d", secs / 3600, (secs % 3600) / 60, secs % 60);
                } else {
                    snprintf(durBuf, sizeof(durBuf), "%d:%02d", secs / 60, secs % 60);
                }
                const std::string durStr = durBuf;
                const float durW = textWidth(ui_, durStr, type::labelSmall) + 8.f;
                const float durH = 18.f;
                const Box durBox{prevBox.right() - durW - 8.f, prevBox.bottom() - durH - 8.f, durW, durH};
                fill(ui_, durBox, durH / 2.f, Rgba{0.f, 0.f, 0.f, 0.70f});
                const float baseline = midBaseline(ui_, type::labelSmall, durBox.y, durH);
                text(ui_, durStr, durBox.x + 4.f, baseline, type::labelSmall, Rgba{1.f, 1.f, 1.f, 1.f});
            } else {
                const Box playBox{prevBox.right() - 26.f, prevBox.bottom() - 26.f, 20.f, 20.f};
                fill(ui_, playBox, 5.f, Rgba{0.f, 0.f, 0.f, 0.70f});
                glyph(ui_, "play_arrow", playBox.cx(), playBox.cy(), 14, Rgba{1.f, 1.f, 1.f, 0.95f});
            }
        }
    } else {
        if (isLoading) {
            const float t = std::fmod(now / 6.28f, 1.f);
            fx::shine(ui_, prevRR, t, fade(P.primary, 0.12f), 1.f, 0.f, 0.4f);
            dirty_ = true;
        }
        kit::icon(ui_, cur.icon, prevBox.cx(), prevBox.cy(), 64);
    }

    y += prevH + 18.f;

    // ── Title Section (Clear hierarchy, multiline on up to 3 lines) ──
    const auto nameLines = wrapAnywhere(ui_, cur.name, type::titleMedium, innerW, 3);
    const float titleLineH = 20.f;
    for (size_t li = 0; li < nameLines.size(); ++li) {
        text(ui_, nameLines[li], panelX + pad,
             midBaseline(ui_, type::titleMedium, y + float(li) * titleLineH, titleLineH),
             type::titleMedium, P.colorOnSurface);
    }
    y += float(nameLines.size()) * titleLineH + 4.f;

    // Subtitle shows strictly the item kind/type (matching DetailsPane.qml)
    text(ui_, cur.kind, panelX + pad, midBaseline(ui_, type::bodySmall, y, 18),
         type::bodySmall, fade(P.colorOnSurfaceVariant, 0.85f));
    y += 24.f;

    // Divider
    fill(ui_, {panelX + pad, y, innerW, 1.f}, 0, fade(P.outlineVariant, 0.35f));
    y += 16.f;

    const bool single = (selectionCount() <= 1);

    // ── "Who made it": the app that downloaded or saved it (DetailsPane.qml:194, the file tracker) ──
    if (single && !cur.isDir && !cur.path.empty()) {
        const auto &w = TrackerIndex::instance().writerFor(cur.path);
        if (!w.name.empty()) {
            const bool hasIcon = !w.icon.empty();
            const float cardH = 52.f;
            const Box wb{panelX + pad, y, innerW, cardH};
            fill(ui_, wb, ui_.shapeRadius(cardH), P.secondaryContainer);
            if (hasIcon) kit::icon(ui_, w.icon, wb.x + 10.f + 14.f, wb.cy(), 28);
            const float tx = wb.x + 10.f + (hasIcon ? 38.f : 0.f);
            const float tw = wb.right() - 10.f - tx;
            const bool downloads = cur.path.rfind(FsModel::xdgDir("DOWNLOAD") + "/", 0) == 0;
            label(ui_, (downloads ? "Downloaded by " : "Saved by ") + w.name, {tx, wb.y + 8.f, tw, 20.f}, type::labelLarge, P.colorOnSecondaryContainer);
            if (w.timeMs > 0) {
                // longTime(): "22 November 2026, 10:15"
                const std::time_t t = std::time_t(w.timeMs / 1000);
                std::tm tm{};
                localtime_r(&t, &tm);
                char when[64];
                std::strftime(when, sizeof when, "%e %B %Y, %H:%M", &tm);
                std::string ws = when;
                if (!ws.empty() && ws[0] == ' ') ws.erase(0, 1);
                label(ui_, ws, {tx, wb.y + 27.f, tw, 18.f}, type::bodySmall, fade(P.colorOnSecondaryContainer, 0.8f));
            }
            y += cardH + 12.f;
        }
    }

    // ── Download Origin Card: the page it came from (the file's own xdg.origin.url, else the
    // browser history's, through the file tracker) ──
    if (single && !cur.isDir && !cur.path.empty()) {
        std::string origin = FsModel::originUrl(cur.path);
        if (origin.empty()) origin = TrackerIndex::instance().writerFor(cur.path).sourceUrl;
        if (!origin.empty()) {
            std::string host = origin;
            auto p = host.find("://");
            if (p != std::string::npos) host = host.substr(p + 3);
            auto slash = host.find('/');
            if (slash != std::string::npos) host = host.substr(0, slash);

            const float cardH = 46.f;
            const Box ob{panelX + pad, y, innerW, cardH};
            fill(ui_, ob, radiusSm, P.secondaryContainer);
            glyph(ui_, "download", ob.x + 20.f, ob.cy(), 20, P.colorOnSecondaryContainer);
            const float ow = ob.w - 38.f - 12.f;
            text(ui_, kit::elided(ui_, "Downloaded from " + host, type::labelLarge, ow), ob.x + 38.f, ob.y + 18.f, type::labelLarge, P.colorOnSecondaryContainer);
            text(ui_, kit::elided(ui_, origin, type::labelSmall, ow), ob.x + 38.f, ob.y + 34.f, type::labelSmall, fade(P.colorOnSecondaryContainer, 0.75f));
            y += cardH + 16.f;
        }
    }

    // ── Metadata Fields (matching DetailsPane.qml with generous spacing & multiline support) ──
    auto drawField = [&](const std::string &fieldLabel, const std::string &fieldValue, bool link = false,
                         const std::string &linkPath = {}) {
        if (fieldValue.empty()) return;
        text(ui_, fieldLabel, panelX + pad, midBaseline(ui_, type::labelMedium, y, 16),
             type::labelMedium, fade(P.colorOnSurfaceVariant, 0.75f));
        y += 18.f;

        const auto valCol = link ? P.primary : P.colorOnSurface;
        const int maxLines = (fieldLabel == "Location" || fieldLabel == "Links to") ? 4 : 2;
        const auto valLines = wrapAnywhere(ui_, fieldValue, type::bodyMedium, innerW, maxLines);
        const float valLineH = 19.f;
        const float blockH = float(valLines.size()) * valLineH;

        if (link) {
            const Box linkBox{panelX + pad, y, innerW, blockH};
            ui_.hit("panel/location", linkBox, 0, kClick);
            panelLocationPath_ = linkPath.empty() ? fieldValue : linkPath;
            if (ui_.hovered("panel/location")) {
                for (size_t li = 0; li < valLines.size(); ++li) {
                    const float lw = std::min(innerW, textWidth(ui_, valLines[li], type::bodyMedium));
                    fill(ui_, {panelX + pad, y + float(li) * valLineH + valLineH - 1.5f, lw, 1.2f}, 0.f, P.primary);
                }
            }
        }

        for (size_t li = 0; li < valLines.size(); ++li) {
            text(ui_, valLines[li], panelX + pad,
                 midBaseline(ui_, type::bodyMedium, y + float(li) * valLineH, valLineH),
                 type::bodyMedium, valCol);
        }
        y += blockH + 8.f;
    };

    // What takes reading comes from the details thread (details.cpp): the pane asks every frame
    // and shows what's known so far, never touching the disk itself
    std::vector<std::string> detailPaths;
    if (selectionCount() > 1) detailPaths = getSelectedPaths();
    else if (!cur.path.empty()) detailPaths = {cur.path};
    std::erase_if(detailPaths, [](const std::string &p) { return p.empty() || p[0] != '/'; });
    const Details::Info info = detailPaths.empty() ? Details::Info{}
                             : details_.get(detailPaths, cur.mime, cur.mtimeSec * 1000003 + cur.sizeBytes);
    auto countText = [&]() -> std::string {
        if (!info.counting && !info.counted) return {};
        auto n = [](uint64_t v, const char *one, const char *many) {
            return std::to_string(v) + " " + (v == 1 ? one : many);
        };
        std::string t = n(info.files, "file", "files") + ", " + n(info.folders, "folder", "folders");
        if (info.truncated) t = "More than " + t;
        if (info.shallow) t += " (top level)";
        if (info.counting) t += "…";
        return t;
    };
    if (info.stuck) drawField("Drive", "Not responding");

    if (single) {
        if (!cur.isDir) {
            drawField("Size", cur.size + " (" + std::to_string(cur.sizeBytes) + " bytes)");

            // Dimensions for images and videos: the thumbnail's, else the file header's (details)
            std::string dims = info.dims;
            if (dims.empty() && thumb.story && thumb.story->valid()) {
                dims = std::to_string(thumb.story->frameW) + " × " + std::to_string(thumb.story->frameH);
            }
            if (!dims.empty()) drawField("Dimensions", dims);
        } else if (stackCard) {
            drawField("Contains", cur.size);
        } else {
            const std::string counted = countText();
            drawField("Contains", counted.empty() ? (info.ready || info.stuck ? std::string() : std::string("Counting…")) : counted);
            if (info.counting || info.counted)
                drawField("Total size", FsModel::formatSize(int64_t(info.bytes), false) + (info.counting ? "…" : ""));
        }
    } else {
        drawField("Selected", std::to_string(selectionCount()) + " items");
        if (info.counting || info.counted) {
            drawField("Total size", FsModel::formatSize(int64_t(info.bytes), false) + (info.counting ? "…" : ""));
            drawField("Contains", countText());
        } else {
            drawField("Total size", cur.size);
        }
    }

    drawField("Modified", cur.modified);
    drawField("Created", stackCard ? stackCreated : info.created);
    if (single) {
        drawField("Accessed", info.accessed);
        drawField("Owner", info.owner);
    }

    {
        // In a folder a plugin names (an unlocked vault): that name and the path inside, not where it's mounted
        const std::string where = cur.path.empty() ? currentPath_ : cur.path;
        if (NamedRoot nr; !stackCard && registry_.namedRootFor(where, &nr))
            drawField("Location", nr.name + where.substr(nr.path.size()), true, where);
        else if (const PlaceItem *nm = !stackCard ? fsModel_.networkMountFor(where) : nullptr)
            drawField("Location", nm->name + where.substr(nm->path.size()), true, where);
        else
            drawField(stackCard ? "Address" : "Location", FsModel::collapseHome(Archives::displayPath(where)), !stackCard);
    }

    // A trashed item: where it came from (Restore puts it back there) and when it went
    drawField("Deleted from", info.trashFrom);
    drawField("Deleted", info.trashDeleted);

    if (!info.linkTarget.empty()) drawField("Links to", info.linkTarget + (info.linkBroken ? " (missing)" : ""));

    if (!stackCard) drawField("Permissions", cur.permissions.empty() ? "Read and write" : cur.permissions);

    // ── Comment Section (matching DetailsPane.qml) ──
    const bool canComment = single && info.ready && info.canComment;
    if (canComment) {
        if (commentTargetFile_ != cur.path) {
            commitComment();
            commentTargetFile_ = cur.path;
            currentComment_ = info.comment;
            commentEdit_.setText(currentComment_);
        }

        fill(ui_, {panelX + pad, y, innerW, 1.f}, 0, fade(P.outlineVariant, 0.35f));
        y += 16.f;

        text(ui_, "Comment", panelX + pad, midBaseline(ui_, type::labelMedium, y, 16),
             type::labelMedium, fade(P.colorOnSurfaceVariant, 0.75f));
        y += 20.f;

        const float commentH = 80.f;
        commentEditBox_ = {panelX + pad, y, innerW, commentH};
        ui_.hit("details/comment", commentEditBox_, 8.f, kClick | kDrag);

        fill(ui_, commentEditBox_, 8.f, P.dark ? P.surfaceContainerLow : P.surfaceContainerLowest);
        stroke(ui_, commentEditBox_, 8.f, (focus_ == 3) ? 2.f : 1.f,
               (focus_ == 3) ? P.primary : fade(P.outlineVariant, 0.45f));

        TextAreaSpec ts;
        ts.font = type::bodyMedium.px(13);
        ts.placeholder = std::string("Add a note about this ") + (cur.isDir ? "folder" : "file");
        ts.focused = (focus_ == 3);
        commentEdit_.draw(ui_, commentEditBox_.inset(10.f, 8.f), ts);
        y += commentH + 16.f;
    }

    // ── Action Buttons (matching DetailsPane.qml) ──
    if (single && !cur.isDir && !cur.path.empty() && !fsModel_.isRecent()) {
        const float openW = pillButton(ui_, "details/act/open", panelX + pad, y, {
            .text = "Open",
            .variant = PillVariant::Tonal,
            .zoomHover = true
        });
        pillButton(ui_, "details/act/openwith", panelX + pad + openW + 8.f, y, {
            .text = "Open with…",
            .variant = PillVariant::Outlined,
            .zoomHover = true
        });
        y += 34.f + 16.f;
    }

    // ── Plugin extras ──
    if (!registry_.empty()) {
        for (const auto &plg : registry_.plugins()) {
            plg->panelExtras(ui_, cur, y, panelX, pad, innerW);
        }
    }

    // Compute max scroll for details pane flickable
    const float contentTotalH = y + panelScroll_ - (headerBottom + 8.f);
    panelMaxScroll_ = std::max(0.f, contentTotalH - viewH + 24.f);

    // Subtle scrollbar on the right edge if scrollable
    if (panelMaxScroll_ > 0.f) {
        const float trackH = viewH - 16.f;
        const float thumbH = std::max(28.f, trackH * (viewH / (viewH + panelMaxScroll_)));
        const float thumbY = headerBottom + 8.f + (trackH - thumbH) * (panelScroll_ / panelMaxScroll_);
        fill(ui_, {panelX + pw - 4.f, thumbY, 3.f, thumbH}, 1.5f, fade(P.colorOnSurfaceVariant, 0.4f));
    }
}

// ── Context Menu ──
std::vector<App::MenuEntry> App::menuEntries() {
    using ItemDef = MenuEntry;
    std::vector<ItemDef> menuItems;
    // One slot for both: Shift turns "Move to trash" into "Delete permanently…" (the menu redraws on Shift)
    const auto trashOrDelete = [this]() -> ItemDef {
        return (input_.mods() & 1) ? ItemDef{"menu/delete", "Delete permanently…", "delete_forever", "⇧ Del", true}
                                   : ItemDef{"menu/trash", "Move to trash", "delete", "Del", true};
    };
    const auto &items = fsModel_.items();

    if (menuTargetItem_ == -2 && selectionCount() == 1) {
        int targetIdx = -1;
        if (!selectedPaths_.empty()) {
            const std::string &selPath = *selectedPaths_.begin();
            for (size_t i = 0; i < items.size(); ++i) {
                if (items[i].path == selPath) { targetIdx = int(i); break; }
            }
        }
        if (targetIdx == -1 && selectedItem_ >= 0 && selectedItem_ < int(items.size())) {
            targetIdx = selectedItem_;
        }
        if (targetIdx >= 0) {
            menuTargetItem_ = targetIdx;
        }
    }

    if (menuTargetItem_ <= -100) {
        // Breadcrumb chevron navigation menu: lists subfolders of crumb
        const size_t crumbIdx = size_t(-menuTargetItem_ - 100);
        const std::string nextCrumbName = (crumbIdx + 1 < crumbs_.size()) ? crumbs_[crumbIdx + 1].name : "";
        if (crumbMenuSubdirs_.empty()) {
            menuItems.push_back({"", "(No subfolders)", "folder_open", "", false, false, false});
        } else {
            for (size_t s = 0; s < crumbMenuSubdirs_.size(); ++s) {
                const auto &sub = crumbMenuSubdirs_[s];
                const bool isCurr = (sub == nextCrumbName);
                menuItems.push_back({"crumb/goto/" + std::to_string(s), sub, "folder", "", false, false, isCurr});
            }
        }
    } else if (menuTargetItem_ == -5) {
        // Sidebar item context menu (removable bookmarks / ejectable devices / standard places)
        bool found = false;
        for (const auto &pl : fsModel_.places()) {
            if (pl.id == contextMenuPlaceId_ || pl.path == contextMenuPlacePath_) {
                found = true;
                if (pl.removable) {
                    menuItems.push_back({"menu/bookmark/remove", "Remove bookmark", "bookmark_remove", ""});
                    menuItems.push_back({"", "", "", "", false, true});
                }
                if (pl.ejectable) {
                    menuItems.push_back({"menu/device/eject", "Eject", "eject", ""});
                    menuItems.push_back({"", "", "", "", false, true});
                }
                if (pl.id == "trash") {
                    menuItems.push_back({"menu/emptytrash", "Empty trash…", "delete_forever", "", true});
                    menuItems.push_back({"", "", "", "", false, true});
                }
                menuItems.push_back({"menu/open", "Open", "open_in_new", "↵"});
                menuItems.push_back({"menu/copypath", "Copy path", "link", ""});
                break;
            }
        }
        if (!found) {
            menuItems.push_back({"menu/open", "Open", "open_in_new", "↵"});
            menuItems.push_back({"menu/copypath", "Copy path", "link", ""});
        }
    } else if (menuTargetItem_ == -6 && pick_) {
        // The picker's file types
        for (size_t i = 0; i < pick_->filters.size(); ++i)
            menuItems.push_back({"menu/pick/filter/" + std::to_string(i), pick_->filters[i].name.empty() ? "Files" : pick_->filters[i].name,
                                 "filter_list", "", false, false, int(i) == pickFilter_});
    } else if (menuTargetItem_ == -7 && pick_ && pickMenuChoice_ >= 0 && pickMenuChoice_ < int(pick_->choices.size())) {
        // One of the app's own choices (an encoding, a format)
        const auto &c = pick_->choices[size_t(pickMenuChoice_)];
        const std::string cur = pickChoices_.count(c.id) ? pickChoices_.at(c.id) : c.value;
        for (size_t i = 0; i < c.options.size(); ++i)
            menuItems.push_back({"menu/pick/opt/" + std::to_string(i), c.options[i].label, "tune", "", false, false, c.options[i].id == cur});
    } else if (menuTargetItem_ == -8) {
        // The stacks button's menu (stacks_ui.cpp): what to do with the selection, then every stack
        std::vector<std::string> sel = getSelectedPaths();
        std::erase_if(sel, [](const std::string &p) { return p.empty() || p[0] != '/'; });
        const auto *shown = shownStack();
        const auto *last = lastStack();
        const auto count = [](size_t n) { return n == 1 ? std::string("1 item") : std::to_string(n) + " items"; };
        if (!sel.empty() && !shown) {
            menuItems.push_back({"menu/stack/new", "New stack of " + count(sel.size()), "note_stack_add", ""});
            if (last && last->fromApp()) {
                if (!last->accepts.empty())
                    menuItems.push_back({"menu/stack/addlast", "Offer " + count(sel.size()) + " to “" + last->name + "”", "add", ""});
            } else if (last) {
                if (const int n = stacks_.newCount(last->id, sel); n > 0)
                    menuItems.push_back({"menu/stack/addlast", "Add " + count(size_t(n)) + " to “" + last->name + "”", "add", ""});
            }
            size_t others = stacks_.stacks().size();
            for (const auto &st : stacks_.appStacks()) others += !st.accepts.empty();
            if (others > (last ? 1u : 0u)) menuItems.push_back({"menu/stack/add", "Add to a stack…", "stacks", ""});
            menuItems.push_back({"", "", "", "", false, true});
        }
        if (stacks_.stacks().empty() && stacks_.appStacks().empty()) {
            menuItems.push_back({"", "No stacks yet", "stacks", ""});
            if (sel.empty()) menuItems.push_back({"", "Select files to make one", "info", ""});
        }
        for (const auto &st : stacks_.stacks())
            menuItems.push_back({"menu/stack/open/" + st.id, st.name, "stacks", std::to_string(st.items.size()), false, false,
                                 shown && shown->id == st.id});
        // The apps' (stacks.wit), each with its app's mark
        if (!stacks_.appStacks().empty() && !stacks_.stacks().empty()) menuItems.push_back({"", "", "", "", false, true});
        for (const auto &st : stacks_.appStacks())
            menuItems.push_back({"menu/stack/open/" + st.id, st.name + " · " + st.appName,
                                 st.appIcon.empty() || st.appIcon.find('/') != std::string::npos ? "apps" : st.appIcon,
                                 std::to_string(st.items.size()), false, false, shown && shown->id == st.id});
    } else if (menuTargetItem_ == -9) {
        // Add to stack…: a new one, or which (one that has them all is ticked)
        menuItems.push_back({"menu/stack/new", "New stack", "note_stack_add", ""});
        if (!stacks_.stacks().empty()) menuItems.push_back({"", "", "", "", false, true});
        for (const auto &st : stacks_.stacks()) {
            const int n = stacks_.newCount(st.id, stackAddPaths_);
            menuItems.push_back({"menu/stack/addto/" + st.id, st.name, "stacks", n > 0 ? "+" + std::to_string(n) : "", false, false, n == 0});
        }
        // The apps' that take any of them: offered (the app answers)
        bool sepDone = stacks_.stacks().empty();
        for (const auto &st : stacks_.appStacks()) {
            if (st.id == (shownStack() ? shownStack()->id : std::string())) continue;
            const bool any = std::any_of(stackAddPaths_.begin(), stackAddPaths_.end(), [&](const std::string &p) {
                return p.rfind("/proc/", 0) != 0 && st.takes(FsModel::detectMime(p.substr(p.rfind('/') + 1)));
            });
            if (!any) continue;
            if (!sepDone) menuItems.push_back({"", "", "", "", false, true}), sepDone = true;
            menuItems.push_back({"menu/stack/addto/" + st.id, st.name + " · " + st.appName,
                                 st.appIcon.empty() || st.appIcon.find('/') != std::string::npos ? "apps" : st.appIcon, "Offer"});
        }
    } else if (menuTargetItem_ == -4) {
        // Group by menu: None, Modified, Size, Type
        const GroupMode eff = effectiveGroupMode();
        menuItems.push_back({"menu/group/none", "None", "block", "", false, false, groupMode_ == GroupMode::None});
        menuItems.push_back({"", "", "", "", false, true, false}); // separator
        menuItems.push_back({"menu/group/modified", "Modified", "schedule", "", false, false, eff == GroupMode::Modified});
        menuItems.push_back({"menu/group/size", "Size", "straighten", "", false, false, eff == GroupMode::Size});
        menuItems.push_back({"menu/group/type", "Type", "category", "", false, false, eff == GroupMode::Type});
    } else if (menuTargetItem_ == -3) {
        // Sort and show menu (matching FilesWindow.qml:sortMenu)
        menuItems.push_back({"menu/sort/name", "Name", "sort_by_alpha", "", false, false, fsModel_.sortKey() == FsModel::SortKey::Name});
        menuItems.push_back({"menu/sort/modified", "Modified", "schedule", "", false, false, fsModel_.sortKey() == FsModel::SortKey::Modified});
        menuItems.push_back({"menu/sort/size", "Size", "straighten", "", false, false, fsModel_.sortKey() == FsModel::SortKey::Size});
        menuItems.push_back({"menu/sort/kind", "Type", "category", "", false, false, fsModel_.sortKey() == FsModel::SortKey::Kind});
        menuItems.push_back({"", "", "", "", false, true, false}); // separator
        menuItems.push_back({"menu/sort/reversed", "Reversed", "swap_vert", "", false, false, fsModel_.isDescending()});
        menuItems.push_back({"menu/sort/hidden", "Show hidden files", "visibility", "Ctrl H", false, false, showHidden_});
    } else if (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
        // Context menu for the specific file that was right clicked
        const auto &f = items[size_t(menuTargetItem_)];
        std::string k = MediaViewer::detectViewerKind(f.path, f.mime);
        if (MediaViewer::isSupported(k)) {
            menuItems.push_back({"menu/view", "View", "visibility", "Space"});
        }
        menuItems.push_back({"menu/open", "Open", "open_in_new", "↵"});
        if (!f.isDir) {
            menuItems.push_back({"menu/openwith", "Open with…", "apps", ""});
            addFileActionEntries(menuItems, menuPathsFor(f.path));  // plugins' entries ("Edit")
        }
        if (!f.isDir && !inArchive() && !inTrashView()) {
            // A Windows program (windows_apps.hpp): its runner's way, or the other's, or to Lutris
            if (windowsProgram(f)) {
                const bool inPrefix = !winapps::enclosingPrefix(f.path).empty();
                const bool installer = !inPrefix && winapps::isInstaller(f.path);
                menuItems.push_back({"menu/win/run", installer ? "Install" : "Run", installer ? "install_desktop" : "play_arrow", ""});
                if (winapps::wineAvailable()) menuItems.push_back({"menu/win/wine", "Run with " + winapps::wine().label, "wine_bar", ""});
                if (winapps::protonAvailable()) menuItems.push_back({"menu/win/proton", "Run with " + winapps::protonBuilds().front().label, "sports_esports", ""});
                if (installer) menuItems.push_back({"menu/win/shared", "Run in the shared prefix", "folder_shared", ""});
                if (winapps::isolationAvailable()) menuItems.push_back({"menu/win/isolated", installer ? "Install isolated (Wine)" : "Run isolated (Wine)", "shield", ""});
                if (winapps::lutrisAvailable() && !winapps::isMsi(f.path)) menuItems.push_back({"menu/win/lutris", "Add to Lutris", "library_add", ""});
                menuItems.push_back({"menu/win/prefix", "Show its Windows drive (C:)", "hard_drive", ""});
            }
            // A program that is a file (programs.hpp): run it, or watch it run
            if (const auto pk = programKind(f); pk != programs::Kind::None) {
                menuItems.push_back({"menu/exec/run", "Run", "play_arrow", ""});
                menuItems.push_back({"menu/exec/terminal", "Run in terminal", "terminal", ""});
            }
            // A package (packages.hpp): what it can do here once it's been read; installing runs in its page's terminal
            if (Packages::formatOf(f.path) != Packages::Format::None) {
                const Packages::Info *pi = packages_.ask(f.path);
                const bool repo = Packages::formatOf(f.path) == Packages::Format::FlatpakRepo;
                if (pkgRun_.waiting && pkgRun_.path == f.path) {
                    menuItems.push_back({"menu/pkg/busy", pkgRun_.remove ? "Uninstalling in the terminal…" : "Installing in the terminal…", "terminal", ""});
                } else if (!pi) {
                    menuItems.push_back({"menu/pkg/busy", "Reading the package…", "hourglass_top", ""});
                } else {
                    if (!pi->installed && pi->installable())
                        menuItems.push_back({"menu/pkg/install", repo ? "Add this source" : "Install", "install_desktop", ""});
                    if (pi->installed && pi->compare > 0 && pi->installable())
                        menuItems.push_back({"menu/pkg/install", "Update to " + pi->version, "upgrade", ""});
                    const bool flatApp = Packages::isFlatpak(pi->format) && !repo && !pi->isRuntime;
                    if (pi->installed && (flatApp || (!Packages::isFlatpak(pi->format) && !pi->apps.empty())))
                        menuItems.push_back({"menu/pkg/open", "Open the app", "rocket_launch", ""});
                    if (pi->installed && !Packages::removeCommand(*pi).empty())
                        menuItems.push_back({"menu/pkg/remove", repo ? "Remove this source" : "Uninstall " + pi->name, "delete", "", true});
                }
            }
        }
        if (f.isDir) {
            // Where a new window goes: a plain one opens on this workspace below the spawn limit, on a
            // new one from the limit up to the workspace maximum, and never on a full workspace.
            // Shift picks the other of the two while there is a choice.
            if (monoMs() - menuRoomAt_ > 2000) { menuRoom_ = queryWorkspaceRoom(); menuRoomAt_ = monoMs(); }
            const auto &room = menuRoom_;
            if (!room.known) {
                menuItems.push_back({"menu/foldernew/auto", "Open in new window", "open_in_new", ""});
            } else if (room.count >= room.max) {
                menuItems.push_back({"menu/foldernew/new", "Open in new workspace", "open_in_new", ""});
            } else if (room.count < room.spawnLimit) {
                menuItems.push_back({"menu/foldernew/new", "Open in new workspace", "open_in_new", ""});
            } else if (input_.mods() & 1) {
                menuItems.push_back({"menu/foldernew/here", "Open in this workspace", "open_in_new", "⇧"});
            } else {
                menuItems.push_back({"menu/foldernew/auto", "Open in new window", "open_in_new", ""});
            }
            menuItems.push_back({"menu/terminal", "Open in terminal", "terminal", ""});
            if (fsModel_.isBookmarked(f.path)) {
                menuItems.push_back({"menu/bookmark/remove_item", "Remove bookmark", "bookmark_remove", "Ctrl D"});
            } else {
                menuItems.push_back({"menu/bookmark/add_item", "Add to bookmarks", "bookmark_add", "Ctrl D"});
            }
        }
        if (fsModel_.isRecent() || fsModel_.isStack()) {
            menuItems.push_back({"menu/reveal", "Show in folder", "folder_open", ""});
        }
        if (!inTrashView() && !pick_) {
            // File stacks (stacks_ui.cpp): this one's own, and into another
            if (fsModel_.isStack() && !(shownStack() && shownStack()->fromApp())) {
                const size_t n = menuPathsFor(f.path).size();
                menuItems.push_back({"menu/stack/remove", n > 1 ? "Remove " + std::to_string(n) + " from the stack" : "Remove from the stack", "remove", ""});
            }
            menuItems.push_back({"menu/stack/add", "Add to stack…", "note_stack_add", ""});
        }
        menuItems.push_back({"", "", "", "", false, true}); // separator
        if (inTrashView()) {
            // A trashed item: back where it was, or gone for good
            menuItems.push_back({"menu/restore", "Restore", "restore_from_trash", ""});
            menuItems.push_back({"menu/copy", "Copy", "content_copy", "Ctrl C"});
            menuItems.push_back({"", "", "", "", false, true});
            menuItems.push_back({"menu/delete", "Delete permanently…", "delete_forever", "⇧ Del", true});
        } else {
            if (!f.isDir && !inArchive() && isSwPackage(f.path)) {
                if (isInstalledSwPackage(f.path)) {
                    menuItems.push_back({"menu/swpkg/open", "Open", "play_arrow", ""});
                    menuItems.push_back({"menu/swpkg/uninstall", "Uninstall…", "delete", "", true});
                } else {
                    menuItems.push_back({"menu/swpkg/install", "Install for me", "install_desktop", ""});
                }
            } else if (Archives::isArchive(f.path)) {
                menuItems.push_back({"menu/extract", menuPathsFor(f.path).size() > 1 ? "Extract archives…" : "Extract…", "unarchive", ""});
            }
            if (!f.isDir && !inArchive() && (stillwater::appimage::hasAppImageName(f.path) || f.mime.find("appimage") != std::string::npos)) {
                if (AppInstaller::isInApplications(f.path)) {
                    menuItems.push_back({"menu/appimage/run", "Run", "play_arrow", ""});
                    menuItems.push_back({"menu/appimage/uninstall", "Uninstall…", "delete", "", true});
                } else {
                    menuItems.push_back({"menu/appimage/install", "Install to Applications", "install_desktop", ""});
                    menuItems.push_back({"menu/appimage/run", "Run without installing", "play_arrow", ""});
                }
            }
            if (!inArchive() && !fsModel_.isRecent() && !fsModel_.isStack()) menuItems.push_back({"menu/compress", "Compress to zip", "archive", ""});
            menuItems.push_back({"", "", "", "", false, true});
            menuItems.push_back({"menu/cut", "Cut", "content_cut", "Ctrl X"});
            menuItems.push_back({"menu/copy", "Copy", "content_copy", "Ctrl C"});
            menuItems.push_back({"menu/copypath", "Copy path", "link", ""});
            menuItems.push_back({"menu/rename", "Rename…", "edit", "F2"});
            menuItems.push_back({"", "", "", "", false, true}); // separator
            menuItems.push_back(trashOrDelete());
        }
        if (!panelAutoHidden()) {
            menuItems.push_back({"menu/details", panelOpen_ ? "Hide details" : "Show details", "info", "Ctrl I"});
        }
    } else if (menuTargetItem_ == -2) {
        // More menu for multi-selection
        const size_t before = menuItems.size();
        addFileActionEntries(menuItems, getSelectedPaths());  // plugins' entries ("Edit 3 images")
        if (menuItems.size() > before) menuItems.push_back({"", "", "", "", false, true});
        menuItems.push_back({"menu/copy", "Copy", "content_copy", "Ctrl C"});
        menuItems.push_back({"menu/cut", "Cut", "content_cut", "Ctrl X"});
        menuItems.push_back({"menu/copypath", "Copy paths", "link", ""});
        menuItems.push_back({"", "", "", "", false, true}); // separator
        menuItems.push_back({"menu/selectall", "Select all", "select_all", "Ctrl A"});
        menuItems.push_back({"menu/clearselection", "Clear selection", "deselect", "Esc"});
        menuItems.push_back({"", "", "", "", false, true}); // separator
        if (!inTrashView() && !pick_) {
            if (fsModel_.isStack() && !(shownStack() && shownStack()->fromApp()))
                menuItems.push_back({"menu/stack/remove", "Remove from the stack", "remove", ""});
            menuItems.push_back({"menu/stack/add", "Add to stack…", "note_stack_add", ""});
            menuItems.push_back({"", "", "", "", false, true});
        }
        if (inTrashView()) {
            menuItems.push_back({"menu/restore", "Restore", "restore_from_trash", ""});
        } else {
            if (allArchives(getSelectedPaths())) menuItems.push_back({"menu/extract", "Extract archives…", "unarchive", ""});
            if (!inArchive() && !fsModel_.isRecent() && !fsModel_.isStack()) menuItems.push_back({"menu/compress", "Compress to zip", "archive", ""});
            menuItems.push_back(trashOrDelete());
        }
        if (inTrashView()) menuItems.push_back({"menu/delete", "Delete permanently…", "delete_forever", "⇧ Del", true});
    } else {
        // Background context menu
        const bool writable = !fsModel_.isRecent() && !inTrashView() && !currentPath_.empty() && currentPath_[0] == '/';
        if (inTrashView()) {
            menuItems.push_back({"menu/emptytrash", "Empty trash…", "delete_forever", "", true});
            menuItems.push_back({"", "", "", "", false, true});
        }
        if (writable) menuItems.push_back({"menu/newfolder", "New folder…", "create_new_folder", "Ctrl ⇧ N"});
        menuItems.push_back({"menu/newwindow", "New window", "open_in_new", "Ctrl N"});
        menuItems.push_back({"menu/selectall", "Select all", "select_all", "Ctrl A"});
        if (writable && canPaste()) {
            menuItems.push_back({"menu/paste", "Paste", "content_paste", "Ctrl V"});
        }
        if (fsModel_.isStack() && canPaste()) {
            const auto *st = shownStack();
            if (!st || !st->fromApp()) menuItems.push_back({"menu/paste", "Add the copied files", "content_paste", "Ctrl V"});
            else if (!st->accepts.empty()) menuItems.push_back({"menu/paste", "Offer the copied files to " + st->appName, "content_paste", "Ctrl V"});
        }
        if (!undo_.empty()) {
            menuItems.push_back({"menu/undo", ops::undoText(undo_.back()), "undo", "Ctrl Z"});
        }
        if (inArchive()) {
            menuItems.push_back({"", "", "", "", false, true});
            menuItems.push_back({"menu/closearchive", "Close archive", "folder_zip", ""});
            const std::string source = Archives::sourceFor(Archives::rootFor(currentPath_));
            if (!source.empty() && archives_.hasPassword(source))
                menuItems.push_back({"menu/forgetpassword", "Forget the password", "key_off", ""});
        }
        if (fsModel_.isBookmarked(currentPath_)) {
            menuItems.push_back({"menu/bookmark/remove_curr", "Remove from bookmarks", "bookmark_remove", "Ctrl D"});
        } else if (!fsModel_.isRecent() && !fsModel_.isStack()) {
            menuItems.push_back({"menu/bookmark/add_curr", "Add to bookmarks", "bookmark_add", "Ctrl D"});
        }
        menuItems.push_back({"", "", "", "", false, true}); // separator
        const std::string curView = currentViewMode();
        menuItems.push_back({"menu/viewmode", (curView == "list") ? "View as icons" : "View as list",
                             (curView == "list") ? "grid_view" : "view_list", (curView == "list") ? "Ctrl 1" : "Ctrl 2"});
        menuItems.push_back({"menu/sort", "Reverse sort", "sort", ""});
        if (curView == "grid") {
            if (zoom_ < 2.4f) menuItems.push_back({"menu/zoomin", "Zoom in", "zoom_in", "Ctrl +"});
            if (zoom_ > 0.6f) menuItems.push_back({"menu/zoomout", "Zoom out", "zoom_out", "Ctrl −"});
            if (zoom_ != 1.f) menuItems.push_back({"menu/zoomreset", "Actual size", "fit_screen", "Ctrl 0"});
        } else if (zoom_ != 1.f) {
            menuItems.push_back({"menu/zoomreset", "Actual size", "fit_screen", "Ctrl 0"});
        }
        menuItems.push_back({"menu/groupmenu", "Group by…", "view_agenda", ""});
        menuItems.push_back({"menu/hidden", showHidden_ ? "Hide hidden files" : "Show hidden files", "visibility", "Ctrl H"});
        menuItems.push_back({"menu/fullscreen", wl_.fullscreen ? "Leave full screen" : "Full screen",
                             wl_.fullscreen ? "fullscreen_exit" : "fullscreen", "F11"});
        if (!sidebarAutoCollapsed()) {
            menuItems.push_back({"menu/sidebar", sidebarOpen_ ? "Hide sidebar" : "Show sidebar",
                                 sidebarOpen_ ? "left_panel_close" : "left_panel_open", "F9"});
        }
        if (!panelAutoHidden()) {
            menuItems.push_back({"menu/details", panelOpen_ ? "Hide details" : "Show details", "info", "Ctrl I"});
        }
    }

    if (!registry_.empty() && menuTargetItem_ != -6 && menuTargetItem_ != -7) {
        const auto selPaths = getSelectedPaths();
        std::vector<std::string> paths = selPaths;
        if (paths.empty() && menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size())) {
            paths.push_back(items[size_t(menuTargetItem_)].path);
        }
        for (const auto &plg : registry_.plugins()) {
            auto extras = plg->contextMenuItems(paths, currentPath_);
            if (!extras.empty()) {
                menuItems.push_back({"", "", "", "", false, true});
                for (auto &mi : extras) {
                    menuItems.push_back({mi.id, mi.label, mi.icon, mi.shortcut, mi.destructive, mi.separator, mi.checked});
                }
            }
        }
    }
    return menuItems;
}

void App::contextMenu() {
    const auto &P = ui_.pal();
    const float rowH = 34.f;
    const float menuW = 224.f;
    const std::vector<MenuEntry> menuItems = menuEntries();
    const auto &items = fsModel_.items();

    const bool hasFileCard = (menuTargetItem_ >= 0 && menuTargetItem_ < int(items.size()));
    const bool hasMultiCard = (menuTargetItem_ == -2 && selectionCount() > 1);
    const bool hasPlaceCard = (menuTargetItem_ == -5);
    const float headerCardH = (hasFileCard ? 54.f : (hasMultiCard || hasPlaceCard) ? 50.f : 0.f);

    float totalH = 8.f + headerCardH;
    for (const auto &it : menuItems) {
        totalH += it.separator ? 7.f : rowH;
    }
    const float maxMenuH = std::min(460.f, float(wl_.height) - 40.f);
    const float menuH = std::min(totalH, maxMenuH);
    menuMaxScroll_ = std::max(0.f, totalH - menuH);
    const float mx = std::clamp(menuX_, 8.f, float(wl_.width) - menuW - 8.f);
    const float my = std::clamp(menuY_, 8.f, float(wl_.height) - menuH - 8.f);
    const Box menuBox{mx, my, menuW, menuH};
    menuBoxX_ = mx, menuBoxY_ = my, menuBoxW_ = menuW, menuBoxH_ = menuH;
    menuBoxValid_ = true;

    // Card background with shadow and outline
    kit::menuCard(ui_, "context_menu", menuBox, radiusMd);  // shadow, fill, outline; traps clicks

    Ui::Scope scope(ui_, menuBox);
    float y = my + 4.f - menuScroll_;

    if (hasFileCard) {
        const auto &targetFile = items[size_t(menuTargetItem_)];
        const float cardPad = 4.f;
        const float cardH = 46.f;
        const Box cardBox{mx + cardPad, y, menuW - cardPad * 2.f, cardH};
        fill(ui_, cardBox, radiusSm, fade(P.surfaceContainerHighest, 0.55f));
        stroke(ui_, cardBox, radiusSm, 1.f, fade(P.outlineVariant, 0.40f));

        const float icBoxX = cardBox.x + 7.f;
        const float icBoxY = cardBox.y + (cardH - 28.f) / 2.f;
        bool drewThumb = false;
        if (!targetFile.isDir) {
            bool needWake = false;
            stillwater::ui::ThumbInfo thumb = thumbCache_.get(targetFile.path, targetFile.mime, targetFile.mtimeSec, targetFile.sizeBytes, needWake);
            if (needWake) dirty_ = true;
            if (thumb.image) {
                float imgW = float(thumb.image->width());
                float imgH = float(thumb.image->height());
                if (imgW > 0.f && imgH > 0.f) {
                    const float aspect = imgW / imgH;
                    float drawW = 28.f;
                    float drawH = 28.f / aspect;
                    if (drawH > 28.f) {
                        drawH = 28.f;
                        drawW = 28.f * aspect;
                    }
                    const Box drawBox{icBoxX + (28.f - drawW) / 2.f, icBoxY + (28.f - drawH) / 2.f, drawW, drawH};
                    const SkRRect drawRR = SkRRect::MakeRectXY(drawBox.sk(), 4.f, 4.f);
                    auto *c = ui_.canvas();
                    c->save();
                    c->clipRRect(drawRR, true);
                    SkPaint p;
                    c->drawImageRect(thumb.image, drawBox.sk(), SkSamplingOptions(SkFilterMode::kLinear), &p);
                    c->restore();
                    stroke(ui_, drawBox, 4.f, 1.f, fade(P.colorOnSurface, 0.15f));
                    drewThumb = true;
                }
            }
        }
        if (!drewThumb) {
            kit::icon(ui_, targetFile.icon, icBoxX + 14.f, cardBox.cy(), 24);
        }

        const float textX = cardBox.x + 42.f;
        const float textW = cardBox.w - 48.f;

        const std::string nameElided = kit::elided(ui_, targetFile.name, type::labelMedium, textW);
        const float nameBase = midBaseline(ui_, type::labelMedium, cardBox.y + 4.f, 20.f);
        text(ui_, nameElided, textX, nameBase, type::labelMedium, P.colorOnSurface);

        std::string sub = targetFile.kind;
        if (!targetFile.isDir && !targetFile.size.empty()) {
            sub += " • " + targetFile.size;
        }
        const std::string subElided = kit::elided(ui_, sub, type::labelSmall, textW);
        const float subBase = midBaseline(ui_, type::labelSmall, cardBox.y + 24.f, 16.f);
        text(ui_, subElided, textX, subBase, type::labelSmall, fade(P.colorOnSurfaceVariant, 0.75f));

        y += cardH + 4.f;
        fill(ui_, {mx + 10.f, y, menuW - 20.f, 1.f}, 0, fade(P.outlineVariant, 0.40f));
        y += 4.f;
    } else if (hasMultiCard) {
        const float cardPad = 4.f;
        const float cardH = 42.f;
        const Box cardBox{mx + cardPad, y, menuW - cardPad * 2.f, cardH};
        fill(ui_, cardBox, radiusSm, fade(P.surfaceContainerHighest, 0.55f));
        stroke(ui_, cardBox, radiusSm, 1.f, fade(P.outlineVariant, 0.40f));

        glyph(ui_, "select_all", cardBox.x + 21.f, cardBox.cy(), 22, P.primary);

        const float textX = cardBox.x + 42.f;
        const float textW = cardBox.w - 48.f;
        const std::string title = std::to_string(selectionCount()) + " items selected";
        const float nameBase = midBaseline(ui_, type::labelMedium, cardBox.y + 4.f, 20.f);
        text(ui_, kit::elided(ui_, title, type::labelMedium, textW), textX, nameBase, type::labelMedium, P.colorOnSurface);

        const float subBase = midBaseline(ui_, type::labelSmall, cardBox.y + 22.f, 16.f);
        text(ui_, "Multiple selection", textX, subBase, type::labelSmall, fade(P.colorOnSurfaceVariant, 0.75f));

        y += cardH + 4.f;
        fill(ui_, {mx + 10.f, y, menuW - 20.f, 1.f}, 0, fade(P.outlineVariant, 0.40f));
        y += 4.f;
    } else if (hasPlaceCard) {
        const PlaceItem *targetPl = nullptr;
        for (const auto &pl : fsModel_.places()) {
            if (pl.id == contextMenuPlaceId_ || pl.path == contextMenuPlacePath_) {
                targetPl = &pl;
                break;
            }
        }
        if (targetPl) {
            const float cardPad = 4.f;
            const float cardH = 42.f;
            const Box cardBox{mx + cardPad, y, menuW - cardPad * 2.f, cardH};
            fill(ui_, cardBox, radiusSm, fade(P.surfaceContainerHighest, 0.55f));
            stroke(ui_, cardBox, radiusSm, 1.f, fade(P.outlineVariant, 0.40f));

            kit::icon(ui_, targetPl->icon, cardBox.x + 21.f, cardBox.cy(), 22);

            const float textX = cardBox.x + 42.f;
            const float textW = cardBox.w - 48.f;
            const float nameBase = midBaseline(ui_, type::labelMedium, cardBox.y + 4.f, 20.f);
            text(ui_, kit::elided(ui_, targetPl->name, type::labelMedium, textW), textX, nameBase, type::labelMedium, P.colorOnSurface);

            const float subBase = midBaseline(ui_, type::labelSmall, cardBox.y + 22.f, 16.f);
            text(ui_, kit::elided(ui_, targetPl->section, type::labelSmall, textW), textX, subBase, type::labelSmall, fade(P.colorOnSurfaceVariant, 0.75f));

            y += cardH + 4.f;
            fill(ui_, {mx + 10.f, y, menuW - 20.f, 1.f}, 0, fade(P.outlineVariant, 0.40f));
            y += 4.f;
        }
    }
    for (const auto &it : menuItems) {
        if (it.separator) {
            fill(ui_, {mx + 10.f, y + 3.f, menuW - 20.f, 1.f}, 0, fade(P.outlineVariant, 0.4f));
            y += 7.f;
            continue;
        }
        const Box rb{mx + 4.f, y, menuW - 8.f, rowH};
        kit::menuRow(ui_, rb, {it.id, it.label, it.icon, it.shortcut, it.destructive, it.separator, it.checked}, radiusSm, 10.f);  // unfurls when cut short
        y += rowH;
    }

    if (menuMaxScroll_ > 0.f) {
        const float trackH = menuH - 12.f;
        const float thumbH = std::max(20.f, trackH * (menuH / totalH));
        const float thumbY = my + 6.f + (trackH - thumbH) * std::clamp(menuScroll_ / menuMaxScroll_, 0.f, 1.f);
        fill(ui_, {menuBox.right() - 4.f, thumbY, 2.5f, thumbH}, 1.25f, fade(P.colorOnSurfaceVariant, 0.5f));
    }
}

void App::openWithDialog() {
    const Palette &P = ui_.pal();
    const float winW = float(wl_.width);
    const float winH = float(wl_.height);

    // Dimmed modal scrim covering entire window
    const Box scrimBox{0.f, 0.f, winW, winH};
    fill(ui_, scrimBox, 0.f, fade(P.scrim, 0.35f));
    ui_.hit("openwith/scrim", scrimBox, 0, kClick);

    // Dialog card sizing and layout (matches OpenWithDialog.qml & FilesDialog.qml)
    const float cardW = std::min(440.f, winW - 48.f);
    const float innerW = cardW - 48.f;

    const bool hasApps = !openWithApps_.empty();
    const float rowH = 48.f;
    const float rowSpacing = 2.f;
    const float totalListH = hasApps ? (float(openWithApps_.size()) * (rowH + rowSpacing) - rowSpacing) : 0.f;
    const float listH = hasApps ? std::min(totalListH, 320.f) : 0.f;

    const float titleH = 26.f;
    const float msgH = hasApps ? 0.f : 24.f;
    const float chkH = (hasApps && !openWithTargetPaths_.empty()) ? 24.f : 0.f;
    const float btnH = 36.f;

    float cardH = 24.f + titleH + 16.f;
    if (!hasApps) cardH += msgH + 16.f;
    else cardH += listH + 12.f + chkH + 16.f;
    cardH += btnH + 24.f;

    const float cardX = std::round((winW - cardW) / 2.f);
    const float cardY = std::round((winH - cardH) / 2.f);
    const Box cardBox{cardX, cardY, cardW, cardH};

    // Dialog card shadow, background and border
    fx::glow(ui_, SkRRect::MakeRectXY(cardBox.sk(), 16.f, 16.f), Rgba{0.f, 0.f, 0.f, 0.35f}, 24.f);
    fill(ui_, cardBox, 16.f, P.surfaceContainerHigh);
    stroke(ui_, cardBox, 16.f, 1.f, fade(P.outlineVariant, 0.45f));
    ui_.hit("openwith/card", cardBox, 0, kClick | kNoHover);

    float curY = cardY + 24.f;

    // Title
    std::string title;
    if (openWithTargetPaths_.size() == 1) {
        std::string fn = openWithTargetPaths_[0];
        size_t s = fn.rfind('/');
        if (s != std::string::npos) fn = fn.substr(s + 1);
        title = "Open “" + fn + "” with";
    } else {
        title = "Open " + std::to_string(openWithTargetPaths_.size()) + " items with";
    }
    const std::string titleElided = kit::elided(ui_, title, type::titleLarge, innerW);
    const float titleBase = midBaseline(ui_, type::titleLarge, curY, titleH);
    text(ui_, titleElided, cardX + 24.f, titleBase, type::titleLarge, P.colorOnSurface);
    curY += titleH + 16.f;

    // Message if 0 apps
    if (!hasApps) {
        const std::string msg = "No installed app says it opens " + (openWithTargetKind_.empty() ? "this kind of file" : openWithTargetKind_) + ".";
        const std::string msgElided = kit::elided(ui_, msg, type::bodyMedium, innerW);
        const float msgBase = midBaseline(ui_, type::bodyMedium, curY, msgH);
        text(ui_, msgElided, cardX + 24.f, msgBase, type::bodyMedium, P.colorOnSurfaceVariant);
        curY += msgH + 16.f;
    } else {
        // App list with scrolling
        openWithMaxScroll_ = std::max(0.f, totalListH - listH);
        openWithScroll_ = std::clamp(openWithScroll_, 0.f, openWithMaxScroll_);

        const Box listBox{cardX + 24.f, curY, innerW, listH};
        ui_.hit("openwith/list", listBox, 0, kNoHover | kWheel);

        {
            Ui::Scope listScope(ui_, listBox);
            float appY = curY - openWithScroll_;
            for (size_t i = 0; i < openWithApps_.size(); ++i) {
                const auto &app = openWithApps_[i];
                const Box rowBox{cardX + 24.f, appY, innerW, rowH};
                if (appY + rowH >= curY && appY <= curY + listH) {
                    const bool isChosen = (openWithChosenApp_ == int(i));
                    const std::string rowId = "openwith/app/" + std::to_string(i);

                    listRow(ui_, rowId, rowBox, {
                        .text = app.name,
                        .trailingText = app.isDefault ? "Default" : "",
                        .selected = isChosen,
                        .checked = isChosen,
                        .centerFill = true,
                        .radius = rowH / 2.f,
                        .leftPadding = 52.f,
                        .flags = kClick,
                        .itemKey = app.id
                    });

                    // Draw 28x28 app icon at left padding
                    sk_sp<SkImage> img = kit::iconImage(app.icon, 56);
                    if (img) {
                        ui_.canvas()->drawImageRect(img, SkRect::MakeXYWH(rowBox.x + 14.f, rowBox.cy() - 14.f, 28.f, 28.f), SkSamplingOptions(SkFilterMode::kLinear));
                    } else {
                        kit::glyph(ui_, "apps", rowBox.x + 28.f, rowBox.cy(), 22, P.primary);
                    }
                }
                appY += rowH + rowSpacing;
            }
        }

        // Scrollbar if needed
        if (openWithMaxScroll_ > 0.f) {
            const float trackH = listH - 8.f;
            const float thumbH = std::max(24.f, trackH * (listH / totalListH));
            const float thumbY = curY + 4.f + (trackH - thumbH) * (openWithScroll_ / openWithMaxScroll_);
            fill(ui_, {cardX + 24.f + innerW - 4.f, thumbY, 3.f, thumbH}, 1.5f, fade(P.colorOnSurfaceVariant, 0.45f));
        }
        curY += listH + 12.f;

        // Checkbox: "Always use for [kind]"
        if (!openWithTargetPaths_.empty()) {
            const Box chkBox{cardX + 24.f, curY, innerW, chkH};
            ui_.hit("openwith/make_default", chkBox, 0, kClick);

            const Box indBox{cardX + 24.f, curY + 3.f, 18.f, 18.f};
            if (openWithMakeDefault_) {
                fill(ui_, indBox, 4.f, P.primary);
                glyph(ui_, "check", indBox.cx(), indBox.cy(), 14, P.colorOnPrimary);
            } else {
                stroke(ui_, indBox, 4.f, 2.f, fade(P.colorOnSurfaceVariant, 0.7f));
            }

            const std::string chkText = "Always use for " + (openWithTargetKind_.empty() ? "this kind of file" : openWithTargetKind_);
            const std::string chkElided = kit::elided(ui_, chkText, type::bodyMedium, innerW - 28.f);
            const float chkBase = midBaseline(ui_, type::bodyMedium, curY, chkH);
            text(ui_, chkElided, cardX + 24.f + 28.f, chkBase, type::bodyMedium, P.colorOnSurface);
            curY += chkH + 16.f;
        }
    }

    // Bottom action buttons: Cancel & Open
    const bool canConfirm = hasApps && openWithChosenApp_ >= 0 && size_t(openWithChosenApp_) < openWithApps_.size();

    PillSpec cancelSpec{
        .text = "Cancel",
        .variant = PillVariant::Text,
        .compact = true,
    };
    const float cancelW = pillWidth(ui_, cancelSpec);

    PillSpec confirmSpec{
        .text = "Open",
        .variant = PillVariant::Filled,
        .compact = true,
        .enabled = canConfirm,
    };
    const float confirmW = pillWidth(ui_, confirmSpec);

    const float btnSpacing = 8.f;
    const float btnsTotalW = cancelW + btnSpacing + confirmW;
    const float btnStartX = cardX + cardW - 24.f - btnsTotalW;

    pillButton(ui_, "openwith/cancel", btnStartX, curY, cancelSpec);
    pillButton(ui_, "openwith/confirm", btnStartX + cancelW + btnSpacing, curY, confirmSpec);
}

// Toasts above the status bar, bottom right: work in progress (with a cancel) and errors that can wait
// The cards of copy and move jobs (TransferStrip.qml), stacked upwards from y
void App::transferCards(float x, float W, float &y) {
    const auto &P = ui_.pal();
    auto card = [&](float h, Rgba bg) {
        y -= h;
        const Box b{x, y, W, h};
        fx::glow(ui_, SkRRect::MakeRectXY(b.sk(), 14.f, 14.f), Rgba{0.f, 0.f, 0.f, 0.3f}, 16.f);
        fill(ui_, b, 14.f, bg);
        y -= 8.f;
        return b;
    };
    auto nameOf = [](const std::string &p) { return std::filesystem::path(p).filename().string(); };
    const auto jobs = transfers_.jobs();
    for (size_t k = jobs.size(); k-- > 0;) {
        const auto &v = jobs[k];
        const std::string ids = std::to_string(v.id);
        const std::string what = v.items == 1 && !v.created.empty() ? "“" + nameOf(v.created[0]) + "”"
                               : std::to_string(v.items) + " items";
        const float textW = W - 32.f - 34.f;
        if (v.state != Transfers::State::Running) {
            // Finished: what happened, and what was skipped
            std::string line, sub;
            switch (v.state) {
            case Transfers::State::Done:
                line = std::string(v.extract ? "Extracted " : v.move ? "Moved " : "Copied ") + what + " to “" + nameOf(v.dest) + "”";
                break;
            case Transfers::State::Partial: {
                line = std::string(v.extract ? "Extracted " : v.move ? "Moved " : "Copied ") + what + " · " + std::to_string(v.skipped.size()) + " skipped";
                sub = "Skipped: ";
                for (size_t i = 0; i < v.skipped.size(); ++i) sub += (i ? ", " : "") + v.skipped[i];
                if (v.move) sub += " (left where they were)";
                break;
            }
            case Transfers::State::Stopped:
                line = std::string(v.move ? "Moving " : "Copying ") + "stopped after " + std::to_string(v.copied) + (v.copied == 1 ? " file" : " files");
                break;
            default:
                line = std::string(v.move ? "Moving " : "Copying ") + "cancelled";
                break;
            }
            const bool bad = v.state == Transfers::State::Partial || v.state == Transfers::State::Stopped;
            const Box b = card(sub.empty() ? 48.f : 64.f, bad ? P.errorContainer : P.surfaceContainerHigh);
            const Rgba fg = bad ? P.colorOnErrorContainer : P.colorOnSurface;
            text(ui_, kit::elided(ui_, line, type::bodyMedium, textW), b.x + 16.f, b.y + (sub.empty() ? 29.f : 26.f), type::bodyMedium, fg);
            if (!sub.empty()) text(ui_, kit::elided(ui_, sub, type::bodySmall, textW), b.x + 16.f, b.y + 46.f, type::bodySmall, fade(fg, 0.8f));
            iconButton(ui_, "xfer/dismiss/" + ids, b.x + W - 12.f - 26.f, b.y + (b.h - 26.f) / 2.f, {
                .icon = "close", .size = 26.f, .iconSize = 16.f, .radius = ui_.shapeRadius(26.f), .zoomHover = true, .tip = "Dismiss"
            });
            continue;
        }
        if (v.prompt.kind != Transfers::Prompt::None) {
            // A question the job waits on: its choices as buttons
            const bool stall = v.prompt.kind == Transfers::Prompt::Stall;
            const Box b = card(16.f + 22.f + 20.f + 12.f + 32.f + 14.f, stall ? P.surfaceContainerHighest : P.errorContainer);
            const Rgba fg = stall ? P.colorOnSurface : P.colorOnErrorContainer;
            text(ui_, kit::elided(ui_, v.prompt.title, type::labelLarge, W - 32.f), b.x + 16.f, b.y + 32.f, type::labelLarge, fg);
            text(ui_, kit::elided(ui_, v.prompt.message, type::bodySmall, W - 32.f), b.x + 16.f, b.y + 52.f, type::bodySmall, fade(fg, 0.8f));
            float bx = b.x + W - 16.f;
            const float by = b.y + b.h - 14.f - 32.f;
            for (size_t c = v.prompt.choices.size(); c-- > 0;) {
                const std::string &ch = v.prompt.choices[c];
                PillSpec ps{.text = choiceLabel(ch), .variant = c == 0 ? PillVariant::Filled : PillVariant::Text,
                            .destructive = ch == "stop", .compact = true};
                bx -= pillWidth(ui_, ps);
                pillButton(ui_, "xfer/answer/" + ids + "/" + ch, bx, by, ps);
                bx -= 6.f;
            }
            continue;
        }
        // Running: the file it's on, how far, Cancel
        const float frac = v.total > 0 ? std::clamp(float(v.done) / float(v.total), 0.f, 1.f) : -1.f;
        const float shown = frac >= 0.f ? ui_.ease("toast/xfer/" + ids, frac, "standard", true) : 0.f;
        std::string line = v.total < 0 ? std::string("Getting ready to ") + (v.extract ? "extract " : v.move ? "move " : "copy ") + what
                         : std::string(v.extract ? "Extracting " : v.move ? "Moving " : "Copying ") + (v.current.empty() ? what : "“" + v.current + "”");
        if (v.total >= 0 && v.copied > 0) line += "  ·  " + std::to_string(v.copied) + (v.copied == 1 ? " file" : " files");
        const Box b = card(58.f, P.surfaceContainerHigh);
        text(ui_, kit::elided(ui_, line, type::bodyMedium, textW - 40.f), b.x + 16.f, b.y + 24.f, type::bodyMedium, P.colorOnSurface);
        if (frac >= 0.f) {
            char pct[16];
            std::snprintf(pct, sizeof(pct), "%d%%", int(shown * 100.f + 0.5f));
            text(ui_, pct, b.x + W - 16.f - 30.f - 36.f, b.y + 24.f, type::bodySmall, P.colorOnSurfaceVariant);
        }
        const Box track{b.x + 16.f, b.y + 38.f, W - 32.f, 4.f};
        fill(ui_, track, 2.f, fade(P.outlineVariant, 0.55f));
        if (frac < 0.f || v.total == 0) {
            // Sizes unknown: a short segment runs along the track
            const float t = float(monoMs() % 1400) / 1400.f;
            const float segW = track.w * 0.25f;
            const float sx = track.x + (track.w + segW) * t - segW;
            const float l = std::max(track.x, sx), r = std::min(track.x + track.w, sx + segW);
            if (r > l) fill(ui_, {l, track.y, r - l, 4.f}, 2.f, P.primary);
        } else if (shown > 0.005f) {
            fill(ui_, {track.x, track.y, std::max(4.f, track.w * shown), 4.f}, 2.f, P.primary);
        }
        iconButton(ui_, "xfer/cancel/" + ids, b.x + W - 12.f - 26.f, b.y + 8.f, {
            .icon = "close", .size = 26.f, .iconSize = 16.f, .radius = ui_.shapeRadius(26.f), .zoomHover = true, .tip = "Cancel"
        });
    }
}

void App::toasts() {
    const auto jobs = transfers_.jobs();
    if (jobs.empty() && toasts_.empty()) return;
    const auto &P = ui_.pal();
    const float W = std::min(400.f, float(wl_.width) - 32.f);
    const float x = float(wl_.width) - W - 16.f;
    float y = float(wl_.height) - statusBarH() - 12.f;
    transferCards(x, W, y);
    for (size_t i = toasts_.size(); i-- > 0;) {
        const auto &t = toasts_[i];
        y -= 48.f;
        const Box b{x, y, W, 48.f};
        y -= 8.f;
        fx::glow(ui_, SkRRect::MakeRectXY(b.sk(), 14.f, 14.f), Rgba{0.f, 0.f, 0.f, 0.3f}, 16.f);
        fill(ui_, b, 14.f, t.error ? P.errorContainer : P.inverseSurface);
        const Rgba fg = t.error ? P.colorOnErrorContainer : P.inverseOnSurface;
        float right = b.x + W - 12.f - 26.f;
        if (!t.action.empty()) {
            PillSpec ps{.text = t.actionLabel, .variant = PillVariant::Text, .compact = true};
            right -= pillWidth(ui_, ps) + 4.f;
            pillButton(ui_, "toast/action/" + std::to_string(t.id), right, b.y + 8.f, ps);
        }
        text(ui_, kit::elided(ui_, t.text, type::bodyMedium, right - b.x - 24.f), b.x + 16.f, b.y + 29.f, type::bodyMedium, fg);
        iconButton(ui_, "toast/close/" + std::to_string(t.id), b.x + W - 12.f - 26.f, b.y + 11.f, {
            .icon = "close", .size = 26.f, .iconSize = 16.f, .radius = ui_.shapeRadius(26.f), .iconColor = fg, .zoomHover = true, .tip = "Dismiss"
        });
    }
}

// Rename / New folder (NameDialog.qml): a field, what's wrong with the name, Cancel / OK
void App::nameDialog() {
    const auto &P = ui_.pal();
    const float winW = float(wl_.width), winH = float(wl_.height);
    const Box scrim{0.f, 0.f, winW, winH};
    fill(ui_, scrim, 0.f, fade(P.scrim, 0.35f));
    ui_.hit("namedlg/scrim", scrim, 0, kClick);
    const float cardW = std::min(440.f, winW - 48.f), innerW = cardW - 48.f;
    const float cardH = 24.f + 26.f + 18.f + 40.f + 8.f + 20.f + 18.f + 32.f + 24.f;
    const Box card{std::round((winW - cardW) / 2.f), std::round((winH - cardH) / 2.f), cardW, cardH};
    fx::glow(ui_, SkRRect::MakeRectXY(card.sk(), 16.f, 16.f), Rgba{0.f, 0.f, 0.f, 0.35f}, 24.f);
    fill(ui_, card, 16.f, P.surfaceContainerHigh);
    stroke(ui_, card, 16.f, 1.f, fade(P.outlineVariant, 0.45f));
    ui_.hit("namedlg/card", card, 0, kClick | kNoHover);
    const bool rename = nameDlg_.mode == NameDialog::Rename;
    const bool stackName = nameDlg_.mode == NameDialog::StackName;  // nameDlg_.path is the stack's id
    const auto *nameStack = stackName ? stacks_.find(nameDlg_.path) : nullptr;
    const std::string title = stackName ? "Name the stack"
                            : rename ? "Rename “" + std::filesystem::path(nameDlg_.path).filename().string() + "”" : "New folder";
    float y = card.y + 24.f;
    text(ui_, kit::elided(ui_, title, type::titleLarge, innerW), card.x + 24.f, midBaseline(ui_, type::titleLarge, y, 26.f), type::titleLarge, P.colorOnSurface);
    y += 26.f + 18.f;
    textField(ui_, "namedlg/field", {card.x + 24.f, y, innerW, 40.f}, nameDlg_.edit, {
        .placeholder = stackName ? "Stack name" : rename ? "Name" : "Folder name", .focused = focus_ == 4, .error = !nameDlg_.error.empty()});
    y += 40.f + 8.f;
    // What's wrong with the name as typed (a stat: cheap), or why the last try failed
    std::string problem = nameDlg_.error;
    if (stackName) {
        if (problem.empty()) problem = stacks_.checkName(nameDlg_.path, nameDlg_.edit.text);
    } else {
        const bool unchanged = rename && nameDlg_.edit.text == std::filesystem::path(nameDlg_.path).filename().string();
        if (problem.empty() && !unchanged)
            problem = ops::checkName(nameDlg_.dir, nameDlg_.edit.text, rename ? nameDlg_.path : std::string());
    }
    if (!problem.empty())
        text(ui_, kit::elided(ui_, problem, type::bodySmall, innerW), card.x + 24.f, midBaseline(ui_, type::bodySmall, y, 20.f), type::bodySmall, P.errorColor);
    else if (nameStack)  // what agents call it by: the address follows the name
        text(ui_, kit::elided(ui_, "Its address: " + stacks_.uriFor(nameStack->id, nameDlg_.edit.text), type::bodySmall, innerW), card.x + 24.f,
             midBaseline(ui_, type::bodySmall, y, 20.f), type::bodySmall, P.colorOnSurfaceVariant);
    y += 20.f + 18.f;
    PillSpec ok{.text = stackName ? "Save" : rename ? "Rename" : "Create", .variant = PillVariant::Filled, .compact = true,
                .enabled = problem.empty() || !nameDlg_.error.empty()};
    PillSpec cancel{.text = "Cancel", .variant = PillVariant::Text, .compact = true};
    float bx = card.x + cardW - 24.f - pillWidth(ui_, ok);
    pillButton(ui_, "namedlg/ok", bx, y, ok);
    bx -= 8.f + pillWidth(ui_, cancel);
    pillButton(ui_, "namedlg/cancel", bx, y, cancel);
}

void App::conflictDialog() {
    if (conflictDlg_.index >= conflictDlg_.sources.size()) return;
    const auto &P = ui_.pal();
    const float winW = float(wl_.width), winH = float(wl_.height);
    const Box scrim{0.f, 0.f, winW, winH};
    fill(ui_, scrim, 0.f, fade(P.scrim, 0.35f));
    ui_.hit("conflictdlg/scrim", scrim, 0, kClick);

    const std::string &src = conflictDlg_.sources[conflictDlg_.index];
    std::error_code ec;
    const bool isDir = std::filesystem::is_directory(src, ec);
    const std::string name = std::filesystem::path(src).filename().string();
    const std::string destName = std::filesystem::path(conflictDlg_.dest).filename().string();
    const std::string title = "“" + name + "” already exists";
    const std::string msg = std::string("A ") + (isDir ? "folder" : "file") +
                            " with this name is already in “" + (destName.empty() ? conflictDlg_.dest : destName) + "”.";

    const float cardW = std::min(480.f, winW - 48.f), innerW = cardW - 48.f;
    const auto lines = wrapAnywhere(ui_, msg, type::bodyMedium, innerW, 3);
    const float cardH = 24.f + 26.f + 12.f + float(lines.size()) * 22.f + 16.f + 40.f + 8.f + 20.f + 14.f + 32.f + 24.f;
    const Box card{std::round((winW - cardW) / 2.f), std::round((winH - cardH) / 2.f), cardW, cardH};
    fx::glow(ui_, SkRRect::MakeRectXY(card.sk(), 16.f, 16.f), Rgba{0.f, 0.f, 0.f, 0.35f}, 24.f);
    fill(ui_, card, 16.f, P.surfaceContainerHigh);
    stroke(ui_, card, 16.f, 1.f, fade(P.outlineVariant, 0.45f));
    ui_.hit("conflictdlg/card", card, 0, kClick | kNoHover);

    float y = card.y + 24.f;
    text(ui_, kit::elided(ui_, title, type::titleLarge, innerW), card.x + 24.f,
         midBaseline(ui_, type::titleLarge, y, 26.f), type::titleLarge, P.colorOnSurface);
    y += 26.f + 12.f;

    for (const auto &l : lines) {
        text(ui_, l, card.x + 24.f, midBaseline(ui_, type::bodyMedium, y, 22.f), type::bodyMedium, P.colorOnSurfaceVariant);
        y += 22.f;
    }
    y += 16.f;

    std::string problem = conflictDlg_.error;
    if (problem.empty()) problem = ops::checkName(conflictDlg_.dest, conflictDlg_.edit.text);

    PillSpec renameSpec{.text = "Rename", .variant = PillVariant::Filled, .compact = true, .enabled = problem.empty()};
    const float renameW = pillWidth(ui_, renameSpec);
    const float fieldW = std::max(120.f, innerW - renameW - 8.f);
    textField(ui_, "conflictdlg/field", {card.x + 24.f, y, fieldW, 40.f}, conflictDlg_.edit, {
        .placeholder = "New name", .focused = focus_ == 10, .error = !problem.empty()
    });
    pillButton(ui_, "conflictdlg/rename", card.x + 24.f + fieldW + 8.f, y + 4.f, renameSpec);
    y += 40.f + 8.f;

    if (!problem.empty()) {
        text(ui_, kit::elided(ui_, problem, type::bodySmall, innerW), card.x + 24.f,
             midBaseline(ui_, type::bodySmall, y, 20.f), type::bodySmall, P.errorColor);
    }
    y += 20.f + 14.f;

    PillSpec skipSpec{.text = conflictDlg_.sources.size() > 1 ? "Skip" : "Cancel", .variant = PillVariant::Text, .compact = true};
    pillButton(ui_, "conflictdlg/skip", card.x + 24.f, y, skipSpec);

    PillSpec replaceSpec{.text = "Replace", .variant = PillVariant::Tonal, .destructive = true, .compact = true};
    PillSpec keepSpec{.text = "Keep both", .variant = PillVariant::Tonal, .compact = true};
    float bx = card.x + cardW - 24.f - pillWidth(ui_, replaceSpec);
    pillButton(ui_, "conflictdlg/replace", bx, y, replaceSpec);
    bx -= 8.f + pillWidth(ui_, keepSpec);
    pillButton(ui_, "conflictdlg/keepboth", bx, y, keepSpec);
}

// Extract (7-Zip's two): "Extract here" beside the archive, or "Extract to “name/”" (several
// archives: each into a folder named after it, "“*/”")
void App::extractDialog() {
    const auto &P = ui_.pal();
    const float winW = float(wl_.width), winH = float(wl_.height);
    const Box scrim{0.f, 0.f, winW, winH};
    fill(ui_, scrim, 0.f, fade(P.scrim, 0.35f));
    ui_.hit("extractdlg/scrim", scrim, 0, kClick);
    const float cardW = std::min(460.f, winW - 48.f), innerW = cardW - 48.f;
    const float rowH = 60.f;
    const float cardH = 24.f + 26.f + 18.f + rowH * 2.f + 8.f + 22.f + 32.f + 24.f;
    const Box card{std::round((winW - cardW) / 2.f), std::round((winH - cardH) / 2.f), cardW, cardH};
    fx::glow(ui_, SkRRect::MakeRectXY(card.sk(), 16.f, 16.f), Rgba{0.f, 0.f, 0.f, 0.35f}, 24.f);
    fill(ui_, card, 16.f, P.surfaceContainerHigh);
    stroke(ui_, card, 16.f, 1.f, fade(P.outlineVariant, 0.45f));
    ui_.hit("extractdlg/card", card, 0, kClick | kNoHover);
    const auto &list = extractDlg_.archives;
    const bool many = list.size() > 1;
    const std::string first = std::filesystem::path(list[0]).filename().string();
    const std::string title = many ? "Extract " + std::to_string(list.size()) + " archives" : "Extract “" + first + "”";
    float y = card.y + 24.f;
    text(ui_, kit::elided(ui_, title, type::titleLarge, innerW), card.x + 24.f, midBaseline(ui_, type::titleLarge, y, 26.f), type::titleLarge, P.colorOnSurface);
    y += 26.f + 18.f;
    const std::string here = FsModel::collapseHome(Archives::displayPath(std::filesystem::path(list[0]).parent_path().string()));
    struct Row { const char *id; std::string label, sub; bool on; };
    const Row rows[2] = {
        {"extractdlg/here", "Extract here", "Into " + here, !extractDlg_.toFolder},
        {"extractdlg/folder", many ? "Extract to “*/”" : "Extract to “" + Archives::stem(list[0]) + "/”",
         many ? "Each into a folder named after it" : "A new folder in " + here, extractDlg_.toFolder},
    };
    for (const auto &r : rows) {
        const Box rb{card.x + 16.f, y, cardW - 32.f, rowH - 4.f};
        if (r.on) fill(ui_, rb, 12.f, P.secondaryContainer);
        stateLayer(ui_, r.id, rb, 12.f, r.on ? P.colorOnSecondaryContainer : P.colorOnSurface, {});
        ui_.hit(r.id, rb, 12.f, kClick);
        // the radio
        const float cx = rb.x + 22.f, cy = rb.cy();
        stroke(ui_, {cx - 9.f, cy - 9.f, 18.f, 18.f}, 9.f, 2.f, r.on ? P.primary : P.outline);
        if (r.on) fill(ui_, {cx - 5.f, cy - 5.f, 10.f, 10.f}, 5.f, P.primary);
        const Rgba fg = r.on ? P.colorOnSecondaryContainer : P.colorOnSurface;
        text(ui_, kit::elided(ui_, r.label, type::bodyLarge, rb.w - 56.f), rb.x + 44.f, rb.y + 23.f, type::bodyLarge, fg);
        text(ui_, kit::elided(ui_, r.sub, type::bodySmall, rb.w - 56.f), rb.x + 44.f, rb.y + 42.f, type::bodySmall, fade(fg, 0.75f));
        y += rowH;
    }
    y += 8.f + 22.f;
    PillSpec ok{.text = "Extract", .variant = PillVariant::Filled, .compact = true};
    PillSpec cancel{.text = "Cancel", .variant = PillVariant::Text, .compact = true};
    float bx = card.x + cardW - 24.f - pillWidth(ui_, ok);
    pillButton(ui_, "extractdlg/ok", bx, y, ok);
    bx -= 8.f + pillWidth(ui_, cancel);
    pillButton(ui_, "extractdlg/cancel", bx, y, cancel);
}

// An archive's password (ArchivePasswordDialog.qml); kept in the keyring once it opens
void App::passwordDialog() {
    const auto &P = ui_.pal();
    const float winW = float(wl_.width), winH = float(wl_.height);
    const Box scrim{0.f, 0.f, winW, winH};
    fill(ui_, scrim, 0.f, fade(P.scrim, 0.35f));
    ui_.hit("pwdlg/scrim", scrim, 0, kClick);
    const float cardW = std::min(440.f, winW - 48.f), innerW = cardW - 48.f;
    const float cardH = 24.f + 26.f + 10.f + 20.f + 16.f + 40.f + 8.f + 20.f + 18.f + 32.f + 24.f;
    const Box card{std::round((winW - cardW) / 2.f), std::round((winH - cardH) / 2.f), cardW, cardH};
    fx::glow(ui_, SkRRect::MakeRectXY(card.sk(), 16.f, 16.f), Rgba{0.f, 0.f, 0.f, 0.35f}, 24.f);
    fill(ui_, card, 16.f, P.surfaceContainerHigh);
    stroke(ui_, card, 16.f, 1.f, fade(P.outlineVariant, 0.45f));
    ui_.hit("pwdlg/card", card, 0, kClick | kNoHover);
    const std::string name = std::filesystem::path(pwDlg_.archive).filename().string();
    float y = card.y + 24.f;
    text(ui_, kit::elided(ui_, "Password of “" + name + "”", type::titleLarge, innerW), card.x + 24.f, midBaseline(ui_, type::titleLarge, y, 26.f), type::titleLarge, P.colorOnSurface);
    y += 26.f + 10.f;
    text(ui_, kit::elided(ui_, "It’s kept in your keyring once the archive opens.", type::bodySmall, innerW), card.x + 24.f,
         midBaseline(ui_, type::bodySmall, y, 20.f), type::bodySmall, P.colorOnSurfaceVariant);
    y += 20.f + 16.f;
    textField(ui_, "pwdlg/field", {card.x + 24.f, y, innerW, 40.f}, pwDlg_.edit, {
        .placeholder = "Password", .icon = "lock", .password = true, .revealable = true, .reveal = pwDlg_.reveal,
        .focused = focus_ == 5, .error = !pwDlg_.error.empty()});
    y += 40.f + 8.f;
    if (!pwDlg_.error.empty())
        text(ui_, kit::elided(ui_, pwDlg_.error, type::bodySmall, innerW), card.x + 24.f, midBaseline(ui_, type::bodySmall, y, 20.f), type::bodySmall, P.errorColor);
    y += 20.f + 18.f;
    PillSpec ok{.text = "Unlock", .variant = PillVariant::Filled, .compact = true, .enabled = !pwDlg_.edit.text.empty()};
    PillSpec cancel{.text = "Cancel", .variant = PillVariant::Text, .compact = true};
    float bx = card.x + cardW - 24.f - pillWidth(ui_, ok);
    pillButton(ui_, "pwdlg/ok", bx, y, ok);
    bx -= 8.f + pillWidth(ui_, cancel);
    pillButton(ui_, "pwdlg/cancel", bx, y, cancel);
}

// A question before something that can't be undone
void App::confirmDialog() {
    const auto &P = ui_.pal();
    const float winW = float(wl_.width), winH = float(wl_.height);
    const Box scrim{0.f, 0.f, winW, winH};
    fill(ui_, scrim, 0.f, fade(P.scrim, 0.35f));
    ui_.hit("confirm/scrim", scrim, 0, kClick);
    const float cardW = std::min(440.f, winW - 48.f), innerW = cardW - 48.f;
    const auto lines = wrapAnywhere(ui_, confirm_.message, type::bodyMedium, innerW, 4);
    const float cardH = 24.f + 26.f + 14.f + float(lines.size()) * 22.f + 22.f + 32.f + 24.f;
    const Box card{std::round((winW - cardW) / 2.f), std::round((winH - cardH) / 2.f), cardW, cardH};
    fx::glow(ui_, SkRRect::MakeRectXY(card.sk(), 16.f, 16.f), Rgba{0.f, 0.f, 0.f, 0.35f}, 24.f);
    fill(ui_, card, 16.f, P.surfaceContainerHigh);
    stroke(ui_, card, 16.f, 1.f, fade(P.outlineVariant, 0.45f));
    ui_.hit("confirm/card", card, 0, kClick | kNoHover);
    float y = card.y + 24.f;
    text(ui_, kit::elided(ui_, confirm_.title, type::titleLarge, innerW), card.x + 24.f, midBaseline(ui_, type::titleLarge, y, 26.f), type::titleLarge, P.colorOnSurface);
    y += 26.f + 14.f;
    for (const auto &l : lines) {
        text(ui_, l, card.x + 24.f, midBaseline(ui_, type::bodyMedium, y, 22.f), type::bodyMedium, P.colorOnSurfaceVariant);
        y += 22.f;
    }
    y += 22.f;
    PillSpec yes{.text = confirm_.yes, .variant = PillVariant::Filled, .destructive = true, .compact = true};
    PillSpec no{.text = "Cancel", .variant = PillVariant::Text, .compact = true};
    float bx = card.x + cardW - 24.f - pillWidth(ui_, yes);
    pillButton(ui_, "confirm/yes", bx, y, yes);
    bx -= 8.f + pillWidth(ui_, no);
    pillButton(ui_, "confirm/no", bx, y, no);
}

// An error that needs an answer now: modal, one button
void App::errorDialog() {
    const auto &P = ui_.pal();
    const float winW = float(wl_.width), winH = float(wl_.height);
    const Box scrim{0.f, 0.f, winW, winH};
    fill(ui_, scrim, 0.f, fade(P.scrim, 0.35f));
    ui_.hit("errdlg/scrim", scrim, 0, kClick);
    const float cardW = std::min(420.f, winW - 48.f), innerW = cardW - 48.f;
    // the message wraps on its own newlines; long lines are elided
    std::vector<std::string> lines;
    for (size_t p = 0; p <= errMsg_.size();) {
        size_t q = errMsg_.find('\n', p);
        if (q == std::string::npos) q = errMsg_.size();
        lines.push_back(errMsg_.substr(p, q - p));
        p = q + 1;
    }
    const float cardH = 24.f + 26.f + 14.f + float(lines.size()) * 22.f + 20.f + 36.f + 24.f;
    const Box card{std::round((winW - cardW) / 2.f), std::round((winH - cardH) / 2.f), cardW, cardH};
    fx::glow(ui_, SkRRect::MakeRectXY(card.sk(), 16.f, 16.f), Rgba{0.f, 0.f, 0.f, 0.35f}, 24.f);
    fill(ui_, card, 16.f, P.surfaceContainerHigh);
    stroke(ui_, card, 16.f, 1.f, fade(P.outlineVariant, 0.45f));
    ui_.hit("errdlg/card", card, 0, kClick | kNoHover);
    float y = card.y + 24.f;
    text(ui_, kit::elided(ui_, errTitle_, type::titleLarge, innerW), card.x + 24.f, midBaseline(ui_, type::titleLarge, y, 26.f), type::titleLarge, P.colorOnSurface);
    y += 26.f + 14.f;
    for (const auto &l : lines) {
        text(ui_, kit::elided(ui_, l, type::bodyMedium, innerW), card.x + 24.f, midBaseline(ui_, type::bodyMedium, y, 22.f), type::bodyMedium, P.colorOnSurfaceVariant);
        y += 22.f;
    }
    y += 20.f;
    PillSpec ok{.text = "OK", .variant = PillVariant::Filled, .compact = true};
    pillButton(ui_, "errdlg/ok", card.x + cardW - 24.f - pillWidth(ui_, ok), y, ok);
}

void App::settingsView() {
    const auto &P = ui_.pal();
    const float left = contentLeft_;
    const float totalW = std::max(1.f, float(wl_.width) - left);
    const float totalH = std::max(0.f, float(wl_.height) - kTitlebarH);
    const float viewTop = kTitlebarH;

    // Background
    fill(ui_, {left, viewTop, totalW, totalH}, 0, P.surface);

    auto pages = registry_.allSettingsPages();

    // Left navigation rail for settings pages
    const float navW = std::min(220.f, totalW * 0.35f);
    const float pad = 12.f;
    float navY = viewTop + 16.f;

    if (!pages.empty()) {
        for (const auto &[plugin, sp] : pages) {
            const bool isSel = (activeSettingsPage_ == sp.id);
            const Box rowBox{left + pad, navY, navW - pad * 2.f, 36.f};
            listRow(ui_, "settings/tab/" + sp.id, rowBox, {
                .icon = sp.icon,
                .text = sp.title,
                .selected = isSel,
                .zoomHover = true,
                .radius = radiusSm,
                .leftPadding = 12.f
            });
            navY += 40.f;
        }

        // Divider between settings nav and content
        fill(ui_, {left + navW, viewTop + 12.f, 1.f, totalH - 24.f}, 0, fade(P.outlineVariant, 0.4f));

        // Right content area
        const float contentX = left + navW + 1.f;
        const float contentW = totalW - navW - 1.f;
        const Box contentBox{contentX, viewTop, contentW, totalH};

        if (auto *plugin = registry_.findPluginForPage(activeSettingsPage_)) {
            plugin->renderSettingsPage(ui_, activeSettingsPage_, contentBox, settingsScroll_);
        }
    } else {
        const std::string msg = "No plugin settings available";
        const float base = midBaseline(ui_, type::titleMedium, viewTop + totalH / 2.f - 10.f, 20.f);
        text(ui_, msg, left + 40.f, base, type::titleMedium, fade(P.colorOnSurface, 0.6f));
    }

    // Version footer at bottom of settings rail
#ifndef FILES_NEO_VERSION
#define FILES_NEO_VERSION "dev"
#endif
    {
        const auto &plugins = registry_.plugins();
        const float lineH = 16.f;
        const float footerH = (1.f + float(plugins.size())) * lineH + 16.f;
        float fy = viewTop + totalH - footerH;
        if (fy > navY + 8.f) {
            fill(ui_, {left + pad, fy - 8.f, navW - pad * 2.f, 1.f}, 0, fade(P.outlineVariant, 0.35f));
            label(ui_, std::string("Files ") + FILES_NEO_VERSION,
                  {left + pad + 4.f, fy, navW - pad * 2.f - 8.f, lineH},
                  type::labelSmall, fade(P.colorOnSurfaceVariant, 0.85f));
            fy += lineH;
            for (const auto &p : plugins) {
                label(ui_, p->displayName() + " v" + p->version(),
                      {left + pad + 4.f, fy, navW - pad * 2.f - 8.f, lineH},
                      type::labelSmall, fade(P.colorOnSurfaceVariant, 0.65f));
                fy += lineH;
            }
        }
    }
}

// ── The picker bar (PickerBar.qml): what will be returned (the chosen items as chips, or the
// name to save as), then the type filter, the app's own choices, Cancel and the accept label ──
void App::pickerBar(float left, float y, float w) {
    const auto &P = ui_.pal();
    const float right = left + w - 4.f - 16.f;  // totalW runs 4 px past the edge
    float x = left + 16.f;
    ui_.hit("picker/bar", {left, y, w, kPickerBarH}, 0, kNoHover);

    // ── Row 1: what accepting returns ──
    const float r1 = y + 14.f;
    const bool saving = pick_->saving(), folderPick = pick_->folderPick();
    const std::string what = saving        ? stillwater::i18n::tr("files.picker.name", "Name")
                             : folderPick ? stillwater::i18n::tr("files.picker.folder", "Folder")
                             : pick_->multiple ? stillwater::i18n::tr("files.picker.files", "Files")
                                               : stillwater::i18n::tr("files.picker.file", "File");
    text(ui_, what, x, midBaseline(ui_, type::labelLarge, r1, 40.f), type::labelLarge, P.colorOnSurfaceVariant);
    x += 64.f;
    const auto chosen = pickChosen();
    if (saving) {
        textField(ui_, "picker/name", {x, r1, std::max(80.f, right - x), 40.f}, pickName_,
                  {.placeholder = stillwater::i18n::tr("files.picker.file_name", "File name"), .focused = focus_ == 6, .error = !pickName_.text.empty() && !pickCanAccept()});
    } else if (chosen.empty()) {
        const std::string hint = folderPick    ? stillwater::i18n::tr("files.picker.hint_folder", "Open a folder to choose it")
                                 : pick_->multiple ? stillwater::i18n::tr("files.picker.hint_files", "Select one or more files")
                                                   : stillwater::i18n::tr("files.picker.hint_file", "Select a file");
        text(ui_, hint, x, midBaseline(ui_, type::bodyMedium, r1, 40.f), type::bodyMedium, P.colorOnSurfaceVariant);
    } else {
        const std::string count = chosen.size() > 1 ? stillwater::i18n::trn("files.picker.selected", "{n} selected", "{n} selected", int64_t(chosen.size())) : "";
        const float countW = count.empty() ? 0.f : textWidth(ui_, count, type::bodySmall) + 12.f;
        const float limit = right - countW;
        size_t shown = 0;
        const auto &curItems = fsModel_.items();
        for (const auto &p : chosen) {
            const std::string name = p == FsModel::getHomeDir() ? "Home" : p == "/" ? "/" : std::filesystem::path(p).filename().string();
            const std::string label = kit::elided(ui_, name, type::labelLarge, 240.f);
            const float cw = 20.f + 22.f + textWidth(ui_, label, type::labelLarge);
            // Room for this chip and, if more follow, a "+N" one
            if (x + cw > limit - (shown + 1 < chosen.size() ? 56.f : 0.f)) break;
            const Box chip{x, r1 + 4.f, cw, 32.f};
            fill(ui_, chip, 16.f, P.secondaryContainer);
            bool isDir = folderPick;
            if (!isDir) {
                bool known = false;
                for (const auto &it : curItems) {
                    if (it.path == p) { isDir = it.isDir; known = true; break; }
                }
                if (!known && !files::fsguard::slowReads(p)) isDir = files::fsguard::isDir(p, 200);
            }
            glyph(ui_, isDir ? "folder" : "description", chip.x + 19.f, chip.cy(), 16, P.colorOnSecondaryContainer);
            text(ui_, label, chip.x + 32.f, midBaseline(ui_, type::labelLarge, chip.y, 32.f), type::labelLarge, P.colorOnSecondaryContainer);
            x += cw + 6.f;
            ++shown;
        }
        if (shown < chosen.size()) {
            const std::string more = "+" + std::to_string(chosen.size() - shown);
            const float mw = textWidth(ui_, more, type::labelLarge) + 20.f;
            const Box chip{x, r1 + 4.f, mw, 32.f};
            fill(ui_, chip, 16.f, P.surfaceContainerHighest);
            text(ui_, more, chip.x + 10.f, midBaseline(ui_, type::labelLarge, chip.y, 32.f), type::labelLarge, P.colorOnSurfaceVariant);
        }
        if (!count.empty())
            text(ui_, count, right - countW + 12.f, midBaseline(ui_, type::bodySmall, r1, 40.f), type::bodySmall, P.colorOnSurfaceVariant);
    }

    // ── Row 2: type, choices, buttons ──
    const float r2 = y + 66.f;
    PillSpec ok{.text = pick_->acceptLabel.empty() ? (saving ? "Save" : "Open") : pick_->acceptLabel,
                .variant = PillVariant::Filled, .compact = true, .zoomHover = true, .enabled = pickCanAccept()};
    PillSpec cancel{.text = "Cancel", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
    float bx = right - pillWidth(ui_, ok);
    pillButton(ui_, "picker/accept", bx, r2, ok);
    bx -= 8.f + pillWidth(ui_, cancel);
    pillButton(ui_, "picker/cancel", bx, r2, cancel);
    const float limit = bx - 12.f;
    x = left + 16.f;
    auto fits = [&](const PillSpec &s) { return x + pillWidth(ui_, s) <= limit; };
    if (!pick_->filters.empty() && !folderPick) {
        const int fi = std::clamp(pickFilter_, 0, int(pick_->filters.size()) - 1);
        const std::string name = pick_->filters[size_t(fi)].name.empty() ? "Files" : pick_->filters[size_t(fi)].name;
        PillSpec f{.text = kit::elided(ui_, name, type::labelLarge, 220.f) + "  ▾", .icon = "filter_list",
                   .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
        if (fits(f)) x += pillButton(ui_, "picker/filter", x, r2, f) + 8.f;
    }
    for (size_t i = 0; i < pick_->choices.size(); ++i) {
        const auto &c = pick_->choices[i];
        const std::string value = pickChoices_.count(c.id) ? pickChoices_.at(c.id) : c.value;
        PillSpec spec{.compact = true, .zoomHover = true};
        if (c.options.empty()) {
            const bool on = value == "true";
            spec.text = c.label;
            spec.icon = on ? "check_box" : "check_box_outline_blank";
            spec.variant = on ? PillVariant::Tonal : PillVariant::Outlined;
        } else {
            std::string opt = value;
            for (const auto &o : c.options)
                if (o.id == value) opt = o.label;
            spec.text = (c.label.empty() ? "" : c.label + ": ") + opt + "  ▾";
            spec.variant = PillVariant::Outlined;
        }
        if (!fits(spec)) break;
        x += pillButton(ui_, "picker/choice/" + std::to_string(i), x, r2, spec) + 8.f;
    }
}

}  // namespace files
