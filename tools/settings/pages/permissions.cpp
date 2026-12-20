// Settings > Privacy & security > App permissions: every answer an app was given through
// xdg-desktop-portal. The portal keeps them in the permission store
// (org.freedesktop.impl.portal.PermissionStore on the session bus): table -> id -> app id ->
// a list of strings (["yes"], ["no"], location's [accuracy, timestamp], screen sharing's restore
// data...). Once "no" is stored the portal never asks again: GNOME Camera then only says
// "camera blocked". Every app that isn't sandboxed shares the empty app id "".
// The store has no call that lists its tables; each is a file in ~/.local/share/flatpak/db,
// so new kinds of permission show here without a change.
// A switch for yes/no answers and location (SetPermission); Forget for all (DeletePermission:
// the app is asked again next time).
#include "app.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <map>

namespace settings {
using namespace kit;

namespace {
constexpr const char *kStore = "org.freedesktop.impl.portal.PermissionStore";
constexpr const char *kPath = "/org/freedesktop/impl/portal/PermissionStore";

struct Bus {
    sd_bus *b = nullptr;
    Bus() { if (sd_bus_open_user(&b) < 0) b = nullptr; }
    ~Bus() { if (b) sd_bus_flush_close_unref(b); }
};

struct Kind { const char *title, *icon, *sub; };
// What a table/id means; unknown ones are shown by their names.
Kind kindOf(const std::string &table, const std::string &id) {
    static const std::map<std::string, Kind> known = {
        {"devices/camera", {"Camera", "videocam", "Apps that asked to use the camera"}},
        {"devices/microphone", {"Microphone", "mic", "Apps that asked to use the microphone"}},
        {"devices/speakers", {"Speakers", "volume_up", "Apps that asked to play sound"}},
        {"location/location", {"Location", "location_on", "Apps that asked where this computer is"}},
        {"background/background", {"Running in the background", "background_dot_large", "Apps that asked to keep running with no window"}},
        {"notifications/notification", {"Notifications", "notifications", "Apps that asked to show notifications"}},
        {"screenshot/screenshot", {"Screenshots", "screenshot_monitor", "Apps that asked to take screenshots"}},
        {"wallpaper/wallpaper", {"Wallpaper", "wallpaper", "Apps that asked to set the wallpaper"}},
        {"gamemode/gamemode", {"GameMode", "sports_esports", "Apps that asked for GameMode"}},
        {"realtime/realtime", {"Realtime scheduling", "speed", "Apps that asked for realtime priority"}},
        {"inhibit/inhibit", {"Preventing sleep", "bedtime_off", "Apps that asked to keep the computer awake"}},
        {"screencast/screencast", {"Remembered screen shares", "screen_share", "What apps may share again without asking"}},
        {"remote-desktop/remote-desktop", {"Remembered remote control", "settings_remote", "Sessions apps may restore without asking"}},
        {"kde-authorized/kde-authorized", {"KDE authorizations", "admin_panel_settings", "KDE portal permissions"}},
    };
    if (const auto it = known.find(table + "/" + id); it != known.end()) return it->second;
    return {nullptr, "shield", nullptr};
}

// The desktop entry's Name= for an app id ("" if none found).
std::string appName(const std::string &id) {
    if (id.empty()) return "";
    const char *home = getenv("HOME");
    const std::string h = home ? home : "";
    const std::string dirs[] = {h + "/.local/share/flatpak/exports/share/applications/", "/var/lib/flatpak/exports/share/applications/",
                                "/var/lib/snapd/desktop/applications/", h + "/.local/share/applications/",
                                "/usr/local/share/applications/", "/usr/share/applications/"};
    for (const auto &d : dirs) {
        std::ifstream f(d + id + ".desktop");
        std::string line;
        while (f && std::getline(f, line))
            if (line.rfind("Name=", 0) == 0) return line.substr(5);
    }
    return "";
}

std::vector<std::string> storeTables() {
    std::vector<std::string> out;
    const char *dataHome = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
    const std::string dir = dataHome && *dataHome ? std::string(dataHome) + "/flatpak/db" : std::string(home ? home : "") + "/.local/share/flatpak/db";
    if (DIR *d = opendir(dir.c_str())) {
        while (const dirent *e = readdir(d))
            if (e->d_name[0] != '.') out.emplace_back(e->d_name);
        closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> listIds(sd_bus *bus, const std::string &table) {
    std::vector<std::string> ids;
    sd_bus_message *reply = nullptr;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    if (sd_bus_call_method(bus, kStore, kPath, kStore, "List", &err, &reply, "s", table.c_str()) >= 0 &&
        sd_bus_message_enter_container(reply, 'a', "s") >= 0) {
        const char *s = nullptr;
        while (sd_bus_message_read_basic(reply, 's', &s) > 0) ids.emplace_back(s ? s : "");
    }
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
    return ids;
}

std::string joined(const std::vector<std::string> &v) {
    std::string s;
    for (const auto &x : v) s += (s.empty() ? "" : ", ") + x;
    return s;
}
}  // namespace

void App::refreshPermissions() {
    PermissionsState p;
    Bus bus;
    if (!bus.b) p.error = "No session bus";
    for (const auto &table : bus.b ? storeTables() : std::vector<std::string>{}) {
        for (const auto &id : listIds(bus.b, table)) {
            sd_bus_message *reply = nullptr;
            sd_bus_error err = SD_BUS_ERROR_NULL;
            if (sd_bus_call_method(bus.b, kStore, kPath, kStore, "Lookup", &err, &reply, "ss", table.c_str(), id.c_str()) >= 0 &&
                sd_bus_message_enter_container(reply, 'a', "{sas}") >= 0) {
                while (sd_bus_message_enter_container(reply, 'e', "sas") > 0) {
                    const char *app = nullptr;
                    sd_bus_message_read_basic(reply, 's', &app);
                    PermissionsState::Entry e{table, id, app ? app : "", "", {}};
                    if (sd_bus_message_enter_container(reply, 'a', "s") >= 0) {
                        const char *v = nullptr;
                        while (sd_bus_message_read_basic(reply, 's', &v) > 0) e.values.emplace_back(v ? v : "");
                        sd_bus_message_exit_container(reply);
                    }
                    sd_bus_message_exit_container(reply);
                    e.name = appName(e.app);
                    p.entries.push_back(std::move(e));
                }
            }
            sd_bus_error_free(&err);
            sd_bus_message_unref(reply);
        }
    }
    // By kind, then unsandboxed apps first, then by name.
    std::stable_sort(p.entries.begin(), p.entries.end(), [](const auto &a, const auto &b) {
        if (a.table != b.table || a.id != b.id) return std::tie(a.table, a.id) < std::tie(b.table, b.id);
        if (a.app.empty() != b.app.empty()) return a.app.empty();
        return (a.name.empty() ? a.app : a.name) < (b.name.empty() ? b.app : b.name);
    });
    if (p != permissions_) { permissions_ = std::move(p); dirty_ = true; }
}

// Location keeps [accuracy, last-used time]; NONE is a refusal. Elsewhere "yes"/"no".
App::PermissionsState::Answer App::PermissionsState::answer(const Entry &e) {
    if (e.table == "location") return e.values.empty() ? Answer::Other : e.values[0] == "NONE" ? Answer::No : Answer::Yes;
    if (e.values.size() == 1 && (e.values[0] == "yes" || e.values[0] == "no")) return e.values[0] == "yes" ? Answer::Yes : Answer::No;
    return Answer::Other;
}

bool App::permissionsEvent(const Event &e) {
    std::string tail;
    const bool sw = e.under("perm/sw/", &tail) || e.under("perm/row/", &tail);
    const bool forget = !sw && e.under("perm/forget/", &tail);
    if (!sw && !forget) return false;
    const size_t i = size_t(std::strtoul(tail.c_str(), nullptr, 10));
    if (i >= permissions_.entries.size()) return true;
    const auto en = permissions_.entries[i];
    const auto ans = PermissionsState::answer(en);
    if (sw && ans == PermissionsState::Answer::Other) return true;
    Bus bus;
    if (bus.b) {
        sd_bus_error err = SD_BUS_ERROR_NULL;
        if (forget) {
            sd_bus_call_method(bus.b, kStore, kPath, kStore, "DeletePermission", &err, nullptr, "sss", en.table.c_str(), en.id.c_str(),
                               en.app.c_str());
        } else {
            const bool allow = ans == PermissionsState::Answer::No;
            sd_bus_message *m = nullptr;
            if (sd_bus_message_new_method_call(bus.b, &m, kStore, kPath, kStore, "SetPermission") >= 0) {
                sd_bus_message_append(m, "sbss", en.table.c_str(), 1, en.id.c_str(), en.app.c_str());
                if (en.table == "location") {
                    const std::string when = en.values.size() > 1 ? en.values[1] : "0";
                    sd_bus_message_append(m, "as", 2, allow ? "EXACT" : "NONE", when.c_str());
                } else {
                    sd_bus_message_append(m, "as", 1, allow ? "yes" : "no");
                }
                sd_bus_call(bus.b, m, 0, &err, nullptr);
                sd_bus_message_unref(m);
            }
        }
        sd_bus_error_free(&err);
    }
    refreshPermissions();
    dirty_ = true;
    return true;
}

void App::permissionsPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &p = permissions_;
    const float rowH = 64.f;
    auto paragraph = [&](const std::string &text) {
        const auto ls = wrap(ui_, text, type::bodyMedium, w - 8, 6);
        return lines(ui_, ls, x + 4, y + 2, 20, type::bodyMedium, P.colorOnSurfaceVariant) + 12;
    };
    section("permissions", "App permissions", x, y, w);
    y = paragraph("Apps ask before they use the camera, the microphone, your location and the like, and your answer is kept. An app you "
                  "turned down isn't asked again, so it may only say it's blocked: turn it on here, or Forget the answer so the app asks "
                  "next time. Apps installed from the distribution's packages aren't in a sandbox and share one answer.");
    if (!p.error.empty() || p.entries.empty()) {
        card({x, y, w, 56 + 8});
        listRow(ui_, "perm/none", {x + 4, y + 4, w - 8, 56},
                {.icon = p.error.empty() ? "verified_user" : "error",
                 .text = p.error.empty() ? "No app has asked for anything yet" : "Couldn't read the permissions",
                 .supportingText = p.error.empty() ? "Apps are listed here once they ask" : p.error, .flags = kNoHover});
        y += 56 + 8 + 16;
        return;
    }
    const PillSpec forget{.text = "Forget", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
    const float fw = pillWidth(ui_, forget);
    for (size_t i = 0; i < p.entries.size();) {
        size_t end = i;
        while (end < p.entries.size() && p.entries[end].table == p.entries[i].table && p.entries[end].id == p.entries[i].id) ++end;
        const Kind k = kindOf(p.entries[i].table, p.entries[i].id);
        const std::string title = k.title ? k.title : p.entries[i].table + " / " + p.entries[i].id;
        section("perm_" + p.entries[i].table + "_" + p.entries[i].id, title, x, y, w);
        if (k.sub) y = paragraph(k.sub);
        card({x, y, w, rowH * float(end - i) + 8});
        float ry = y + 4;
        for (size_t j = i; j < end; ++j) {
            const auto &e = p.entries[j];
            const auto ans = PermissionsState::answer(e);
            const std::string key = std::to_string(j);
            const std::string who = e.app.empty() ? "Apps not in a sandbox" : e.name.empty() ? e.app : e.name;
            std::string state = ans == PermissionsState::Answer::Yes ? "Allowed"
                              : ans == PermissionsState::Answer::No  ? "Blocked"
                              : e.table == "screencast" || e.table == "remote-desktop" ? "Remembered"
                                                                                        : joined(e.values);
            const std::string sub = e.app.empty() ? "Installed from the distribution's packages · " + state
                                                  : (e.name.empty() ? "" : e.app + " · ") + state;
            const bool hasSwitch = ans != PermissionsState::Answer::Other;
            listRow(ui_, "perm/row/" + key, {x + 4, ry, w - 8, 56},
                    {.icon = ans == PermissionsState::Answer::No ? "block" : (k.icon ? k.icon : "shield"), .text = who, .supportingText = sub,
                     .trailingWidth = (hasSwitch ? 64.f : 8.f) + fw + 12, .flags = hasSwitch ? uint32_t(kClick) : uint32_t(kNoHover)});
            pillButton(ui_, "perm/forget/" + key, x + w - (hasSwitch ? 64.f : 16.f) - fw - 8, ry + 12, forget);
            ui_.tip("perm/forget/" + key, "Forget the answer: the app asks next time");
            if (hasSwitch) toggleSwitch(ui_, "perm/sw/" + key, x + w - 64, ry + 14, ans == PermissionsState::Answer::Yes, true, false);
            ry += rowH;
        }
        y += rowH * float(end - i) + 8 + 16;
        i = end;
    }
}

}  // namespace settings
