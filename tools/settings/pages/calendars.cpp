#include "app.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>
#include <sys/stat.h>

namespace settings {
using namespace kit;
using stillwater::svc::monoMs;

namespace {

std::string feedsPath() {
    const char *xdg = std::getenv("XDG_DATA_HOME");
    const char *home = std::getenv("HOME");
    const std::string base = xdg && *xdg ? xdg : std::string(home ? home : "") + "/.local/share";
    return base + "/MyShell/TelemetryService/calendar_feeds.json";
}

std::vector<App::CalendarFeed> loadFeeds() {
    std::vector<App::CalendarFeed> out;
    std::ifstream in(feedsPath());
    if (!in) return out;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const stillwater::json::Value root = stillwater::json::parse(text);
    if (!root.isArray()) return out;
    for (const auto &v : root.a) {
        App::CalendarFeed f;
        f.id = int(v.num("id"));
        f.name = v.str("name");
        f.url = v.str("url");
        f.color = v.str("color");
        f.enabled = (v.get("enabled") ? v.get("enabled")->b : true);
        if (f.id == 0) continue;
        out.push_back(std::move(f));
    }
    return out;
}

void saveFeeds(const std::vector<App::CalendarFeed> &feeds) {
    stillwater::json::Value arr;
    arr.kind = stillwater::json::Value::Array;
    for (const auto &f : feeds) {
        stillwater::json::Value o;
        o.kind = stillwater::json::Value::Object;
        o.o.push_back({"id", stillwater::json::Value{}});
        o.o.back().second.kind = stillwater::json::Value::Number;
        o.o.back().second.n = f.id;
        o.o.push_back({"name", stillwater::json::Value{}});
        o.o.back().second.kind = stillwater::json::Value::String;
        o.o.back().second.s = f.name;
        o.o.push_back({"url", stillwater::json::Value{}});
        o.o.back().second.kind = stillwater::json::Value::String;
        o.o.back().second.s = f.url;
        o.o.push_back({"color", stillwater::json::Value{}});
        o.o.back().second.kind = stillwater::json::Value::String;
        o.o.back().second.s = f.color.empty() ? std::string("#3b82f6") : f.color;
        o.o.push_back({"enabled", stillwater::json::Value{}});
        o.o.back().second.kind = stillwater::json::Value::Bool;
        o.o.back().second.b = f.enabled;
        arr.a.push_back(std::move(o));
    }
    const std::string path = feedsPath();
    // ensure dir
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) {
        std::string dir = path.substr(0, slash);
        // mkdir -p
        std::string cur;
        if (dir[0] == '/') cur = "/";
        std::string part;
        for (char c : dir) {
            if (c == '/') {
                if (!part.empty()) {
                    cur += part + "/";
                    mkdir(cur.c_str(), 0755);
                    part.clear();
                }
            } else part += c;
        }
        if (!part.empty()) { cur += part; mkdir(cur.c_str(), 0755); }
    }
    std::ofstream out(path, std::ios::trunc);
    if (out) out << stillwater::json::dump(arr) << "\n";
}

bool validUrl(const std::string &u) {
    return !u.empty() && u.find("://") != std::string::npos;
}

}  // namespace

