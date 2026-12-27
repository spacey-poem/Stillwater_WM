#include "shell_ui/bar/dock_menu.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/state_glyph.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkSamplingOptions.h"

#include <algorithm>
#include <cctype>

namespace stillwater::ui {

using namespace kit;

namespace {
// DockMenu.qml's measures (logical px).
constexpr float kPad = 16, kFoot = 52, kTileH = 52, kMaxH = 560;

// Text.ElideMiddle.
std::string elideMiddle(Ui &ui, const std::string &s, Font f, float maxW) {
    if (textWidth(ui, s, f) <= maxW) return s;
    std::vector<std::string> cps;
    for (size_t i = 0; i < s.size();) {
        size_t n = 1;
        while (i + n < s.size() && (static_cast<unsigned char>(s[i + n]) & 0xC0) == 0x80) ++n;
        cps.push_back(s.substr(i, n));
        i += n;
    }
    for (size_t keep = cps.size(); keep > 1; --keep) {
        const size_t head = (keep + 1) / 2, tail = keep - head;
        std::string t;
        for (size_t i = 0; i < head; ++i) t += cps[i];
        t += "…";
        for (size_t i = cps.size() - tail; i < cps.size(); ++i) t += cps[i];
        if (textWidth(ui, t, f) <= maxW) return t;
    }
    return "…";
}
bool containsNoCase(std::string hay, std::string needle) {
    for (char &c : hay) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (char &c : needle) c = char(std::tolower(static_cast<unsigned char>(c)));
    return hay.find(needle) != std::string::npos;
}
bool offersNewWindow(const svc::AppEntry *app) {
    if (!app) return false;
    for (const svc::AppAction &a : app->actions)
        if (containsNoCase(a.name, "new window")) return true;
    return false;
}
// The not-responding banner (DockMenu.qml's errorContainer box): its body text's lines.
std::vector<std::string> bannerBody(Ui &ui, const std::string &name, float w) {
    return wrap(ui, (name.empty() ? std::string("The app") : name) + " isn't answering. Closing it normally may not work.", Font{12, 400},
                w - 24, 4);
}
float bannerHeight(Ui &ui, const std::string &name, float w) {
    const float head = std::max(20 * 1.2f, lineHeight(ui, Font{14, 600}));
    return 12 + head + 4 + float(bannerBody(ui, name, w).size()) * lineHeight(ui, Font{12, 400}) + 4 + 6 + 32 + 12;
}
// The launcher holds nine: with every place taken the switch says so and does nothing.
std::string startSub(const DockMenu::Info &d) { return !d.started && d.startFull ? "Start is full" : ""; }
constexpr const char *kCaptureText = "Hide from screen capture", *kCaptureSub = "Screenshots and sharing";
ListRowSpec switchSpec(const char *icon, const std::string &text, const std::string &sup, float leftPad) {
    ListRowSpec r;
    r.icon = icon, r.text = text, r.supportingText = sup;
    r.zoomHover = true;
    r.leftPadding = leftPad;
    r.trailingWidth = kSwitchW;
    return r;
}
}  // namespace

void notRespondingBadge(Ui &ui, float cx, float cy, float r, Rgba ground, float opacity) {
    if (opacity <= 0.002f) return;
    // Red in both themes: the palette's dark-theme error is a pale pink.
    const Rgba red{0.851f, 0.188f, 0.145f, 1}, white{1, 1, 1, 1};
    const float ring = r >= 7 ? 2.f : 1.5f;
    circle(ui, cx, cy, r + ring, fade(ground, opacity));
    circle(ui, cx, cy, r, fade(red, opacity));
    glyph(ui, "priority_high", cx, cy, std::round(r * 1.4f), fade(white, opacity), 1, 700);
}

void DockMenu::setTarget(const std::string &kind, const std::string &id) {
    if (kind == kind_ && id == id_) return;
    kind_ = kind, id_ = id;
    confirming_ = false;
    waited_ = false;
    scroll_ = 0;
}

bool DockMenu::escape() {
    if (!confirming_) return false;
    confirming_ = false;
    return true;
}

DockMenu::Info DockMenu::info(const DockMenuConfig &cfg) const {
    Info d;
    const auto &cat = cfg.catalog;
    d.home = kind_ == "home";
    if (kind_ == "window")
        for (const DockWindow &w : cfg.windows)
            if (std::to_string(w.id) == id_) d.win = &w;
    if (cat) {
        const std::string id = kind_ == "pin" ? id_ : (d.win ? d.win->appId : std::string());
        d.app = cat->findLoose(id);
        if (d.app) {
            d.pinned = std::find(cat->dock.begin(), cat->dock.end(), d.app->id) != cat->dock.end();
            d.placement = cat->placement(d.app->id);
            d.started = std::find(cat->quick.begin(), cat->quick.end(), d.app->id) != cat->quick.end();
            d.startFull = std::find(cat->quick.begin(), cat->quick.end(), std::string()) == cat->quick.end();
        }
    }
    d.gone = d.home ? false
             : kind_ == "window" ? d.win == nullptr
             : kind_ == "pin"    ? (cat && std::find(cat->dock.begin(), cat->dock.end(), id_) == cat->dock.end())
                                 : kind_.empty();
    d.name = d.home ? "Desktop" : d.app ? d.app->name : d.win ? (!d.win->title.empty() ? d.win->title : !d.win->appId.empty() ? d.win->appId : "Window") : "";
    const std::string where = d.home ? "Workspace 0"
                              : !d.win ? "Pinned · not running"
                              : d.win->minimized ? "Minimized"
                                                 : "Workspace " + std::to_string(d.win->workspace) + (d.win->maximized ? " · maximized" : "");
    const std::string title = d.win && !d.win->title.empty() && d.win->title != d.name ? d.win->title : "";
    d.subtitle = title.empty() ? where : title + " · " + where;
    d.iconKey = d.app ? d.app->key() : d.win && !d.win->appId.empty() ? d.win->appId : "application-x-executable";
    if (d.win && !d.win->hung) waited_ = false;  // answered: a later hang shows again
    d.hung = d.win && d.win->hung && !waited_;
    if (d.win && cfg.browserTabs && cfg.browserTabs->isBrowser(d.win->appId, d.app)) {
        d.isBrowser = true;
        d.tabs = cfg.browserTabs->tabsForWindow(d.win->title, d.win->focused);
    }
    return d;
}

void DockMenu::drawHeader(Ui &ui, const Info &d, Box b, const sk_sp<SkImage> &icon, bool glass, bool desktopGlyph) const {
    const Palette &P = ui.pal();
    const Box ib{b.x + 16, b.y + (b.h - 40) / 2, 40, 40};
    if (d.home && desktopGlyph) {
        drawStateGlyph(ui, "menu:home", ib.inset(3), {StateGlyph::Desktop, 0, "", false, 0}, P.surfaceContainerHigh);
    } else if (d.home) {
        fill(ui, ib, ui.shapeRadius(40), P.secondaryContainer);
        glyph(ui, "home", ib.cx(), ib.cy(), 25, P.colorOnSecondaryContainer, 1, 500);
    } else if (icon) {
        ui.canvas()->drawImageRect(icon, ib.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
    } else {
        fill(ui, ib.inset(6), 8, fade(P.colorOnSurfaceVariant, 0.18f));
        ui.wake();
    }
    const Font nameF{15, 500}, subF{12, 400};
    const float tx = ib.right() + 12, tw = b.w - 32 - 52;
    const float l1 = lineHeight(ui, nameF), l2 = lineHeight(ui, subF), ty = b.y + (b.h - (l1 + 1 + l2)) / 2;
    label(ui, d.name, {tx, ty, tw, l1}, nameF, P.colorOnSurface);
    text(ui, elideMiddle(ui, d.subtitle, subF, tw), tx, midBaseline(ui, subF, ty + l1 + 1, l2), subF, glass ? P.colorOnSurface : P.colorOnSurfaceVariant);
}

float DockMenu::wantedHeight(Ui &ui, const Info &d, float width) const {
    const float w = width - 2 * kPad;
    float y = kPad;
    if (d.win) y += kTileH + 8;
    if (d.hung) y += bannerHeight(ui, d.name, width - 2 * kPad) + 6;
    if (d.app && !d.app->actions.empty() && !d.hung) {
        float px = 0, py = 0;
        for (const svc::AppAction &a : d.app->actions) {
            PillSpec p;
            p.variant = PillVariant::Outlined, p.icon = "subdirectory_arrow_right", p.text = a.name;
            const float pw = pillWidth(ui, p);
            if (px > 0 && px + pw > w) px = 0, py += 32 + 6;
            px += pw + 6;
        }
        y += py + 32 + 8;
    }
    if (d.isBrowser && !d.tabs.empty() && d.win && !d.hung) {
        y += 4 + 1 + 6;
        y += lineHeight(ui, Font{11, 600}) + 4;
        ListRowSpec tr;
        tr.icon = "add", tr.text = "New tab";
        y += listRowHeight(tr);
        tr.icon = "tab";
        for (size_t i = 0; i < d.tabs.size(); ++i) y += listRowHeight(tr);
    }
    if (d.home) y += listRowHeight(switchSpec("widgets", "Show widgets", "Clock, now playing, events and the shelf", space3));
    if (!d.win && !d.home) {
        ListRowSpec r;
        r.icon = "open_in_new", r.text = "Open";
        y += listRowHeight(r);
    }
    if (d.app) {
        y += 9;
        y += listRowHeight(switchSpec("bookmark", "Pin to start", startSub(d), space3));
        y += listRowHeight(switchSpec("keep", "Pin to bar", "", space3));
        if (d.pinned) y += listRowHeight(switchSpec("add_to_queue", "Always use a new workspace", "Even when this workspace has room", space3));
        if (d.pinned && !d.placement.empty()) y += listRowHeight(switchSpec("visibility_off", "Open off screen", "You stay here; its icon blinks", space3 + 32));
    }
    if (d.win && d.win->capture) {
        if (!d.app) y += 9;
        y += listRowHeight(switchSpec("screen_share", kCaptureText, kCaptureSub, space3));
    }
    y += kPad;
    return std::min(kMaxH, y + (d.home ? 0.f : kFoot));
}

void DockMenu::drawPane(Ui &ui, const Info &d, const DockMenuConfig &cfg, Box pane) {
    const Palette &P = ui.pal();
    if (confirming_) {
        // Force stop's question, in the pane's own bounds.
        const float cw = pane.w - 40, cx = pane.cx();
        const Font titleF{17, 500}, bodyF{13, 400}, escF{11, 400};
        const auto title = wrap(ui, "Force stop " + d.name + "?", titleF, cw, 3);
        const auto body = wrap(ui, "This ends the app at once, with every window it has open. Unsaved changes are lost.", bodyF, cw, 4);
        const float tl = lineHeight(ui, titleF), bl = lineHeight(ui, bodyF), el = lineHeight(ui, escF);
        const float total = 56 + 10 + float(title.size()) * tl + 10 + float(body.size()) * bl + 10 + 6 + 32 + 10 + el;
        float y = pane.y + (pane.h - total) / 2;
        fill(ui, {cx - 28, y, 56, 56}, 28, P.errorContainer);
        glyph(ui, "dangerous", cx, y + 28, 30, P.colorOnErrorContainer, 1);
        y += 56 + 10;
        for (const std::string &l : title) {
            label(ui, l, {pane.x + 20, y, cw, tl}, titleF, P.colorOnSurface, Align::Center);
            y += tl;
        }
        y += 10;
        for (const std::string &l : body) {
            label(ui, l, {pane.x + 20, y, cw, bl}, bodyF, P.colorOnSurfaceVariant, Align::Center);
            y += bl;
        }
        y += 10 + 6;
        PillSpec cancel, stop;
        cancel.variant = PillVariant::Text, cancel.text = "Cancel";
        stop.variant = PillVariant::Filled, stop.destructive = true, stop.text = "Force stop";
        const float cwid = pillWidth(ui, cancel), swid = pillWidth(ui, stop), rx = cx - (cwid + 8 + swid) / 2;
        pillButton(ui, "dk:cancel", rx, y, cancel);
        pillButton(ui, "dk:stop", rx + cwid + 8, y, stop);
        y += 32 + 10;
        label(ui, "Esc also cancels", {pane.x + 20, y, cw, el}, escF, P.colorOnSurfaceVariant, Align::Center);
        return;
    }
    const float footH = d.home ? 0.f : kFoot, viewH = pane.h - footH;
    const float x = pane.x + kPad, w = pane.w - 2 * kPad;
    const auto &cat = cfg.catalog;
    scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, contentH_ - viewH));
    {
        Ui::Scope flick(ui, {pane.x, pane.y, pane.w, viewH}, 0, -scroll_);
        float y = pane.y + kPad;
        // A window's actions: one row of tiles.
        if (d.win) {
            struct Tile {
                std::string id, icon, text;
                bool enabled;
            };
            std::vector<Tile> tiles;
            tiles.push_back({"dk:min", d.win->minimized ? "expand_content" : "minimize", d.win->minimized ? "Restore" : "Minimize", true});
            tiles.push_back({"dk:max", d.win->maximized ? "filter_none" : "crop_square", d.win->maximized ? "Unmaximize" : "Maximize", !d.win->minimized});
            if (d.app && !offersNewWindow(d.app)) tiles.push_back({"dk:new", "open_in_new", "New", true});
            if (d.win->container) tiles.push_back({"dk:float", d.win->container == 2 ? "pip_exit" : "picture_in_picture_alt", d.win->container == 2 ? "Unfloat" : "Float", true});
            tiles.push_back({"dk:close", "close", d.hung ? "Ask to close" : "Close", true});
            const float tw = (w - 6 * float(tiles.size() - 1)) / float(tiles.size());
            const float r = ui.shapeRadius(kTileH);
            for (size_t i = 0; i < tiles.size(); ++i) {
                const Tile &t = tiles[i];
                const Box b{x + float(i) * (tw + 6), y, tw, kTileH};
                const float o = t.enabled ? 1.f : 0.45f;
                fill(ui, b, r, fade(P.windowBar, o));
                Layer layer;
                layer.zoomHover = true;
                layer.enabled = t.enabled;
                stateLayer(ui, t.id, b, r, P.colorOnSurface, layer);
                const Font f{11, 500};
                const float ih = 19 * 1.2f, lh = lineHeight(ui, f), colTop = b.cy() - (ih + 3 + lh) / 2;
                glyph(ui, t.icon, b.cx(), colTop + ih / 2, 19, fade(P.colorOnSurface, o));
                label(ui, t.text, {b.x + 2, colTop + ih + 3, b.w - 4, lh}, f, fade(P.colorOnSurfaceVariant, o), Align::Center);
            }
            y += kTileH + 8;
        }
        // Not responding: what the compositor's ping says, and what to do about it.
        if (d.hung) {
            const float bh = bannerHeight(ui, d.name, w);
            fill(ui, {x, y, w, bh}, 12, P.errorContainer);
            const Font headF{14, 600}, bodyF{12, 400};
            const float head = std::max(20 * 1.2f, lineHeight(ui, headF));
            float by = y + 12;
            glyph(ui, "warning", x + 12 + 10, by + head / 2, 20, P.colorOnErrorContainer, 1);
            label(ui, "Not responding", {x + 12 + 20 + 8, by, w - 24 - 28, head}, headF, P.colorOnErrorContainer);
            by += head + 4;
            const float bl = lineHeight(ui, bodyF);
            for (const std::string &l : bannerBody(ui, d.name, w)) {
                label(ui, l, {x + 12, by, w - 24, bl}, bodyF, P.colorOnErrorContainer);
                by += bl;
            }
            by += 4 + 6;
            PillSpec wait, stop;
            wait.variant = PillVariant::Text, wait.text = "Keep waiting";
            stop.variant = PillVariant::Filled, stop.destructive = true, stop.text = "Force stop";
            const float sw = pillWidth(ui, stop), ww = pillWidth(ui, wait), right = x + w - 12;
            pillButton(ui, "dk:force", right - sw, by, stop);
            pillButton(ui, "dk:wait", right - sw - 8 - ww, by, wait);
            y += bh + 6;
        }
        // The app's own actions (New tab, New window...): pills that wrap.
        if (d.app && !d.app->actions.empty() && !d.hung) {
            float px = x, py = y;
            for (size_t i = 0; i < d.app->actions.size(); ++i) {
                PillSpec p;
                p.variant = PillVariant::Outlined;
                p.icon = "subdirectory_arrow_right";
                p.text = d.app->actions[i].name;
                const float pw = pillWidth(ui, p);
                if (px > x && px + pw > x + w) px = x, py += 32 + 6;
                pillButton(ui, "dk:act:" + std::to_string(i), px, py, p);
                px += pw + 6;
            }
            y = py + 32 + 8;
        }
        // Browser tabs (Chrome / Chromium): list of tabs for this window.
        if (d.isBrowser && !d.tabs.empty() && d.win && !d.hung) {
            fill(ui, {x + 10, y + 4, w - 20, 1}, 0, fade(P.colorOnSurface, 0.12f));
            y += 4 + 1 + 6;
            const Font secF{11, 600};
            const float slh = lineHeight(ui, secF);
            label(ui, "Open Tabs (" + std::to_string(d.tabs.size()) + ")", {x + 16, y, w - 32, slh}, secF, fade(P.colorOnSurfaceVariant, 0.75f));
            y += slh + 4;
            ListRowSpec nr;
            nr.icon = "add", nr.text = "New tab", nr.zoomHover = true;
            listRow(ui, "dk:newtab", {x, y, w, listRowHeight(nr)}, nr);
            y += listRowHeight(nr);
            for (size_t i = 0; i < d.tabs.size(); ++i) {
                const auto &t = d.tabs[i];
                ListRowSpec tr;
                tr.icon = "tab";
                tr.text = t.title.empty() ? t.url : t.title;
                tr.checked = t.active;
                tr.zoomHover = true;
                const std::string tid = "dk:tab:" + std::to_string(t.id) + ":" + std::to_string(t.windowId);
                listRow(ui, tid, {x, y, w, listRowHeight(tr)}, tr);
                y += listRowHeight(tr);
            }
        }
        // A switch row: the whole row toggles.
        auto switchRow = [&](const std::string &id, const char *icon, const std::string &text, const std::string &sup, bool on, float leftPad) {
            const ListRowSpec r = switchSpec(icon, text, sup, leftPad);
            const Box b{x, y, w, listRowHeight(r)};
            const Box slot = listRow(ui, id, b, r);
            toggleSwitch(ui, id + "/sw", slot.x, slot.cy() - kSwitchH / 2, on, true, false);
            y += b.h;
        };
        if (d.home) switchRow("dk:widgets", "widgets", "Show widgets", "Clock, now playing, events and the shelf", !cat || cat->showWidgets, space3);
        // A pin that isn't running: Open, by its placement.
        if (!d.win && !d.home) {
            ListRowSpec r;
            r.icon = "open_in_new", r.text = "Open", r.zoomHover = true;
            r.trailingText = d.placement == "offscreen" ? "Off screen" : d.placement == "new" ? "New workspace" : "";
            listRow(ui, "dk:open", {x, y, w, listRowHeight(r)}, r);
            y += listRowHeight(r);
        }
        if (d.app) {
            // The separator: 10 in from each side, 4 above and below.
            fill(ui, {x + 10, y + 4, w - 20, 1}, 0, fade(P.colorOnSurface, 0.12f));
            y += 4 + 1 + 4;
            switchRow("dk:start", "bookmark", "Pin to start", startSub(d), d.started, space3);
            switchRow("dk:pinned", "keep", "Pin to bar", "", d.pinned, space3);
            if (d.pinned) switchRow("dk:place", "add_to_queue", "Always use a new workspace", "Even when this workspace has room", !d.placement.empty(), space3);
            if (d.pinned && !d.placement.empty())
                switchRow("dk:off", "visibility_off", "Open off screen", "You stay here; its icon blinks", d.placement == "offscreen", space3 + 32);
        }
        // This window only, until it closes (not the app's, so not under its pin).
        if (d.win && d.win->capture) {
            if (!d.app) {
                fill(ui, {x + 10, y + 4, w - 20, 1}, 0, fade(P.colorOnSurface, 0.12f));
                y += 4 + 1 + 4;
            }
            switchRow("dk:capture", "screen_share", kCaptureText, kCaptureSub, d.win->capture == 2, space3);
        }
        contentH_ = y - pane.y + kPad;
    }
    if (contentH_ > viewH) {  // the scroll bar (as needed)
        const float bh = std::max(24.f, viewH * viewH / contentH_), by = pane.y + (viewH - bh) * (scroll_ / (contentH_ - viewH));
        fill(ui, {pane.right() - 6, by, 3, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f));
    }
    // Details and Force stop, along the bottom.
    if (!d.home) {
        const float fy = pane.y + viewH;
        fill(ui, {pane.x, fy, pane.w, 1}, 0, alpha(P.outlineVariant, 0.7f));
        if (d.app) {
            PillSpec p;
            p.variant = PillVariant::Text, p.icon = "info", p.text = "Details";
            pillButton(ui, "dk:details", pane.x + 8, fy + (kFoot - 32) / 2, p);
        }
        if (d.win && !d.hung) {  // hung: the banner has it
            PillSpec p;
            p.variant = PillVariant::Text, p.destructive = true, p.icon = "dangerous", p.text = "Force stop";
            pillButton(ui, "dk:force", pane.right() - 8 - pillWidth(ui, p), fy + (kFoot - 32) / 2, p);
        }
    }
}

