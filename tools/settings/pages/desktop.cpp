#include "app.hpp"
#include "util/i18n.hpp"
#include "plugins/preview.hpp"
#include "pointer_prefs.hpp"
#include "services/launcher.hpp"
#include "util/json.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include <unistd.h>

namespace settings {
using namespace kit;

namespace {

namespace fs = std::filesystem;

std::string configRoot() {
    const char *cfg = std::getenv("XDG_CONFIG_HOME");
    if (cfg && *cfg) return cfg;
    const char *home = std::getenv("HOME");
    return (home && *home) ? (std::string(home) + "/.config") : std::string();
}

std::string telemetryConfPath() {
    const std::string root = configRoot();
    return root.empty() ? std::string() : root + "/MyShell/TelemetryService.conf";
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::map<std::string, std::map<std::string, std::string>> readIni(const std::string &path) {
    std::map<std::string, std::map<std::string, std::string>> ini;
    std::ifstream in(path);
    std::string line, sec;
    while (std::getline(in, line)) {
        const std::string s = trim(line);
        if (s.empty() || s[0] == '#' || s[0] == ';') continue;
        if (s.front() == '[' && s.back() == ']') { sec = trim(s.substr(1, s.size() - 2)); continue; }
        if (const size_t eq = s.find('='); eq != std::string::npos)
            ini[sec][trim(s.substr(0, eq))] = trim(s.substr(eq + 1));
    }
    return ini;
}

void updateIniSections(const std::string &path, const std::map<std::string, std::map<std::string, std::string>> &updates) {
    if (path.empty()) return;
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
    }
    std::map<std::string, std::map<std::string, bool>> wrote;
    std::vector<std::string> out;
    std::string section;
    for (const std::string &line : lines) {
        const std::string s = trim(line);
        if (!s.empty() && s.front() == '[' && s.back() == ']') {
            if (!section.empty()) {
                if (const auto sit = updates.find(section); sit != updates.end()) {
                    for (const auto &[k, v] : sit->second) {
                        if (!wrote[section][k]) { out.push_back(k + "=" + v); wrote[section][k] = true; }
                    }
                }
            }
            section = trim(s.substr(1, s.size() - 2));
            out.push_back(line);
            continue;
        }
        if (!section.empty() && !s.empty() && s[0] != '#' && s[0] != ';') {
            if (const size_t eq = s.find('='); eq != std::string::npos) {
                const std::string k = trim(s.substr(0, eq));
                if (const auto sit = updates.find(section); sit != updates.end()) {
                    if (const auto kit = sit->second.find(k); kit != sit->second.end()) {
                        out.push_back(k + "=" + kit->second);
                        wrote[section][k] = true;
                        continue;
                    }
                }
            }
        }
        out.push_back(line);
    }
    if (!section.empty()) {
        if (const auto sit = updates.find(section); sit != updates.end()) {
            for (const auto &[k, v] : sit->second) {
                if (!wrote[section][k]) { out.push_back(k + "=" + v); wrote[section][k] = true; }
            }
        }
    }
    for (const auto &[sec, kvs] : updates) {
        bool anyWritten = false;
        for (const auto &[k, _] : kvs) anyWritten = anyWritten || wrote[sec][k];
        if (!anyWritten) {
            if (!out.empty() && !out.back().empty()) out.emplace_back();
            out.push_back("[" + sec + "]");
            for (const auto &[k, v] : kvs) out.push_back(k + "=" + v);
        }
    }
    std::ostringstream body;
    for (const std::string &l : out) body << l << '\n';
    const std::string path2 = path;
    const fs::path p(path2);
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    const fs::path tmp = p.string() + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream out2(tmp, std::ios::binary | std::ios::trunc);
        if (!out2) return;
        out2.write(body.str().data(), static_cast<std::streamsize>(body.str().size()));
        out2.flush();
    }
    fs::rename(tmp, p, ec);
    if (ec) fs::remove(tmp, ec);
}

bool parseBoolStr(std::string s, bool fallback) {
    s = trim(s);
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
    if (s == "false" || s == "0" || s == "no" || s == "off") return false;
    return fallback;
}

}  // namespace

namespace {

// XDG_DESKTOP_DIR from user-dirs.dirs (what the shell's desktopFolder.folderPath shows), else ~/Desktop.
std::string desktopFolderPath() {
    const char *home = std::getenv("HOME");
    const std::string h = home ? home : "";
    std::ifstream in(configRoot() + "/user-dirs.dirs");
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.rfind("XDG_DESKTOP_DIR=", 0) != 0) continue;
        std::string v = t.substr(16);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        if (v.rfind("$HOME", 0) == 0) v = h + v.substr(5);
        if (!v.empty()) return v;
    }
    return h + "/Desktop";
}


const char *const kStepKinds[3] = {"screen", "keyboard", "volume"};
using Curve = std::vector<std::pair<int, int>>;

// OsdManager::defaultCurve / sanitize / encode / decode / nextLevel
Curve defaultCurve(int kind) {
    if (kind == 1) return {{20, 2}, {100, 10}};
    if (kind == 2) return {{10, 1}, {30, 2}, {100, 5}};
    return {{10, 1}, {30, 3}, {100, 5}};
}
Curve sanitizeCurve(Curve c) {
    for (auto &[u, st] : c) u = std::clamp(u, 1, 100), st = std::clamp(st, 1, 100);
    std::stable_sort(c.begin(), c.end(), [](auto &a, auto &b) { return a.first < b.first; });
    Curve out;
    for (const auto &t : c) {
        if (!out.empty() && out.back().first == t.first) out.back() = t;
        else out.push_back(t);
    }
    if (out.empty()) out.push_back({100, 5});
    out.back().first = 100;
    return out;
}
std::string encodeCurve(const Curve &c) {
    std::string s;
    for (const auto &[u, st] : c) s += (s.empty() ? "" : ",") + std::to_string(u) + ":" + std::to_string(st);
    return s;
}
Curve decodeCurve(std::string s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    Curve c;
    std::istringstream in(s);
    for (std::string part; std::getline(in, part, ',');) {
        const size_t colon = part.find(':');
        if (colon == std::string::npos) continue;
        c.push_back({std::atoi(part.substr(0, colon).c_str()), std::atoi(part.substr(colon + 1).c_str())});
    }
    return c;
}
std::vector<int> curveLevels(const Curve &c) {
    std::vector<int> out{0};
    int v = 0;
    while (v < 100) {
        int next = v;
        for (const auto &[u, st] : c) if (v < u) { next = std::min(v + st, u); break; }
        if (next == v) break;
        out.push_back(v = next);
    }
    return out;
}

// One line to myshell-wm.sock, no answer awaited.
void wmSend(const std::string &line) {
    const int fd = connectWm();
    if (fd < 0) return;
    sendLine(fd, line + "\n");
    ::close(fd);
}

void writeConf(const std::string &sec, const std::string &key, const std::string &value) {
    updateIniSections(telemetryConfPath(), {{sec, {{key, value}}}});
}

}  // namespace