void App::calendars(float x, float &y, float w) {
    calendarFeeds_ = loadFeeds();

    section("calendars", "Calendars", x, y, w);
    label(ui_, "Subscribe to iCal/ICS feed URLs, such as a Google Calendar \"secret address in iCal format\". Events are read-only and appear in the clock's agenda.",
          {x + 4, y, w - 8, 32}, type::bodyMedium, ui_.pal().colorOnSurfaceVariant);
    y += 40;

    // Add a calendar
    label(ui_, "Add a calendar", {x + 4, y, w - 8, 24}, type::titleSmall, ui_.pal().primary);
    y += 28;
    const float pad = 16.f;
    const float inner = w - 2 * pad;
    const float btnW = 72.f;
    card({x, y, w, 96});
    float yy = y + pad;
    calendarNameBox_ = {x + pad, yy, 150.f, 38};
    calendarUrlBox_ = {x + pad + 158.f, yy, inner - 158.f - btnW - 8.f, 38};
    searchField(ui_, "calendar/name", calendarNameBox_, calendarName_, {.placeholder = "Name", .focused = focus_ == 7});
    if (focus_ == 7) preedit(calendarNameBox_, calendarName_, false);
    searchField(ui_, "calendar/url", calendarUrlBox_, calendarUrl_, {.placeholder = "https://…/calendar.ics", .focused = focus_ == 8});
    if (focus_ == 8) preedit(calendarUrlBox_, calendarUrl_, false);
    const PillSpec addBtn{.text = "Add", .icon = "add", .variant = PillVariant::Filled, .zoomHover = true,
                          .enabled = !calendarUrl_.text.empty()};
    pillButton(ui_, "calendar/add", x + w - pad - btnW, yy + 3, addBtn);
    yy += 46;
    if (calendarAddError_) {
        glyph(ui_, "error", x + pad + 4, yy + 4, 14, ui_.pal().errorColor);
        label(ui_, "That doesn't look like a valid feed URL.", {x + pad + 22, yy, inner - 22, 20}, type::bodySmall, ui_.pal().errorColor);
    }
    y += 96 + 16;

    // Subscribed
    label(ui_, "Subscribed", {x + 4, y, w - 8, 24}, type::titleSmall, ui_.pal().primary);
    y += 28;

    if (calendarFeeds_.empty()) {
        card({x, y, w, 64});
        listRow(ui_, "calendar/none", {x + 4, y + 4, w - 8, 56},
                {.icon = "calendar_month", .text = "No calendars yet.", .flags = kNoHover});
        y += 80;
        return;
    }

    card({x, y, w, 64.f * float(calendarFeeds_.size()) + 8});
    float ry = y + 4;
    for (const auto &f : calendarFeeds_) {
        const std::string desc = f.enabled ? (std::to_string(0) + " upcoming event(s)") : "Disabled";
        // We don't have event counts locally; show sync status generically.
        listRow(ui_, "calendar/row/" + std::to_string(f.id), {x + 4, ry, w - 8, 56}, {
            .icon = "calendar_month",
            .text = f.name.empty() ? f.url : f.name,
            .supportingText = f.url,
            .zoomHover = true,
            .trailingWidth = 120.f,
            .flags = kClick,
        });
        // color dot
        (void)desc;
        // refresh button
        iconButton(ui_, "calendar/refresh/" + std::to_string(f.id), x + w - 120, ry + 10, {.icon = "refresh", .size = 36, .zoomHover = true, .tip = "Refresh"});
        toggleSwitch(ui_, "calendar/sw/" + std::to_string(f.id), x + w - 80, ry + 14, f.enabled, true, false);
        iconButton(ui_, "calendar/del/" + std::to_string(f.id), x + w - 40, ry + 10, {.icon = "delete", .size = 36, .zoomHover = true, .tip = "Remove"});
        ry += 64;
    }
    y += 64.f * float(calendarFeeds_.size()) + 8 + 16;
}


void App::addCalendarFeed() {
    const std::string name = calendarName_.text;
    const std::string url = calendarUrl_.text;
    if (!validUrl(url)) { calendarAddError_ = true; dirty_ = true; return; }
    auto feeds = loadFeeds();
    int maxId = 0;
    for (const auto &f : feeds) maxId = std::max(maxId, f.id);
    App::CalendarFeed nf;
    nf.id = maxId + 1;
    nf.name = name;
    nf.url = url;
    nf.color = "#3b82f6";
    nf.enabled = true;
    feeds.push_back(nf);
    saveFeeds(feeds);
    calendarFeeds_ = feeds;
    calendarName_.clear(monoMs());
    calendarUrl_.clear(monoMs());
    calendarAddError_ = false;
    dirty_ = true;
}

void App::toggleCalendarFeed(int id) {
    auto feeds = loadFeeds();
    for (auto &f : feeds) if (f.id == id) f.enabled = !f.enabled;
    saveFeeds(feeds);
    calendarFeeds_ = feeds;
    dirty_ = true;
}

void App::removeCalendarFeed(int id) {
    auto feeds = loadFeeds();
    feeds.erase(std::remove_if(feeds.begin(), feeds.end(), [&](const CalendarFeed &f){ return f.id == id; }), feeds.end());
    saveFeeds(feeds);
    calendarFeeds_ = feeds;
    dirty_ = true;
}

}  // namespace settings