DockMenu::Click DockMenu::click(const Event &e, const Info &d, const DockMenuConfig &cfg, const std::function<void(const ShellAction &)> &send) {
    if (!e.under("dk:")) return Click::NotMine;
    const std::string wid = d.win ? std::to_string(d.win->id) : std::string();
    auto dock = [&](const std::string &verb, const std::string &arg) {
        if (send) send({"dock", verb, arg});
        return Click::Done;
    };
    std::string rest;
    if (e.is("dk:min") && d.win) return dock(d.win->minimized ? "restore" : "minimize", wid);
    if (e.is("dk:max") && d.win && !d.win->minimized) return dock("maximize", wid);
    if (e.is("dk:new") && d.app) return dock("new", d.app->id);
    if (e.is("dk:float") && d.win && d.win->container) return dock("float", wid);
    if (e.is("dk:close") && d.win) return dock("close", wid);
    if (e.is("dk:newtab") && d.win) {
        int winId = d.tabs.empty() ? 0 : d.tabs.front().windowId;
        return dock("new_tab", std::to_string(winId) + " " + wid);
    }
    if (e.under("dk:tab:", &rest) && d.win) {
        auto colon = rest.find(':');
        std::string tabId = (colon != std::string::npos) ? rest.substr(0, colon) : rest;
        std::string winId = (colon != std::string::npos) ? rest.substr(colon + 1) : "0";
        return dock("activate_tab", tabId + " " + winId + " " + wid);
    }
    if (e.under("dk:act:", &rest) && d.app) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i < d.app->actions.size() && send) send({"action", d.app->id, d.app->actions[i].id});
        return Click::Done;
    }
    if (e.is("dk:widgets")) return dock("widgets", !cfg.catalog || cfg.catalog->showWidgets ? "off" : "on");
    if (e.is("dk:open")) return dock("launchpin", id_);
    if (e.is("dk:start") && d.app) {
        if (!d.started && d.startFull) return Click::Stay;
        if (send) send({"quick", d.app->id, d.started ? "remove" : "add"});
        return Click::Done;
    }
    if (e.is("dk:pinned") && d.app) return dock("pinned", d.app->id + (d.pinned ? " off" : " on"));
    if (e.is("dk:place") && d.app) return dock("placement", d.app->id + (d.placement.empty() ? " new" : " none"));
    if (e.is("dk:off") && d.app) return dock("placement", d.app->id + (d.placement == "offscreen" ? " new" : " offscreen"));
    if (e.is("dk:capture") && d.win && d.win->capture) return dock("capturehide", wid + (d.win->capture == 2 ? " off" : " on"));
    if (e.is("dk:details") && d.app) {
        if (send) send({"details", d.app->id, ""});
        return Click::Done;
    }
    if (e.is("dk:wait")) {
        waited_ = true;
        return Click::Stay;
    }
    if (e.is("dk:force")) {
        confirming_ = true;
        return Click::Stay;
    }
    if (e.is("dk:cancel")) {
        confirming_ = false;
        return Click::Stay;
    }
    if (e.is("dk:stop") && d.win) {
        confirming_ = false;
        return dock("forcequit", wid);
    }
    return Click::Stay;
}

}  // namespace stillwater::ui