void App::loadDesktopConfig() {
    // Re-read only when the file changed (the shell writes it too), not every frame.
    std::error_code ec;
    const auto mt = fs::last_write_time(telemetryConfPath(), ec);
    const int64_t stamp = ec ? -1 : int64_t(mt.time_since_epoch().count());
    if (desktopLoaded_ && stamp == desktopConfStamp_) return;
    desktopLoaded_ = true;
    desktopConfStamp_ = stamp;
    const auto ini = readIni(telemetryConfPath());
    auto get = [&](const char *sec, const char *key, const std::string &fallback) {
        auto sit = ini.find(sec);
        if (sit == ini.end()) return fallback;
        auto kit = sit->second.find(key);
        return kit == sit->second.end() ? fallback : kit->second;
    };
    desktopShowIcons_ = parseBoolStr(get("DesktopDisplay", "showIcons", "true"), true);
    desktopShowWidgets_ = parseBoolStr(get("DesktopDisplay", "showWidgets", "true"), true);
    desktopWidgetOpacity_ = std::clamp(std::strtof(get("DesktopDisplay", "widgetOpacity", "1").c_str(), nullptr), 0.f, 1.f);
    appMenuCorner_ = parseBoolStr(get("TopBar", "appMenuCorner", "true"), true);
    barPins_ = stillwater::svc::launcher::barActions();
    osdAlignToKeys_ = parseBoolStr(get("Osd", "alignToKeys", "false"), false);
    osdKey_ = std::clamp(std::atoi(get("Osd", "keySizePx", std::to_string(osdKey_)).c_str()), 24, 160);
    osdLeft_ = std::max(-1, std::atoi(get("Osd", "leftOffsetPx", std::to_string(osdLeft_)).c_str()));
    for (int i = 0; i < 3; ++i) {
        const Curve c = decodeCurve(get("Osd", ("steps\\" + std::string(kStepKinds[i])).c_str(), ""));
        osdSteps_[i] = c.empty() ? defaultCurve(i) : sanitizeCurve(c);
    }
}

void App::saveDesktopConfig() {
    std::map<std::string, std::map<std::string, std::string>> upd;
    upd["DesktopDisplay"]["showIcons"] = desktopShowIcons_ ? "true" : "false";
    upd["DesktopDisplay"]["showWidgets"] = desktopShowWidgets_ ? "true" : "false";
    upd["DesktopDisplay"]["widgetOpacity"] = std::to_string(desktopWidgetOpacity_);
    upd["TopBar"]["appMenuCorner"] = appMenuCorner_ ? "true" : "false";
    updateIniSections(telemetryConfPath(), upd);
    std::error_code ec;
    const auto mt = fs::last_write_time(telemetryConfPath(), ec);
    desktopConfStamp_ = ec ? -1 : int64_t(mt.time_since_epoch().count());
}

void App::desktop(float x, float &y, float w) {
    loadDesktopConfig();
    desktopDock(x, y, w);
    barShortcuts(x, y, w);
    statusIcons(x, y, w);
    trayPage(x, y, w);
    y += 8.f;
    desktopWindows(x, y, w);
    desktopIcons(x, y, w);
    desktopOsd(x, y, w);
}

// Desktop > Icons & shelf: what sits on the wallpaper when no window covers it.
void App::desktopIcons(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const float pad = 16.f;

    section("desktop", "Icons & shelf", x, y, w);
    label(ui_, "What sits on the wallpaper. Right-click the desktop to add the shelf back or reset the layout.",
          {x + 4, y, w - 8, 32}, type::bodyMedium, P.colorOnSurfaceVariant);
    y += 40;

    auto rowSpec = [&](const std::string &icon, const std::string &title, const std::string &desc) {
        return ListRowSpec{.icon = icon, .text = title, .supportingText = desc, .zoomHover = true,
                           .trailingWidth = kSwitchW, .flags = kClick};
    };
    const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
    std::string folder = desktopFolderPath();
    if (!home.empty() && folder.rfind(home, 0) == 0) folder = "~" + folder.substr(home.size());
    const ListRowSpec rows[] = {
        rowSpec("folder", "Show icons", "Home, Trash, and the files and launchers in " + folder),
        rowSpec("widgets", "Show the shelf", "Files pinned from the app-widgets popout, or dropped on the card"),
    };
    const float rowH[] = {listRowHeight(rows[0]) + 8.f, listRowHeight(rows[1]) + 8.f};
    constexpr float kSliderH = 102.f;
    card({x, y, w, rowH[0] + rowH[1] + kSliderH + 2});

    auto divider = [&] { fill(ui_, {x + pad, y, w - 2 * pad, 1}, 0, fade(P.outlineVariant, 0.35f)); y += 1; };
    auto swRow = [&](int i, const std::string &id, bool checked) {
        const Box slot = listRow(ui_, id, {x + 4, y + 4, w - 8, rowH[i] - 8}, rows[i]);
        toggleSwitch(ui_, id + "/sw", slot.x, slot.cy() - kSwitchH / 2.f, checked, true, false);
        y += rowH[i];
    };

    swRow(0, "desktop/showIcons", desktopShowIcons_);
    divider();
    swRow(1, "desktop/showWidgets", desktopShowWidgets_);
    divider();

    {   // Shelf background: SliderRow (Clear .. Solid), 0..100 step 5, dimmed while the shelf is off
        const bool en = desktopShowWidgets_;
        const float val = std::round(desktopWidgetOpacity_ * 100.f);
        const std::string value = std::to_string(int(val)) + "%";
        const PillSpec vp{.text = value, .compact = true, .enabled = false, .flags = 0};
        const float vw = pillWidth(ui_, vp), rightX = x + w - pad - vw;
        rect(ui_, {rightX, y + 12, vw, 24}, 12, en ? P.secondaryContainer : fade(P.surfaceContainerHighest, 0.7f));
        label(ui_, value, {rightX, y + 12, vw, 24}, type::labelSmall,
              en ? P.colorOnSecondaryContainer : fade(P.colorOnSurface, 0.45f), Align::Center);
        glyph(ui_, "opacity", x + pad + 10, y + 22, 20, en ? P.primary : fade(P.colorOnSurface, 0.38f));
        const float tl = x + pad + 28, tw = std::max(80.f, rightX - tl - 8);
        label(ui_, "Shelf background", {tl, y + 12, tw, 22}, type::titleSmall,
              en ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f));
        label(ui_, "Opacity of the shelf's card. Its contents stay solid.", {tl, y + 32, tw, 18}, type::bodySmall,
              en ? P.colorOnSurfaceVariant : fade(P.colorOnSurface, 0.38f));
        seekBar(ui_, "desktop/slider/opacity", {x + pad, y + 52, std::max(120.f, w - 2 * pad), 26}, {
            .range = {0.f, 100.f, 5.f, val},
            .scaleShown = true,
            .scaleAlways = true,
            .scaleText = [](float v) { return v <= 0.f ? std::string("Clear") : v >= 100.f ? std::string("Solid") : std::to_string(int(v)) + "%"; },
            .scaleMarks = {0.f, 50.f, 100.f},
            .enabled = en,
        });
        y += kSliderH;
    }
    y += 24;
}

// ---- Workspaces, Dock, On-screen display (WorkspacesPage / DockPage / OsdPage.qml) -----------

namespace {

constexpr float kPad = 16.f, kBtn = 32.f;

}  // namespace

