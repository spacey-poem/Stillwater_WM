// Automation > App menus: the menu we make for the app in front (libs/services app_menu.*), revealed in the
// top-left corner, and how much of each app is read for it and for the palette's This App.
// Backed by TelemetryService.conf: [TopBar] appMenuCorner, [AppAutomation] <app id>=<mode> (app_automation.hpp).
// Apps are listed by the app id their open windows have: a desktop entry's name is often another one.

#include "app.hpp"
#include "services/app_menu_config.hpp"
#include "services/browser_tabs.hpp"
#include "services/internal_menu.hpp"
#include "util/account.hpp"
#include "util/icons.hpp"

#include <algorithm>
#include <filesystem>
#include <set>

namespace settings {
using namespace kit;
using stillwater::svc::AppAutomationConfig;
using stillwater::svc::AppAutomationMode;

namespace {

constexpr float kPad = 16.f;

const std::vector<Segment> &modeSegments() {
    static const std::vector<Segment> s = {{"auto", "Automatic"}, {"atspi", "Full"}, {"dbusmenu", "Menus only"}, {"off", "Off"}};
    return s;
}

// The segment a mode shows as; preload is only a quicker "menus only".
std::string segmentOf(AppAutomationMode m) {
    return stillwater::svc::appAutomationModeName(m == AppAutomationMode::DbusMenuPreload ? AppAutomationMode::DbusMenu : m);
}

std::string modeNote(AppAutomationMode m, const std::string &appId) {
    switch (m) {
    case AppAutomationMode::AtspiScoped: return "Menus and controls, with its accessibility support turned on";
    case AppAutomationMode::DbusMenu:
    case AppAutomationMode::DbusMenuPreload: return "Only the menus it shares with the desktop";
    case AppAutomationMode::Off: return "Nothing is read";
    case AppAutomationMode::Auto: break;
    }
    return stillwater::svc::BrowserTabs::isBrowser(appId) ? "Menus, tabs and toolbar, never a page's contents"
                                                         : "Menus and controls, if it already shares them";
}

}  // namespace

bool App::appMenusEvent(const Event &e) {
    std::string tail;
    if (!e.under("appmenus/", &tail)) return false;
    if (tail == "corner" || tail == "corner/sw") {
        if (readOnly_) return true;
        appMenuCorner_ = !appMenuCorner_;
        saveDesktopConfig();
        return true;
    }
    if (e.under("appmenus/mode/", &tail)) {  // <app id>/<mode>; an app id may hold a slash, a mode doesn't
        const size_t slash = tail.rfind('/');
        AppAutomationMode mode;
        if (slash == std::string::npos || !stillwater::svc::parseAppAutomationMode(tail.substr(slash + 1), mode)) return true;
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: the app's setting was not saved."});
            return true;
        }
        if (!appAutomation_.save(tail.substr(0, slash), mode)) notify({Notice::Error, "Could not save the app's setting"});
        return true;
    }
    if (e.under("appmenus/reset/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: the custom menu was not removed."});
            return true;
        }
        const std::string id = stillwater::svc::normalizeAppMenuId(tail);
        if (id.empty()) return true;
        const std::string path = stillwater::account::configHome() + "/stillwater/app-menus/" + id + ".json";
        std::error_code ec;
        if (std::filesystem::remove(path, ec)) {
            notify({Notice::Info, "Removed custom menu for " + id});
        } else {
            notify({Notice::Error, "Could not remove custom menu for " + id});
        }
        return true;
    }
    return true;
}