void App::refreshDesktopWm() {
    const int fd = connectWm();
    if (fd < 0) return;
    std::string got;
    if (sendLine(fd, "GET_DOCK_WIDTH\nGET_ISLAND_ICON\nGET_SIDE_ICON\nGET_SHELL_LAYOUT\nGET_SIDEBAR_STYLE\nGET_BAR_STYLES\nGET_OSD\n")) {
        char buf[2048];
        for (int i = 0; i < 24; ++i) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            got.append(buf, size_t(n));
            const size_t at = got.find("EVENT:OSD ");
            if (at != std::string::npos && got.find('\n', at) != std::string::npos) break;
        }
    }
    ::close(fd);
    std::istringstream in(got);
    for (std::string line; std::getline(in, line);) {
        std::istringstream ls(line);
        std::string ev;
        ls >> ev;
        if (ev == "EVENT:DOCK_WIDTH") ls >> dockWidth_;
        else if (ev == "EVENT:ISLAND_ICON") ls >> islandIcon_;
        else if (ev == "EVENT:SIDE_ICON") ls >> sideIcon_;
        else if (ev == "EVENT:SHELL_LAYOUT") ls >> shellLayout_;
        else if (ev == "EVENT:SIDEBAR_STYLE") ls >> sideStyle_ >> barEdge_;
        else if (ev == "EVENT:BAR_STYLE") ls >> barStyle_;
        else if (ev == "EVENT:BAR_STYLES") {
            std::string rest;
            std::getline(ls >> std::ws, rest);
            barStylesInstalled_.clear();
            const stillwater::json::Value v = stillwater::json::parse(rest);
            for (const auto &e : v.a) {
                const stillwater::json::Value *b = e.get("builtin");
                if (b && b->b) continue;
                BarStyleChoice c{e.str("id"), e.str("title"), e.str("description"), e.str("package"), e.str("packageName")};
                const stillwater::json::Value *sealed = e.get("sealed");
                c.sealed = sealed && sealed->b;
                c.thickness = int(e.num("thickness", 0));
                c.min = int(e.num("min", 16));
                c.max = int(e.num("max", 160));
                const stillwater::json::Value *floats = e.get("floats");
                c.floats = floats && floats->b;
                const stillwater::json::Value *flights = e.get("flights");
                c.flights = flights && flights->b;
                barStylesInstalled_.push_back(std::move(c));
            }
        }
        else if (ev == "EVENT:BAR_STYLE_HEIGHT") ls >> barStyleHeight_;
        else if (ev == "EVENT:BAR_STYLE_FLOAT") ls >> barStyleFloat_;
        else if (ev == "EVENT:BAR_STYLE_SHRINK") ls >> barStyleShrink_;
        else if (ev == "EVENT:OSD") ls >> osdKey_ >> osdLeft_ >> screenW_;
    }
    if (dockWidth_ <= 0) dockWidth_ = 42;
    if (screenW_ <= 0) screenW_ = 1920;
    dirty_ = true;
}

void App::desktopPageShown(bool shown) {
    if (shown) { refreshDesktopWm(); loadDesktopConfig(); }
    // The alignment preview, when asked for: both popups stay up while the page shows.
    const bool want = shown && osdAlignToKeys_ && osdPreviewWanted_;
    if (want != osdPreviewOn_) {
        wmSend(std::string("SHELL_OSD preview ") + (want ? "1" : "0"));
        osdPreviewOn_ = want;
    }
}

int App::desktopOsdMaxOffset() const { return std::max(0, screenW_ - 5 * osdKey_); }
int App::desktopOsdOffset() const { return osdLeft_ >= 0 ? osdLeft_ : int(std::lround(desktopOsdMaxOffset() / 2.0)); }

void App::desktopSendOsdPlace() {
    osdKey_ = std::clamp(osdKey_, 24, 160);
    if (osdLeft_ >= 0) osdLeft_ = std::clamp(osdLeft_, 0, desktopOsdMaxOffset());
    wmSend("SHELL_OSD place " + std::to_string(osdKey_) + " " + std::to_string(osdLeft_));
    writeConf("Osd", "keySizePx", std::to_string(osdKey_));
    writeConf("Osd", "leftOffsetPx", std::to_string(osdLeft_));
}

namespace {
// Each slider: its range, keyed by the id's tail.
SliderRange desktopRange(const std::string &t, int maxOffset) {
    if (t == "opacity") return {0, 100, 5, 0};
    if (t == "breadth") return {32, 42, 2, 0};
    if (t == "islandicon") return {20, 44, 2, 0};
    if (t == "sideicon") return {28, 64, 2, 0};
    if (t == "osdkey") return {24, 160, 1, 0};
    if (t == "osdleft") return {0, float(std::max(1, maxOffset)), 1, 0};
    return {0, 1, 1, 0};
}
}  // namespace

void App::desktopSlider(const std::string &tail, const Event &e) {
    if (readOnly_) return;
    std::string key = tail;
    int v;
    SliderRange r = desktopRange(key, desktopOsdMaxOffset());
    if (key.rfind("stylepx", 0) == 0) {
        r = {16, 160, 1, 0};
        for (const auto &s : barStylesInstalled_)
            if (s.id == barStyle_) r = {float(s.min), float(s.max), 1, 0};
    }
    if (const size_t tk = tail.find("/tick/"); tk != std::string::npos) {
        key = tail.substr(0, tk);
        if (key != "stylepx") r = desktopRange(key, desktopOsdMaxOffset());
        v = int(std::lround(std::strtof(tail.c_str() + tk + 6, nullptr)));
    } else {
        desktopDragKey_ = key;
        const float raw = sliderValue(e, r);
        v = int(std::lround(std::clamp(std::round(raw / r.step) * r.step, r.from, r.to)));
    }
    v = std::clamp(v, int(r.from), int(r.to));
    if (key == "stylepx") {  // the plugin bar's height: its own range, not desktopRange's
        if (v == barStyleHeight_) return;
        barStyleHeight_ = v;
        wmSend("SET_BAR_STYLE_HEIGHT " + std::to_string(v));
        dirty_ = true;
        return;
    }
    if (pluginBarInUse() && key == "breadth") return;  // the built-in bar's: off while a plugin's is in use
    if (key == "opacity") {
        if (!desktopShowWidgets_) return;
        desktopWidgetOpacity_ = v / 100.f;
        saveDesktopConfig();
    } else if (key == "breadth") {
        if (v == dockWidth_) return;
        dockWidth_ = v;
        wmSend("SET_DOCK_WIDTH " + std::to_string(v));
    } else if (key == "sideicon") {
        if (v == sideIcon_) return;
        sideIcon_ = v;
        wmSend("SET_SIDE_ICON " + std::to_string(v));
    } else if (key == "islandicon") {
        if (v == islandIcon_) return;
        islandIcon_ = v;
        wmSend("SET_ISLAND_ICON " + std::to_string(v));
    } else if (key == "osdkey") {
        if (v == osdKey_) return;
        osdKey_ = v;
        desktopSendOsdPlace();
    } else if (key == "osdleft") {
        if (v == desktopOsdOffset() && osdLeft_ >= 0) return;
        osdLeft_ = v;
        desktopSendOsdPlace();
    } else {
        return;
    }
    dirty_ = true;
}