void App::appMenusPage(float x, float &y, float w) {
    loadDesktopConfig();
    if (appAutomation_.iniPath().empty())
        appAutomation_.setIniPath(stillwater::account::configHome() + "/MyShell/TelemetryService.conf");
    appAutomation_.refreshIfNeeded();
    const auto &P = ui_.pal();

    section("app_menus", "App menus", x, y, w);
    const auto intro = wrap(ui_,
                            "One menu for whichever app is in front, made from the menus and buttons the app shares. "
                            "The command palette lists the same entries under This App.",
                            type::bodyMedium, w - 8.f, 3);
    y = lines(ui_, intro, x + 4.f, y + 8.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 12.f;
    {
        const ListRowSpec spec{.icon = "menu", .text = "App menu in the top-left corner",
                               .supportingText = "Rest the pointer in the corner to drop the app's menu",
                               .zoomHover = true, .trailingWidth = kSwitchW, .flags = kClick};
        const float rh = listRowHeight(spec) + 8.f;
        card({x, y, w, rh});
        const Box slot = listRow(ui_, "appmenus/corner", {x + 4.f, y + 4.f, w - 8.f, rh - 8.f}, spec);
        toggleSwitch(ui_, "appmenus/corner/sw", slot.x, slot.cy() - kSwitchH / 2.f, appMenuCorner_, true, false);
        y += rh + 24.f;
    }

    section("app_menu_apps", "Apps", x, y, w);
    const auto note = wrap(ui_,
                           "Apps like VS Code list their menus only once their accessibility support is on. Automatic leaves "
                           "that off, as it costs the app memory and some speed, and the app may switch to its screen reader "
                           "mode. Full turns it on. An app that isn't listed shows up here once it's open.",
                           type::bodyMedium, w - 8.f, 6);
    y = lines(ui_, note, x + 4.f, y + 8.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 12.f;

    // The apps with a window, then those set in the file; each once.
    struct Row {
        std::string id, name, icon;
        bool open = false;
        bool internal = false;
    };
    std::vector<Row> rows;
    std::set<std::string> seen;
    const auto catalog = wsApps_ ? wsApps_->get() : nullptr;
    const auto add = [&](const std::string &appId, bool open) {
        const std::string id = AppAutomationConfig::normalizeAppId(appId);
        if (id.empty() || !seen.insert(id).second) return;
        const auto *entry = catalog ? catalog->findLoose(appId) : nullptr;
        rows.push_back({id, entry ? entry->name : appId, stillwater::iface::iconPathFor(appId), open,
                        stillwater::svc::isInternalMenuApp(appId)});
    };
    for (const auto &win : wsRunningWindows_) add(win.appId, true);
    for (const auto &[id, mode] : appAutomation_.entries())
        if (mode != AppAutomationMode::Auto) add(id, false);
    std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.open != b.open ? a.open : a.name < b.name; });

    if (rows.empty()) {
        card({x, y, w, 64.f});
        listRow(ui_, "appmenus/none", {x + 4.f, y + 4.f, w - 8.f, 56.f},
                {.icon = "web_asset", .text = "No other app is open", .supportingText = "Open one to choose how it's read.", .flags = kNoHover});
        y += 64.f + 16.f;
    } else {
        const float segW = segmentedWidth(ui_, modeSegments(), 10.f);
        const bool stacked = segW > w * 0.56f;  // no room for the name beside it
        float appsH = float(rows.size() - 1);
        for (const Row &r : rows) appsH += r.internal ? 64.f : (stacked ? 108.f : 64.f);
        card({x, y, w, appsH});
        int iconBudget = 8;
        for (size_t i = 0; i < rows.size(); ++i) {
            const Row &r = rows[i];
            if (i) {
                fill(ui_, {x + kPad, y, w - 2.f * kPad, 1.f}, 0, fade(P.outlineVariant, 0.35f));
                y += 1.f;
            }
            const sk_sp<SkImage> img = appIcon(r.icon, iconBudget);
            if (r.internal) {
                listRow(ui_, "appmenus/row/" + r.id, {x + 4.f, y + 4.f, w - 8.f, 56.f},
                        {.icon = img ? "" : "web_asset", .image = img, .text = r.name,
                         .supportingText = "Built-in live context menu (no accessibility scan needed)",
                         .flags = kNoHover});
                y += 64.f;
                continue;
            }
            const float rowH = stacked ? 108.f : 64.f;
            const AppAutomationMode mode = appAutomation_.rawModeFor(r.id);
            listRow(ui_, "appmenus/row/" + r.id, {x + 4.f, y + 4.f, w - 8.f, 56.f},
                    {.icon = img ? "" : "web_asset", .image = img, .text = r.name,
                     .supportingText = modeNote(mode, r.id) + (r.open ? "" : " \u00b7 Not open"),
                     .trailingWidth = stacked ? 0.f : segW + 8.f, .flags = kNoHover});
            segmented(ui_, "appmenus/mode/" + r.id, stacked ? x + kPad : x + w - kPad - segW, stacked ? y + 62.f : y + 14.f,
                      modeSegments(), segmentOf(mode), true, 10.f);
            y += rowH;
        }
        y += 24.f;
    }

    // ── Custom & generated menus (<configHome>/stillwater/app-menus/*.json) ──
    section("app_menu_custom", "Custom menus", x, y, w);
    const auto customNote = wrap(ui_,
                                 "Saved menus for external apps (generated from class templates, shortcut scans, or AI). "
                                 "Internal apps use their own live menu connection and are excluded here.",
                                 type::bodyMedium, w - 8.f, 4);
    y = lines(ui_, customNote, x + 4.f, y + 8.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 12.f;

    struct CustomRow {
        std::string id, name, icon, summary, preview;
    };
    std::vector<CustomRow> custom;
    const std::string dir = stillwater::account::configHome() + "/stillwater/app-menus";
    std::error_code ec;
    if (std::filesystem::is_directory(dir, ec)) {
        for (const auto &ent : std::filesystem::directory_iterator(dir, ec)) {
            if (!ent.is_regular_file() || ent.path().extension() != ".json") continue;
            stillwater::svc::AppMenuConfig cfg;
            if (!stillwater::svc::loadAppMenuConfig(ent.path().string(), cfg)) continue;
            const std::string id = cfg.appId.empty() ? stillwater::svc::normalizeAppMenuId(ent.path().stem().string()) : cfg.appId;
            if (id.empty() || stillwater::svc::isInternalMenuApp(id)) continue;
            const auto *entry = catalog ? catalog->findLoose(id) : nullptr;
            int itemCount = 0;
            std::string preview;
            for (const auto &g : cfg.menus) {
                if (!preview.empty()) preview += " \u00b7 ";
                preview += g.title;
                for (const auto &it : g.items)
                    if (it.kind != stillwater::svc::AppMenuEntryDef::Separator) ++itemCount;
            }
            const std::string origin = !cfg.generatedBy.empty() ? cfg.generatedBy : (cfg.generated ? "generated" : "custom");
            std::string summary = cfg.appClass + " \u00b7 " + origin + " \u00b7 " + std::to_string(cfg.menus.size()) +
                                  " menus, " + std::to_string(itemCount) + " items";
            if (!cfg.shortcuts.empty()) summary += ", " + std::to_string(cfg.shortcuts.size()) + " shortcuts";
            custom.push_back({id, entry ? entry->name : id, stillwater::iface::iconPathFor(id), std::move(summary), std::move(preview)});
        }
    }
    std::sort(custom.begin(), custom.end(), [](const CustomRow &a, const CustomRow &b) { return a.name < b.name; });

    if (custom.empty()) {
        card({x, y, w, 64.f});
        listRow(ui_, "appmenus/custom/none", {x + 4.f, y + 4.f, w - 8.f, 56.f},
                {.icon = "menu_book", .text = "No custom menus saved yet",
                 .supportingText = "Open an external app's menu or choose Generate Menu with AI in This App.", .flags = kNoHover});
        y += 64.f + 16.f;
        return;
    }

    const float rowH = 74.f;
    const PillSpec resetSpec{.text = "Reset", .variant = PillVariant::Outlined, .compact = true};
    const float btnW = pillWidth(ui_, resetSpec);
    card({x, y, w, rowH * float(custom.size()) + float(custom.size() - 1)});
    int customIconBudget = 8;
    for (size_t i = 0; i < custom.size(); ++i) {
        const CustomRow &c = custom[i];
        if (i) {
            fill(ui_, {x + kPad, y, w - 2.f * kPad, 1.f}, 0, fade(P.outlineVariant, 0.35f));
            y += 1.f;
        }
        const sk_sp<SkImage> img = appIcon(c.icon, customIconBudget);
        const std::string sub = c.preview.empty() ? c.summary : c.summary + "\n" + c.preview;
        const Box slot = listRow(ui_, "appmenus/custom/" + c.id, {x + 4.f, y + 4.f, w - 8.f, rowH - 8.f},
                                 {.icon = img ? "" : "menu_book", .image = img, .text = c.name,
                                  .supportingText = sub, .trailingWidth = btnW + 12.f, .flags = kNoHover});
        pillButton(ui_, "appmenus/reset/" + c.id, slot.x + 4.f, slot.cy() - 16.f, resetSpec);
        ui_.tip("appmenus/reset/" + c.id, "Remove this custom menu so it regenerates next time");
        y += rowH;
    }
    y += 16.f;
}

}  // namespace settings