bool App::desktopClick(const Event &e) {
    std::string t;
    if (!e.under("desktop/", &t)) return false;
    if (t.size() > 3 && t.compare(t.size() - 3, 3, "/sw") == 0) t.resize(t.size() - 3);
    if (readOnly_) return true;
    auto saveSteps = [&](int k) {
        osdSteps_[k] = sanitizeCurve(osdSteps_[k]);
        writeConf("Osd", std::string("steps\\") + kStepKinds[k], "\"" + encodeCurve(osdSteps_[k]) + "\"");
    };
    std::string rest;
    if (t == "showIcons") { desktopShowIcons_ = !desktopShowIcons_; saveDesktopConfig(); }
    else if (t == "showWidgets") { desktopShowWidgets_ = !desktopShowWidgets_; saveDesktopConfig(); }
    else if (t == "floating") setPointerPref("floating_windows", pointerPref("floating_windows") != 0 ? 0 : 1);
    else if (t == "floatingStart") {
        if (pointerPref("floating_windows") != 0) setPointerPref("floating_start", pointerPref("floating_start") != 0 ? 0 : 1);
    }
    else if (t == "x11Floating") {
        if (pointerPref("floating_windows") != 0) setPointerPref("x11_floating", pointerPref("x11_floating") != 0 ? 0 : 1);
    }
    else if (e.under("desktop/qa/", &rest)) {
        if (rest.size() > 3 && rest.compare(rest.size() - 3, 3, "/sw") == 0) rest.resize(rest.size() - 3);
        setBarPin(rest, !stillwater::svc::launcher::barActionPinned(rest));
    }
    else if (e.under("desktop/status/", &rest)) {
        const auto slash = rest.find('/');
        if (slash != std::string::npos) stillwater::svc::launcher::setStatusIconMode(rest.substr(0, slash), rest.substr(slash + 1));
    }
    else if (t.rfind("slider/", 0) == 0) desktopSlider(t.substr(7), e);
    else if (pluginBarInUse() && (e.under("desktop/dock/layout/", &rest) || e.under("desktop/dock/style/", &rest) ||
                                    e.under("desktop/dock/edge/", &rest))) {
        return true;  // the built-in bar's settings stand aside while a plugin's bar is in use
    } else if (e.under("desktop/plugbar/use/", &rest)) {
        barStyle_ = rest;
        barStyleHeight_ = 0;
        barStyleFloat_ = false;
        wmSend("SET_BAR_STYLE " + rest + " " + barEdge_);
        refreshDesktopWm();
    } else if (t == "plugbar/float" || t == "plugbar/float/sw") {
        barStyleFloat_ = !barStyleFloat_;
        wmSend(std::string("SET_BAR_STYLE_FLOAT ") + (barStyleFloat_ ? "1" : "0"));
        dirty_ = true;
    } else if (t == "plugbar/shrink" || t == "plugbar/shrink/sw") {
        barStyleShrink_ = !barStyleShrink_;
        wmSend(std::string("SET_BAR_STYLE_SHRINK ") + (barStyleShrink_ ? "1" : "0"));
        dirty_ = true;
    } else if (t == "plugbar/builtin") {
        barStyle_ = shellLayout_;
        wmSend("SET_BAR_STYLE builtin");  // as it was before the plugin's
        refreshDesktopWm();
    } else if (e.under("desktop/plugbar/row/", &rest) || e.under("desktop/plugbar/why/", &rest)) {
        navigate("plugins/" + rest);  // the plugin's own page: what it is, what it may do
    } else if (e.under("desktop/plugbar/on/", &rest)) {
        // A turned-off plugin's style: turned on as the Plugins page does (its permissions asked first).
        if (const auto *p = pkgFind(rest); p && p->error.empty()) {
            if (p->manifest.permissions == 0) pkgSetEnabled(rest, true, 0);
            else {
                pkgConsent_ = rest;
                pkgDetail_.clear();
                navigate("plugins");
            }
        }
    } else if (e.under("desktop/dock/layout/", &rest)) {
        if (rest != "sidebar" && rest != "topbar" && rest != "bottombar") return true;
        shellLayout_ = rest;
        barStyle_ = rest;
        wmSend("SET_SHELL_LAYOUT " + rest);
        if (rest == "topbar") wmSend("SET_SHELL_COMPACT 1");
    } else if (e.under("desktop/dock/barstyle/", &rest)) {
        // An installed style, or none: the built-in the Layout row shows.
        if (rest == "none") {
            barStyle_ = shellLayout_;
            wmSend(shellLayout_ == "sidebar" ? "SET_SIDEBAR_STYLE " + sideStyle_ + " " + barEdge_ : "SET_SHELL_LAYOUT " + shellLayout_);
        } else {
            barStyle_ = rest;
            wmSend("SET_BAR_STYLE " + rest + " " + barEdge_);
        }
        refreshDesktopWm();
    } else if (e.under("desktop/dock/style/", &rest)) {
        if (rest != "islands" && rest != "bar") return true;
        sideStyle_ = rest;
        wmSend("SET_SIDEBAR_STYLE " + sideStyle_ + " " + barEdge_);
    } else if (e.under("desktop/dock/edge/", &rest)) {
        if (rest != "right" && rest != "left") return true;
        barEdge_ = rest;
        wmSend("SET_SIDEBAR_STYLE " + sideStyle_ + " " + barEdge_);
    } else if (t == "osd/align") {
        osdAlignToKeys_ = !osdAlignToKeys_;
        wmSend(std::string("SHELL_OSD align ") + (osdAlignToKeys_ ? "1" : "0"));
        writeConf("Osd", "alignToKeys", osdAlignToKeys_ ? "true" : "false");
        if (!osdAlignToKeys_) osdPreviewWanted_ = false;
        desktopPageShown(true);
    } else if (t == "osd/preview") {
        osdPreviewWanted_ = !osdPreviewWanted_;
        desktopPageShown(true);
    } else if (t == "osd/key/dec" || t == "osd/key/inc") {
        osdKey_ += t.back() == 'c' && t[t.size() - 2] == 'n' ? 1 : -1;
        desktopSendOsdPlace();
    } else if (t == "osd/left/dec" || t == "osd/left/inc") {
        osdLeft_ = std::clamp(desktopOsdOffset() + (t == "osd/left/inc" ? 1 : -1), 0, desktopOsdMaxOffset());
        desktopSendOsdPlace();
    } else if (t == "osd/center") {
        osdLeft_ = -1;
        desktopSendOsdPlace();
    } else if (e.under("desktop/steps/", &rest)) {
        // <kind>/add | <kind>/reset | <kind>/<i>/up/dec|inc | <kind>/<i>/step/dec|inc | <kind>/<i>/del
        const int k = std::clamp(std::atoi(rest.c_str()), 0, 2);
        const std::string op = rest.substr(std::min(rest.size(), rest.find('/') + 1));
        Curve &c = osdSteps_[k];
        if (op == "add") {
            // Split the last range in half; the new one gets the finer step.
            const int n = int(c.size()), lo = n > 1 ? c[n - 2].first : 0;
            if (100 - lo < 2) return true;
            const int last = c.back().second;
            c.back() = {int(std::lround((lo + 100) / 2.0)), std::max(1, last / 2)};
            c.push_back({100, last});
        } else if (op == "reset") {
            c = defaultCurve(k);
        } else {
            const int i = std::atoi(op.c_str());
            if (i < 0 || i >= int(c.size())) return true;
            const std::string what = op.substr(std::min(op.size(), op.find('/') + 1));
            const int lo = i > 0 ? c[i - 1].first : 0;
            const int hi = i + 1 < int(c.size()) ? c[i + 1].first : 101;
            const bool last = i == int(c.size()) - 1;
            if (what == "del") { if (c.size() > 1) c.erase(c.begin() + i); }
            else if (what == "up/dec" && !last) c[i].first = std::max(lo + 1, c[i].first - 1);
            else if (what == "up/inc" && !last) c[i].first = std::min(hi - 1, c[i].first + 1);
            else if (what == "step/dec") c[i].second = std::max(1, c[i].second - 1);
            else if (what == "step/inc") c[i].second = std::min(std::max(1, c[i].first - lo), c[i].second + 1);
        }
        saveSteps(k);
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

namespace {

// Shared drawing for the three sections.
struct Draw {
    Ui &ui;
    float x, w;
    const Palette &P;

    float textW(float tw) const { return std::max(80.f, w - 2 * kPad - 28 - tw - 12); }
    // A SettingRow whose control (width tw) sits at the right: its height for `desc`.
    float rowH(const std::string &desc, float tw) const {
        if (desc.empty()) return 56;
        const auto ls = wrap(ui, desc, type::bodySmall, textW(tw), 4);
        return std::max(56.f, 34 + 18.f * float(ls.size()) + 10);
    }
    // Draws it; returns the control's left x (centre y in cy).
    float row(float y, const std::string &icon, const std::string &title, const std::string &desc, float tw, float &cy,
              bool enabled = true) const {
        const float h = rowH(desc, tw);
        float tl = x + kPad;
        if (!icon.empty()) {
            glyph(ui, icon, tl + 10, y + 22 + (desc.empty() ? 6 : 0), 20, enabled ? P.primary : fade(P.colorOnSurface, 0.38f));
            tl += 28;
        }
        const float tW = w - (tl - x) - kPad - tw - 12;
        label(ui, title, {tl, desc.empty() ? y + 17 : y + 12, tW, 22}, type::titleSmall,
              enabled ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f));
        if (!desc.empty())
            lines(ui, wrap(ui, desc, type::bodySmall, tW, 4), tl, y + 46, 18, type::bodySmall,
                  enabled ? P.colorOnSurfaceVariant : fade(P.colorOnSurface, 0.38f));
        cy = y + h / 2;
        return x + w - kPad - tw;
    }
    void divider(float &y) const { fill(ui, {x + kPad, y, w - 2 * kPad, 1}, 0, fade(P.outlineVariant, 0.35f)); y += 1; }
    static float sliderH(const std::string &desc) { return desc.empty() ? 86.f : 102.f; }
    // A SliderRow: icon, title, value pill, description, a seek bar with min/max labels at its ends.
    void slider(float &y, const std::string &id, const std::string &icon, const std::string &title, const std::string &desc,
                const std::string &value, SliderRange r, const std::string &minLabel, const std::string &maxLabel,
                bool en = true) const {
        const PillSpec vp{.text = value, .compact = true, .enabled = false, .flags = 0};
        const float vw = pillWidth(ui, vp), rightX = x + w - kPad - vw;
        rect(ui, {rightX, y + 12, vw, 24}, 12, en ? P.secondaryContainer : fade(P.surfaceContainerHighest, 0.7f));
        label(ui, value, {rightX, y + 12, vw, 24}, type::labelSmall,
              en ? P.colorOnSecondaryContainer : fade(P.colorOnSurface, 0.45f), Align::Center);
        float tl = x + kPad;
        if (!icon.empty()) {
            glyph(ui, icon, tl + 10, y + 22, 20, en ? P.primary : fade(P.colorOnSurface, 0.38f));
            tl += 28;
        }
        const float tw = std::max(80.f, rightX - tl - 8);
        label(ui, title, {tl, y + 12, tw, 22}, type::titleSmall, en ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f));
        if (!desc.empty())
            label(ui, desc, {tl, y + 32, tw, 18}, type::bodySmall, en ? P.colorOnSurfaceVariant : fade(P.colorOnSurface, 0.38f));
        const float from = r.from, to = r.to;
        seekBar(ui, id, {x + kPad, y + (desc.empty() ? 36.f : 52.f), std::max(120.f, w - 2 * kPad), 26}, {
            .range = r,
            .scaleShown = true,
            .scaleAlways = true,
            .scaleText = [=](float v) { return v <= from ? minLabel : v >= to ? maxLabel : std::to_string(int(v)); },
            .scaleMarks = {from, to},
            .enabled = en,
        });
        y += sliderH(desc);
    }
    // Stepper: [-] value [+]; its width.
    static float stepperW(float mid) { return 2 * kBtn + mid; }
    void stepper(const std::string &id, float sx, float cy, float mid, const std::string &txt, bool canDec, bool canInc,
                 bool en = true) const {
        const float sy = cy - kBtn / 2;
        iconButton(ui, id + "/dec", sx, sy, {.icon = "remove", .size = kBtn, .zoomHover = true, .enabled = en && canDec});
        label(ui, txt, {sx + kBtn, sy, mid, kBtn}, type::bodyMedium, en ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f),
              Align::Center);
        iconButton(ui, id + "/inc", sx + kBtn + mid, sy, {.icon = "add", .size = kBtn, .zoomHover = true, .enabled = en && canInc});
    }
    void group(float &y, const std::string &text) const {
        label(ui, text, {x + 4, y, w - 8, 24}, type::titleSmall, P.primary);
        y += 30;
    }
    void para(float &y, const std::string &text) const {
        y = lines(ui, wrap(ui, text, type::bodySmall, w - 8, 8), x + 4, y + 13, 18, type::bodySmall, P.colorOnSurfaceVariant) + 10;
    }
};

}  // namespace

// Desktop > Bar: every bar in one list, the built-in first, and under it the settings of the one in use. Those are the
// built-in's own rows, or a page the plugin draws (a bar style's "settingsPage": plugin_ui.hpp), or rows made from its
// manifest when it draws none or its page fails. Choosing a bar, permissions and turning a plugin on stay here, so there is
// always a way to another bar.
void App::desktopDock(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const Draw d{ui_, x, w, P};
    struct Row {
        std::string id, title, about, note, package;  // package "": the built-in
        bool on = true, inUse = false;
        bool asks = false;  // on, with permissions not given yet
        bool away = false;  // on, but not running: its page says why
    };
    const auto styleId = [](const std::string &package, const std::string &style) {
        std::string sid = "ext-" + package + "-" + style;
        std::replace(sid.begin(), sid.begin() + std::ptrdiff_t(4 + package.size()), '.', '-');
        return sid;
    };
    pkgRefresh(false);
    const bool plugged = pluginBarInUse();
    std::vector<Row> rows{{"", "Built-in", "A sidebar, or a bar along the top or the bottom", "", "", true, !plugged}};
    const BarStyleChoice *now = nullptr;
    for (const auto &s : barStylesInstalled_) {
        Row r{s.id, s.title, s.description, "From " + (s.packageName.empty() ? s.package : s.packageName), s.package, true, s.id == barStyle_};
        const auto *p = pkgFind(s.package);
        r.asks = p && (p->manifest.permissions & ~pkgEnabled_.granted(s.package)) != 0;
        if (p && stillwater::plugins::confined(*p)) r.note += " \u00b7 Private: it sees your apps and windows, and can't send anything out";
        else if (s.sealed) r.note += " \u00b7 Sealed: it never sees your apps or theme";
        if (r.inUse) now = &s;
        rows.push_back(std::move(r));
    }
    // The other plugins' styles, from their manifests: a turned-off one's offered with Turn on, and one that is on but
    // gave no style (it didn't start, or still starts) said to be so, never left out.
    for (const auto &p : pkgs_) {
        if (!p.error.empty()) continue;
        const bool on = pkgEnabled_.enabled(p.manifest.id);
        for (const auto &b : p.manifest.barStyles) {
            const std::string sid = styleId(p.manifest.id, b.id);
            if (on && std::any_of(barStylesInstalled_.begin(), barStylesInstalled_.end(), [&](const auto &s) { return s.id == sid; })) continue;
            Row r{sid, b.title.empty() ? b.id : b.title, b.description, "", p.manifest.id, on, false};
            const auto st = pkgStatus_.find(p.manifest.id);
            r.asks = on && (p.manifest.permissions & ~pkgEnabled_.granted(p.manifest.id)) != 0;
            r.away = on && !r.asks;
            r.note = "From " + (p.manifest.name.empty() ? p.manifest.id : p.manifest.name) + " \u00b7 " +
                     (!on ? "the plugin is turned off" : r.asks ? "it waits for your permission"
                      : st != pkgStatus_.end() && !st->second.error.empty() ? "it didn't start" : "it is starting");
            rows.push_back(std::move(r));
        }
    }

    section("dock", "Bar", x, y, w);
    sectionY_["pluginbars"] = sectionY_["dock"];  // what the plugins' part was called: links to it still land here
    if (rows.size() > 1) {
        label(ui_, "Choose a bar. Its settings are below the list.", {x + 4, y - 6, w - 8, 22}, type::bodyMedium, P.colorOnSurfaceVariant);
        y += 24;
        namespace preview = stillwater::plugins::preview;
        const auto rowH = [](const Row &r) { return r.note.empty() ? 72.f : 88.f; };
        float total = float(rows.size() - 1);
        for (const Row &r : rows) total += rowH(r);
        card({x, y, w, total});
        for (size_t i = 0; i < rows.size(); ++i) {
            const Row &r = rows[i];
            const float h = rowH(r);
            if (i) d.divider(y);
            const bool details = r.away && !r.inUse;
            const PillSpec pill{.text = r.inUse ? "In use" : r.asks ? "Allow..." : details ? "Details" : r.on ? "Use" : "Turn on",
                                .variant = r.inUse || details ? PillVariant::Tonal : PillVariant::Filled, .compact = true, .enabled = !r.inUse && !readOnly_};
            const float pw = pillWidth(ui_, pill);
            const Box in{x + 4, y + 4, w - 8, h - 8};
            const Box slot = listRow(ui_, r.package.empty() ? "desktop/plugbar/builtin" : "desktop/plugbar/row/" + r.package, in,
                                     {.leftPadding = preview::kRowLead, .trailingWidth = pw, .flags = r.package.empty() && r.inUse ? 0u : uint32_t(kClick)});
            const Box square = preview::rowSquare(in);
            const float seen = r.away || !r.on ? 0.5f : 1.f;
            const auto *p = r.package.empty() ? nullptr : pkgFind(r.package);
            if (p) preview::tile(ui_, square, p->manifest, p->dir, seen);
            else preview::tile(ui_, square, r.package.empty() ? "dashboard" : "toolbar", seen);
            const float tx = in.x + preview::kRowLead, tw = std::max(60.f, slot.right() - pw - 12 - tx);
            const float ty = in.cy() - (r.note.empty() ? 21.f : 30.f);
            label(ui_, r.title, {tx, ty, tw, 22}, type::titleSmall, fade(P.colorOnSurface, seen));
            label(ui_, r.about, {tx, ty + 22, tw, 20}, type::bodySmall, fade(P.colorOnSurfaceVariant, seen));
            if (!r.note.empty()) label(ui_, r.note, {tx, ty + 41, tw, 18}, type::labelSmall, fade(P.colorOnSurfaceVariant, 0.8f));
            pillButton(ui_, r.inUse ? "desktop/plugbar/inuse" : r.package.empty() ? "desktop/plugbar/builtin" : details ? "desktop/plugbar/why/" + r.package
                            : r.on && !r.asks ? "desktop/plugbar/use/" + r.id : "desktop/plugbar/on/" + r.package,
                       slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
            y += h;
        }
        y += 16;
        d.group(y, now ? now->title : plugged ? "The bar in use" : "Built-in");
    }
    if (now) desktopPluginBar(*now, x, y, w);
    else if (!plugged) desktopBuiltinBar(x, y, w);
    y += 24;
}

// The built-in bar's settings: its layout, and for the sidebar its look and edge.
void App::desktopBuiltinBar(float x, float &y, float w) {
    const Draw d{ui_, x, w, ui_.pal()};
    const bool topBar = shellLayout_ == "topbar", bottomBar = shellLayout_ == "bottombar";
    const bool sideBar = !topBar && !bottomBar && sideStyle_ == "bar";
    const std::string edgeWord = barEdge_ == "left" ? "left" : "right";

    const std::vector<Segment> layouts = {{"sidebar", "Sidebar"}, {"topbar", "Top bar"}, {"bottombar", "Bottom bar"}};
    const float lw = segmentedWidth(ui_, layouts);
    const std::string ld = topBar
        ? "One strip flush with the top edge: the launcher and app icons, the clock with what's playing, the status icons and the quick menu. Panels drop out of the strip itself."
        : bottomBar
        ? "One thin bar along the bottom edge: the launcher and app icons at the left, what's playing, the status icons and the clock at the right. Panels drop out of the bar itself."
        : "Along the left or right edge: the clock, the status icons, what's playing, and the dock with its buttons.";
    const float lh = d.rowH(ld, lw);
    // The sidebar's look: its islands, or one edge-to-edge bar on the right or left edge.
    const std::vector<Segment> styles = {{"islands", "Islands"}, {"bar", "Bar"}};
    const std::vector<Segment> edges = {{"left", "Left"}, {"right", "Right"}};
    const float stw = segmentedWidth(ui_, styles), ew = segmentedWidth(ui_, edges);
    const std::string sd = sideBar ? "One bar edge to edge, the islands' contents where they were. Panels drop out of the bar itself."
                                   : "Each part a card of its own, the panels opening beside them.";
    const std::string ed = barEdge_ == "left" ? "Down the left edge, the clock at the top: the right edge mirrored."
                                              : "Down the right edge, the clock at the top.";
    const float sh = (topBar || bottomBar) ? 0.f : d.rowH(sd, stw) + 1;
    const float eh = (topBar || bottomBar) ? 0.f : d.rowH(ed, ew) + 1;
    const float rest = topBar ? 0.f : 1.f + sh + eh + Draw::sliderH("");
    card({x, y, w, lh + rest});
    float cy;
    const float cx = d.row(y, "dashboard", "Layout", ld, lw, cy);
    segmented(ui_, "desktop/dock/layout", cx, cy - 18, layouts, topBar ? "topbar" : bottomBar ? "bottombar" : "sidebar", true);
    y += lh;
    if (topBar) return;
    d.divider(y);
    if (!bottomBar) {
        const float sx = d.row(y, "view_column", "Style", sd, stw, cy);
        segmented(ui_, "desktop/dock/style", sx, cy - 18, styles, sideBar ? "bar" : "islands", true);
        y += sh - 1;
        d.divider(y);
        const float ex = d.row(y, "border_outer", "Edge", ed, ew, cy);
        segmented(ui_, "desktop/dock/edge", ex, cy - 18, edges, edgeWord, true);
        y += eh - 1;
        d.divider(y);
    }
    if (!bottomBar) {
        const int now = sideBar ? sideIcon_ : islandIcon_, px = now > 0 ? now : sideBar ? 42 : 32;
        const SliderRange r = sideBar ? SliderRange{28, 64, 2, float(px)} : SliderRange{20, 44, 2, float(px)};
        d.slider(y, sideBar ? "desktop/slider/sideicon" : "desktop/slider/islandicon", "apps", "App icon size", "", std::to_string(px) + " px", r, sideBar ? "28" : "20",
                 sideBar ? "64" : "44", now > 0);
        return;
    }
    const int bw = std::clamp(dockWidth_, 32, 42);
    d.slider(y, "desktop/slider/breadth", "width", "Breadth", "", std::to_string(bw) + " px", {32, 42, 2, float(bw)}, "32", "42");
}

// A plugin's bar's settings: its own page, else rows for its height, up to four of its settings, and what the host does for it.
void App::desktopPluginBar(const BarStyleChoice &s, float x, float &y, float w) {
    namespace pl = stillwater::plugins;
    const auto &P = ui_.pal();
    const Draw d{ui_, x, w, P};
    const auto *p = pkgFind(s.package);
    std::vector<const pl::SettingDecl *> settings;
    if (p)
        for (const auto &b : p->manifest.barStyles) {
            std::string sid = "ext-" + p->manifest.id;
            std::replace(sid.begin(), sid.end(), '.', '-');
            if (sid + "-" + b.id != s.id) continue;
            if (!b.settingsPage.empty()) {
                if (plugUi(*p, b.settingsPage, x, y, w)) return;
                label(ui_, "The page this bar draws here didn't load. These are its standard settings.", {x + 4, y - 4, w - 8, 22}, type::bodySmall, P.colorOnSurfaceVariant);
                y += 24;
            }
            for (const std::string &k : b.hints.settings)
                if (const auto *decl = p->manifest.setting(k)) settings.push_back(decl);
        }
    const auto settingH = [](const pl::SettingDecl &k) { return k.type == pl::Value::Boolean ? 64.f : Draw::sliderH("") + 1; };
    float total = Draw::sliderH("") + (s.floats ? 64 : 0) + (s.flights ? 64 : 0);
    for (const auto *k : settings) total += settingH(*k);
    card({x, y, w, total});
    const int h = std::clamp(barStyleHeight_ > 0 ? barStyleHeight_ : s.thickness, s.min, s.max);
    d.slider(y, "desktop/slider/stylepx", "height", "Height", "", std::to_string(h) + " px", {float(s.min), float(s.max), 1, float(h)},
             std::to_string(s.min), std::to_string(s.max), !readOnly_);
    for (const auto *k : settings) {
        d.divider(y);
        const auto v = pkgValue(s.package, *k);
        const std::string at = "pkgset/" + s.package + "/" + k->key;
        const float top = y;
        if (v && k->type == pl::Value::Boolean) {
            float ky;
            const float kx = d.row(y, "tune", k->title, "", kSwitchW, ky);
            toggleSwitch(ui_, at + "/sw", kx, ky - kSwitchH / 2.f, v->b, !readOnly_);
        } else if (v) {
            const bool whole = k->type == pl::Value::Integer;
            const auto text = [&](double n) {
                char b[32];
                std::snprintf(b, sizeof b, whole ? "%.0f" : "%.2f", n);
                return b + (k->unit.empty() ? "" : k->unit == "%" ? k->unit : " " + k->unit);
            };
            const double at0 = whole ? double(v->i) : v->n;
            d.slider(y, at + "/slider", "tune", k->title, "", text(at0), {float(*k->min), float(*k->max), whole ? 1.f : float((*k->max - *k->min) / 100.0), float(at0)},
                     text(*k->min), text(*k->max), !readOnly_);
        }
        y = top + settingH(*k) - 1;
    }
    const auto hostSwitch = [&](const char *id, const char *icon, const char *title, const char *desc, bool on) {
        d.divider(y);
        float cy;
        const float sx = d.row(y, icon, title, desc, kSwitchW, cy);
        toggleSwitch(ui_, std::string("desktop/plugbar/") + id + "/sw", sx, cy - kSwitchH / 2.f, on, !readOnly_);
        y += 63;
    };
    if (s.floats) hostSwitch("float", "vertical_align_bottom", "Hide until needed", "Windows use its room. It comes out at the screen's edge, and while you switch or drag.", barStyleFloat_);
    if (s.flights) hostSwitch("shrink", "close_fullscreen", "Shrink windows to their icon", "They minimize straight into it, and not the way this bar animates them.", barStyleShrink_);
}

void App::desktopStepCard(int k, float x, float &y, float w) {
    const auto &P = ui_.pal();
    const Draw d{ui_, x, w, P};
    static const struct { const char *title, *icon; } kinds[3] = {
        {"Screen brightness", "brightness_high"}, {"Keyboard backlight", "keyboard"}, {"Volume", "volume_up"}};
    const Curve &c = osdSteps_[k];
    const auto levels = curveLevels(c);
    const std::string base = "desktop/steps/" + std::to_string(k);
    const PillSpec add{.text = "Add range", .icon = "add", .variant = PillVariant::Tonal, .zoomHover = true};
    const PillSpec reset{.text = "Reset", .icon = "restart_alt", .variant = PillVariant::Tonal, .zoomHover = true};
    const float aw = pillWidth(ui_, add), rw = pillWidth(ui_, reset), tw = aw + 8 + rw;
    const std::string desc = std::to_string(levels.size() - 1) + " presses from 0 to 100%";
    const float hh = d.rowH(desc, tw), tierH = 48;
    card({x, y, w, hh + 36 + tierH * float(c.size())});

    float cy;
    const float cx = d.row(y, kinds[k].icon, kinds[k].title, desc, tw, cy);
    pillButton(ui_, base + "/add", cx, cy - 16, add);
    pillButton(ui_, base + "/reset", cx + aw + 8, cy - 16, reset);
    y += hh;

    // Levels strip: tier ranges tinted, a tick per reachable level.
    const float sx = x + 56, sw = w - 56 - kPad;
    int lo = 0;
    for (size_t i = 0; i < c.size(); ++i) {
        rect(ui_, {sx + sw * lo / 100.f, y + 4, sw * float(c[i].first - lo) / 100.f, 12}, 3,
             i % 2 == 0 ? P.secondaryContainer : P.primaryContainer);
        lo = c[i].first;
    }
    for (int lv : levels) fill(ui_, {std::round(sx + sw * lv / 100.f) - 0.5f, y + 2, 1, 16}, 0, fade(P.colorOnSurface, 0.55f));
    label(ui_, "0", {sx, y + 19, 40, 12}, type::labelSmall, P.colorOnSurfaceVariant);
    label(ui_, "100%", {sx + sw - 40, y + 19, 40, 12}, type::labelSmall, P.colorOnSurfaceVariant, Align::Right);
    y += 36;

    for (size_t i = 0; i < c.size(); ++i) {
        const int tlo = i > 0 ? c[i - 1].first : 0;
        const int thi = i + 1 < c.size() ? c[i + 1].first : 101;
        const bool last = i + 1 == c.size();
        fill(ui_, {x + kPad, y, w - 2 * kPad, 1}, 0, fade(P.outlineVariant, 0.6f));
        const float rcy = y + tierH / 2;
        const std::string id = base + "/" + std::to_string(i);
        float rx = x + 56;
        label(ui_, std::to_string(tlo) + "% up to", {rx, rcy - 10, 72, 20}, type::bodyMedium, P.colorOnSurfaceVariant);
        rx += 82;
        d.stepper(id + "/up", rx, rcy, 52, std::to_string(c[i].first) + "%", c[i].first > tlo + 1, c[i].first < thi - 1, !last);
        rx += Draw::stepperW(52) + 10;
        label(ui_, "by", {rx, rcy - 10, 20, 20}, type::bodyMedium, P.colorOnSurfaceVariant);
        rx += 30;
        d.stepper(id + "/step", rx, rcy, 96, std::to_string(c[i].second) + "% / press", c[i].second > 1,
                  c[i].second < std::max(1, c[i].first - tlo));
        if (c.size() > 1)
            iconButton(ui_, id + "/del", x + w - kPad - 30, rcy - 15, {.icon = "delete", .size = 30, .zoomHover = true});
        y += tierH;
    }
    y += 16;
}

// Desktop > Window arrangement: full UI mode (plugin roles/floating.cpp; input.conf).
void App::desktopWindows(float x, float &y, float w) {
    const Draw d{ui_, x, w, ui_.pal()};
    section("arrangement", stillwater::i18n::tr("settings.desktop.arrangement", "Window arrangement"), x, y, w);
    const bool on = pointerPref("floating_windows") != 0;
    const ListRowSpec rows[] = {
        {.icon = "stacks", .text = stillwater::i18n::tr("settings.desktop.floating", "Experimental full UI mode"),
         .supportingText = stillwater::i18n::tr("settings.desktop.floating.desc", "Each workspace is tiled or floating: a button on the bar switches it"),
         .zoomHover = true, .trailingWidth = kSwitchW, .flags = kClick},
        {.icon = "flip_to_front", .text = stillwater::i18n::tr("settings.desktop.floatingStart", "Start workspaces floating"),
         .supportingText = stillwater::i18n::tr("settings.desktop.floatingStart.desc", "New workspaces open floating instead of tiled"),
         .zoomHover = true, .enabled = on, .trailingWidth = kSwitchW, .flags = on ? kClick : 0u},
        {.icon = "open_in_new", .text = stillwater::i18n::tr("settings.desktop.x11Floating", "Float X11 apps"),
         .supportingText = stillwater::i18n::tr("settings.desktop.x11Floating.desc", "Apps such as Zoom place their own windows: they open on a floating workspace"),
         .zoomHover = true, .enabled = on, .trailingWidth = kSwitchW, .flags = on ? kClick : 0u}};
    const char *const ids[] = {"desktop/floating", "desktop/floatingStart", "desktop/x11Floating"};
    const float h = listRowHeight(rows[0]) + 8;
    card({x, y, w, 3 * h + 2});
    for (int i = 0; i < 3; ++i) {
        if (i) d.divider(y);
        const std::string id = ids[i];
        const Box slot = listRow(ui_, id, {x + 4, y + 4, w - 8, h - 8}, rows[i]);
        toggleSwitch(ui_, id + "/sw", slot.x, slot.cy() - kSwitchH / 2, i == 2 ? pointerPref("x11_floating") != 0 : i ? pointerPref("floating_start") != 0 : on, i ? on : true, false);
        y += h;
    }
    y += 8;
    d.para(y, stillwater::i18n::tr("settings.desktop.floating.note",
        "An experiment: still being worked on. The button is just before the bar's home icon and shows how the workspace in view is arranged. "
        "Holding a window on an empty part of the bar switches it too. Hold it at the screen's edge and the next workspace opens, tiled if it is new; "
        "hold on to see them all. Floating windows are resized by their edges. Extra monitors keep tiling."));
    y += 24;
}

void App::desktopOsd(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const Draw d{ui_, x, w, P};
    section("osd", "On-screen display", x, y, w);
    d.para(y, "What the volume and brightness keys show: a popup at the bottom centre of the main monitor.");
    y += 6;

    // The switches: above the keys, and with that on, the preview to line them up by.
    std::vector<ListRowSpec> rows{{.icon = "keyboard", .text = "Line up with Chromebook keys",
                                   .supportingText = "Shows each popup right above its keys, on the built-in display. For a Chromebook's top row.",
                                   .zoomHover = true, .trailingWidth = kSwitchW, .flags = kClick}};
    if (osdAlignToKeys_)
        rows.push_back({.icon = "visibility", .text = "Show alignment preview",
                        .supportingText = "Keeps both popups on screen while you adjust them.",
                        .zoomHover = true, .trailingWidth = kSwitchW, .flags = kClick});
    float rowsH = float(rows.size()) - 1;
    for (const ListRowSpec &r : rows) rowsH += listRowHeight(r) + 8;
    card({x, y, w, rowsH});
    for (size_t i = 0; i < rows.size(); ++i) {
        if (i) d.divider(y);
        const std::string id = i ? "desktop/osd/preview" : "desktop/osd/align";
        const float rh = listRowHeight(rows[i]) + 8;
        const Box slot = listRow(ui_, id, {x + 4, y + 4, w - 8, rh - 8}, rows[i]);
        toggleSwitch(ui_, id + "/sw", slot.x, slot.cy() - kSwitchH / 2, i ? osdPreviewWanted_ : osdAlignToKeys_, true, false);
        y += rh;
    }
    y += 24;

    if (osdAlignToKeys_) {
        d.group(y, "Placement");
        const int maxOff = desktopOsdMaxOffset(), off = desktopOsdOffset();
        const std::string kd = "Width of one media key, gap included. Brightness spans 2 keys, volume 3.";
        const std::string ld = "From the screen's left edge to the brightness-down key.";
        const PillSpec center{.text = "Center", .variant = PillVariant::Tonal, .zoomHover = true, .enabled = osdLeft_ >= 0};
        const float stW = Draw::stepperW(72), cw = pillWidth(ui_, center);
        card({x, y, w, Draw::sliderH(kd) + 1 + 56 + 1 + Draw::sliderH(ld) + 1 + 56});
        d.slider(y, "desktop/slider/osdkey", "keyboard", "Key size", kd, std::to_string(osdKey_) + " px",
                 {24, 160, 1, float(osdKey_)}, "24", "160");
        d.divider(y);
        float cy;
        float cx = d.row(y, "", "Fine-tune key size", "", stW, cy);
        d.stepper("desktop/osd/key", cx, cy, 72, std::to_string(osdKey_) + " px", osdKey_ > 24, osdKey_ < 160);
        y += 56;
        d.divider(y);
        d.slider(y, "desktop/slider/osdleft", "format_indent_increase", "Distance from left edge", ld, std::to_string(off) + " px",
                 {0, float(std::max(1, maxOff)), 1, float(off)}, "0", std::to_string(maxOff), maxOff > 0);
        d.divider(y);
        cx = d.row(y, "", "Fine-tune position", "", stW + 8 + cw, cy);
        d.stepper("desktop/osd/left", cx, cy, 72, std::to_string(off) + " px", off > 0, off < maxOff);
        pillButton(ui_, "desktop/osd/center", cx + stW + 8, cy - 16, center);
        y += 56 + 24;
    }

    d.group(y, "Key steps");
    d.para(y, "How far one press moves each setting. Split 0–100% into ranges with their own step, e.g. fine 1% steps near the bottom and bigger ones above. A step never jumps past the end of its range.");
    for (int k = 0; k < 3; ++k) desktopStepCard(k, x, y, w);
}

}  // namespace settings
